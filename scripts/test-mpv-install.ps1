<#
  Headless test of pushmpc-install.ps1's mpv route (stage of the vsplugin component, step-install / step-uninstall -Part mpv, status,
  and install / uninstall as dry runs). Everything happens in a temporary folder: a stage, a fake root for
  mpv-integration.ps1 (-MpvRoot: APPDATA, LOCALAPPDATA, Program Files and the user PATH are files under it) and an
  install folder inside that root. No mpv, VapourSynth or MPC-HC change on this machine; registry: a test root only.
  Prints PASS/FAIL per check; exit code = number of failures.

    powershell -ExecutionPolicy Bypass -File scripts\test-mpv-install.ps1 [-FilterBin <dir>] [-UpdaterExe <exe>]
  -FilterBin / -UpdaterExe: the build outputs its stage runs take (default: the repo's build folders; the core and shaders:
  PUSHMPC_BUILD_DIR), e.g. a stamped tip build.
#>
param([string]$FilterBin = '', [string]$UpdaterExe = '')
$ErrorActionPreference = 'Stop'
$script = Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) 'pushmpc-install.ps1'
. (Join-Path (Split-Path -Parent $script) 'pm_names.ps1')   # the names table beside it ($PmInstallRoot)
. (Join-Path (Split-Path -Parent $script) 'pm_install.ps1')   # New-RegKey: Setup's own way to make a key
$tmp = Join-Path $env:TEMP ("PushMPC-MpvTest-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
$stage = Join-Path $tmp 'stage'; $root = Join-Path $tmp 'root'
$inst = Join-Path $root 'AppData\Local\PushMPC'
$mpvDir = Join-Path $root 'Program Files\mpv'; $conf = Join-Path $mpvDir 'portable_config\mpv.conf'
$rtDir = Join-Path $inst 'vapoursynth'; $userPath = Join-Path $root 'user-path.txt'
$noPins = Join-Path $root 'pins\none.json'
function Lays([string]$out, [string]$part) { $out -match "would have \S+ --apply put in .*\b$part\b" }   # a dry run's word (pm_install.ps1) that this part's files are put in: asked for, or asked not to be there, by the one sentence
$fails = 0
$env:PUSHMPC_REG_ROOT = "Software\PushMPC-MpvTest-$PID"   # the updater's and Setup's keys: a test root, removed at the end
$built = @(if ($FilterBin) { '-FilterBin', $FilterBin }) + @(if ($UpdaterExe) { '-UpdaterExe', $UpdaterExe })
function Check([string]$what, [bool]$ok) { if ($ok) { Write-Host "  PASS  $what" } else { Write-Host "  FAIL  $what" -ForegroundColor Red; $script:fails++ } }
function Run([string]$action, [string[]]$more = @()) {
    # empty pin data of the test's own: a test must never download the runtime
    if (-not (Test-Path $noPins)) { New-Item -ItemType Directory -Force (Split-Path $noPins) | Out-Null; [IO.File]::WriteAllText($noPins, '{}') }
    $a = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script, $action, '-StageDir', $stage, '-InstallDir', $inst, '-MpvRoot', $root, '-PartPins', $noPins) + $more
    $out = & powershell.exe @a 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) { Write-Host $out; throw "$action exited $LASTEXITCODE" }
    return $out
}
function Hash([string]$p) { (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash }
function Snapshot { Get-ChildItem -LiteralPath $root -Recurse -File -Force | Sort-Object FullName | ForEach-Object { "$($_.FullName.Substring($root.Length))=$(Hash $_.FullName)" } }
function StateProp([string]$n) { $p = Join-Path $inst $PmInstallRoot.kStateJson; if (-not (Test-Path $p)) { return $null }; $s = Get-Content $p -Raw | ConvertFrom-Json; if ($s.PSObject.Properties[$n]) { $s.$n } else { $null } }
try {
    New-Item -ItemType Directory -Force $root | Out-Null
    $fakeDll = Join-Path $tmp 'pushmpc_vs.dll'; [IO.File]::WriteAllText($fakeDll, 'fake plugin')

    Write-Host 'stage without pushmpc_vs.dll'
    $o = Run 'stage' (@('-VsPluginDll', (Join-Path $tmp 'missing\pushmpc_vs.dll')) + $built)
    Check 'warns that the vsplugin component is skipped' ($o -match 'vsplugin \(the mpv route\) not staged: missing')
    $need = @($PmParts.Keys | Where-Object { $p = ConvertFrom-Json $PmParts[$_]; $p.kind -eq 'built' -and $p.install -eq 'required' })
    Check "every part an install needs is staged ($($need -join ', ')), the filter's holds its two files, no vsplugin folder" (-not @($need | Where-Object { -not (Test-Path "$stage\$_\manifest.txt") }).Count -and
        (@(Get-ChildItem "$stage\filter" -Recurse -File | ForEach-Object Name | Sort-Object) -join ',') -eq 'manifest.txt,PushMpcExit.dll,PushMpcFilter.ax' -and -not (Test-Path "$stage\vsplugin"))

    Write-Host 'stage with a (fake) pushmpc_vs.dll'
    $o = Run 'stage' (@('-VsPluginDll', $fakeDll) + $built)
    $m = Get-Content "$stage\vsplugin\manifest.txt"
    $want = @('pushmpc_vs.dll') + @($PmShip.vsplugin | ForEach-Object { Split-Path $_ -Leaf })   # the stage's own list (names.json ship.vsplugin)
    Check "vsplugin manifest and folder: component, version, $($want -join ', ')" (($m -contains 'component=vsplugin') -and ($m | Where-Object { $_ -match '^version=\d' }) -and -not @($want | Where-Object { -not ($m -match "^file \S+ \d+ $([regex]::Escape($_))$") -or -not (Test-Path -LiteralPath "$stage\vsplugin\$_") }))
    # install puts the updater into the install folder first (the stage's copy); the vsplugin component installs through its --apply
    New-Item -ItemType Directory -Force $inst | Out-Null; Copy-Item "$stage\app\$($PmNames.kUpdaterExe)" $inst

    Write-Host 'no mpv in the fake root'
    $o = Run 'step-install' @('-Part', 'mpv')
    Check 'reports no mpv / SMPlayer, installs nothing' ($o -match 'no mpv or SMPlayer found' -and -not (Test-Path "$inst\vsplugin"))

    Write-Host 'shinchiro portable mpv with its own mpv.conf; VapourSynth cannot be brought'
    New-Item -ItemType Directory -Force (Split-Path $conf) | Out-Null
    [IO.File]::WriteAllText("$mpvDir\mpv.exe", 'fake'); [IO.File]::WriteAllText("$mpvDir\updater.bat", 'rem')
    [IO.File]::WriteAllText($conf, "vo=gpu-next`r`n[film]`r`nhwdec=d3d11va`r`n")
    $confHash = Hash $conf
    $o = Run 'step-install' @('-Part', 'mpv')
    Check 'detects the shinchiro mpv' ($o -match 'mpv \(shinchiro build\)')
    Check 'vsplugin installed' (Test-Path "$inst\vsplugin\pushmpc_vs.dll")
    Check 'no pins: runtime skipped with a clear message' ($o -match 'VapourSynth could not be brought: no pinned files for' -and -not (Test-Path $rtDir))
    Check 'mpv.conf untouched without a runtime' ((Hash $conf) -eq $confHash -and -not (Test-Path "$conf.pushmpc-backup"))
    [IO.File]::WriteAllText($noPins, '{"vapoursynth-python":{"files":[{"rel":"../own"}]}}')   # a row only this test's data has
    Check 'the pins named on the command line are the ones read' ((Run 'step-install' @('-Part', 'mpv')) -match 'a pinned file outside its folder')
    [IO.File]::WriteAllText($noPins, '{}')

    Write-Host 'runtime present (fake VSScript.dll): dry run'
    New-Item -ItemType Directory -Force $rtDir | Out-Null; [IO.File]::WriteAllText("$rtDir\VSScript.dll", 'fake')
    $before = Snapshot
    $o = Run 'step-install' @('-Part', 'mpv', '-DryRun')
    Check 'dry run changes nothing' ($null -eq (Compare-Object $before (Snapshot)))

    Write-Host 'apply'
    $o = Run 'step-install' @('-Part', 'mpv')
    $t = [IO.File]::ReadAllText($conf)
    Check 'mpv.conf has the PushMPC block with the installed pushmpc.vpy' ($t.StartsWith('# >>> PushMPC managed') -and $t.Contains("$($inst.Replace('\', '/'))/vsplugin/pushmpc.vpy"))
    Check 'runtime folder on the (fake) user PATH' ((Test-Path $userPath) -and ((Get-Content $userPath -Raw) -split ';' | ForEach-Object Trim) -contains $rtDir)
    Check 'state.json records mpvRoute' ($null -ne (StateProp 'mpvRoute'))
    $o = Run 'status'
    Check 'status lists vsplugin and the installed mpv' ($o -match 'vsplugin\s+version' -and $o -match 'mpv \(shinchiro build\): installed True')
    $once = Hash $conf
    Run 'step-install' @('-Part', 'mpv') | Out-Null
    Check 'a second apply changes nothing' ((Hash $conf) -eq $once)

    Write-Host 'remove'
    $bystander = Join-Path $mpvDir 'portable_config\input.conf'; [IO.File]::WriteAllText($bystander, 'q quit'); $was = Hash $bystander
    $o = Run 'step-uninstall' @('-Part', 'mpv')
    Check 'the rest of the player''s folder is as it was' ((Hash $bystander) -eq $was -and (Test-Path "$mpvDir\mpv.exe") -and (Test-Path "$mpvDir\updater.bat"))
    Check 'mpv.conf restored byte for byte, backup gone' ((Hash $conf) -eq $confHash -and -not (Test-Path "$conf.pushmpc-backup"))
    Check 'runtime folder off the user PATH' (-not (((Get-Content $userPath -Raw) -split ';' | ForEach-Object Trim) -contains $rtDir))
    Check 'vsplugin removed; a runtime without our manifest kept' (-not (Test-Path "$inst\vsplugin") -and (Test-Path "$rtDir\VSScript.dll"))
    Check 'state.json without mpvRoute, mpv-integration.json gone' ($null -eq (StateProp 'mpvRoute') -and -not (Test-Path "$inst\mpv-integration.json"))

    Write-Host 'the part set up anew without a network: the VapourSynth Setup brought stays'
    [IO.File]::WriteAllText("$rtDir\manifest.txt", "component=vapoursynth`r`n")
    Run 'step-install' @('-Part', 'mpv') | Out-Null; Run 'step-uninstall' @('-Part', 'mpv') | Out-Null; $o = Run 'step-install' @('-Part', 'mpv')
    Check 'VapourSynth is still there and mpv runs PushMPC again' ((Test-Path "$rtDir\VSScript.dll") -and [IO.File]::ReadAllText($conf).StartsWith('# >>> PushMPC managed'))
    Run 'step-uninstall' @('-Part', 'mpv') | Out-Null
    New-Item -ItemType Directory -Force $rtDir | Out-Null; [IO.File]::WriteAllText("$rtDir\VSScript.dll", 'fake'); Remove-Item "$rtDir\manifest.txt" -ErrorAction SilentlyContinue

    Write-Host 'another install folder: an earlier Setup''s VapourSynth below the data root comes along'
    $was = $inst; $inst = Join-Path $root 'Own'; New-Item -ItemType Directory -Force $inst | Out-Null; Copy-Item "$stage\app\$($PmNames.kUpdaterExe)" $inst
    [IO.File]::WriteAllText("$rtDir\manifest.txt", "component=vapoursynth`r`n"); [IO.File]::WriteAllText($userPath, 'C:\Windows')
    Run 'step-install' @('-Part', 'mpv') | Out-Null
    Check 'moved below the install folder, whole, and on the user PATH there' ((Test-Path "$inst\vapoursynth\VSScript.dll") -and -not (Test-Path $rtDir) -and [IO.File]::ReadAllText($userPath) -eq "C:\Windows;$inst\vapoursynth")
    Run 'step-uninstall' @('-Part', 'mpv') | Out-Null
    New-Item -ItemType Directory -Force $rtDir | Out-Null; [IO.File]::WriteAllText("$rtDir\VSScript.dll", 'the user''s')
    Run 'step-install' @('-Part', 'mpv') | Out-Null; Run 'step-uninstall' @('-Part', 'mpv') | Out-Null
    Check 'a VapourSynth without our manifest at the old place is not touched' ([IO.File]::ReadAllText("$rtDir\VSScript.dll") -eq 'the user''s')
    Remove-Item $inst, $userPath -Recurse -Force; $inst = $was

    Write-Host '-NoMpv'
    $o = Run 'step-install' @('-Part', 'mpv', '-NoMpv')
    Check 'skipped' ($o -match 'mpv and the players built on it: left out, as chosen' -and -not (Test-Path "$inst\vsplugin") -and (Hash $conf) -eq $confHash)

    Write-Host 'install and uninstall, dry runs (MPC-HC, MPC-BE, regsvr32, logon task off)'
    $before = Snapshot
    $off = @('-DryRun', '-NoMpcHc', '-NoMpcBe', '-NoRegister', '-NoTask', '-NoExisting', '-KeepSettings')
    $o = Run 'install' $off
    Check 'install runs the mpv step' ($o -match 'mpv, SMPlayer, MPC-QT' -and (Lays $o 'vsplugin'))
    $o = Run 'uninstall' $off
    Check 'uninstall dry run reaches the end' ($o -match 'Removed' -and $o -notmatch '--vrr-off')
    $vrr = "HKCU:\$env:PUSHMPC_REG_ROOT\$($PmNames.kRegSubVrrBackup)\windows"; New-RegKey $vrr; New-ItemProperty $vrr -Name 'C:\x\vlc.exe' -Value 'none:x' | Out-Null
    Check 'uninstall puts variable refresh back' ((Run 'uninstall' $off) -match 'would run .*--vrr-off')
    Remove-Item (Split-Path $vrr) -Recurse
    Check 'dry runs change nothing' ($null -eq (Compare-Object $before (Snapshot)))
    $recs = Join-Path $inst $PmInstallRoot.kComponentsStateJson
    [IO.File]::WriteAllText($recs, '{"version": 1, "records": {"vsplugin": {"status": "removed", "by": "user", "why": "removed by the user"}}}')
    $o = Run 'install' $off
    Check 'a part the user removed: Setup leaves its step out' ($o -notmatch 'mpv, SMPlayer, MPC-QT' -and -not (Lays $o 'vsplugin'))
    [IO.File]::WriteAllText($recs, '{"version": 1, "records": {"plexnative": {"status": "removed", "by": "user", "why": "removed by the user"}}}')
    Check 'Plex removed by the user: left out, and back when Setup is asked for it (-PlexSwap Yes)' ((Run 'install' $off) -notmatch 'smoother motion inside Plex' -and (Run 'install' ($off + @('-PlexSwap', 'Yes'))) -match 'smoother motion inside Plex')
    Remove-Item $recs
    Check 'Plex unticked in Setup: its part is taken out, as if removed in the app' ((Run 'install' ($off + @('-PlexSwap', 'No'))) -match 'would uninstall plexnative')
    $stateFile = Join-Path $inst $PmInstallRoot.kStateJson; $kept = [IO.File]::ReadAllText($stateFile); $old = $kept | ConvertFrom-Json
    $old | Add-Member choices ([pscustomobject]@{ plex = 'No' }) -Force; [IO.File]::WriteAllText($stateFile, ($old | ConvertTo-Json -Depth 9))
    Check 'an older Setup''s No to Plex still counts' ((Run 'install' $off) -match 'would uninstall plexnative')
    [IO.File]::WriteAllText($stateFile, $kept)

    Write-Host 'the Plex part alone (a stand-in of its installer and of Plex; nothing is elevated)'
    $plex = Join-Path $root 'Program Files\Plex\Plex HTPC'; $pn = Join-Path $inst 'plexnative'; New-Item -ItemType Directory -Force $plex, $pn | Out-Null
    foreach ($f in @{ 'avfilter-8.dll' = 'proxy'; 'avfilter-8-plex.dll' = 'their own'; 'plex.ini' = 'the user''s' }.GetEnumerator()) { [IO.File]::WriteAllText("$plex\$($f.Key)", $f.Value) }
    [IO.File]::WriteAllText("$pn\pushmpc-plex-native.ps1", "param([string]`$Action, [string]`$From, [switch]`$Json)`r`nMove-Item -LiteralPath '$plex\avfilter-8-plex.dll' '$plex\avfilter-8.dll' -Force`r`n[Console]::Out.WriteLine('{""target"":""htpc"",""action"":""' + `$Action + '"",""state"":""uninstalled"",""detail"":""""}'); exit 0")
    $of = Get-Item "$pn\pushmpc-plex-native.ps1"; [IO.File]::WriteAllText("$pn\manifest.txt", "component=plexnative`r`nfile $(Hash $of.FullName) $($of.Length) $($of.Name)"); [IO.File]::WriteAllText("$pn\mine.txt", 'the user''s')
    $plain = 'function Start-Process($FilePath, $ArgumentList, $Verb, $WindowStyle, [switch]$Wait, [switch]$PassThru) { Microsoft.PowerShell.Management\Start-Process -FilePath $FilePath -ArgumentList $ArgumentList -WindowStyle Hidden -Wait -PassThru }; '
    $out = { $ErrorActionPreference = 'Continue'; & powershell.exe -NoProfile -ExecutionPolicy Bypass -Command ($plain + "`$env:ProgramData = '$tmp\pd'; & '$script' step-uninstall -Part plex -InstallDir '$inst'; exit `$LASTEXITCODE") 2>&1 | Out-String }
    Add-Type -OutputAssembly "$plex\Plex HTPC.exe" -OutputType ConsoleApplication -TypeDefinition 'class P { static void Main() { System.Threading.Thread.Sleep(600000); } }'
    $open = Start-Process "$plex\Plex HTPC.exe" -WindowStyle Hidden -PassThru; try { $o = & $out; $rc = $LASTEXITCODE; $on = -not $open.HasExited } finally { if (-not $open.HasExited) { $open.Kill(); $open.WaitForExit() } }
    Check 'Plex is open: said, it goes on, and PushMPC stays in it whole' ($rc -ne 0 -and $o -match 'Plex HTPC is running\. Close it' -and $on -and [IO.File]::ReadAllText("$plex\avfilter-8.dll") -eq 'proxy' -and (Test-Path "$pn\pushmpc-plex-native.ps1"))
    $o = & $out
    Check 'Plex: its own file back, our part gone, the user''s files as they were, in Plex and in our part''s folder' ($LASTEXITCODE -eq 0 -and $o -match 'htpc, uninstall' -and [IO.File]::ReadAllText("$plex\avfilter-8.dll") -eq 'their own' -and [IO.File]::ReadAllText("$plex\plex.ini") -eq 'the user''s' -and (@(Get-ChildItem -LiteralPath $pn -Force).Name -join ' ') -eq 'mine.txt')
    Remove-Item -LiteralPath $pn -Recurse -Force   # looked at
    # its other way, the swapped libmpv: the same question, the same two answers
    $sw = Join-Path $inst 'plex'; $lib = "$plex\libmpv-2.dll"; New-Item -ItemType Directory -Force "$sw\backup" | Out-Null; [IO.File]::WriteAllText($lib, 'swapped'); [IO.File]::WriteAllText("$sw\backup\libmpv-2.dll", 'their own')
    [IO.File]::WriteAllText("$sw\plex.json", (@{ Name = 'Plex HTPC'; Dir = $plex; Dll = $lib; Backup = "$sw\backup\libmpv-2.dll"; PlexSha = (Hash "$sw\backup\libmpv-2.dll"); OursSha = (Hash $lib) } | ConvertTo-Json))
    $open = Start-Process "$plex\Plex HTPC.exe" -WindowStyle Hidden -PassThru; try { $o = & $out; $rc = $LASTEXITCODE } finally { if (-not $open.HasExited) { $open.Kill(); $open.WaitForExit() } }
    Check 'Plex is open with the swapped libmpv in it: said, and nothing is taken out' ($rc -ne 0 -and $o -match 'Plex HTPC is running\. Close it' -and [IO.File]::ReadAllText($lib) -eq 'swapped' -and (Test-Path "$sw\backup\libmpv-2.dll"))
    $o = & $out
    Check 'and once it is closed its own libmpv is back' ($LASTEXITCODE -eq 0 -and [IO.File]::ReadAllText($lib) -eq 'their own' -and -not (Test-Path $sw))

    Write-Host "SVP's VapourSynth on the (fake) user PATH (RC2 F5)"
    Remove-Item $rtDir -Recurse -Force
    $svp = Join-Path $root 'Program Files\SVP 4\mpv64'
    New-Item -ItemType Directory -Force $svp | Out-Null; [IO.File]::WriteAllText("$svp\VSScript.dll", 'fake SVP'); [IO.File]::WriteAllText("$svp\mpv.exe", 'fake SVP mpv')
    [IO.File]::WriteAllText($userPath, "C:\Windows;$svp")
    $o = Run 'step-install' @('-Part', 'mpv')
    Check "SVP's VSScript.dll is not taken as the user's own" ($o -match 'belongs to SVP' -and $o -notmatch 'your own installation')
    Check 'PushMPC wants its own runtime (no pins: skipped), mpv.conf untouched' ($o -match 'VapourSynth could not be brought' -and (Hash $conf) -eq $confHash)
    Check "SVP's mpv is detected and left alone" ($o -match "SVP's mpv" -and $o -match 'left alone')
    $own = Join-Path $root 'VapourSynth'
    New-Item -ItemType Directory -Force $own | Out-Null; [IO.File]::WriteAllText("$own\VSScript.dll", 'fake own')
    [IO.File]::WriteAllText($userPath, "C:\Windows;$svp;$own")
    $o = Run 'step-install' @('-Part', 'mpv')
    Check 'a VapourSynth outside SVP still counts as the user''s own' ($o -match [regex]::Escape("your own installation ($own)"))
    Run 'step-uninstall' @('-Part', 'mpv') | Out-Null
    Check 'mpv.conf restored after the own-runtime apply' ((Hash $conf) -eq $confHash)
    New-Item -ItemType Directory -Force $rtDir | Out-Null; [IO.File]::WriteAllText("$rtDir\VSScript.dll", 'fake')
    [IO.File]::WriteAllText($userPath, "C:\Windows;$svp")
    Run 'step-install' @('-Part', 'mpv') | Out-Null
    $parts = @((Get-Content $userPath -Raw).Split(';') | ForEach-Object Trim | Where-Object { $_ })
    Check 'our runtime goes in front of SVP''s folder on the user PATH' ($parts[0] -eq $rtDir -and $parts -contains $svp)
    Run 'step-uninstall' @('-Part', 'mpv') | Out-Null
    $parts = @((Get-Content $userPath -Raw).Split(';') | ForEach-Object Trim | Where-Object { $_ })
    Check 'remove takes only our entry off the user PATH' (($parts -join ';') -eq "C:\Windows;$svp")

    Write-Host 'repair with a same-version component whose files differ (RC2 F3), dry run'
    foreach ($n in $need) { & robocopy "$stage\$n" "$inst\$n" /E /NFL /NDL /NJH /NJS /NP | Out-Null }
    $o = Run 'install' $off
    Check 'identical components: already installed' ($o -match 'filter \S+ is already installed \(every file matches' -and $o -match 'core \S+ is already installed \(every file matches')
    $ax = "$inst\filter\PushMpcFilter.ax"; [IO.File]::AppendAllText($ax, 'x')
    $mf = "$inst\filter\manifest.txt"; $fi = Get-Item $ax
    $lines = @(Get-Content $mf | ForEach-Object { if ($_ -match '^file \S+ \d+ PushMpcFilter\.ax$') { "file $(Hash $ax) $($fi.Length) PushMpcFilter.ax" } else { $_ } })
    [IO.File]::WriteAllLines($mf, $lines)
    $o = Run 'install' $off
    Check 'same version, other files: the filter is replaced' ($o -match 'filter : same version \S+, but the files differ from this setup''s: PushMpcFilter\.ax' -and (Lays $o 'filter'))
    Check 'the core still counts as installed' ($o -match 'core \S+ is already installed')
    [IO.File]::AppendAllText("$inst\core\pushcore.dll", 'x')
    $o = Run 'install' $off
    Check 'an installed file that does not match its own manifest is repaired too' ($o -match 'core : the installed files do not match their manifest: pushcore\.dll')
} finally {
    if (Test-Path $tmp) { Remove-Item $tmp -Recurse -Force }
    Remove-Item "HKCU:\$env:PUSHMPC_REG_ROOT" -Recurse -Force -ErrorAction SilentlyContinue; Remove-Item Env:PUSHMPC_REG_ROOT
}
Write-Host ''
Write-Host ("{0} failure(s)" -f $fails)
exit $fails
