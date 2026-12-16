# PushMPC Setup's shared part: what every player route uses (manifests, the runtime, stage and package, state, the Auto plan,
# the one apply path). Loaded by pushmpc-install.ps1 (pm_names.ps1 $PmShipFiles); runs in its scope, reads its parameters.

# Every place a player can be, in the table's order (the rule is in schema/gen.js, DETECT_KEYS); the first is the one used
function Find-PlayerFiles($row) {
    $d = $row.detect; if (-not $d) { return @() }
    $expand = { param($s)
        $all = switch -Regex ($s) {
            '^%PATH%$' { @($env:PATH -split ';') }
            '^%Programs%' { foreach ($r in @($env:ProgramFiles, ${env:ProgramFiles(x86)}, $(if ($env:LOCALAPPDATA) { Join-Path $env:LOCALAPPDATA 'Programs' }))) { if ($r) { $r + $s.Substring(10) } } }
            default { [Environment]::ExpandEnvironmentVariables($s) } }
        foreach ($e in @($all)) { if ($e -and $e -notmatch '%') { $e.TrimEnd('\', '/') } } }
    $uninst = { param($pre)
        foreach ($u in 'HKCU:', 'HKLM:') { foreach ($w in '', 'WOW6432Node\') {
            foreach ($k in @(Get-ChildItem "$u\Software\${w}Microsoft\Windows\CurrentVersion\Uninstall" -ErrorAction SilentlyContinue)) {
                $pr = Get-ItemProperty $k.PSPath -ErrorAction SilentlyContinue
                if (-not ($pr.PSObject.Properties['DisplayName'] -and $pr.DisplayName -like "$pre*")) { continue }
                if ($pr.PSObject.Properties['InstallLocation'] -and $pr.InstallLocation) { $pr.InstallLocation }
                elseif ($pr.PSObject.Properties['UninstallString'] -and $pr.UninstallString) { Split-Path -Parent $pr.UninstallString.Trim('"') } } } } }
    $cands = @(foreach ($g in @($d.reg)) { if ($g) { $k, $v = $g -split '\|'; (Get-ItemProperty -Path ($k -replace '^(HK..)\\', '$1:\') -Name $v -ErrorAction SilentlyContinue).$v } }) +
        @(foreach ($pre in @($d.uninstall)) { if ($pre) { & $uninst $pre } }) + @(foreach ($s in @($d.path)) { if ($s) { & $expand $s } })
    $skip = @(foreach ($s in @($d.skip)) { if ($s) { & $expand $s } })
    $hits = @(foreach ($f in $(if ($d.file) { @($d.file) } else { @('') })) { foreach ($c in $cands) {
        if (-not $c -or $skip -contains $c.TrimEnd('\')) { continue }
        if ($f -and (Split-Path -Leaf $c) -eq $f -and (Test-Path -LiteralPath $c -PathType Leaf)) { $c }
        elseif ($f -and (Test-Path -LiteralPath (Join-Path $c $f) -PathType Leaf)) { Join-Path $c $f }
        elseif (-not $f -and (Test-Path -LiteralPath $c)) { $c } } })
    $hits += @(foreach ($a in @($d.appx)) { if ($a -and (Get-AppxPackage -Name $a -ErrorAction SilentlyContinue)) { "appx:$a" } })
    return @($hits | Select-Object -Unique)
}
function Find-PlayerFile([string]$id) { @(Find-PlayerFiles ($PmPlayers | Where-Object { $_.player -eq $id -and $_.os -eq 'win' }))[0] }
# A registry key, created only when it is missing: New-Item -Force on an existing key replaces it with an EMPTY key
# (every value and subkey goes; R-REG1 wiped HKCU\Software\PushMPC this way). Never call New-Item -Force on a key directly.
function New-RegKey([string]$Key) { if (-not (Test-Path -LiteralPath $Key)) { New-Item -Path $Key -Force | Out-Null } }
# a change in that key, as the players and the app make theirs: under the key's writer locks (settings, HDR pins; platform/os/writer_lock.h)
function Invoke-SettingsWrite([string]$what, [scriptblock]$change) {
    $held = @()
    try {
        foreach ($lockName in $PmNames.kSettingsWriteMutexWin, $PmNames.kHdrPinMutexWin) {
            $lock = New-Object Threading.Mutex($false, (Get-PmScopedName $lockName))
            try { $got = $lock.WaitOne(2000) } catch [Threading.AbandonedMutexException] { $got = $true }
            if (-not $got) { $lock.Dispose(); Warn "$what`: not done, another program is changing PushMPC's settings"; return }
            $held += $lock
        }
        & $change
    } finally { foreach ($lock in $held) { $lock.ReleaseMutex(); $lock.Dispose() } }
}
# Setup's own values there: set when the user has none (the state file remembers it), taken back only while they are still Setup's
function Set-OwnValue($state, [string]$name, [string]$value, [string]$stateName) {
    Invoke-SettingsWrite "The setting $name" {
        if ((Get-ItemProperty $PmKey -Name $name -ErrorAction SilentlyContinue).$name) { return }
        New-RegKey $PmKey; Set-ItemProperty $PmKey -Name $name -Value $value; Set-StateValue $state $stateName $value
    }
}
function Clear-OwnValue($state, [string]$name, [string]$stateName) {
    $own = Get-StateValue $state $stateName
    if (-not $own -or $DryRun) { return }
    Invoke-SettingsWrite "The setting $name" { if ((Get-ItemProperty $PmKey -Name $name -ErrorAction SilentlyContinue).$name -eq $own) { Remove-ItemProperty $PmKey -Name $name -ErrorAction SilentlyContinue } }
}
# The video controllers' vendors (NVIDIA, AMD, Intel, Other), from the PCI vendor id or the name.
# Tests: PUSHMPC_TEST_CONTROLLERS="<vendor hex>:<device hex>:<name>[;...]" stands in for them (';' alone: none).
function Get-GpuVendorsPresent {
    $list = if ($env:PUSHMPC_TEST_CONTROLLERS) {
        @($env:PUSHMPC_TEST_CONTROLLERS.Split(';') | Where-Object { $_ } | ForEach-Object { $p = $_.Split(':', 3); [pscustomobject]@{ Ven = $p[0]; Name = "$($p[2])" } })
    } else {
        @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | ForEach-Object {
            $ven = if ("$($_.PNPDeviceID)" -match 'VEN_([0-9A-Fa-f]{4})') { $Matches[1] } else { '' }
            [pscustomobject]@{ Ven = $ven; Name = "$($_.Name) $($_.AdapterCompatibility)" } })
    }
    @($list | ForEach-Object {
        if ($_.Ven -eq '10DE' -or $_.Name -match 'NVIDIA') { 'NVIDIA' }
        elseif ($_.Ven -eq '1002' -or $_.Name -match '\bAMD\b|Radeon|Advanced Micro Devices') { 'AMD' }
        elseif ($_.Ven -eq '8086' -or $_.Name -match 'Intel') { 'Intel' }
        elseif ($_.Ven -eq '1414' -or $_.Name -match 'Microsoft Basic') { }   # a software adapter is no card
        else { 'Other' } } | Sort-Object -Unique)
}
function Resolve-GpuVendor {
    if ($Gpu -ne 'Auto') { return $Gpu }
    $have = @(Get-GpuVendorsPresent)
    $fresh = if ($have -contains 'NVIDIA') { 'NVIDIA' } else { 'AMD' }
    $installed = Join-Path $InstallDir 'runtime\manifest.txt'
    $old = ''
    if (Test-Path $installed) { $v = (Select-String -Path $installed -Pattern '^vendor=(.+)$' | Select-Object -First 1); if ($v -and $v.Matches[0].Groups[1].Value -in @('NVIDIA', 'AMD')) { $old = $v.Matches[0].Groups[1].Value } }
    if (-not $old) { return $fresh }
    if (-not @($have | Where-Object { $_ -ne 'Other' }).Count) { return $old }   # no known card found: keep what is installed
    $keep = if ($old -eq 'NVIDIA') { $have -contains 'NVIDIA' } else { $have -contains 'AMD' -or $have -notcontains 'NVIDIA' }
    if ($keep) { return $old }
    # named by the cards present now (the old card is not known, only the old package); AMD's package also serves Intel and others
    $script:GpuCards = @($have | Where-Object { $_ -ne 'Other' }) -join ' + '
    $serves = if ($fresh -eq 'AMD' -and $have -notcontains 'AMD') { "; it also serves $script:GpuCards graphics cards" } else { '' }
    $script:GpuVendorChange = "graphics card changed (now $script:GpuCards): the $fresh runtime package replaces the $old one$serves"
    return $fresh
}
# The one way a JSON file is read: UTF-8, with or without a mark (Get-Content in Windows PowerShell takes the PC's old code page without one,
# so a folder name with an accent or Japanese letters came back wrong)
function Read-Json([string]$path) { ConvertFrom-Json ([IO.File]::ReadAllText($path)) }
# A file that travels with Setup (pm_names.ps1 $PmShipFiles, the core's tools), the one lookup every part uses: the installed
# unit's copy, else the staged one, else the one beside this script (in-place runs); '' when none is there
function Find-ShippedFile([string]$name, [string]$unit = 'filter') {
    foreach ($p in @((Join-Path $InstallDir "$unit\$name"), (Join-Path $StageDir "$unit\$name"), (Join-Path $here $name))) { if ($p -and (Test-Path -LiteralPath $p)) { return $p } }; return ''
}
# A route's own installer script, the one way a part runs one: Windows PowerShell 5.1 (every Windows has it; a pwsh on PATH can
# be the Store's alias stub), under Continue (5.1 turns a child's stderr into a terminating error under Stop); each non-empty
# line it prints is reported as "<label>: <line>". Returns its exit code.
function Invoke-SetupScript([string]$label, [string]$script, [object[]]$arguments) {
    $ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $eap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { $out = @(& $ps -NoProfile -ExecutionPolicy Bypass -File $script @arguments 2>&1 | ForEach-Object { "$_" }); $rc = $LASTEXITCODE }
    finally { $ErrorActionPreference = $eap }
    foreach ($l in $out) { if ($l.Trim()) { Info "${label}: $l" } }
    return $rc
}
# Setup's per-player steps, the one dispatch: the players table's setup list (pm_players.ps1 $PmSetupSteps): install runs the
# steps that follow Setup's own step $after, in list order, each step's fn under its title (results by step id in $done, for the
# steps after it), but the undo of one whose component row the user removed: a Repair never brings it back; uninstall runs every
# step's undo in $PmSetupUndo's order. A step with a warn text warns when it fails, one
# without stops Setup. Any other verb (check: recheck; status) runs every step's functions of that name in list order, each on
# its own, warning with its <verb>Warn (a verb without one: a failure stops the run).
function Get-SetupSteps([string]$verb, [string]$after) { switch ($verb) { install { @($PmSetupSteps | Where-Object { $_.after -eq $after }) } uninstall { foreach ($id in $PmSetupUndo) { $PmSetupSteps | Where-Object { $_.id -eq $id } } } default { @($PmSetupSteps | Where-Object { $_[$verb] }) } } }
function Invoke-SetupSteps([string]$verb, [string]$after, $state, $done) {
    $gone = @(if ($verb -eq 'install') { (Get-ComponentPlan).skipped | Where-Object { $_.step -and $_.why -eq 'removed by the user' } | ForEach-Object step })
    foreach ($s in Get-SetupSteps $verb $after) {
        if ($verb -notin 'install', 'uninstall') { for ($i = 0; $i -lt $s[$verb].Count; $i++) { try { & $s[$verb][$i] $state } catch { if (-not $s["${verb}Warn"]) { throw }; Warn ($s["${verb}Warn"][$i] -f $_.Exception.Message) } }; continue }
        $inst = $verb -eq 'install' -and $s.id -notin $gone; $r = $null
        if ($inst -and $s.title) { Step $s.title }
        try { if ($inst) { $r = foreach ($f in $s.fn) { & $f $state $done } } else { foreach ($f in $s.undo) { & $f $state } } }
        catch { $w = if ($inst) { $s.warn } else { $s.undoWarn }; if (-not $w) { throw }; Warn ($w -f $_.Exception.Message, $InstallDir) }
        if ($inst) { $done[$s.id] = $r }
    }
}
# A player step's player that rewrites its settings when it closes (the table's close role, closeRoutes) stops Setup while it
# runs, unless the step's switch (skip) leaves that player alone
function Assert-PlayersClosed([string]$verb) {
    if ($DryRun) { return }
    foreach ($s in @($PmSetupSteps | Where-Object { $_.player })) {
        if ($s.skip -and (Get-Variable $s.skip -ValueOnly -ErrorAction SilentlyContinue)) { continue }
        if (@(Get-PlayerProcesses $s.player close).Count) {
            Fail $(if ($verb -eq 'install') { "$($s.title) is running. Close it, then run the installer again ($($s.title) also rewrites its settings when it closes)." } else { "$($s.title) is running. Close it first." })
        }
    }
}
# The Start menu entries (pm_names.ps1 $PmStartMenu rows): the one way they are made and removed, in one folder (-StartMenu,
# default the user's Programs\$PmStartMenuFolder). Also loaded by pushmpc-capture.ps1: everything comes in as arguments.
function Get-StartMenuDir([string]$dir) { if ($dir) { $dir } else { Join-Path ([Environment]::GetFolderPath('Programs')) $PmStartMenuFolder } }
function Set-StartMenuEntry([string]$dir, [string]$row, [string]$target, [string]$arguments = '', [string]$icon = '') {
    if (-not (Test-Path -LiteralPath $target)) { return }
    New-Item -ItemType Directory -Force $dir | Out-Null
    $sh = (New-Object -ComObject WScript.Shell).CreateShortcut((Join-Path $dir "$($PmStartMenu[$row].Name).lnk"))
    $sh.TargetPath = $target; $sh.WorkingDirectory = Split-Path $target; $sh.Arguments = $arguments; $sh.Description = $PmStartMenu[$row].About
    if ($icon -and (Test-Path -LiteralPath $icon)) { $sh.IconLocation = "$icon,0" }
    $sh.Save()
}
# removes the rows' entries (returns the names removed), then the folder when nothing else is in it
function Remove-StartMenuEntry([string]$dir, [string[]]$rows) {
    foreach ($r in $rows) { $l = Join-Path $dir "$($PmStartMenu[$r].Name).lnk"; if (Test-Path -LiteralPath $l) { Remove-Item -LiteralPath $l -Force; $PmStartMenu[$r].Name } }
    if ((Test-Path -LiteralPath $dir) -and -not @(Get-ChildItem -LiteralPath $dir -Force).Count) { Remove-Item -LiteralPath $dir -Force }
}
# progress of this script's own work, 0..100 (PushMPC-Setup.exe maps it into its bar)
function Progress([int]$pct, [string]$t) { if ($Machine) { M "progress|$pct|$t" } }
# ------------------------------------------------------------------------------------------------ manifests
function Read-Manifest([string]$dir) {
    $p = Join-Path $dir 'manifest.txt'
    if (-not (Test-Path $p)) { return $null }
    $m = @{ kv = @{}; files = @() }
    foreach ($line in [IO.File]::ReadAllLines($p)) {
        if (-not $line -or $line.StartsWith('#')) { continue }
        if ($line.StartsWith('file ')) {
            $parts = $line.Substring(5).Split(' ', 3)
            $m.files += [pscustomobject]@{ Sha = $parts[0]; Size = [int64]$parts[1]; Rel = $parts[2] }
        } elseif ($line.Contains('=')) {
            $i = $line.IndexOf('='); $m.kv[$line.Substring(0, $i)] = $line.Substring($i + 1)
        }
    }
    return $m
}
# The one way a file that must never be cut is written (manifest.txt, state.json, pending.json; the updater's is WriteFileBytes): beside
# it, then renamed over the old one in one step (MoveFileEx; Move-Item -Force deletes first). A stop leaves the old one whole.
function Write-Whole([string]$to, [string]$text, $encoding = (New-Object System.Text.UTF8Encoding($false))) {
    [IO.File]::WriteAllText("$to.new", $text, $encoding)
    Add-Type -AssemblyName Microsoft.VisualBasic; [Microsoft.VisualBasic.FileIO.FileSystem]::MoveFile("$to.new", $to, $true)
}
function Write-Manifest([string]$dir, [hashtable]$kv) {
    $lines = @('# PushMPC component manifest: key=value, then "file <sha256> <size> <relative path>"')
    foreach ($k in ($kv.Keys | Sort-Object)) { $lines += "$k=$($kv[$k])" }
    $root = (Resolve-Path $dir).Path.TrimEnd('\'); $to = "$root\manifest.txt"
    if (Test-Path -LiteralPath "$to.new") { Remove-Item -LiteralPath "$to.new" -Force }   # of a run that was stopped: never a file of the component
    foreach ($f in (Get-ChildItem $dir -Recurse -File | Where-Object { $_.Name -ne 'manifest.txt' } | Sort-Object FullName)) {
        $rel = $f.FullName.Substring($root.Length + 1)
        $lines += "file $(Get-Sha256 $f.FullName) $($f.Length) $rel"
    }
    Write-Whole $to (($lines -join "`r`n") + "`r`n")
}
function Test-ComponentFiles([string]$dir, [switch]$Hash) {
    $m = Read-Manifest $dir
    if (-not $m) { return 'no manifest.txt' }
    $bad = @()
    foreach ($f in $m.files) {
        $p = Join-Path $dir $f.Rel
        if (-not (Test-Path $p)) { $bad += "$($f.Rel) missing"; continue }
        if ((Get-Item $p).Length -ne $f.Size) { $bad += "$($f.Rel) size"; continue }
        if ($Hash -and (Get-Sha256 $p) -ne $f.Sha) { $bad += "$($f.Rel) hash" }
    }
    if ($bad.Count) { return ($bad -join ', ') }
    return ''
}
# RC2 F3: a repair / update compares the FILES, not only the version: an installed component counts as current only when
# its manifest lists the same files (SHA-256, size, path) as the payload's and every installed file matches its hash.
# A rebuilt same-version release (another filter build, another key, another core) is then replaced.
function Get-ManifestFileSet($m) { if (-not $m) { return '' }; return (@($m.files | ForEach-Object { "$($_.Sha.ToUpperInvariant()) $($_.Size) $($_.Rel.ToLowerInvariant())" } | Sort-Object) -join "`n") }
function Get-ComponentDifference([string]$installedDir, [string]$payloadDir) {
    $cur = Read-Manifest $installedDir; $new = Read-Manifest $payloadDir
    if (-not $cur) { return 'not installed' }
    if (-not $new) { return '' }
    if ($cur.kv['version'] -ne $new.kv['version']) { return "version $($cur.kv['version']) -> $($new.kv['version'])" }
    if ((Get-ManifestFileSet $cur) -ne (Get-ManifestFileSet $new)) {
        $a = @{}; foreach ($f in $cur.files) { $a[$f.Rel.ToLowerInvariant()] = $f.Sha.ToUpperInvariant() }
        $newRels = @($new.files | ForEach-Object { $_.Rel.ToLowerInvariant() })
        $list = @(foreach ($f in $new.files) { if ($a[$f.Rel.ToLowerInvariant()] -ne $f.Sha.ToUpperInvariant()) { $f.Rel } })
        $list += @($cur.files | Where-Object { $newRels -notcontains $_.Rel.ToLowerInvariant() } | ForEach-Object { "$($_.Rel) (not in this setup)" })
        $more = if ($list.Count -gt 4) { " and $($list.Count - 4) more" } else { '' }
        return "same version $($new.kv['version']), but the files differ from this setup's: $((@($list | Select-Object -First 4)) -join ', ')$more"
    }
    $bad = Test-ComponentFiles $installedDir -Hash
    if ($bad) { return "the installed files do not match their manifest: $bad" }
    return ''
}
function Component-Summary([string]$dir) {
    $m = Read-Manifest $dir
    if (-not $m) { return 'not installed' }
    $s = "version $($m.kv['version'])"
    if ($m.kv['engine']) { $s += ", engine $($m.kv['engine'])" } elseif ($m.kv['pushfps']) { $s += ", PushFPS $($m.kv['pushfps'])" }
    if ($m.kv['requires-runtime']) { $s += ", needs runtime $($m.kv['requires-runtime'])" }
    if ($m.kv['package']) { $s += ", from $($m.kv['package']) (SHA-256 $($m.kv['package-sha256']))" }
    if ($m.kv['subset']) { $s += ", file list $($m.kv['subset'])" }
    if ($m.kv['extras']) { $s += ", extras: $($m.kv['extras'])" }
    return "$s, $($m.files.Count) files, $([math]::Round((($m.files | Measure-Object Size -Sum).Sum) / 1MB, 1)) MB"
}
# ------------------------------------------------------------------------------------------------ plan (for Setup and the updater)
# The runtime package a release manifest names for this GPU vendor (schema 3: one runtime entry per vendor; schema 2:
# one entry). Returns the package hashtable Prepare-Runtime takes, or $null when the manifest has no runtime.
function Get-ReleaseRuntime($rel) {
    $rts = @($rel.components | Where-Object { $_.name -eq 'runtime' })
    $c = $rts | Where-Object { $_.vendor -and $_.vendor -eq $GpuVendor } | Select-Object -First 1
    if (-not $c) { $c = $rts | Where-Object { -not $_.vendor } | Select-Object -First 1 }
    if (-not $c) { return $null }
    if ($c.format -ne 'veyra-package' -or $c.url -notmatch '^https://github\.com/[^/]+/[^/]+/releases/download/') {
        Fail 'The release manifest''s runtime is not a Veyra package reference (format veyra-package, a GitHub release URL): refused.'
    }
    if ($c.subset -and $c.subset -ne $Runtime.Subset) { Warn "The release's runtime file list (subset $($c.subset)) differs from this installer's ($($Runtime.Subset)): this installer's list is used." }
    return @{ Version = $c.version; Vendor = $GpuVendor; Asset = $(if ($c.asset) { $c.asset } else { Split-Path $c.url -Leaf }); Url = $c.url; Sha256 = $c.sha256 }
}
# An existing PushFPS / Veyra install with every pinned runtime file (package or overlay pin; checked, nothing copied), or ''
function Find-ExistingRuntimeDir {
    if ($NoExisting) { return '' }
    foreach ($dir in (Find-ExistingInstalls)) {
        if (-not @($RuntimeFiles | Where-Object { -not (Test-RuntimeFile $dir $_) }).Count) { return $dir }
        Info "Existing install $dir : not the pinned runtime files (not used)"
    }
    return ''
}
# Where PushFlow would come from: existing | zip | download
function Find-PushFlowSource {
    if (-not $NoExisting) {
        foreach ($dir in (Find-ExistingInstalls)) {
            $src = Join-Path $dir $PushFlow.Rel
            if (-not (Test-Path $src)) { continue }
            $all = $true
            foreach ($k in $PushFlow.Files.Keys) { if (-not (Test-PinnedFile (Join-Path $src $k) $PushFlow.Files[$k])) { $all = $false; break } }
            if ($all) { return 'existing' }
        }
    }
    if ($PackageCache -and @(Get-ChildItem $PackageCache -Filter 'PushFPS-*-win64.zip' -ErrorAction SilentlyContinue).Count) { return 'zip' }
    if (Test-Path (Join-Path $InstallDir "download\$($PushFlow.Asset)")) { return 'zip' }
    return 'download'
}
# ------------------------------------------------------------------------------------------------ code signing hook
# PUSHMPC_CODESIGN = a command line with {file}, e.g.
#   "C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\signtool.exe" sign /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 /a "{file}"
# Unset: nothing is signed (PushMPC's binaries are unsigned today; SmartScreen warns on the first run of Setup).
# Binaries are signed before their component manifest is written (the manifest holds their SHA-256).
function Invoke-CodeSign([string[]]$files) {
    if (-not $env:PUSHMPC_CODESIGN) { Info "Code signing: not configured (PUSHMPC_CODESIGN unset), $($files.Count) file(s) stay unsigned"; return }
    foreach ($f in $files) {
        $cmd = $env:PUSHMPC_CODESIGN.Replace('{file}', $f)
        Info "Signing $(Split-Path $f -Leaf)"
        & cmd.exe /d /c $cmd
        if ($LASTEXITCODE -ne 0) { Fail "Code signing failed for $f (exit $LASTEXITCODE)" }
    }
}
# release.json.sig: base64 RSA-SHA256 (PKCS#1 v1.5) over the file bytes. Key: -SigningKey <xml file>, else the
# PUSHMPC_SIGNING_KEY environment variable (the XML text; GitHub secret), else <repo>\deps\signing\release-private.xml.
function Get-SigningKeyXml {
    if ($SigningKey) { return [IO.File]::ReadAllText($SigningKey) }
    if ($env:PUSHMPC_SIGNING_KEY) { return $env:PUSHMPC_SIGNING_KEY }
    $p = Join-Path $repo 'deps\signing\release-private.xml'
    if (Test-Path $p) { return [IO.File]::ReadAllText($p) }
    return ''
}
# ------------------------------------------------------------------------------------------------ stage (build the components)
function Test-CoreNvof([string]$dll) {
    $t = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($dll))
    return $t.IndexOf('NvOFAPICreateInstanceD3D12', [StringComparison]::Ordinal) -ge 0
}
# the "PushCoreFeatures" value of pushcore.dll's version resource (cores built since 0.6.0 RC2: "nvof" or "no-nvof"), or ''
function Get-CoreFeatures([string]$dll) {
    $b = [IO.File]::ReadAllBytes($dll)
    $u = [Text.Encoding]::Unicode.GetString($b)
    $m = [regex]::Match($u, 'PushCoreFeatures\x00+([a-z0-9,\-]+)')
    if ($m.Success) { return $m.Groups[1].Value }
    return ''
}
function Invoke-Stage {
    $build = $env:PUSHMPC_BUILD_DIR
    if (-not $build) { $build = Join-Path $repo 'build' }
    if (-not $FilterBin) { $script:FilterBin = Join-Path $repo 'routes\dshow\build\bin' }
    if (-not $CoreDll) { $script:CoreDll = Join-Path $build 'pushmpc\pushcore.dll' }
    if (-not $ShaderDir) { $script:ShaderDir = Join-Path $build 'shaders' }
    foreach ($p in @((Join-Path $FilterBin 'PushMpcFilter.ax'), (Join-Path $FilterBin 'PushMpcExit.dll'), $CoreDll, $ShaderDir)) { if (-not (Test-Path $p)) { Fail "Build output missing: $p" } }
    $verHeader = Join-Path $repo 'routes\dshow\src\version.h'
    $filterVersion = ([regex]::Match([IO.File]::ReadAllText($verHeader), 'PUSHMPC_VERSION_STR "([^"]+)"')).Groups[1].Value
    # the engine the core is built against (pushcore.dll's version resource): x.y.z and "Veyra x.y.z with PushMPC changes"
    $engineVer = (Get-Item $CoreDll).VersionInfo.ProductVersion
    $engineName = "Veyra $engineVer with PushMPC changes"
    Step "Staging PushMPC $filterVersion into $StageDir"
    if (Test-Path $StageDir) { Remove-Item $StageDir -Recurse -Force }
    $f = Join-Path $StageDir 'filter'; $c = Join-Path $StageDir 'core'; $r = Join-Path $StageDir 'runtime'
    New-Item -ItemType Directory -Force $f, $c, (Join-Path $c 'shaders'), $r | Out-Null
    Copy-Item (Join-Path $FilterBin 'PushMpcFilter.ax'), (Join-Path $FilterBin 'PushMpcExit.dll') $f
    # the installer, its helpers and the pin data travel with the filter (uninstall, update, repair): the one ship list
    Copy-Item @($PmShipFiles | ForEach-Object { Join-Path $here $_ }) (Join-Path $StageDir $PmShipFolder) -ErrorAction Stop
    # the anime upscalers' graphs (no weights: the component engine fetches those, pins.json)
    $pg = $PmmlGraphs
    if (-not $pg -and $env:PUSHFLOW_PYTHON) {
        $pg = Join-Path ([IO.Path]::GetTempPath()) 'pushmpc-pmml-graphs'
        & $env:PUSHFLOW_PYTHON -I (Join-Path $repo 'pmml\scripts\make_graphs.py') --out $pg | Out-Null
        if ($LASTEXITCODE -ne 0) { Fail "make_graphs.py failed ($LASTEXITCODE)" }
    }
    if ($pg -and (Test-Path -LiteralPath (Join-Path $pg 'anime-sr'))) {
        $ag = Join-Path $f 'anime-sr-graphs'
        New-Item -ItemType Directory -Force (Join-Path $ag 'anime-sr') | Out-Null
        Copy-Item (Join-Path $pg 'sr_*.onnx') $ag
        Copy-Item (Join-Path $pg 'anime-sr\*.onnx') (Join-Path $ag 'anime-sr')
    } else { Warn 'anime upscalers: no pmml graphs to ship (-PmmlGraphs or PUSHFLOW_PYTHON): Setup will not offer them' }
    # the updater travels with the filter too (install copies it to <InstallDir>\PushMpcUpdater.exe; it updates itself from here)
    if (-not $UpdaterExe) { $script:UpdaterExe = Join-Path $repo 'app\updater\build\bin\PushMpcUpdater.exe' }
    if (-not (Test-Path $UpdaterExe)) { Fail "Build output missing: $UpdaterExe (run app\updater\build.cmd)" }
    Copy-Item $UpdaterExe $f
    $key = Join-Path $repo 'app\updater\release-key.xml'   # public key: the script's update action checks release.json.sig with it
    if (Test-Path $key) { Copy-Item $key $f }
    # the built programs on the ship list (names.json ship.built: the companion app): a -Built file of that name, else the build
    # entry's default tree; one not built is warned here (scripts/release-components.txt makes a release fail without it)
    $progs = @(foreach ($n in $PmShipBuilt.Keys) {
        $def = Join-Path $repo "$($PmShipBuilt[$n])\build\bin\$n"
        $p = @(@($Built | Where-Object { (Split-Path $_ -Leaf) -eq $n }) + $def | Where-Object { Test-Path -LiteralPath $_ })
        if ($p) { Copy-Item -LiteralPath $p[0] (Join-Path $StageDir $PmShipFolder); Join-Path $StageDir "$PmShipFolder\$n" } else { Warn "$n is not built (no -Built file, nothing at $def): this stage does not carry it" }
    })
    Invoke-CodeSign (@((Join-Path $f 'PushMpcFilter.ax'), (Join-Path $f 'PushMpcExit.dll'), (Join-Path $f 'PushMpcUpdater.exe')) + $progs)
    # root = the programs the updater keeps at <InstallDir>\ (pm_names.ps1 $PmShipRoot); written again below when the mpv builds join
    $filterKeys = @{ component = 'filter'; version = $filterVersion; repo = $PushMpcRepo; clsid = $FilterClsid; root = $PmShipRoot -join '|' }
    Write-Manifest $f $filterKeys
    Copy-Item $CoreDll $c
    $preflight = Join-Path (Split-Path $CoreDll) 'pushcore_hip_preflight.exe'   # the AMD HIP self-test child (RX 9000 NR)
    if (Test-Path $preflight) { Copy-Item $preflight $c }
    # licence texts of what is built into pushcore.dll (libvpl, the XeSS SDK; release.yml collects them next to the build)
    $coreLic = Join-Path (Split-Path $CoreDll) 'licenses'
    if (Test-Path $coreLic) { Copy-Item $coreLic $c -Recurse -Force }
    # G11: the ZLUDA RTX VSR worker (RX 7000 / 9000) and the Windows ML EP catalog tool (AMD's GPU EP for PushFlow)
    foreach ($x in 'pushcore_zluda_vsr_worker.exe', 'pmml_winml_ep.exe') { $p = Join-Path (Split-Path $CoreDll) $x; if (Test-Path $p) { Copy-Item $p $c } }
    Copy-Item (Join-Path $ShaderDir '*') (Join-Path $c 'shaders') -Recurse -Include *.dxil
    if (Test-Path (Join-Path $ShaderDir 'dis')) { Copy-Item (Join-Path $ShaderDir 'dis') (Join-Path $c 'shaders') -Recurse -Force }
    Get-ChildItem (Join-Path $c 'shaders') -Recurse -File | Where-Object { $_.Extension -ne '.dxil' } | Remove-Item -Force
    Invoke-CodeSign @(Get-ChildItem $c -File -Include *.dll, *.exe -Recurse | ForEach-Object FullName)
    # RC2 F1: NVIDIA optical flow (VFG's flow source) is built in only with the NVOF SDK headers; without them pushcore links
    # PushFPS's "unavailable" session, VFG fails with "failed backend 2" and Auto falls back to DLSS-G. The real session
    # resolves NvOFAPICreateInstanceD3D12 by name, so the name is in the DLL exactly when NVOF is built in. Recorded as
    # nvof=1|0 in the core manifest (and release.json); -RequireNvof (release.yml) refuses a core without it.
    $nvof = Test-CoreNvof $CoreDll
    $feat = Get-CoreFeatures $CoreDll
    if ($nvof) { Info "pushcore.dll: NVIDIA optical flow built in$(if ($feat) { " (features: $feat)" })" }
    elseif ($RequireNvof) { Fail "pushcore.dll was built WITHOUT NVIDIA optical flow (no NVOF SDK headers): NVIDIA VFG would not start. Not staged (-RequireNvof)." }
    else { Warn "pushcore.dll was built WITHOUT NVIDIA optical flow (no NVOF SDK headers): NVIDIA VFG will not start, Auto falls back to DLSS-G." }
    # RC2 F6: the core is the same for every GPU: both runtime packages are named (the install picks one by vendor)
    $coreKv = @{ component = 'core'; version = "$filterVersion+veyra$engineVer"; engine = $engineName; 'engine-version' = $engineVer; 'requires-runtime' = ($Packages.NVIDIA.Version + '|' + $Packages.AMD.Version)
                 'runtime-package-nvidia' = $Packages.NVIDIA.Url; 'runtime-sha256-nvidia' = $Packages.NVIDIA.Sha256
                 'runtime-package-amd' = $Packages.AMD.Url; 'runtime-sha256-amd' = $Packages.AMD.Sha256
                 'runtime-subset' = $Runtime.Subset; abi = '3'; nvof = $(if ($nvof) { '1' } else { '0' }) }
    # the PushFPS layer inside the engine (the status box names it): engine-pin.json's pushfpsLayer.tag without its "v", never a constant
    $pinFile = Join-Path $here 'engine-pin.json'
    if (-not (Test-Path -LiteralPath $pinFile)) { Fail "engine-pin.json is missing next to ${PSCommandPath}: the stage needs the engine pin" }
    $pfv = ([string](Read-Json $pinFile).pushfpsLayer.tag) -replace '^v', ''
    if (-not $pfv) { Fail "engine-pin.json has no pushfpsLayer.tag" }
    $coreKv['pushfps-layer'] = $pfv
    Write-Manifest $c $coreKv
    # The runtime is never part of a release. -WithRuntime stages it too, for a developer's local install from a
    # package already on disk (-PackageCache / -RuntimePackage); "package" leaves it out either way.
    if ($WithRuntime) {
        $zip = Get-RuntimePackage
        if ($zip) { New-Item -ItemType Directory -Force $r | Out-Null; Build-RuntimeComponent $zip $r }
        else { Info 'Runtime not staged (dry run without a package).' }
    } elseif (Test-Path $r) { Remove-Item $r -Recurse -Force }
    Stage-VsPlugin $filterVersion
    Stage-Vlc $filterVersion
    Stage-Kodi $filterVersion
    Stage-PlexNative $filterVersion
    if ($MpvBuildZip -and (Test-Path -LiteralPath $MpvBuildZip) -and $MpvBuildUrl) {
        # the zip itself is a release asset (package copies it); the filter component carries where to get it and its hash
        [ordered]@{ asset = (Split-Path $MpvBuildZip -Leaf); url = $MpvBuildUrl; sha256 = (Get-Sha256 $MpvBuildZip); size = (Get-Item -LiteralPath $MpvBuildZip).Length } |
            ConvertTo-Json | Set-Content -LiteralPath (Join-Path $f 'mpvbuild.json') -Encoding ASCII
        $ni = Join-Path $repo 'routes\mpv\install\pushmpc-native.ps1'; if (Test-Path -LiteralPath $ni) { Copy-Item -LiteralPath $ni $f }
        Copy-Item -LiteralPath $MpvBuildZip (Join-Path $StageDir (Split-Path $MpvBuildZip -Leaf))
        Write-Manifest $f $filterKeys
        Info "PushMPC's mpv build: $(Split-Path $MpvBuildZip -Leaf) (an optional download; mpvbuild.json in the filter component)"
    }
    if ($MpvBuildArm64Zip -and (Test-Path -LiteralPath $MpvBuildArm64Zip) -and $MpvBuildArm64Url) {
        # the Windows on Arm build: the same, as mpvbuild-arm64.json (Install-MpvBuild takes it on an ARM64 OS)
        [ordered]@{ asset = (Split-Path $MpvBuildArm64Zip -Leaf); url = $MpvBuildArm64Url; sha256 = (Get-Sha256 $MpvBuildArm64Zip); size = (Get-Item -LiteralPath $MpvBuildArm64Zip).Length } |
            ConvertTo-Json | Set-Content -LiteralPath (Join-Path $f 'mpvbuild-arm64.json') -Encoding ASCII
        $ni = Join-Path $repo 'routes\mpv\install\pushmpc-native.ps1'; if (Test-Path -LiteralPath $ni) { Copy-Item -LiteralPath $ni $f }
        Copy-Item -LiteralPath $MpvBuildArm64Zip (Join-Path $StageDir (Split-Path $MpvBuildArm64Zip -Leaf))
        Write-Manifest $f $filterKeys
        Info "PushMPC's mpv build for Windows on Arm: $(Split-Path $MpvBuildArm64Zip -Leaf) (mpvbuild-arm64.json in the filter component)"
    }
    Step 'Staged'
    foreach ($n in $Components) {
        if ($n -eq 'runtime' -and -not $WithRuntime) { Info ("{0,-8} not staged: a release never contains it (Veyra's package at install time)" -f $n); continue }
        Info ("{0,-8} {1}" -f $n, (Component-Summary (Join-Path $StageDir $n)))
    }
    $vsm = Join-Path $StageDir 'vsplugin'
    if (Read-Manifest $vsm) { Info ("{0,-8} {1}" -f 'vsplugin', (Component-Summary $vsm)) } else { Info ("{0,-8} not staged (optional: the mpv route)" -f 'vsplugin') }
}
# ------------------------------------------------------------------------------------------------ package (a release)
# release\PushMPC-<v>\ = this installer + filter\ + core\ (and Install-PushMPC.cmd), zipped as PushMPC-<v>.zip; the
# per-component zips and release.json for "update". No NVIDIA file may be in any of them (checked).
function Invoke-Package {
    foreach ($n in @('filter', 'core')) { $bad = Test-ComponentFiles (Join-Path $StageDir $n); if ($bad) { Fail "Stage $StageDir\$n is not complete ($bad). Run: pushmpc-install.ps1 stage" } }
    $fv = (Read-Manifest (Join-Path $StageDir 'filter')).kv['version']
    $cm = Read-Manifest (Join-Path $StageDir 'core')
    $out = Join-Path $ReleaseDir "PushMPC-$fv"
    # the optional vsplugin component (mpv route) goes in when it is staged and complete
    $relNames = @('filter', 'core')
    $vsStage = Join-Path $StageDir 'vsplugin'
    if (Read-Manifest $vsStage) {
        $bad = Test-ComponentFiles $vsStage
        if ($bad) { Warn "vsplugin left out of the release: the stage is not complete ($bad)" } else { $relNames += 'vsplugin' }
    } else { Info 'vsplugin (the mpv route) is not staged: the release has the MPC-HC / MPC-BE filter only' }
    if ((Read-Manifest (Join-Path $StageDir 'vlc')) -and -not (Test-ComponentFiles (Join-Path $StageDir 'vlc'))) { $relNames += 'vlc' }
    if ((Read-Manifest (Join-Path $StageDir 'kodi')) -and -not (Test-ComponentFiles (Join-Path $StageDir 'kodi'))) { $relNames += 'kodi' }
    if ((Read-Manifest (Join-Path $StageDir 'plexnative')) -and -not (Test-ComponentFiles (Join-Path $StageDir 'plexnative'))) { $relNames += 'plexnative' }
    Step "Packaging PushMPC $fv into $ReleaseDir"
    if ($DryRun) { Dry "would write $out (installer, filter\, core\), PushMPC-$fv.zip, the component zips and release.json"; return }
    if (Test-Path $out) { Remove-Item $out -Recurse -Force }
    New-Item -ItemType Directory -Force $out | Out-Null
    Copy-Item @($PmShipFiles | ForEach-Object { Join-Path $here $_ }) $out -ErrorAction Stop   # the installer and what travels with it (the one ship list)
    # PushMPC's own mpv build (an optional release asset, not in Setup's payload)
    foreach ($z in @(Get-ChildItem -LiteralPath $StageDir -Filter 'PushMPC-mpv-windows-*.zip' -ErrorAction SilentlyContinue)) { Copy-Item -LiteralPath $z.FullName $ReleaseDir -Force }    $cmd = @('@echo off', 'rem PushMPC: installs for this Windows user (no administrator rights). Veyra''s runtime package is downloaded from Veyra''s GitHub release.',
             'powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0pushmpc-install.ps1" install %*', 'pause')
    [IO.File]::WriteAllText((Join-Path $out 'Install-PushMPC.cmd'), ($cmd -join "`r`n") + "`r`n")
    foreach ($n in $relNames) { & robocopy (Join-Path $StageDir $n) (Join-Path $out $n) /E /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { Fail "copy $n failed" } }
    # guard: nothing of NVIDIA's (by company name) in a release
    $nv = Get-ChildItem $out -Recurse -File -Include *.dll, *.exe, *.ax | Where-Object { $_.VersionInfo.CompanyName -match 'NVIDIA' }
    if ($nv) { Fail "NVIDIA files in the release folder: $(($nv | ForEach-Object Name) -join ', ')" }
    $relVersion = if ($ReleaseVersion) { $ReleaseVersion.TrimStart('v') } else { $fv }
    # which release this is: an installed copy asks that one's signed list for its own package again (logic/components/bundle.h)
    Write-Whole (Join-Path $out 'filter\bundle.json') ([pscustomobject][ordered]@{ tag = "v$relVersion"; list = "$PushMpcRepo/releases/download/v$relVersion/release.json" } | ConvertTo-Json -Compress)
    Write-Manifest (Join-Path $out 'filter') (Read-Manifest (Join-Path $out 'filter')).kv
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zips = @{}
    foreach ($n in $relNames) {
        $v = (Read-Manifest (Join-Path $out $n)).kv['version']
        $zipPath = Join-Path $ReleaseDir "PushMPC-$n-$v.zip"
        if (Test-Path $zipPath) { Remove-Item $zipPath -Force }
        [IO.Compression.ZipFile]::CreateFromDirectory((Join-Path $out $n), $zipPath)
        $zips[$n] = @{ version = $v; file = (Split-Path $zipPath -Leaf); sha = (Get-Sha256 $zipPath); msha = (Get-Sha256 (Join-Path (Join-Path $out $n) 'manifest.txt')) }
    }
    $all = Join-Path $ReleaseDir "PushMPC-$fv.zip"
    if (Test-Path $all) { Remove-Item $all -Force }
    [IO.Compression.ZipFile]::CreateFromDirectory($out, $all, [IO.Compression.CompressionLevel]::Optimal, $true)
    $runtimes = @(foreach ($vendor in @('NVIDIA', 'AMD')) {
        $p = $Packages[$vendor]
        # the runtime is Veyra's package, referenced, never hosted by PushMPC (one entry per GPU vendor)
        [ordered]@{ name = 'runtime'; vendor = $vendor; format = 'veyra-package'; version = $p.Version; subset = $p.Subset; asset = $p.Asset
                    repository = "https://github.com/$($p.Repo)"; tag = $p.Tag; url = $p.Url; sha256 = $p.Sha256; overlay = (Get-OverlayPins '' $RuntimePins[$vendor]) }
    })
    $rel = [ordered]@{
        schema = 3
        release = $relVersion
        tag = "v$relVersion"
        repository = $PushMpcRepo
        channel = $(if ($Prerelease) { 'beta' } else { 'stable' })
        components = @(
            [ordered]@{ name = 'filter'; version = $zips.filter.version; url = $zips.filter.file; sha256 = $zips.filter.sha; manifestSha256 = $zips.filter.msha },
            [ordered]@{ name = 'core'; version = $zips.core.version; engine = $cm.kv['engine']; nvof = $cm.kv['nvof']; requiresRuntime = ($Packages.NVIDIA.Version + '|' + $Packages.AMD.Version); url = $zips.core.file; sha256 = $zips.core.sha; manifestSha256 = $zips.core.msha }
        ) + @(if ($zips.vsplugin) { [ordered]@{ name = 'vsplugin'; version = $zips.vsplugin.version; optional = $true; url = $zips.vsplugin.file; sha256 = $zips.vsplugin.sha; manifestSha256 = $zips.vsplugin.msha } }) + @(if ($zips.plexnative) { [ordered]@{ name = 'plexnative'; version = $zips.plexnative.version; optional = $true; url = $zips.plexnative.file; sha256 = $zips.plexnative.sha; manifestSha256 = $zips.plexnative.msha } }) + $runtimes
        # what an installed copy on Linux or macOS repairs itself from (logic/components/bundle.h)
        downloads = @(if ($Downloads -and (Test-Path -LiteralPath $Downloads)) { Get-ChildItem -Path (Join-Path $Downloads "*-$fv.tar.gz") -File | ForEach-Object { [ordered]@{ name = $_.Name.Substring(0, $_.Name.Length - "-$fv.tar.gz".Length); version = $fv; url = $_.Name; sha256 = (Get-Sha256 $_.FullName) } } })
        note = 'Component URLs are relative to this release (https://github.com/CptPakundo/PushMPC/releases/download/<tag>/). The runtime is a reference to Veyra''s package on Veyra''s GitHub release; PushMPC hosts no NVIDIA file.'
        signature = 'release.json.sig next to this file: base64 RSA-SHA256 over the file bytes, checked with release-key.xml'
    }
    $json = Join-Path $ReleaseDir 'release.json'
    [IO.File]::WriteAllText($json, ($rel | ConvertTo-Json -Depth 5), (New-Object System.Text.UTF8Encoding($false)))
    # sign the manifest, then check the signature against the public key the updater embeds
    $sigPath = "$json.sig"
    if (Test-Path $sigPath) { Remove-Item $sigPath -Force }
    $keyXml = Get-SigningKeyXml
    $pubPath = Join-Path $repo 'app\updater\release-key.xml'
    if ($keyXml) {
        $rsa = New-Object System.Security.Cryptography.RSACryptoServiceProvider
        try {
            $rsa.FromXmlString($keyXml)
            $sig = [Convert]::ToBase64String($rsa.SignData([IO.File]::ReadAllBytes($json), 'SHA256'))
        } finally { $rsa.Dispose() }
        [IO.File]::WriteAllText($sigPath, $sig, (New-Object System.Text.UTF8Encoding($false)))
        if (Test-Path $pubPath) {
            $pub = New-Object System.Security.Cryptography.RSACryptoServiceProvider
            try { $pub.FromXmlString([IO.File]::ReadAllText($pubPath)); $ok = $pub.VerifyData([IO.File]::ReadAllBytes($json), 'SHA256', [Convert]::FromBase64String($sig)) } finally { $pub.Dispose() }
            if (-not $ok) { Fail "release.json.sig does not verify with ${pubPath}: the signing key is not the one whose public half the updater embeds." }
            Info 'release.json signed (verified with app\updater\release-key.xml)'
        } else { Warn 'release.json signed, but app\updater\release-key.xml is missing: the updater cannot check it' }
    } else { Warn 'release.json is NOT signed (no -SigningKey, PUSHMPC_SIGNING_KEY or deps\signing\release-private.xml): updaters in the field refuse it' }
    # PushMPC-Setup.exe: the filter and core components embedded (the one build entry's installer component links the
    # payload in, stamped, in its own tree: <repo>\app\installer\build, so a branch tip's developer Setup is not rebuilt)
    if (-not $NoSetup) {
        $payload = Join-Path $ReleaseDir 'setup-payload.bin'
        Write-SetupPayload $out $payload $relVersion
        $tree = Join-Path $repo 'app\installer\build'
        & cmd.exe /d /c "set `"PUSHMPC_BUILD_DIR=$tree`"& set `"PUSHMPC_INSTALLER_CMAKE_ARGS=-DPUSHMPC_PAYLOAD=$payload`"& `"$(Join-Path $repo 'scripts\build-pushmpc.cmd')`" installer"
        if ($LASTEXITCODE -ne 0) { Fail "build-pushmpc.cmd installer failed (exit $LASTEXITCODE)" }
        $setup = Join-Path $ReleaseDir 'PushMPC-Setup.exe'
        Copy-Item (Join-Path $tree 'bin\PushMPC-Setup.exe') $setup -Force
        Remove-Item $payload -Force
        Invoke-CodeSign @($setup)
    }
    Step 'Packaged'
    Get-ChildItem $ReleaseDir -File | ForEach-Object { Info ("{0,-50} {1,12:N0} bytes" -f $_.Name, $_.Length) }
    Info 'Not in the release: the runtime (the installer gets Veyra''s package from Veyra''s GitHub release).'
}
# The payload PushMPC-Setup.exe embeds: "PMPAYLD1", uint32 count, then per file uint32 path length, the UTF-8 path
# (filter\..., core\..., payload.txt), uint64 size, the bytes. Uncompressed (about 5 MB).
function Write-SetupPayload([string]$releaseFolder, [string]$dest, [string]$version) {
    $root = (Resolve-Path $releaseFolder).Path.TrimEnd('\')
    $dirs = @('filter', 'core', 'vsplugin', 'vlc', 'kodi', 'plexnative') | ForEach-Object { Join-Path $root $_ } | Where-Object { Test-Path $_ }
    $files = @(Get-ChildItem $dirs -Recurse -File | Sort-Object FullName)
    $info = [Text.Encoding]::UTF8.GetBytes("release=$version`r`nfilter=$((Read-Manifest (Join-Path $root 'filter')).kv['version'])`r`ncore=$((Read-Manifest (Join-Path $root 'core')).kv['version'])`r`n")
    $fs = [IO.File]::Create($dest)
    try {
        $bw = New-Object IO.BinaryWriter($fs)
        $bw.Write([Text.Encoding]::ASCII.GetBytes('PMPAYLD1'))
        $bw.Write([uint32]($files.Count + 1))
        $entry = {
            param([string]$rel, [byte[]]$bytes)
            $p = [Text.Encoding]::UTF8.GetBytes($rel)
            $bw.Write([uint32]$p.Length); $bw.Write($p); $bw.Write([uint64]$bytes.Length); $bw.Write($bytes)
        }
        & $entry 'payload.txt' $info
        foreach ($f in $files) { & $entry $f.FullName.Substring($root.Length + 1) ([IO.File]::ReadAllBytes($f.FullName)) }
        $bw.Flush()
    } finally { $fs.Dispose() }
    Info ("Setup payload: {0} files, {1:N1} MB" -f $files.Count, ((Get-Item $dest).Length / 1MB))
}
# players' running processes by the players table's names for a role: identity (detect.proc), hold (load our files) or
# close (Setup closes them: they rewrite their settings); no player = every Windows row's
function Get-PlayerProcesses([string[]]$player, [ValidateSet('identity', 'hold', 'close')][string]$role = 'identity') {
    $names = @($PmPlayers | Where-Object { $_.os -eq 'win' -and (-not $player -or $_.player -in $player) } | ForEach-Object { if ($role -eq 'identity') { $_.detect.proc } else { $_[$role] } } | Where-Object { $_ })
    if (-not $names.Count) { return @() }
    @(Get-Process -Name $names -ErrorAction SilentlyContinue)
}
# player processes that have a file of this component loaded (or whose modules cannot be read)
function Get-Holders([string]$dir) {
    $full = [IO.Path]::GetFullPath($dir).TrimEnd('\') + '\'
    $h = @()
    foreach ($p in (Get-PlayerProcesses -role hold)) {
        try { if ($p.Modules | Where-Object { $_.FileName -and $_.FileName.StartsWith($full, [StringComparison]::OrdinalIgnoreCase) }) { $h += $p } } catch { $h += $p }
    }
    return $h
}
# state.json: what this install chose, and what it changed that the PC does not show by itself. A file that is cut, empty or gone never
# stops Setup: what stands whole in front of the cut is kept, the rest is read off what is installed (an entry or folder of ours is known by
# its CLSID, its manifest or its script). Only which of SVP's filters Setup switched off, the choices and the empty keys it made are lost then.
function Read-State {
    $p = Join-Path $InstallDir $PmInstallRoot.kStateJson
    $there = Test-Path -LiteralPath $p; $text = if ($there) { [IO.File]::ReadAllText($p) } else { '' }
    try { $s = ConvertFrom-Json $text; if ($s -is [pscustomobject]) { return $s } } catch { }
    $s = [pscustomobject]@{}; $l = $text -split '\r?\n'
    for ($n = $l.Count - 1; $n -gt 0; $n--) { try { $s = ConvertFrom-Json (($l[0..($n - 1)] -join "`n").TrimEnd(" `n,") + '}'); break } catch { } }
    foreach ($f in 'vlcRoute=vlc\pushmpc-vlc.ps1', 'plexNative=plexnative\pushmpc-plex-native.ps1', 'plexSwap=plex\plex.json', 'mpvBuild=mpv-native\mpv.exe', 'capture=capture\capture.json') {
        $name, $file = $f.Split('='); $file = Join-Path $InstallDir $file
        if (-not (Get-StateValue $s $name) -and (Test-Path -LiteralPath $file)) { Set-StateValue $s $name (Split-Path $file) }
    }
    Set-StateValue $s 'fetched' ([string[]]@($ComponentFolders.Keys | Where-Object { Test-Path -LiteralPath (Join-Path $InstallDir "$_\manifest.txt") }))
    foreach ($n in 'MlRuntime', 'MlModels') {   # a path into this install: Setup's own
        $v = "$((Get-ItemProperty $PmKey -Name $n -ErrorAction SilentlyContinue).$n)"
        if ($v.StartsWith("$InstallDir\", [StringComparison]::OrdinalIgnoreCase)) { Set-StateValue $s "m$($n.Substring(1))Set" $v }
    }
    $lav = Get-PotEntries | Where-Object { Test-PotLavOurs $_ } | Select-Object -First 1
    if ($lav) { Set-StateValue $s 'potLavEntry' $lav.Name }
    if ($there -or (Read-Manifest (Join-Path $InstallDir 'filter'))) {
        Warn "Setup's record of this install (state.json) was damaged or missing: it is made again from what is installed.$(if ($Action -eq 'install' -and -not (Get-StateValue $s 'choices')) { ' What was chosen at the first install is decided again.' })"
        foreach ($q in @('MPC-HC', 'disabledVapourSynth', @(Get-MpcEntries)), @('MPC-BE', 'mpcBeDisabledVapourSynth', @(Get-MpcBeEntries)), @('PotPlayer', 'potDisabledVapourSynth', @(Get-PotEntries))) {
            if (-not (Get-StateValue $s $q[1]) -and ($q[2] | Where-Object { $_.Props.CLSID -eq $VapourSynthClsid -and ($_.Props.Enabled -eq 0 -or $_.Props.Disabled -eq 1) })) {
                Warn "SVP's VapourSynth Filter is switched off in $($q[0]), and it is no longer known whether Setup did that: it stays off. To use SVP there, switch it on in $($q[0])'s filter settings."
            }
        }
    }
    return $s
}
function Write-State($s) { if (-not $DryRun) { Write-Whole (Join-Path $InstallDir $PmInstallRoot.kStateJson) "$($s | ConvertTo-Json)`r`n" ([Text.Encoding]::UTF8) } }   # with a BOM: an older Setup reads it with Get-Content
function Set-StateValue($state, [string]$name, $value) { $state | Add-Member -NotePropertyName $name -NotePropertyValue $value -Force }
function Get-StateValue($state, [string]$name) { if ($state.PSObject.Properties[$name]) { return $state.$name }; return '' }
# ------------------------------------------------------------------------------------------------ Auto plan (Setup's engine choice)
# What Auto starts with on this PC, per player route, by the same rules the players' Auto uses: pushcore's GPU family
# and Auto's orders for it (pm_gpu.ps1, both generated: schema/gpu.json, schema/auto/types.json "orders"), the unlocks (unlocks.h) and
# the mpv route's engine (vsplugin backend.h SelectBackend). Setup logs it, writes <InstallDir>\auto-plan.json, and
# writes PushFlow's pmml.txt from it. During playback Auto still measures this GPU and steps down where a method does
# not fit; nothing here is a fixed setting.
# Tests: PUSHMPC_TEST_GPU="<vendor hex>:<device hex>:<adapter name>" stands in for the video controllers (CI has no GPU).
function Get-GpuInfo {
    $t = $env:PUSHMPC_TEST_GPU
    if ($t) {
        $p = $t.Split(':', 3)
        return [pscustomobject]@{ Name = $p[2]; Vendor = [Convert]::ToUInt32($p[0], 16); Device = [Convert]::ToUInt32($p[1], 16); Driver = 'test'; Source = 'PUSHMPC_TEST_GPU' }
    }
    $list = @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | ForEach-Object {
        $v = 0; $d = 0
        if ("$($_.PNPDeviceID)" -match 'VEN_([0-9A-Fa-f]{4})&DEV_([0-9A-Fa-f]{4})') { $v = [Convert]::ToUInt32($Matches[1], 16); $d = [Convert]::ToUInt32($Matches[2], 16) }
        [pscustomobject]@{ Name = "$($_.Name)".Trim(); Vendor = $v; Device = $d; Driver = "$($_.DriverVersion)"; Source = 'Win32_VideoController' } })
    # the adapter pushcore takes is DXGI's high-performance one: the discrete GPU of a laptop with two
    $rank = @{ 0x10DE = 0; 0x1002 = 1; 0x8086 = 2; 0x5143 = 3 }
    $hw = @($list | Where-Object { $_.Vendor -and $_.Vendor -ne 0x1414 } | Sort-Object { if ($rank.ContainsKey([int]$_.Vendor)) { $rank[[int]$_.Vendor] } else { 9 } })
    if ($hw.Count) { return $hw[0] }
    if ($list.Count) { return $list[0] }   # e.g. Microsoft Basic Display Adapter (a runner, a VM)
    return [pscustomobject]@{ Name = ''; Vendor = 0; Device = 0; Driver = ''; Source = 'none' }
}
function Test-Gtx16($g) { $g.Vendor -eq 0x10DE -and ((Get-GpuChip $g).Name -in 'TU116', 'TU117' -or "$($g.Name)" -match 'GTX ?16|MX[45]50') }
# the pmml runtime (PushFlow on other ONNX Runtime EPs; optional): the order of pm::MlRuntimeFolder (pm_data_root.h) after
# the per-call -PmmlRuntime: a set -PmmlRuntime or PMML_RUNTIME is authoritative (that folder or none), HKCU MlRuntime,
# <InstallDir>\pmml. Usable = holds one of the marks: pushcore's ONNX Runtime (ort\core|directml) or the ml backends' graphs.
function Find-PmmlRuntime {
    $ok = { param($d) $d -and (@('ort\core\onnxruntime.dll', 'ort\directml\onnxruntime.dll', 'graphs\synth-yuv.onnx') | Where-Object { Test-Path -LiteralPath (Join-Path $d $_) }) }
    foreach ($o in @($PmmlRuntime, $env:PMML_RUNTIME)) { if ($o) { if (& $ok $o) { return $o }; return '' } }   # an explicit pick: it or none
    foreach ($d in @((Get-ItemProperty $PmKey -Name MlRuntime -ErrorAction SilentlyContinue).MlRuntime, (Join-Path $InstallDir 'pmml'))) { if (& $ok $d) { return $d } }
    return ''
}
# The pmml runtime Setup installs for this GPU (the quality path for PushFlow) is the component plan's: the wanted pmml-<ep> rows
# (schema/gpu.json pmmlEp; Get-WantedParts 'pmml-*'), brought by the component engine with ONNX Runtime (Install-ComponentRows).
# Where a GPU has none, or its EP does not load or its session fails, PushFlow runs on DirectML, pushcore's own zero-copy session.
# EPs pinned with version "catalog" have no package: Windows ML's EP catalog provides them (pmml_winml_ep.exe, in core\)
# a catalog EP counts as installed while the library its ep.json names is on disk (Windows updates catalog EPs on its
# own; a moved library makes Repair or the next update ask the catalog again)
function Test-CatalogEpPresent([string]$dir, [string]$ep) {
    $j = Join-Path $dir "eps\$ep\ep.json"
    if (-not (Test-Path -LiteralPath $j)) { return $false }
    try { $lib = (Read-Json $j).library; return [bool]($lib -and (Test-Path -LiteralPath $lib)) } catch { return $false }
}
# The folders a fetch step filled (relative to <InstallDir>), listed in state.json "fetched", each with a manifest.txt
# written right after the fetch: status [-Verify] checks them as it checks the components. A folder that is
# not there goes off the list.
function Set-Fetched($state, [string[]]$rel) {
    if ($DryRun) { return }
    $list = @(@(Get-StateValue $state 'fetched') | Where-Object { $_ -and $_ -notin $rel })
    foreach ($r in $rel) { $d = Join-Path $InstallDir $r; if (Test-Path -LiteralPath $d) { Write-Manifest $d @{ component = $r }; $list += $r } }
    Set-StateValue $state 'fetched' ([string[]]$list)
}
# The rows the component engine fetches itself (pinned urls into a folder outside the release units): the anime upscalers' models (ArtCNN,
# CuNNy, AnimeSR) and ContentDetect's image model (CLIP ViT-B/32, the drawn-vs-not evidence of Auto's animation detection; without it the
# hand-built cues decide alone), and the PushFlow runtime (ONNX Runtime's build and the EP for this GPU). Its provision verb brings them to
# the plan: installs, repairs, removes. Setup adds the graphs this release ships beside the weights (filter\anime-sr-graphs), and drops the folders that no wanted row uses any more.
$AnimeRows = 'artcnn', 'cunny', 'animesr'
$ComponentFolders = @{ 'pmml\graphs\anime-sr' = $AnimeRows; 'pmml\content-model' = 'content-model'; 'pmml\ort' = 'onnxruntime', 'onnxruntime-directml'; 'pmml\winml' = 'winml'
    'pmml\eps' = 'pmml-trt-rtx', 'pmml-openvino', 'pmml-amdgpu', 'pmml-qnn'; 'pmml\licenses' = @() }   # licenses: an older Setup's (the texts lie beside their part now)
$AbsentParts = @()   # what this PC should have and could not be brought: Setup ends with exit 1
function Install-ComponentRows($state) {
    $pins = Find-ShippedFile 'pins.json'
    if (-not $pins) { Warn 'pins.json is not in this release: the anime upscalers, the content model and the PushFlow runtime are not installed'; return }
    $r = Invoke-ComponentEngine (@(Get-EngineArgs provision (Get-UserChoices)) + @('--pins', $pins) + @(if ($DryRun) { '--dry-run' }))
    $said = @($r.Out -split '\r?\n' | Where-Object { $_ -like '{*' } | ForEach-Object { ConvertFrom-Json $_ })
    if ($r.Code -and -not $said.Count) { Warn "PushMpcUpdater.exe --components provision: exit $($r.Code): $($r.Out)"; $script:AbsentParts += 'the optional parts' }
    foreach ($l in $said) {
        if ($l.step) { if ($l.step -eq 'fetch') { Info "  $($l.id): $($l.file)" } }
        elseif ($DryRun) { Dry "would $($l.op) $($l.id)" }
        elseif (-not $l.ok) { Warn "$($l.id): $($l.op) failed ($($l.why)); run Repair to try again"; if ($l.absent) { $script:AbsentParts += $l.id } }   # not absent: an older file of it still works
        elseif ($l.op -eq 'uninstall') { Info "removed $($l.id)" }
    }
    if ($DryRun) { return }
    $ComponentPlans.Clear()   # the records changed
    $want = @((Get-ComponentPlan).want | ForEach-Object id); $graphs = Join-Path $InstallDir 'pmml\graphs'
    foreach ($f in @($ComponentFolders.Keys)) {
        $d = Join-Path $InstallDir $f
        if (@($ComponentFolders[$f] | Where-Object { $want -contains $_ }).Count -or $f -notin @(Get-StateValue $state 'fetched') -or -not (Test-Path -LiteralPath $d)) { continue }
        Remove-Item -LiteralPath $d -Recurse -Force; Info "removed $d"
        if ($f -like '*anime-sr') { Get-ChildItem -LiteralPath $graphs -Filter 'sr_*.onnx' -File | Remove-Item -Force }
    }
    if (@($AnimeRows | Where-Object { $want -contains $_ }).Count) {
        $ship = Find-ShippedFile 'anime-sr-graphs'
        if ($ship) { New-Item -ItemType Directory -Force "$graphs\anime-sr" | Out-Null; Copy-Item (Join-Path $ship 'sr_*.onnx') $graphs -Force; Copy-Item (Join-Path $ship 'anime-sr\*.onnx') "$graphs\anime-sr" -Force }
        else { Warn 'anime upscalers: this release has no graphs for them: Auto skips them' }
    }
    Set-Fetched $state @($ComponentFolders.Keys)
}
# What the component engine cannot fetch of it: an EP without a package (its pin's version is "catalog": AMD's). Windows ML downloads it on the first
# request (pmml_winml_ep.exe, with the winml row's DLL; can take minutes). A PC that has none is asked again with the next Windows ML (state.json winmlNone).
function Install-PmmlRuntime($state) {
    $dir = Join-Path $InstallDir 'pmml'; $eps = @(Get-WantedParts 'pmml-*'); $fam = Get-GpuFamily (Get-GpuInfo)
    if (-not $eps.Count) {
        Info $(if (@((Get-ComponentPlan).skipped | Where-Object { $_.id -like 'pmml-*' -and $_.why -eq 'removed by the user' }).Count) { 'PushFlow runtime: not installed (-Pmml No); PushFlow runs on DirectML' } else { "PushFlow runtime: none needed for $fam (PushFlow runs on DirectML, pushcore's own session)" })
        return
    }
    $pins = Read-Json (Find-ShippedFile 'ml-runtime-pin.json'); $tool = Find-ShippedFile 'pmml_winml_ep.exe' 'core'
    foreach ($ep in @($eps | Where-Object { $pins.eps.$_.version -eq 'catalog' -and -not (Test-CatalogEpPresent $dir $_) })) {
        $ask = "$ep $($pins.winmlCatalog.version)"
        if (-not $tool) { Info "PushFlow runtime: $ep needs Windows ML's EP catalog, which this build does not carry: DirectML stays"; continue }
        if ((Get-StateValue $state 'winmlNone') -eq $ask) { Info "PushFlow runtime: $ep is not available from Windows ML on this PC: DirectML stays"; continue }
        if ($DryRun) { Dry "would ask Windows ML for $ep"; continue }
        if (-not (Test-Path -LiteralPath (Join-Path $dir 'winml'))) { Warn "PushFlow runtime: Windows ML could not be fetched, so $ep is missing: DirectML stays; run Repair to try again"; continue }
        Progress 94 'Asking Windows ML for AMD''s AI engine'
        $o = & $tool --winml (Join-Path $dir 'winml') --out (Join-Path $dir "eps\$ep") --id $ep --ep $pins.eps.$ep.epName --fallback 'MIGraphXExecutionProvider' 2>&1
        $rc = $LASTEXITCODE
        foreach ($l in @($o)) { if ("$l" -match '^(RESULT|ensure)') { Info "  $l" } }
        if ($rc) { Info "  eps/$ep`: not available from Windows ML on this PC (exit $rc): PushFlow stays on DirectML"; Set-StateValue $state 'winmlNone' $ask }
        else { Remove-Item -LiteralPath (Join-Path $dir 'pmml-autobench.json') -Force -ErrorAction SilentlyContinue; Set-Fetched $state 'pmml\eps' }   # a new EP: measured again
    }
    Complete-PmmlArm64 $dir $state
}
# G15, Windows on Arm with PushMPC's ARM64 mpv: the rest the ml engine (PushFlow through pmml, the QNN EP) needs next to
# ONNX Runtime and the EP: pmml's graphs (shipped in the mpv build), the PushFlow models (the installed runtime's, through
# the MlModels setting: no second copy), and the measurement Auto decides with (pmml_cli auto: every EP x tier on this
# PC, each in its own process, at the sizes the engine looks up; pmml-autobench.json). Without a measurement the engine
# leaves PushFlow out and the portable GPU engine runs. Runs at install and update only (never during playback).
function Complete-PmmlArm64([string]$dir, $state) {
    if ((Get-NativeArch) -ne 'ARM64') { return }
    $mpv = Join-Path $InstallDir 'mpv-native'
    $cli = Join-Path $mpv 'pmml_cli.exe'
    if (-not (Test-Path -LiteralPath $cli)) { Info "PushFlow on this PC's NPU: PushMPC's ARM64 mpv is not installed (its ml engine is what uses it)"; return }
    if ($DryRun) { Dry "would copy pmml's graphs into $dir\graphs, point MlModels at the runtime's PushFlow models and measure with pmml_cli auto"; return }
    $g = Join-Path $mpv 'pmml-graphs'
    if (Test-Path -LiteralPath $g) { New-Item -ItemType Directory -Force (Join-Path $dir 'graphs') | Out-Null; Copy-Item (Join-Path $g '*.onnx') (Join-Path $dir 'graphs') -Force }
    # O4: the int8 networks for the NPU that passed their accuracy gate in CI (pmml-qdq.yml), with their reports; pmml's
    # qnn-split candidate uses one only when its report says pass (Auto then takes it only where it is the faster fit)
    $q = Join-Path $mpv 'pmml-qdq'
    if (Test-Path -LiteralPath $q) { New-Item -ItemType Directory -Force (Join-Path $dir 'qdq') | Out-Null; Copy-Item (Join-Path $q 'pushflow-*-qdq.*'), (Join-Path $q 'NOTICE.txt'), (Join-Path $q 'RIFE_LICENSE.txt') (Join-Path $dir 'qdq') -Force -ErrorAction SilentlyContinue }
    $models = Join-Path (Join-Path (Join-Path $InstallDir 'runtime') $PushFlow.Rel) 'models'
    if (-not (Test-Path -LiteralPath (Join-Path $models 'pushflow-fast.onnx'))) { Warn "PushFlow on this PC's NPU: the PushFlow models are not installed ($models): the portable GPU engine runs"; return }
    if (-not $NoRegister) { Set-OwnValue $state 'MlModels' $models 'mlModelsSet'; Set-OwnValue $state 'MlRuntime' $dir 'mlRuntimeSet' }
    # pmml_cli keeps its results per device + driver + size: a measured PC is not measured again until its driver changes
    # (or a new ONNX Runtime / QNN EP: the engine drops the results with them). Its probes also write the QNN EP context cache
    # (<pmml>/ep-context: the compiled NPU / GPU graphs, keyed by model, device + driver, EP and ONNX Runtime versions), so playback skips the compile
    Progress 95 'Measuring PushFlow on this PC (NPU and GPU)'
    # --vfg: VFG-EMA's candidates too (Experimental; pushcore's x64 route has no VFG off NVIDIA): pmml finds its weights in
    # the AMD package's runtime\amd-vfg (installed on every non-NVIDIA GPU); each candidate must pass its correctness gate
    foreach ($size in '1280x720', '1920x1080', '3840x2160') {
        $o = & $cli auto --runtime $dir --models $models --graphs (Join-Path $dir 'graphs') --size $size --fps 23.976 --mult 4 --cache $dir --vfg 2>&1
        $rc = $LASTEXITCODE
        foreach ($l in @($o) | Select-Object -Last 3) { Info "  pmml_cli auto $size`: $l" }
        if ($rc -ne 0) { Info "  pmml_cli auto $size`: exit $rc (no candidate ran: the portable GPU engine runs at this size)" }
    }
}
# PushFlow's EP for pushcore: the pmml Auto benchmark's measurement when this card has one (pmml-autobench.json: the
# backend with the fastest network among the candidates that ran), else pmml's order without a measurement (trt-rtx,
# then dml, ...): TensorRT-RTX on an NVIDIA RTX card when its EP is installed. DirectML is pushcore's own default (no
# pmml.txt then).
function Get-PmmlChoice([string]$rt, [string]$fam, $g) {
    if (-not $rt) { return @{ backend = ''; why = 'no pmml runtime installed: PushFlow on DirectML (pushcore''s own session)' } }
    # G15: on Windows on Arm the pmml runtime is ARM64 (the ARM64 mpv's ml engine); pushcore is x64 under emulation
    if ((Get-NativeArch) -eq 'ARM64') { return @{ backend = ''; why = 'Windows on Arm: the pmml runtime is ARM64 (PushMPC''s ARM64 mpv); pushcore (x64, emulated) keeps DirectML' } }
    $cache = Join-Path $rt 'pmml-autobench.json'
    if (Test-Path -LiteralPath $cache) {
        try {
            $j = Read-Json $cache
            $entries = @($j.entries.PSObject.Properties | Where-Object { -not $g.Name -or $_.Name -like "*$($g.Name)*" })
            $best = $null
            foreach ($e in $entries) { foreach ($r in $e.Value.results.PSObject.Properties) { $v = $r.Value; if ($v.ok -and $v.netMs -gt 0 -and (-not $best -or $v.netMs -lt $best.netMs)) { $best = $v } } }
            if ($best) {
                $b = ($best.candidate -split '\|')[0]
                return @{ backend = $(if ($b -match ':dml:') { '' } else { $b }); why = "pmml's measurement on this card: $($best.candidate) ($([math]::Round($best.netMs, 1)) ms per network run)" }
            }
        } catch { }
    }
    if ($fam -like 'RTX*' -and (Test-Path -LiteralPath (Join-Path $rt 'eps\trt-rtx\ep.json'))) { return @{ backend = 'ort:core:trt-rtx:0'; why = 'NVIDIA RTX with the TensorRT-RTX EP installed (pmml''s order without a measurement: trt-rtx before dml)' } }
    # GeForce GTX 16 / MX450 / MX550 (Turing, SM 7.5: TensorRT-RTX's oldest supported architecture): the same as RTX;
    # pushcore goes back to DirectML when the EP does not load or its session fails
    if ($fam -eq 'GTX' -and $g -and (Test-Gtx16 $g) -and (Test-Path -LiteralPath (Join-Path $rt 'eps\trt-rtx\ep.json'))) { return @{ backend = 'ort:core:trt-rtx:0'; why = 'GeForce GTX 16 / MX450 / MX550 (Turing, SM 7.5) with the TensorRT-RTX EP installed (DirectML when its session fails)' } }
    # Intel: OpenVINO's GPU plugin uses the XMX engines DirectML does not reach (Auto's default table for Arc / Xe)
    if ($fam -eq 'Intel' -and (Test-Path -LiteralPath (Join-Path $rt 'eps\openvino\ep.json'))) { return @{ backend = 'ort:core:openvino:0'; why = 'Intel GPU with the OpenVINO EP installed (Auto''s default for Arc / Xe: OpenVINO uses the XMX engines)' } }
    return @{ backend = ''; why = 'pmml''s order without a measurement keeps DirectML on this GPU' }
}
# The plan: one row per route, plus what Setup offers (FSR SDK 2.4) and pmml.txt
function Get-AutoPlan {
    $g = Get-GpuInfo
    $fam = Get-GpuFamily $g
    $auto = Get-AutoOrders $g; $fg = $auto.fg; $sr = $auto.sr
    $pushflow = Test-Path -LiteralPath (Join-Path (Join-Path $InstallDir 'runtime') $PushFlow.Rel)
    $rt = Find-PmmlRuntime
    $pm = Get-PmmlChoice $rt $fam $g
    $hwGpu = $fam -ne 'none'
    # pushcore on this GPU (backend.h PushcoreUsable: RTX, or any DirectX 12 hardware GPU with a GPU frame generation method)
    $dshow = if ($hwGpu) { "pushcore: $fg; upscaling: $sr" } else { 'pushcore needs a DirectX 12 hardware GPU: none found (the filter passes video through)' }
    $mpv = if ($hwGpu) { "pushcore through VapourSynth (the same Auto as the filter): $fg; upscaling: $sr" }
           elseif ($rt) { 'ml: PushFlow through pmml' }
           else { 'portable: the GPU engine on a Vulkan device, else the CPU engine (about 2x at 1080p)' }
    $fsrOffer = $fam -in 'RX 6000', 'RX 7000', 'RX 9000'
    return [pscustomobject][ordered]@{
        gpu = $(if ($g.Name) { $g.Name } else { 'none' }); gpuVendor = ('{0:X4}' -f [int]$g.Vendor); gpuDevice = ('{0:X4}' -f [int]$g.Device); gpuDriver = $g.Driver; gpuSource = $g.Source
        family = $fam; runtimePackage = $GpuVendor
        directshow = $dshow; mpv = $mpv
        vlc = $(if (-not (Find-VlcExe)) { 'VLC not found (Setup adds the VLC module when VLC is installed)' }
                elseif ($hwGpu) { "the VLC module on pushcore: $fg; upscaling: VLC's own (RTX Video Super Resolution, Intel VPL or NIS)" }
                else { 'the VLC module on the portable engine (a Vulkan GPU, else the CPU)' })
        pushflow = $(if ($pushflow) { 'installed' } else { 'not installed' })
        pmmlRuntime = $rt; pmmlBackend = $pm.backend; pmmlWhy = $pm.why; pmmlEps = (@(Get-WantedParts 'pmml-*') -join ',')
        fsrSdk240 = $(if ($fsrOffer) { if ($FidelityFx -eq 'Package' -or @((Get-ComponentPlan).skipped | Where-Object { $_.id -eq 'fsr-sdk' -and $_.why -eq 'removed by the user' }).Count) { 'offered, declined (the package''s FSR SDK 2.3 set)' } else { 'on: AMD FSR SDK 2.4.0 (FSR 4.1 INT8 upscaling)' } } else { 'not for this GPU' })
        fetches = $(@(Get-RuntimeAddons | Where-Object Want | ForEach-Object Name) -join ', ' | ForEach-Object { if ($_) { $_ } else { 'none' } })   # the add-ons Setup fetches here
    }
}
function Show-AutoPlan($p) {
    Info "GPU: $($p.gpu) [$($p.gpuVendor):$($p.gpuDevice)] (family $($p.family); from $($p.gpuSource))"
    Info "Engine for MPC-HC / MPC-BE / PotPlayer: $($p.directshow)"
    Info "Engine for mpv and mpv-based players: $($p.mpv)"
    Info "PushFlow's ONNX Runtime EP: $(if ($p.pmmlBackend) { $p.pmmlBackend } else { 'DirectML' }) ($($p.pmmlWhy))"
    Info "AMD FSR SDK 2.4: $($p.fsrSdk240)"
    Info "Setup also fetches: $($p.fetches)"
}
# pmml.txt beside PushFlow's models (<InstallDir>\runtime\runtime\experimental\pushflow: the runtime component keeps the
# package's runtime\ folder): pushcore reads runtime= and backend= from it (the engine patch named in scripts/engine-pin.json,
# pmmlChoice); without it, or with dml, PushFlow runs on its own DirectML session.
function Write-PmmlChoice($p, $state) {
    $dir = Join-Path (Join-Path $InstallDir 'runtime') $PushFlow.Rel
    $file = Join-Path $dir 'pmml.txt'
    if (-not $p.pmmlBackend) {
        if (Test-Path -LiteralPath $file) { if ($DryRun) { Dry "would remove $file" } else { Remove-Item -LiteralPath $file -Force; Info 'pmml.txt removed (DirectML is the choice now)' } }
        Info "pmml.txt: not written ($($p.pmmlWhy))"
        return
    }
    if (-not (Test-Path -LiteralPath $dir)) { Info "pmml.txt: not written (PushFlow is not installed in $dir)"; return }
    $text = "# written by PushMPC Setup from Auto's choice: $($p.pmmlWhy)`r`nruntime=$($p.pmmlRuntime)`r`nbackend=$($p.pmmlBackend)`r`n"
    if ($DryRun) { Dry "would write $file (backend=$($p.pmmlBackend))"; return }
    [IO.File]::WriteAllText($file, $text, (New-Object System.Text.UTF8Encoding($false)))
    Info "pmml.txt written: backend=$($p.pmmlBackend), runtime=$($p.pmmlRuntime)"
    # the mpv route's ml backend finds the same runtime (vsplugin ReadSetting MlRuntime)
    if (-not $NoRegister) { Set-OwnValue $state 'MlRuntime' $p.pmmlRuntime 'mlRuntimeSet' }
}
function Save-AutoPlan($p) {
    if ($DryRun) { return }
    $p | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $InstallDir $PmInstallRoot.kAutoPlanJson) -Encoding UTF8
}
# ------------------------------------------------------------------------------------------------ the one apply path
# install, update, apply-pending, rollback and the mpv route's vsplugin: PushMpcUpdater.exe --apply installs pending.json's entries (every file's SHA-256, the swap
# in unit order, the self-tests, rollback on failure). It moves each staged folder, so one outside staging\ is copied
# there first. Returns its exit code: 0 installed, 2 in use or not yet (pending.json stays), else failed (Fail); -Alone
# (rollback) never writes over a waiting update's pending.json: 3, nothing done; -Now (install, rollback): in use = not
# left for later (pending.json and the staged copies removed, the status as before) and Fail naming the holder; nothing
# to install (-Install, Setup's own units: --setup): every installed unit is checked (Setup asks --kept first, before fetching);
# -Setup (Setup's own units, id=version|...): a waiting unit Setup carries a same or newer version of is dropped, and a failed
# one is rolled back and dropped (a warning, Setup goes on).
function Invoke-UpdaterApply([object[]]$entries, [switch]$Alone, [switch]$Now, [string]$Setup, [switch]$Install) {
    if ($Alone -and (Test-Path (Join-Path $InstallDir $PmInstallRoot.kPendingJson))) { return 3 }
    if ($DryRun) { Dry "would put $(($entries | ForEach-Object name) -join ', ') in pending.json and run PushMpcUpdater.exe --apply"; return -1 }
    $tool = @((Join-Path $InstallDir 'PushMpcUpdater.exe'), (Join-Path $InstallDir 'filter\PushMpcUpdater.exe')) | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $tool) { Fail 'PushMpcUpdater.exe is not installed: run Setup again to repair PushMPC.' }
    $stg = [IO.Path]::GetFullPath((Join-Path $InstallDir 'staging'))
    foreach ($e in $entries) {
        if (-not ([IO.Path]::GetFullPath($e.staging) + '\').StartsWith("$stg\", [StringComparison]::OrdinalIgnoreCase)) {
            $to = Join-Path $stg "$($e.name)-$($e.version)"
            if (Test-Path $to) { Remove-Item $to -Recurse -Force }
            New-Item -ItemType Directory -Force $stg | Out-Null
            Copy-Item $e.staging $to -Recurse; $e.staging = $to
        }
    }
    Write-Whole (Join-Path $InstallDir $PmInstallRoot.kPendingJson) (ConvertTo-Json -InputObject @($entries))
    $a = @('--apply', '--install-dir', "`"$InstallDir`"") + @(if ($NoRegister) { '--no-register' }) +
         @(if ($Install) { '--setup' }) + @(if ($Setup) { '--superseded-by', "`"$Setup`"" })
    $st = Get-ItemProperty $UpdKey -ErrorAction SilentlyContinue
    $rc = (Start-Process -FilePath $tool -ArgumentList $a -Wait -PassThru -WindowStyle Hidden).ExitCode
    $script:UpdMessage = (Get-ItemProperty $UpdKey -Name Message -ErrorAction SilentlyContinue).Message   # exit 2: names the holder
    if ($rc -ne 0 -and $rc -ne 2 -and $Setup) { Warn "$UpdMessage The waiting update was dropped; Setup installs its own." }
    elseif ($rc -ne 0 -and $rc -ne 2) { Fail "$UpdMessage (updater exit $rc)" }
    if ($rc -eq 2 -and $Now) {
        Remove-Item (@(Join-Path $InstallDir $PmInstallRoot.kPendingJson) + @($entries | ForEach-Object staging)) -Recurse -Force -ErrorAction SilentlyContinue
        foreach ($n in 'Status', 'Message', 'AvailableVersion') { if ($null -ne $st.$n) { Set-ItemProperty $UpdKey $n $st.$n } else { Remove-ItemProperty $UpdKey $n -ErrorAction SilentlyContinue } }
        Fail "PushMPC is $(if ($UpdMessage -match '\((in use by .+)\)\.$') { $Matches[1] } else { 'in use' }): close it first, then try again."
    }
    return $rc
}
# what pending.json holds (apply-pending; -First: Setup and every test apply action run it before their own apply, which must not write
# over a waiting update, so a held one stops them)
function Invoke-PendingApply([switch]$First, [string]$Setup) {
    $p = Join-Path $InstallDir $PmInstallRoot.kPendingJson
    if (-not (Test-Path $p)) { return 0 }
    # (Windows PowerShell 5.1's ConvertFrom-Json returns a JSON array as one object: unrolled)
    $rc = Invoke-UpdaterApply @(Read-Json $p | ForEach-Object { $_ }) -Setup $Setup
    if ($rc -eq 2) { Warn $UpdMessage } elseif ($rc -eq 0) { Info $UpdMessage }
    if ($rc -eq 2 -and $First) { Fail 'A downloaded update is waiting and PushMPC is in use: close it first, then run Setup again.' }
    return $rc
}
function Show-Selection([string]$from) {
    Step "Files of each component (from $from)"
    $total = 0
    foreach ($n in $Components) {
        $m = Read-Manifest (Join-Path $from $n)
        if (-not $m -and $n -eq 'runtime') {
            Info ("runtime {0} : not part of the release; {1} files + licence texts extracted from Veyra's {2}" -f $Runtime.Version, $RuntimeFiles.Count, $Runtime.Asset)
            continue
        }
        if (-not $m) { Warn "$n : not staged"; continue }
        $sum = ($m.files | Measure-Object Size -Sum).Sum
        $total += $sum
        Info ("{0} {1} : {2} files, {3:N1} MB" -f $n, $m.kv['version'], $m.files.Count, ($sum / 1MB))
        $groups = $m.files | Group-Object { if ($_.Rel -like 'shaders\*') { 'shaders\*.dxil' } elseif ($_.Rel -like 'licenses\*') { 'licenses\*' } else { $_.Rel } }
        foreach ($g in $groups) { Info ("      {0,-60} {1,10:N0} bytes{2}" -f $g.Name, (($g.Group | Measure-Object Size -Sum).Sum), $(if ($g.Count -gt 1) { " ($($g.Count) files)" } else { '' })) }
    }
    Info ("total {0:N1} MB" -f ($total / 1MB))
}
