# PushMPC Setup's side of the component engine: what this PC gets is the engine's plan, what comes, is repaired and goes is its work, and its records say
# what is installed. Setup adds the user's choices, where this PC may hold the files already, and Microsoft's Visual C++ files beside the programs.
# Loaded by pushmpc-install.ps1 (pm_names.ps1 $PmShip.app); runs in its scope, reads its parameters.

# ------------------------------------------------------------------------------------------------ existing installs
# PushFPS or Veyra already on this PC: folders that may hold the same files (never written to; the engine copies what is whole by its hash).
function Find-ExistingInstalls {
    $dirs = @()
    foreach ($root in @('HKCU:', 'HKLM:')) {
        foreach ($view in @('Software\Microsoft\Windows\CurrentVersion\Uninstall', 'Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall')) {
            $k = "$root\$view"
            if (-not (Test-Path $k)) { continue }
            foreach ($e in Get-ChildItem $k -ErrorAction SilentlyContinue) {
                $p = Get-ItemProperty $e.PSPath -ErrorAction SilentlyContinue
                if (-not $p -or $p.DisplayName -notmatch '^(PushFPS|Veyra)') { continue }
                foreach ($v in @($p.InstallLocation, $p.DisplayIcon)) {
                    if (-not $v) { continue }
                    $d = ($v -replace '"', '') -replace ',\d+$', ''
                    if ($d -like '*.exe') { $d = Split-Path $d }
                    if (Test-Path $d) { $dirs += $d }
                }
            }
        }
    }
    foreach ($d in @((Join-Path $env:LOCALAPPDATA 'Programs\PushFPS'), (Join-Path $env:LOCALAPPDATA 'Programs\Veyra'))) { if (Test-Path $d) { $dirs += $d } }
    return @($dirs | ForEach-Object { (Resolve-Path $_).Path.TrimEnd('\') } | Select-Object -Unique)
}
# Microsoft's Visual C++ runtime beside every DLL under $dir that needs it (pm_fetch.ps1 Add-VcRuntime finds them; runtime-pins.json VcRuntime). A failure
# is a warning: a PC with Microsoft's runtime installed needs none of them. Every install and repair comes here, so what one run could not get, the next does.
# Where a part was taken out and nothing that needs these files is left, they go, and the folder with them; Setup's choice for PushFlow (pmml.txt) stays for
# a PushFlow that comes back. One that is in use goes the next time.
function Add-VcFiles([string]$dir) {
    if ($DryRun -or -not (Test-Path -LiteralPath $dir)) { return }
    $cache = if ($PackageCache) { $PackageCache } else { Join-Path $InstallDir 'download' }
    $why = try {
        $vc = (Read-Json (Get-ListFile 'runtime-pins.json')).VcRuntime; $ms = @($vc.x64.files.PSObject.Properties.Name)
        foreach ($d in @(Get-ChildItem -LiteralPath $dir -Recurse -Directory)) {
            $in = @(Get-ChildItem -LiteralPath $d.FullName -Force)
            if (-not $in.Count -or @($in | Where-Object { $_.PSIsContainer -or $ms + 'pmml.txt' -notcontains $_.Name }).Count) { continue }
            $in | Where-Object { $ms -contains $_.Name } | Remove-Item -Force -ErrorAction SilentlyContinue
            if (-not @(Get-ChildItem -LiteralPath $d.FullName -Force).Count) { Remove-Item -LiteralPath $d.FullName -Force -ErrorAction SilentlyContinue }
        }
        (Add-VcRuntime $vc $dir $cache (Join-Path $InstallDir 'runtime')).Error
    } catch { $_.Exception.Message }
    if ($why) { Warn "Microsoft's Visual C++ runtime is not complete in ${dir} (the next Setup tries again): $why" }
}

# ------------------------------------------------------------------------------------------------ the component engine
# every unlock switched off here (PUSHMPC_DISABLE_<UNLOCK>=1, true, yes or on; or HKCU\Software\PushMPC\Unlocks <unlock> = 0; read whole: the names as given, the engine matches them in any case)
function Get-UnlocksOff {
    $e = @(Get-ChildItem Env: | Where-Object { $_.Name -like 'PUSHMPC_DISABLE_*' -and $_.Value -match '^(1|true|yes|on)$' } | ForEach-Object { $_.Name.Substring(16) })
    $r = @(try { $k = Get-Item "$PmKey\Unlocks" -ErrorAction Stop; $k.GetValueNames() | Where-Object { $k.GetValue($_) -eq 0 } } catch { })
    @($e + $r | Where-Object { $_ -match '^[A-Za-z0-9_]+$' } | Sort-Object -Unique)   # SwitchName: a name with a blank or comma is no switch
}
# The component engine's plan for this PC (logic/components over schema/components.json): PushMpcUpdater.exe --components plan --json
# for the adapter (Get-GpuInfo: the PUSHMPC_TEST_GPU stand-in or this PC's), the unlocks switched off, the install folder's records (a damaged
# file: its .bak's user records) and the user's Setup choices over them (Get-UserChoices; -Save writes them there: install). The exe: -UpdaterExe,
# else the one next to this script (the package's), else this setup's, else the installed one; none, or no plan from it, stops Setup. One run per input.
$ComponentPlans = @{}
function Get-ComponentPlan([string]$Choices = (Get-UserChoices), [switch]$Save) {
    $a = @(Get-EngineArgs plan $Choices) + @(if ($Save) { '--save' })
    $key = $a -join '|'
    if ($ComponentPlans.ContainsKey($key)) { return $ComponentPlans[$key] }
    $r = Invoke-ComponentEngine $a
    $plan = $null; try { $plan = $r.Out | ConvertFrom-Json } catch { }
    if ($r.Code -ne 0 -or -not $plan -or $null -eq $plan.want) { Fail "PushMpcUpdater.exe --components plan gave no plan (exit $($r.Code)): $($r.Out)" }
    if ($Save) { $ComponentPlans.Clear() }   # the state changed: every plan read before it is stale
    $ComponentPlans[$key] = $plan
    return $plan
}
function Get-EngineArgs([string]$verb, [string]$Choices) {
    $g = Get-GpuInfo; $off = @(Get-UnlocksOff) -join ','
    @('--components', $verb, '--json', '--gpu', ('{0:X4}:{1:X4}:{2}' -f [int]$g.Vendor, [int]$g.Device, $g.Name)) + @(if ($off) { '--unlocks-off', $off }) +
         @(if ($InstallDir) { '--install-dir', $InstallDir }) + @(if ($Choices) { '--user', $Choices })
}
# what a call that brings files needs beside: the pin data ($lists: the folder whose lists count, else the installed ones), where this PC may hold the
# files already (-PackageCache, a PushFPS or Veyra here), and this process: Setup stopped = the loading stops
function Get-FetchArgs([string]$lists) {
    $pins = if ($PartPins) { $PartPins } elseif ($lists) { Join-Path $lists 'pins.json' } else { Get-ListFile 'pins.json' }
    $near = @(if ($PackageCache) { $PackageCache }) + @(if (-not $NoExisting) { Find-ExistingInstalls })
    @('--setup', '--pins', "$pins", '--parent-pid', "$PID") + @(if ($near) { '--from', ($near -join '|') })
}
# -Line: called with each line as it comes; what it answers besides is in Out (the lines of a load are only progress)
function Invoke-ComponentEngine([string[]]$a, [scriptblock]$Line) {
    $exe = @($UpdaterExe, (Join-Path $PSScriptRoot 'PushMpcUpdater.exe'), $(if ($StageDir) { Join-Path $StageDir 'app\PushMpcUpdater.exe' }), $(if ($InstallDir) { Join-Path $InstallDir 'PushMpcUpdater.exe' })) | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
    if (-not $exe) { Fail "PushMpcUpdater.exe not found (-UpdaterExe, next to Setup's script or in the install folder): Setup cannot plan the components" }
    $p = New-Object Diagnostics.Process
    $p.StartInfo = New-Object Diagnostics.ProcessStartInfo $exe, (($a | ForEach-Object { if ("$_" -match '[\s"]') { '"' + ("$_" -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"' } else { "$_" } }) -join ' ')
    $p.StartInfo.UseShellExecute = $false; $p.StartInfo.RedirectStandardOutput = $true; $p.StartInfo.CreateNoWindow = $true; $p.StartInfo.StandardOutputEncoding = [Text.Encoding]::UTF8
    [void]$p.Start(); $out = New-Object Text.StringBuilder
    while ($null -ne ($l = $p.StandardOutput.ReadLine())) {
        if (-not $l.StartsWith('{"step": "load"')) { [void]$out.AppendLine($l) }
        if ($Line) { & $Line $l }
    }
    $p.WaitForExit()
    [pscustomobject]@{ Code = $p.ExitCode; Out = $out.ToString() }
}
# The user's Setup choices as the engine's by:user records (id=removed|wanted|auto): -Xess Yes / No, -ExperimentalExtras No = every community row
# of the catalogue removed, -Pmml No = the PushFlow runtime (EP) this card gets removed, -AnimeUpscalers No = the anime upscalers' models, -PlexSwap No = the
# Plex part; Yes of these three = Auto decides again; Auto = no record (an earlier choice stays); -ComponentChoice = any row by its id, as the engine reads it.
$GraphRows = @($PmPartFolders.Keys | Where-Object { $PmPartFolders[$_] -like '*\graphs\*' })   # the anime upscalers: their weights lie beside the graphs this release ships
function Get-UserChoices {
    $c = @(@(@{ Yes = 'xess=wanted'; No = 'xess=removed' }["$Xess"], @{ Yes = 'plexnative=auto'; No = 'plexnative=removed' }["$PlexSwap"]) | Where-Object { $_ })
    if ($ExperimentalExtras -eq 'No') { $p = Get-ComponentPlan ''; $c += @(@($p.want) + @($p.skipped) | Where-Object community | ForEach-Object { "$($_.id)=removed" }) }
    foreach ($s in @($Pmml, '^pmml-'), @($AnimeUpscalers, "^($($GraphRows -join '|'))$")) {
        if ($s[0] -in 'Yes', 'No') { $p = Get-ComponentPlan ''; $c += @(@($p.want) + @(if ($s[0] -eq 'Yes') { $p.skipped }) | Where-Object id -match $s[1] | ForEach-Object { "$($_.id)=$(if ($s[0] -eq 'Yes') { 'auto' } else { 'removed' })" }) }
    }
    if ($ComponentChoice) { $c += $ComponentChoice }
    $c -join ','
}
# One operation of the component engine on these parts, in this order, in the install folder: install | repair | uninstall | reinstall (its record
# names the part then). -Auto: Setup's own doing, not the user's: a part the user removed stays out. '' or why not
function Invoke-ComponentOp([string]$op, [string[]]$ids, [switch]$Auto) {
    foreach ($id in $ids) {
        $r = Invoke-ComponentEngine (@('--components', 'run', '--op', $op, '--id', $id, '--json', '--install-dir', $InstallDir) + @(Get-FetchArgs) + @(if ($Auto) { '--by', 'auto' }))
        if ($r.Code) { $why = @($r.Out -split '\r?\n' | Where-Object { $_ -like '{"op"*' }) | Select-Object -Last 1; return "$(if ($why) { (ConvertFrom-Json $why).why } else { "$($r.Out)".Trim() }) (exit $($r.Code))" }
    }
    return ''
}
# the parts wanted on their own (not pulled by a part that requires them), by the last name of their member map (source "pin:<pin>#<key>.<part>"), in catalogue order
function Get-WantedParts([string]$like) { @((Get-ComponentPlan).want | Where-Object { $_.id -like $like -and -not $_.requiredBy } | ForEach-Object { ($_.source -replace '\.files$' -split '\.')[-1] }) }

# ------------------------------------------------------------------------------------------------ the installed parts
# the engine's records of this install: id -> { status, by, files, ... }
function Get-PartRecords {
    $f = Join-Path $InstallDir $PmInstallRoot.kComponentsStateJson; $r = @{}
    if (Test-Path -LiteralPath $f) { try { foreach ($p in (Read-Json $f).records.PSObject.Properties) { $r[$p.Name] = $p.Value } } catch { } }
    return $r
}
# the top folders the parts lie in, as their records have it, and an earlier Setup's (state.json "fetched"): what the uninstall of everything removes
function Get-PartTops($state) {
    $rec = Get-PartRecords; $ids = @($PmPartFolders.Keys | ForEach-Object { ($_ -split '@')[0] } | Where-Object { $rec[$_] -and $rec[$_].status -in 'installed', 'failed' })
    @(@($ids | ForEach-Object { $rec[$_].files } | ForEach-Object { $_.path }) + @(Get-StateValue $state 'fetched') | Where-Object { $_ } | ForEach-Object { ($_ -split '[\\/]')[0] } | Sort-Object -Unique)
}
# status: each part's line, its files as its record has them (-Hash: their SHA-256 too)
function Show-Parts([switch]$Hash) {
    $rec = Get-PartRecords
    foreach ($id in @($rec.Keys | Where-Object { $rec[$_].status -in 'installed', 'failed' -and $rec[$_].files } | Sort-Object)) {
        $bad = @(foreach ($f in $rec[$id].files) { $p = Join-Path $InstallDir $f.path
            if (-not (Test-Path -LiteralPath $p)) { "$($f.path) missing" } elseif ((Get-Item -LiteralPath $p).Length -ne $f.size) { "$($f.path) size" } elseif ($Hash -and (Get-Sha256 $p) -ine $f.sha256) { "$($f.path) hash" } })
        Info ('{0,-22} {1}, {2} files{3}' -f $id, $(if ($rec[$id].version) { "version $($rec[$id].version)" } else { $rec[$id].status }), @($rec[$id].files).Count, $(if ($bad) { " - PROBLEM: $(($bad | Select-Object -First 6) -join '; ')" } elseif ($Hash) { ' - all hashes match' }))
    }
}
# A folder an earlier Setup laid down as one piece, with a manifest.txt of its own, after the engine has taken it over: of the files that
# manifest lists go those no part's record names (Microsoft's Visual C++ files stay beside the DLLs that need them, and so does what lies in the folder of
# a wanted part without a record: Windows brought that), then the manifest. A file it does not list is not PushMPC's and stays.
function Remove-OldForm([string]$dir) {
    $m = Read-Manifest $dir
    if (-not $m -or $DryRun) { return }
    $root = (Resolve-Path -LiteralPath $InstallDir).Path.TrimEnd('\') + '\'; $at = (Resolve-Path -LiteralPath $dir).Path.TrimEnd('\') + '\'
    $rec = Get-PartRecords; $keep = @{}; foreach ($r in $rec.Values) { foreach ($f in @($r.files | Where-Object { $_ })) { $keep[$f.path.Replace('/', '\')] = $true } }
    $open = @((Get-ComponentPlan).want | Where-Object { -not $rec[$_.id] -and $PmPartFolders[$_.id] } | ForEach-Object { $PmPartFolders[$_.id] + '\' })
    $gone = @(foreach ($f in $m.files) {
        $rel = ($at + $f.Rel).Substring($root.Length)
        if (-not $keep[$rel] -and (Split-Path -Leaf $rel) -notmatch $VcRuntimeName -and -not @($open | Where-Object { $rel.StartsWith($_, [StringComparison]::OrdinalIgnoreCase) }).Count -and (Test-Path -LiteralPath ($at + $f.Rel) -PathType Leaf)) { $at + $f.Rel }
    })
    foreach ($f in $gone) { Remove-Item -LiteralPath $f -Force }
    Remove-Item -LiteralPath (Join-Path $dir 'manifest.txt') -Force
    Get-ChildItem -LiteralPath $dir -Recurse -Directory | Sort-Object { $_.FullName.Length } -Descending | Where-Object { -not @(Get-ChildItem -LiteralPath $_.FullName -Force).Count } | Remove-Item -Force
    Info "$dir is now the component engine's$(if ($gone.Count) { "; $($gone.Count) files no part needs any more removed" })"
}
# every such folder of an earlier Setup: the parts' folders and those above them where a manifest of PushMPC's lies, and the ones its state.json names
function Find-OldForms($state) {
    $dirs = @($PmPartFolders.Values | ForEach-Object { $d = $_; while ($d) { $d; $d = Split-Path $d } }) + @(Get-StateValue $state 'fetched') | Where-Object { $_ } | Sort-Object -Unique
    @($dirs | ForEach-Object { Join-Path $InstallDir $_ } | Where-Object { $f = Join-Path $_ 'manifest.txt'; (Test-Path -LiteralPath $f) -and "$(Get-Content -LiteralPath $f -TotalCount 1)" -like '# PushMPC component manifest*' })
}

# ------------------------------------------------------------------------------------------------ install, repair, update
$AbsentParts = @()   # what this PC should have and could not be brought: Setup ends with exit 1
# Every part this PC should have, in the engine's one provision run (it installs, repairs and removes to the plan; what lies whole here is never loaded
# again). $new: PushMPC's own parts this Setup is about to put in, so
# their staged lists and graphs count; of any other the installed ones do. Then what an earlier Setup left
# in its own form goes, and what Setup adds beside the parts comes: the graphs this release ships, Microsoft's Visual C++ files.
function Install-ComponentRows($state, [string[]]$new = @()) {
    $of = { param($part) Get-PartDir $(if ($new -contains $part) { $StageDir } else { $InstallDir }) $part }; $lists = & $of 'lists'
    # an earlier "AMD FSR SDK: no" meant the older set in Veyra's package; the parts have only the one set, so Auto decides again
    $old = [bool](Read-Manifest (Join-Path $InstallDir 'runtime'))
    $choices = @((Get-UserChoices), $(if ($old -and (Get-PartRecords)['amd-fidelityfx'].status -eq 'removed') { 'amd-fidelityfx=auto' }) | Where-Object { $_ }) -join ','
    $want = @((Get-ComponentPlan $choices).want | ForEach-Object id); $load = @{ at = 0; said = '' }; $said = New-Object Collections.ArrayList
    if ($Machine -and -not $DryRun) { M 'cancel|1' }   # until the last part is there Setup may be stopped: the engine leaves no part half done
    $r = Invoke-ComponentEngine (@(Get-EngineArgs provision $choices) + @(Get-FetchArgs $lists) + @(if ($DryRun) { '--dry-run' })) {
        param($text)
        if ($text -notlike '{*') { return }
        $l = ConvertFrom-Json $text
        if ($l.step -eq 'load') {
            $now = 'Downloading {0}: {1:N0} of {2:N0} MB' -f $(if ($PmPartNames[$l.id]) { $PmPartNames[$l.id] } else { $l.id }), ($l.done / 1MB), ($l.total / 1MB)
            if ($now -eq $load.said) { return }
            $load.said = $now; $load.at = [math]::Max($load.at, [array]::IndexOf($want, $l.id)); $part = if ($l.total) { $l.done / $l.total } else { 0 }
            Progress (5 + [int](80 * ($load.at + $part) / [math]::Max($want.Count, 1))) $now
        } elseif ($l.step) { if ($l.step -eq 'fetch') { Info "  $($l.id): $($l.file)" } }
        elseif ($l.id) {   # the last line sums up what each part's own line has said
            [void]$said.Add($l)
            if ($DryRun) { Dry "would $($l.op) $($l.id)" }
            elseif (-not $l.ok) { Warn "$($l.id): $($l.op) failed ($($l.why)); run Repair to try again"; if ($l.absent) { $script:AbsentParts += $l.id } }   # not absent: an older file of it still works
            elseif ($l.op -eq 'uninstall') { Info "removed $($l.id)" }
        }
    }
    if ($Machine -and -not $DryRun) { M 'cancel|0' }
    if ($r.Code -and -not $said.Count) { Warn "PushMpcUpdater.exe --components provision: exit $($r.Code): $($r.Out)"; $script:AbsentParts += 'the parts' }
    if ($DryRun) { return }
    $ComponentPlans.Clear()   # the records changed
    if (-not $r.Code) {   # a part that did not come keeps its older files, and the earlier form with them, until the next run
        foreach ($d in @(Find-OldForms $state)) { Remove-OldForm $d }
        Set-StateValue $state 'fetched' @()
        $back = Join-Path $InstallDir 'previous\runtime'; if (Test-Path -LiteralPath $back) { Remove-Item -LiteralPath $back -Recurse -Force }   # the way back to the one-piece form
    }
    $graphs = Join-Path $InstallDir 'pmml\graphs'; $ship = Join-Path (& $of 'core') 'anime-sr-graphs'; $anime = @((Get-ComponentPlan).want | Where-Object { $GraphRows -contains $_.id }).Count
    if ($anime -and -not (Test-Path -LiteralPath $ship)) { Warn 'anime upscalers: this release has no graphs for them: Auto skips them' }
    foreach ($f in @(if (Test-Path -LiteralPath $ship) { Get-ChildItem -LiteralPath $ship -Recurse -File -Filter '*.onnx' })) {
        $to = Join-Path $graphs $f.FullName.Substring((Resolve-Path -LiteralPath $ship).Path.Length + 1)
        if ($anime) { New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null; Copy-Item -LiteralPath $f.FullName $to -Force } elseif (Test-Path -LiteralPath $to) { Remove-Item -LiteralPath $to -Force }
    }
    foreach ($d in 'runtime', 'pmml') { Add-VcFiles (Join-Path $InstallDir $d) }
}
# A repair or update (quiet ones too) keeps what the first install chose: a choice the caller left at Auto follows the recorded one (state "choices",
# written by every install). The choices about parts are the engine's by:user records; an older record's PushFlow runtime "no" becomes one at this
# install's save, unless it was made for another maker's card
function Use-EarlierChoices($state) {
    $c = Get-StateValue $state 'choices'
    if (-not $c) { return }
    $m = Read-Manifest (Join-Path $InstallDir 'runtime'); $was = if ($c.PSObject.Properties['vendor']) { "$($c.vendor)" } elseif ($m) { "$($m.kv['vendor'])" } else { '' }
    $here = if ((Get-GpuInfo).Vendor -eq 0x10DE) { 'NVIDIA' } else { 'AMD' }
    if ($Pmml -eq 'Auto' -and $c.PSObject.Properties['pmml'] -and $c.pmml -ne 'Yes' -and @(Get-StateValue $state 'fetched') -notcontains 'pmml\ort' -and (-not $was -or $was -eq $here)) { $script:Pmml = 'No'; Info 'PushFlow runtime: this install did not have it, so a repair or update does not download it (-Pmml Yes adds it)' }
    if ($PlexSwap -eq 'Auto' -and $c.PSObject.Properties['plex'] -and $c.plex -eq 'No') { $script:PlexSwap = 'No' }   # an earlier record's No to Plex: the engine's record from this install on
    if ($MpvBuild -eq 'Auto' -and $c.PSObject.Properties['mpvbuild'] -and $c.mpvbuild -eq 'No') { $script:MpvBuild = 'No' }
    if ($LibmpvSwap -eq 'Auto' -and $c.PSObject.Properties['libmpv'] -and $c.libmpv -eq 'No') { $script:LibmpvSwap = 'No' }
}
# the choices that have no catalogue row yet (PushMPC's mpv, libmpv: CM5); the catalogue rows' choices are
# the engine's by:user records (Get-ComponentPlan -Save)
function Save-Choices($state) {
    Set-StateValue $state 'choices' ([pscustomobject][ordered]@{
        mpvbuild = $(if ($MpvBuild -eq 'No') { 'No' } else { 'Yes' }); libmpv = $(if ($LibmpvSwap -eq 'No') { 'No' } else { 'Yes' }) })
}
