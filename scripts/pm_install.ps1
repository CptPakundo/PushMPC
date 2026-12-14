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
# ------------------------------------------------------------------------------------------------ existing installs
# PushFPS or Veyra already on this PC: folders that may hold the same files (never written to; files are copied, or
# hard-linked with -LinkExisting when on the same volume).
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
# A self-test record (Setup's own checks): $PmKey\SelfTest\<name> { Key, Result pass / fail, Reason, When (UTC) }
function Set-SelfTestRecord([string]$name, [string]$key, [bool]$pass, [string]$why) {
    $k = "$PmKey\SelfTest\$name"; if (-not (Test-Path -LiteralPath $k)) { New-Item -Force $k | Out-Null }   # never -Force on an existing key: it would empty it
    @{ Key = $key; Result = $(if ($pass) { 'pass' } else { 'fail' }); Reason = $why; When = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ') }.GetEnumerator() | ForEach-Object { Set-ItemProperty -LiteralPath $k $_.Key $_.Value }
}
# Upstream overlays: each row whose path is in this vendor's pin table and not yet at its pin is fetched (the download cache
# first), checked and laid over the package's copy (-FetchOnly: into the cache only); any failure keeps the package's copy (one
# line). Returns the number of rows that failed.
function Add-UpstreamOverlay([string]$dest, [switch]$FetchOnly) {
    $cache = if ($PackageCache) { $PackageCache } else { Join-Path $InstallDir 'download' }
    $failed = 0
    foreach ($o in @($Overlays | Where-Object { $RuntimeFileHashes.ContainsKey($_.Rel) })) {
        $to = Join-Path $dest $o.Rel
        if (Test-PinnedFile $to $o.Pin) { continue }   # e.g. an existing Veyra / PushFPS install that already has it
        if ($DryRun) { Dry "would lay $($o.Name) from $($o.Url) over $($o.Rel) (pinned)"; continue }
        $file = Join-Path $cache ("overlay-$($o.Pin.Substring(0, 12))\" + (Split-Path $o.Rel -Leaf))
        $err = Save-PinnedUrl $o.Url $o.Pin $file
        if ($err) { Warn "$($o.Name): $err; the package's copy stays"; $failed++; continue }
        if ($FetchOnly) { continue }
        Remove-Item -LiteralPath $to -Force -ErrorAction SilentlyContinue   # may be a hard link into an existing install (Copy-Existing): never write through it
        Copy-Item -LiteralPath $file $to -Force
        $script:RuntimeSource = "$(if ($script:RuntimeSource) { $script:RuntimeSource } else { $Runtime.Asset }) + $($o.Name) $($o.Url)"
    }
    return $failed
}
# The overlay rows a runtime carries ('<path> <pin>' of a vendor's rows, '|'-joined): with a folder, the rows whose file there
# matches its pin (Write-RuntimeManifest records it as overlay=); without, every row (what a current runtime's manifest must record,
# and the release's runtime entry "overlay": part of the updater's runtime identity)
function Get-OverlayPins([string]$dir, $hashes = $RuntimeFileHashes) {
    (@($Overlays | Where-Object { $hashes.ContainsKey($_.Rel) -and (-not $dir -or (Test-PinnedFile (Join-Path $dir $_.Rel) $_.Pin)) } | ForEach-Object { "$($_.Rel) $($_.Pin)" }) -join '|')
}
# A runtime file as pinned: the package's pin, or for an overlay path the overlay's (an install that already has the newer file)
function Test-RuntimeFile([string]$root, [string]$rel) {
    if ($RuntimeFileHashes.ContainsKey($rel) -and (Test-PinnedFile (Join-Path $root $rel) $RuntimeFileHashes[$rel])) { return $true }
    return [bool](@($Overlays | Where-Object { $_.Rel -eq $rel -and (Test-PinnedFile (Join-Path $root $rel) $_.Pin) }).Count)
}
function Copy-Existing([string]$from, [string]$to) {
    New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null
    if ($LinkExisting -and ([IO.Path]::GetPathRoot($from) -ieq [IO.Path]::GetPathRoot($to))) {
        if (Test-Path $to) { Remove-Item $to -Force }
        New-Item -ItemType HardLink -Path $to -Target $from | Out-Null
    } else { Copy-Item $from $to -Force }
}
# The runtime subset from an existing install: every required file must match its pinned SHA-256; the folders in
# $RuntimeDirs (files with a pin must match it) and the licence texts come along when present. Returns $true when $dest was filled.
function Get-ExistingRuntime([string]$dest, $pkg = $Runtime) {
    $dir = Find-ExistingRuntimeDir
    if ($dir) {
        Step "Runtime files from the existing install $dir ($(if ($LinkExisting) { 'hard links where possible' } else { 'copied' }); every file checked)"
        if ($DryRun) { Dry "would take $($RuntimeFiles.Count) files and $($RuntimeDirs -join ', ') from $dir"; return $true }
        $i = 0
        foreach ($r in $RuntimeFiles) { $i++; Progress ([int](5 + 60 * $i / $RuntimeFiles.Count)) "Copying $r"; Copy-Existing (Join-Path $dir $r) (Join-Path $dest $r) }
        Progress 70 'Copying the runtime folders'
        foreach ($d in $RuntimeDirs) {
            $src = Join-Path $dir $d
            if (-not (Test-Path $src)) { continue }
            foreach ($f in Get-ChildItem $src -Recurse -File) {
                $rel = $f.FullName.Substring($dir.Length + 1)
                if ($RuntimeFileHashes.ContainsKey($rel) -and -not (Test-RuntimeFile $dir $rel)) { Warn "$rel differs from the package: not taken"; continue }
                Copy-Existing $f.FullName (Join-Path $dest $rel)
            }
        }
        foreach ($n in $RuntimeNotices) { $p = Join-Path $dir $n; if (Test-Path $p) { Copy-Item $p (Join-Path $dest $n) -Force } }
        foreach ($d in $RuntimeNoticeDirs) { $p = Join-Path $dir $d; if (Test-Path $p) { Copy-Item $p $dest -Recurse -Force } }
        $script:RuntimeSource = "existing install $dir"
        return $true
    }
    return $false
}
# PushFlow's runtime into <dest>\runtime\experimental\pushflow (every file checked against its pinned SHA-256)
function Add-PushFlow([string]$dest) {
    $target = Join-Path $dest $PushFlow.Rel
    $check = { param($root) foreach ($k in $PushFlow.Files.Keys) { if (-not (Test-PinnedFile (Join-Path $root $k) $PushFlow.Files[$k])) { return $false } }; return $true }
    # 1. an installed PushFPS
    if (-not $NoExisting) {
        foreach ($dir in (Find-ExistingInstalls)) {
            $src = Join-Path $dir $PushFlow.Rel
            if (-not (Test-Path $src) -or -not (& $check $src)) { continue }
            Info "PushFlow: from the existing install $dir"
            if ($DryRun) { Dry "would copy $($PushFlow.Files.Count) PushFlow files from $src"; return "existing install $dir" }
            foreach ($k in $PushFlow.Files.Keys) { Copy-Existing (Join-Path $src $k) (Join-Path $target $k) }
            return "existing install $dir"
        }
    }
    # 2. a PushFPS release zip on disk (any version with the same PushFlow files), else 3. PushFPS's GitHub release
    $zips = @()
    if ($PackageCache) { $zips += @(Get-ChildItem $PackageCache -Filter 'PushFPS-*-win64.zip' -ErrorAction SilentlyContinue | ForEach-Object FullName) }
    $own = Join-Path $InstallDir "download\$($PushFlow.Asset)"
    if (Test-Path $own) { $zips += $own }
    if (-not $zips.Count) {
        if ($DryRun) { Dry "would download $($PushFlow.Url) (PushFPS's release, for PushFlow only) and check every PushFlow file's SHA-256"; return "download $($PushFlow.Url)" }
        Step "Downloading PushFPS's release for PushFlow's runtime"
        Info $PushFlow.Url
        $err = Save-PinnedUrl $PushFlow.Url "$($PushFlow.Sha256) $($PushFlow.Size)" $own
        if ($err) { Warn "PushFlow: $err; PushFlow stays unavailable"; return '' }
        $zips += $own
    }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    foreach ($zip in $zips) {
        if ($DryRun) { Dry "would take PushFlow from $zip (every file checked)"; return $zip }
        # the pinned release zip (Setup's or this script's own download) must be exactly the pinned file; a zip of another
        # PushFPS version in -PackageCache is checked file by file below
        if ($zip -eq $own -and (Get-Sha256 $own) -ine $PushFlow.Sha256) {
            Warn "$own does not match the pinned SHA-256 of PushFPS's release: removed (not used)"
            Remove-Item -LiteralPath $own -Force -ErrorAction SilentlyContinue; continue
        }
        $tmp = Join-Path $InstallDir ("staging\pushflow-" + [guid]::NewGuid().ToString('N'))
        $root = [IO.Path]::GetFullPath($tmp).TrimEnd('\') + '\'
        $z = [IO.Compression.ZipFile]::OpenRead($zip)
        try {
            foreach ($e in $z.Entries) {
                $m = [regex]::Match($e.FullName, '(?i)(^|/)runtime/experimental/pushflow/(.+)$')
                if (-not $m.Success -or -not $e.Name) { continue }
                # zip-slip: an entry whose path leaves the staging folder ("..", a rooted or drive path) is never written
                $out = $null
                try { $out = [IO.Path]::GetFullPath((Join-Path $tmp ($m.Groups[2].Value.Replace('/', '\')))) } catch { }
                if (-not $out -or -not $out.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) { Warn "$zip : the entry $($e.FullName) points outside the staging folder (skipped)"; continue }
                New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null
                [IO.Compression.ZipFileExtensions]::ExtractToFile($e, $out, $true)
            }
        } finally { $z.Dispose() }
        if (& $check $tmp) {
            foreach ($k in $PushFlow.Files.Keys) { $o = Join-Path $target $k; New-Item -ItemType Directory -Force (Split-Path $o) | Out-Null; Move-Item (Join-Path $tmp $k) $o -Force }
            Remove-Item $tmp -Recurse -Force
            Info "PushFlow: from $zip (every file matches)"
            return (Split-Path $zip -Leaf)
        }
        Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
        Warn "$zip : its PushFlow files do not match the pinned ones (not used)"
    }
    Warn 'PushFlow: no matching runtime found; PushFlow stays unavailable (the other methods are not affected)'
    return ''
}
# ------------------------------------------------------------------------------------------------ the runtime package
# Veyra's package: -RuntimePackage <zip>, else <PackageCache>\<asset>, else our own download folder
# (<InstallDir>\download), else downloaded from Veyra's GitHub release into that folder. Whatever is found must match
# the pinned SHA-256 ($pkg: Asset, Url, Sha256; the update flow passes the release manifest's values).
function Get-RuntimePackage($pkg = $Runtime) {
    $candidates = @()
    if ($RuntimePackage) { $candidates += $RuntimePackage }
    if ($PackageCache) { $candidates += (Join-Path $PackageCache $pkg.Asset) }
    $own = Join-Path $InstallDir "download\$($pkg.Asset)"
    $candidates += $own
    foreach ($zip in $candidates) {
        if (-not (Test-Path $zip)) { continue }
        if ((Get-Sha256 $zip) -ieq $pkg.Sha256) { Info "Runtime package: $zip (SHA-256 verified: $($pkg.Sha256))"; return $zip }
        Warn "$zip does not match the pinned SHA-256: not used"
    }
    if ($DryRun) {
        Dry "would download $($pkg.Url)"
        Dry "  to $own (resumable; about $(if ($pkg.Vendor -eq 'AMD') { '990' } else { '800' }) MB), then check SHA-256 $($pkg.Sha256) and delete it on a mismatch"
        return $null
    }
    Step "Downloading Veyra's runtime package (about $(if ($pkg.Vendor -eq 'AMD') { '990' } else { '800' }) MB) from Veyra's GitHub release"
    Info $pkg.Url
    $err = Save-PinnedUrl $pkg.Url $pkg.Sha256 $own
    if ($err) { Fail "$err. Check the internet connection and run the installer again; it continues where it stopped." }
    Info "SHA-256 verified: $($pkg.Sha256)"
    return $own
}
function Test-NvidiaOriginal([string]$path) {
    $vi = (Get-Item $path).VersionInfo
    if ($vi.CompanyName -notmatch 'NVIDIA') { return $true }   # not an NVIDIA file: not an NVIDIA licence question
    $sig = Get-AuthenticodeSignature -FilePath $path
    $signer = ''
    if ($sig.SignerCertificate) { $signer = $sig.SignerCertificate.Subject }
    return ($sig.Status -eq 'Valid' -and $signer -match 'NVIDIA')
}
# Extracts the runtime subset into $dest (only the selected entries are read from the zip).
function Expand-RuntimeSubset([string]$zip, [string]$dest) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $z = [IO.Compression.ZipFile]::OpenRead($zip)
    try {
        $exe = $z.Entries | Where-Object { $_.FullName -match '(^|/)veyra_qml_ui\.exe$' } | Select-Object -First 1
        if (-not $exe) { Fail 'The runtime package has an unexpected layout (veyra_qml_ui.exe not found).' }
        $prefix = $exe.FullName.Substring(0, $exe.FullName.Length - 'veyra_qml_ui.exe'.Length)
        $want = @{}
        foreach ($r in ($RuntimeFiles + $ExtraCandidates + $RuntimeNotices)) { $want[($prefix + $r.Replace('\', '/')).ToLowerInvariant()] = $r }
        $got = @{}
        $todo = @()
        foreach ($e in $z.Entries) {
            $key = $e.FullName.ToLowerInvariant()
            $rel = $null
            if ($want.ContainsKey($key)) { $rel = $want[$key] }
            else { foreach ($d in ($RuntimeNoticeDirs + $RuntimeDirs)) { if ($key.StartsWith(($prefix + $d.Replace('\', '/') + '/').ToLowerInvariant()) -and $e.Name) { $rel = $e.FullName.Substring($prefix.Length).Replace('/', '\') } } }
            if ($rel) { $todo += [pscustomobject]@{ E = $e; Rel = $rel } }
        }
        $total = [double](($todo | ForEach-Object { $_.E.Length } | Measure-Object -Sum).Sum); if ($total -le 0) { $total = 1 }
        $doneBytes = 0.0
        foreach ($t in $todo) {
            $e = $t.E; $rel = $t.Rel
            $doneBytes += $e.Length
            Progress ([int](5 + 75 * $doneBytes / $total)) "Extracting $rel"
            $out = Join-Path $dest $rel
            New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null
            [IO.Compression.ZipFileExtensions]::ExtractToFile($e, $out, $true)
            $got[$rel] = $true
        }
        # NVIDIA's Video Effects files from NVIDIA's own wheel (pinned, the same SHA-256 as $RuntimeFileHashes): when asked
        # for (-VfxSource Wheel) or when the package does not carry them
        $vfx = @($RuntimeFiles | Where-Object { $_ -like 'runtime\nvidia-vfg\*' })
        $vfxMissing = @($vfx | Where-Object { -not $got.ContainsKey($_) })
        if ($vfx.Count -and ($VfxSource -eq 'Wheel' -or $vfxMissing.Count)) {
            $fetch = Join-Path $PSScriptRoot 'nvidia-vfx-fetch.ps1'
            if (-not (Test-Path $fetch)) { Fail "The runtime package lacks $($vfxMissing -join ', ') and nvidia-vfx-fetch.ps1 is not next to the installer." }
            Step "NVIDIA Video Effects files from NVIDIA's PyPI wheel (pinned SHA-256)"
            $names = @($vfx | ForEach-Object { Split-Path $_ -Leaf })
            $cache = if ($PackageCache) { $PackageCache } else { Join-Path $InstallDir 'download' }
            & $fetch -Dest (Join-Path $dest 'runtime\nvidia-vfg') -Cache $cache -Only $names -AcceptNvidiaLicense
            if ($LASTEXITCODE -ne 0) { Fail "nvidia-vfx-fetch.ps1 failed (exit $LASTEXITCODE)." }
            foreach ($r in $vfx) { $got[$r] = $true }
            $script:RuntimeSource = "$($Runtime.Asset) + nvidia-vfx $VfxSource"
        }
        foreach ($r in $RuntimeFiles) { if (-not $got.ContainsKey($r)) { Fail "The runtime package lacks $r." } }
        foreach ($r in $got.Keys) { if ($RuntimeFileHashes.ContainsKey($r) -and -not (Test-PinnedFile (Join-Path $dest $r) $RuntimeFileHashes[$r])) { Fail "$r does not match its pinned SHA-256." } }
    } finally { $z.Dispose() }
}
# ------------------------------------------------------------------------------------------------ own release assets (repack)
# PushMPC's own copies of the pinned upstream parts (release packaging, CI). $sel: the entries to take, each
# { E = source zip entry; Rel = path in the new zip ('/'); Pin = '<SHA-256> <size>' or ''; Notice = licence text (unpinned,
# its SHA-256 recorded) }. Pass 1 hashes every selected source entry and lists every pinned file that differs or is missing
# and every non-licence file without a pin; only with an empty list is the zip written (sorted entries, the source's times),
# and pass 3 reads every written entry back against what pass 1 measured. No staging folder, nothing extracted to disk.
# The NVIDIA signature check stays where it is (install, after extraction); here the per-file SHA-256 pin is the check.
function Get-StreamSha256($stream) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try { return ([System.BitConverter]::ToString($sha.ComputeHash($stream))).Replace('-', '') } finally { $sha.Dispose(); $stream.Dispose() }
}
function Write-PartsZip([string]$name, $sel, [string[]]$missing, [string]$root, $source) {
    $bad = @($missing | Where-Object { $_ } | ForEach-Object { "missing: $_" })
    $files = @()
    foreach ($s in $sel) {
        $h = Get-StreamSha256 $s.E.Open()
        if ($s.Pin) {
            $psha, $psize = $s.Pin.Split(' ')
            if ($h -ine $psha -or $s.E.Length -ne [int64]$psize) { $bad += "differs: $($s.Rel) ($h $($s.E.Length); pinned $($s.Pin))"; continue }
        } elseif (-not $s.Notice) { $bad += "unpinned: $($s.Rel)"; continue }
        $files += [pscustomobject]@{ Rel = $s.Rel; Sha = $h.ToUpperInvariant(); Size = [int64]$s.E.Length; Pinned = [bool]$s.Pin; E = $s.E }
    }
    if ($bad.Count) { foreach ($b in $bad) { Warn "$name : $b" }; Fail "$name not written: $($bad.Count) file(s) differ from their pins, are missing or have no pin." }
    $files = @($files | Sort-Object { $_.Rel.ToLowerInvariant() })
    $mf = [ordered]@{
        format = 1; asset = $name; source = $source
        files  = @($files | ForEach-Object { [ordered]@{ path = $_.Rel; sha256 = $_.Sha; size = $_.Size; pinned = $_.Pinned } })
    }
    $mfBytes = (New-Object System.Text.UTF8Encoding($false)).GetBytes(($mf | ConvertTo-Json -Depth 6))
    New-Item -ItemType Directory -Force $OutDir | Out-Null
    $zp = Join-Path $OutDir $name
    $part = "$zp.part"
    if (Test-Path -LiteralPath $part) { Remove-Item -LiteralPath $part -Force }
    $stamp = ($files | ForEach-Object { $_.E.LastWriteTime } | Sort-Object | Select-Object -Last 1)
    $fs = [IO.File]::Open($part, [IO.FileMode]::CreateNew)
    $za = New-Object IO.Compression.ZipArchive($fs, [IO.Compression.ZipArchiveMode]::Create)
    try {
        $i = 0
        foreach ($f in $files) {
            $i++; Progress ([int](100 * $i / $files.Count)) "Packing $($f.Rel)"
            $ne = $za.CreateEntry($f.Rel, [IO.Compression.CompressionLevel]::Optimal); $ne.LastWriteTime = $f.E.LastWriteTime
            $in = $f.E.Open(); $o = $ne.Open()
            try { $in.CopyTo($o) } finally { $o.Dispose(); $in.Dispose() }
        }
        $ne = $za.CreateEntry("$($root)pushmpc-parts.json", [IO.Compression.CompressionLevel]::Optimal); $ne.LastWriteTime = $stamp
        $o = $ne.Open(); try { $o.Write($mfBytes, 0, $mfBytes.Length) } finally { $o.Dispose() }
    } finally { $za.Dispose(); $fs.Dispose() }
    # pass 3: read back
    $rz = [IO.Compression.ZipFile]::OpenRead($part)
    try {
        $by = @{}; foreach ($e in $rz.Entries) { $by[$e.FullName] = $e }
        if ($rz.Entries.Count -ne $files.Count + 1) { Fail "$name : $($rz.Entries.Count) entries read back, $($files.Count + 1) written." }
        foreach ($f in $files) {
            $e = $by[$f.Rel]
            if (-not $e -or $e.Length -ne $f.Size -or (Get-StreamSha256 $e.Open()) -ine $f.Sha) { Fail "$name : $($f.Rel) does not read back as written." }
        }
        $packed = [int64](($rz.Entries | ForEach-Object { $_.CompressedLength } | Measure-Object -Sum).Sum)
    } finally { $rz.Dispose() }
    if (Test-Path -LiteralPath $zp) { Remove-Item -LiteralPath $zp -Force }
    Move-Item -LiteralPath $part -Destination $zp
    $zsha = (Get-Sha256 $zp).ToLowerInvariant(); $zsize = (Get-Item -LiteralPath $zp).Length
    [IO.File]::WriteAllText("$zp.sha256", "$zsha  $name`n", (New-Object System.Text.UTF8Encoding($false)))
    $unpacked = [int64](($files | Measure-Object -Property Size -Sum).Sum)
    $pinned = @($files | Where-Object { $_.Pinned }).Count
    Info ("{0}: {1} files ({2} pinned, {3} licence texts), {4:N1} MiB unpacked, {5:N1} MiB packed ({6:N0} B zip), every file read back" -f $name, $files.Count, $pinned, ($files.Count - $pinned), ($unpacked / 1MB), ($packed / 1MB), $zsize)
    Info "  SHA-256 $zsha"
    if ($Machine) { M "repack|$name|files=$($files.Count)|pinned=$pinned|unpacked=$unpacked|zip=$zsize|sha256=$zsha" }
}
# repack-runtime: PushMPC-runtime-<vendor>-<Veyra version>.zip, laid out as the package root ($RuntimeFilesByVendor,
# $RuntimeDirsByVendor, the licence texts); pushmpc-parts.json at its root
function Invoke-RepackRuntime {
    if ($Gpu -notin @('NVIDIA', 'AMD')) { Fail 'repack-runtime needs -Gpu NVIDIA or -Gpu AMD.' }
    if (-not $RuntimePackage -or -not (Test-Path -LiteralPath $RuntimePackage -PathType Leaf)) { Fail 'repack-runtime needs -RuntimePackage <Veyra portable zip>.' }
    if (-not $OutDir) { Fail 'repack-runtime needs -OutDir <dir>.' }
    $pkg = $Packages[$Gpu]
    $pins = if ($Gpu -eq 'AMD') { $RuntimeFileHashesAmd } else { $RuntimeFileHashesNvidia }
    $files = $RuntimeFilesByVendor[$Gpu]; $dirs = $RuntimeDirsByVendor[$Gpu]
    $zipSha = Get-Sha256 $RuntimePackage
    $isPinned = $zipSha -ieq $pkg.Sha256
    if (-not $isPinned) { Warn "$(Split-Path $RuntimePackage -Leaf) is not the pinned $($pkg.Asset): every file is checked against its pin" }
    $name = "PushMPC-runtime-$($Gpu.ToLowerInvariant())-$($pkg.Tag.TrimStart('v')).zip"
    Step "Repacking PushMPC's $Gpu runtime subset into $name"
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $z = [IO.Compression.ZipFile]::OpenRead($RuntimePackage)
    try {
        $exe = $z.Entries | Where-Object { $_.FullName.Replace('\', '/') -match '(^|/)veyra_qml_ui\.exe$' } | Select-Object -First 1
        if (-not $exe) { Fail 'The runtime package has an unexpected layout (veyra_qml_ui.exe not found).' }
        $full = $exe.FullName.Replace('\', '/'); $prefix = $full.Substring(0, $full.Length - 'veyra_qml_ui.exe'.Length)
        $sel = @(); $seen = @{}
        foreach ($e in $z.Entries) {
            $p = $e.FullName.Replace('\', '/')
            if (-not $e.Name -or -not $p.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) { continue }
            $rel = $p.Substring($prefix.Length).Replace('/', '\')
            $take = ($files -contains $rel); $notice = $false
            if (-not $take -and $RuntimeNotices -contains $rel) { $take = $true; $notice = $true }
            if (-not $take) { foreach ($d in $dirs) { if ($rel.StartsWith("$d\", [StringComparison]::OrdinalIgnoreCase)) { $take = $true } } }
            if (-not $take) { foreach ($d in $RuntimeNoticeDirs) { if ($rel.StartsWith("$d\", [StringComparison]::OrdinalIgnoreCase)) { $take = $true; $notice = $true } } }
            if (-not $take) { continue }
            $pin = ''; if ($pins.ContainsKey($rel)) { $pin = $pins[$rel]; $seen[$rel] = $true }
            $sel += [pscustomobject]@{ E = $e; Rel = $rel.Replace('\', '/'); Pin = $pin; Notice = $notice }
        }
        $missing = @($pins.Keys | Where-Object { -not $seen.ContainsKey($_) } | Sort-Object)
        $took = @{}; foreach ($s in $sel) { $took[$s.Rel] = $true }
        $missing += @($files | Where-Object { -not $pins.ContainsKey($_) -and -not $took.ContainsKey($_.Replace('\', '/')) })
        $source = [ordered]@{ asset = $pkg.Asset; url = $pkg.Url; sha256 = $zipSha.ToUpperInvariant(); pinnedPackage = $isPinned; vendor = $Gpu; subset = $pkg.Subset }
        Write-PartsZip $name $sel $missing '' $source
    } finally { $z.Dispose() }
}
# repack-pushflow: PushMPC-pushflow-<PushFPS version>.zip (Windows: the 20 pinned PushFlow files) and
# PushMPC-pushflow-models-<version>.zip (Linux / Mac: the two RIFE models pushflow-<role>.onnx, their .onnx.txt
# settings, models.json and RIFE's licence: setup.sh's and pmml-models.py's keep list). Both under one top folder, at
# <top>/runtime/experimental/pushflow/ as in PushFPS's zip, so the existing extractors (Add-PushFlow, setup.sh,
# pmml-models.py) find them as they find PushFPS's.
function Invoke-RepackPushFlow {
    if (-not $RuntimePackage -or -not (Test-Path -LiteralPath $RuntimePackage -PathType Leaf)) { Fail 'repack-pushflow needs -RuntimePackage <PushFPS win64 zip>.' }
    if (-not $OutDir) { Fail 'repack-pushflow needs -OutDir <dir>.' }
    if ($PushFlow.Asset -notmatch '^PushFPS-(.+)-win64\.zip$') { Fail "Unexpected PushFlow asset name $($PushFlow.Asset)." }
    $ver = $Matches[1]
    $zipSha = Get-Sha256 $RuntimePackage
    $isPinned = $zipSha -ieq $PushFlow.Sha256
    if (-not $isPinned) { Warn "$(Split-Path $RuntimePackage -Leaf) is not the pinned $($PushFlow.Asset): every file is checked against its pin" }
    $source = [ordered]@{ asset = $PushFlow.Asset; url = $PushFlow.Url; sha256 = $zipSha.ToUpperInvariant(); pinnedPackage = $isPinned }
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $z = [IO.Compression.ZipFile]::OpenRead($RuntimePackage)
    try {
        $all = @{}
        foreach ($e in $z.Entries) {
            $m = [regex]::Match($e.FullName.Replace('\', '/'), '(?i)(^|/)runtime/experimental/pushflow/(.+)$')
            if ($m.Success -and $e.Name) { $all[$m.Groups[2].Value.Replace('/', '\')] = $e }
        }
        # a model row missing from the pins fails in Write-PartsZip ("unpinned"), as every other file does
        $models = @('fast', 'quality' | ForEach-Object { "models\pushflow-$_.onnx", "models\pushflow-$_.onnx.txt" }) + 'models.json', 'licenses\RIFE_LICENSE.txt'
        foreach ($set in @(@{ Name = "PushMPC-pushflow-$ver.zip"; Keys = @($PushFlow.Files.Keys) }, @{ Name = "PushMPC-pushflow-models-$ver.zip"; Keys = $models })) {
            $root = "$($set.Name -replace '\.zip$', '')/"
            Step "Repacking PushFlow ($($set.Keys.Count) files) into $($set.Name)"
            $sel = @($set.Keys | Where-Object { $all.ContainsKey($_) } | ForEach-Object { [pscustomobject]@{ E = $all[$_]; Rel = "$($root)runtime/experimental/pushflow/$($_.Replace('\', '/'))"; Pin = $PushFlow.Files[$_]; Notice = $false } })
            $missing = @($set.Keys | Where-Object { -not $all.ContainsKey($_) })
            Write-PartsZip $set.Name $sel $missing $root $source
        }
    } finally { $z.Dispose() }
}
# The runtime component in $dest from the package: the subset, then the licence rule of PushFPS's installer:
#  - NVIDIA's files only as NVIDIA ships them: every NVIDIA file PushMPC needs must be an NVIDIA-signed original
#    (else the package is not the expected one: stop);
#  - an NVIDIA file that is not a signed original (a community-modified build) is an "experimental extra": left out
#    unless chosen (-ExperimentalExtras Yes, or yes when asked in a console);
#  - the package's licence texts (LICENSE, NOTICE, THIRD_PARTY_NOTICES, licenses\*) go with the files.
function Build-RuntimeComponent([string]$zip, [string]$dest, $pkg = $Runtime) {
    Step "Extracting PushMPC's subset of $($pkg.Asset)"
    Expand-RuntimeSubset $zip $dest
    foreach ($x in ($RuntimeFiles | Where-Object { $_ -like '*.dll' })) {
        if (-not (Test-NvidiaOriginal (Join-Path $dest $x))) { Fail "$x claims to be NVIDIA's but is not an NVIDIA-signed original: the package is not the expected one." }
    }
    $extras = @()
    foreach ($f in (Get-ChildItem $dest -Recurse -File -Include *.dll, *.exe)) {
        $rel = $f.FullName.Substring((Resolve-Path $dest).Path.TrimEnd('\').Length + 1)
        if ($RuntimeFiles -contains $rel) { continue }
        if (-not (Test-NvidiaOriginal $f.FullName)) { $extras += $rel }
    }
    $keep = $false
    if ($extras.Count) {
        if ($ExperimentalExtras -eq 'Yes') { $keep = $true }
        elseif ($ExperimentalExtras -eq 'Ask' -and -not [Console]::IsInputRedirected -and -not $DryRun) {
            Step "Optional: Veyra's experimental extras"
            foreach ($x in $extras) { Info "- $x (community-modified NVIDIA file: PushFPS's default DLSS 5 Neural Rendering slot, for RTX 20-40)" }
            Info 'They use NVIDIA files outside the terms NVIDIA licenses them under, so PushMPC leaves them out unless you choose them.'
            Info "Without them, DLSS 5 Neural Rendering uses NVIDIA's original runtime (RTX 50 only)."
            $keep = (Read-Host '    Install the experimental extras too? [y/N]') -match '^(y|yes|j|ja)$'
        }
    }
    foreach ($x in $extras) {
        if ($keep) { Info "Experimental extra kept by your choice: $x" } else { Remove-Item (Join-Path $dest $x) -Force; Info "Not installed: $x (install with -ExperimentalExtras Yes)" }
    }
    Get-ChildItem $dest -Recurse -Directory | Sort-Object FullName -Descending | Where-Object { -not (Get-ChildItem $_.FullName -Force) } | Remove-Item -Force
    Complete-Runtime $dest $pkg $(if ($keep -and $extras.Count) { $extras -join ';' } else { 'none' })
    Info 'Licences: the package''s licence texts are in the runtime folder (LICENSE, THIRD_PARTY_NOTICES.md, licenses\).'
}
# After the package's files (from the package or an existing install): the upstream overlays, the add-ons, the manifest
function Complete-Runtime([string]$dest, $pkg, [string]$extraNote) {
    $baseDlls = @(Get-RuntimeDlls $dest)   # the package's DLLs: required; what the add-ons below bring is optional
    [void](Add-UpstreamOverlay $dest)
    Add-FidelityFxSdk $dest; Add-XessSdk $dest; Add-ZludaVsrFile $dest; Add-DlssgPort $dest; Add-HelixSr $dest
    $pf = Add-PushFlow $dest
    Add-RifeRuntime $dest
    $vc = Add-VcFiles $dest   # last: for whatever the steps above brought
    Write-RuntimeManifest $dest $pkg $extraNote $pf $baseDlls $vc.Unfetched
}
# Microsoft's Visual C++ runtime beside every DLL under $dir that needs it (pm_fetch.ps1 Add-VcRuntime finds them). A failure is a
# warning: a PC with Microsoft's runtime installed needs none of them, and on another the updater's load check names what is missing.
# Every install and repair comes here for every such folder, so what one run could not get, the next one does. Returns its result.
function Add-VcFiles([string]$dir) {
    $vc = [pscustomobject]@{ Error = ''; Added = @(); Unfetched = '' }
    if ($DryRun -or -not (Test-Path -LiteralPath $dir)) { return $vc }
    try { $vc = Add-VcRuntime $pinsJson.VcRuntime $dir $(if ($PackageCache) { $PackageCache } else { Join-Path $InstallDir 'download' }) (Join-Path $InstallDir 'runtime') } catch { $vc.Error = $_.Exception.Message }
    if ($vc.Error) { Warn "Microsoft's Visual C++ runtime is not complete in ${dir} (the next Setup tries again): $($vc.Error)" }
    return $vc
}
# The same for a runtime that has its manifest: in place (files are only added or mended), then recorded there.
# unfetched= names what could not be downloaded now: the updater's load check does not hold that against the release.
function Complete-RuntimeVc([string]$dir) {
    $vc = Add-VcFiles $dir; $m = Read-Manifest $dir; $kv = $m.kv; $had = @($m.files | ForEach-Object { $_.Rel })
    if ($DryRun -or (-not $vc.Added.Count -and "$($kv['unfetched'])" -eq $vc.Unfetched)) { return }
    $new = @(Get-RuntimeDlls $dir | Where-Object { $had -notcontains $_ })
    $kv['unfetched'] = $vc.Unfetched; $kv['optional'] = @(@("$($kv['optional'])" -split '\|') + $new | Where-Object { $_ } | Sort-Object -Unique) -join '|'
    Write-Manifest $dir $kv; Info "Microsoft's Visual C++ runtime: $($vc.Added.Count) missing files added"
}
# AMD FSR SDK 2.4.0's signed DLLs (runtime-pins.json "FidelityFX") over the package's 2.3.0 set (unlock Fsr4Int8; the self-test is
# the pin and AMD-signature check, recorded in SelfTest\Fsr4Int8). A failure keeps the package's set.
function Add-FidelityFxSdk([string]$dest) {
    if (-not (Test-ComponentPicked 'fsr-sdk')) {
        if ($FidelityFx -eq 'Auto' -and @((Get-ComponentPlan).skipped | Where-Object { $_.id -eq 'fsr-sdk' -and $_.why -like 'switched off*' }).Count) { Info 'FSR SDK 2.4.0: switched off (unlock Fsr4Int8): the package''s FidelityFX 2.3.0 stays' }
        return
    }
    $x = $pinsJson.FidelityFX
    if ($DryRun) { Dry "would replace runtime_local\amd\fidelityfx with AMD FSR SDK $($x.version)'s signed DLLs (pinned)"; return }
    Step 'AMD FSR SDK 2.4.0 (FSR 4.1 upscaling on RX 6000 / 7000 / 9000), from AMD''s repository, pinned'
    $err = Save-PinnedMembers (Get-PinnedRow $x $x.files) (Join-Path $dest 'runtime_local\amd\fidelityfx') (Join-Path $(if ($PackageCache) { $PackageCache } else { Join-Path $InstallDir 'download' }) "fidelityfx-v$($x.version)")
    Set-SelfTestRecord Fsr4Int8 "fidelityfx-v$($x.version)" (-not $err) $(if ($err) { $err } else { "AMD FSR SDK v$($x.version): upscaler 4.1.2.4555, frame generation 4.0.2.4555, loader 2.3.0.4555 (pinned, AMD-signed)" })
    if ($err) { Warn "FSR SDK 2.4.0 not installed ($err): the package's FidelityFX 2.3.0 stays" }
    else { $script:RuntimeSource = "$(if ($script:RuntimeSource) { $script:RuntimeSource } else { $Runtime.Asset }) + FidelityFX SDK 2.4.0" }
}
# Intel's XeSS DLLs (G10: XeSS SR, XeSS frame generation): fetched pinned and checked by xess-fetch.ps1; pushcore decides
# per GPU and driver by their self-tests. A failure leaves them out (XeSS then says "not installed"; everything else runs).
# An unlock's off switch: PUSHMPC_DISABLE_<UNLOCK>=1 (or true / yes / on) or HKCU\Software\PushMPC\Unlocks <unlock> = 0
function Test-UnlockOff([string]$u) {
    if ([Environment]::GetEnvironmentVariable("PUSHMPC_DISABLE_$($u.ToUpperInvariant())") -match '^(1|true|yes|on)$') { return $true }
    try { return (Get-ItemProperty "$PmKey\Unlocks" -Name $u -ErrorAction Stop).$u -eq 0 } catch { return $false }
}
# every unlock switched off here (the same two switches, read whole: the names as given, the engine matches them in any case)
function Get-UnlocksOff {
    $e = @(Get-ChildItem Env: | Where-Object { $_.Name -like 'PUSHMPC_DISABLE_*' -and $_.Value -match '^(1|true|yes|on)$' } | ForEach-Object { $_.Name.Substring(16) })
    $r = @(try { $k = Get-Item "$PmKey\Unlocks" -ErrorAction Stop; $k.GetValueNames() | Where-Object { $k.GetValue($_) -eq 0 } } catch { })
    @($e + $r | Sort-Object -Unique)
}
# The component engine's plan for this PC (logic/components over schema/components.json): PushMpcUpdater.exe --components plan --json
# for the adapter (Get-GpuInfo: the PUSHMPC_TEST_GPU stand-in or this PC's), the runtime package ($GpuVendor), the unlocks switched off
# the install folder's records (a damaged file: its .bak's user records) and the user's Setup choices over them (Get-UserChoices; -Save
# writes them there: install). The exe: -UpdaterExe, else the one next to this script (the package's), else the installed one; none, or
# no plan from it, stops Setup. One run per input.
$ComponentPlans = @{}
function Get-ComponentPlan([string]$Choices = (Get-UserChoices), [switch]$Save) {
    $g = Get-GpuInfo; $off = @(Get-UnlocksOff) -join ','
    $a = @('--components', 'plan', '--json', '--gpu', ('{0:X4}:{1:X4}:{2}' -f [int]$g.Vendor, [int]$g.Device, $g.Name), '--package', "$GpuVendor") + @(if ($off) { '--unlocks-off', $off }) +
         @(if ($InstallDir) { '--install-dir', $InstallDir }) + @(if ($Choices) { '--user', $Choices }) + @(if ($Save) { '--save' })
    $key = $a -join '|'
    if ($ComponentPlans.ContainsKey($key)) { return $ComponentPlans[$key] }
    $exe = @($UpdaterExe, (Join-Path $PSScriptRoot 'PushMpcUpdater.exe'), $(if ($InstallDir) { Join-Path $InstallDir 'PushMpcUpdater.exe' })) | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
    if (-not $exe) { Fail "PushMpcUpdater.exe not found (-UpdaterExe, next to Setup's script or in the install folder): Setup cannot plan the components" }
    $p = New-Object Diagnostics.Process
    $p.StartInfo = New-Object Diagnostics.ProcessStartInfo $exe, (($a | ForEach-Object { if ("$_" -match '[\s"]') { '"' + ("$_" -replace '"', '\"') + '"' } else { "$_" } }) -join ' ')
    $p.StartInfo.UseShellExecute = $false; $p.StartInfo.RedirectStandardOutput = $true; $p.StartInfo.CreateNoWindow = $true
    [void]$p.Start(); $out = $p.StandardOutput.ReadToEnd(); $p.WaitForExit()
    $plan = $null; try { $plan = $out | ConvertFrom-Json } catch { }
    if ($p.ExitCode -ne 0 -or -not $plan -or $null -eq $plan.want) { Fail "PushMpcUpdater.exe --components plan gave no plan (exit $($p.ExitCode)): $out" }
    if ($Save) { $ComponentPlans.Clear() }   # the state changed: every plan read before it is stale
    $ComponentPlans[$key] = $plan
    return $plan
}
# The user's Setup choices as the engine's by:user records (id=removed|wanted): -Xess Yes / No, -FidelityFx Sdk240 / Package, and
# -ExperimentalExtras No = every community row of the catalogue removed; Auto = no record (an earlier choice stays).
function Get-UserChoices {
    $c = @(@(@{ Yes = 'xess=wanted'; No = 'xess=removed' }["$Xess"], @{ Sdk240 = 'fsr-sdk=wanted'; Package = 'fsr-sdk=removed' }["$FidelityFx"]) | Where-Object { $_ })
    if ($ExperimentalExtras -eq 'No') { $p = Get-ComponentPlan ''; $c += @(@($p.want) + @($p.skipped) | Where-Object community | ForEach-Object { "$($_.id)=removed" }) }
    $c -join ','
}
function Test-ComponentPicked([string]$id) { [bool]@((Get-ComponentPlan).want | Where-Object id -eq $id).Count }
# the parts of the rows wanted on their own (not pulled by a row that requires them), by the last name of their member map (source
# "pin:<pin>#<key>.<part>"; helixsr-* -> Fg, Fsr4Lite, Fsr4Full), in catalogue order
function Get-WantedParts([string]$like) { @((Get-ComponentPlan).want | Where-Object { $_.id -like $like -and -not $_.requiredBy } | ForEach-Object { ($_.source -split '\.')[-1] }) }
# the member maps of every wanted row (pulled ones too: helixsr-common), each the source's path walked in the runtime pins, in catalogue order
function Get-WantedMaps([string]$like) {
    @((Get-ComponentPlan).want | Where-Object id -like $like | ForEach-Object { $m = $pinsJson; foreach ($k in ($_.source -split '#')[1] -split '\.') { $m = $m.$k }; $m })
}
function Add-XessSdk([string]$dest) {
    if (-not (Test-ComponentPicked 'xess')) { return }
    $fetch = Join-Path $PSScriptRoot 'xess-fetch.ps1'
    if (-not (Test-Path $fetch)) { Warn 'xess-fetch.ps1 is not next to the installer: Intel XeSS is left out'; return }
    if ($DryRun) { Dry "would add Intel's XeSS SDK 3.0.2 DLLs to runtime_local\intel\experimental (xess-fetch.ps1, about 100 MB)"; return }
    Step 'Intel XeSS (super resolution and frame generation; on Intel and on GPUs without a better method), from Intel''s repository, pinned'
    $cache = if ($PackageCache) { Join-Path $PackageCache 'xess-v3.0.2' } else { Join-Path $InstallDir 'download\xess-v3.0.2' }
    & $fetch -Dest (Join-Path $dest 'runtime_local\intel\experimental') -Cache $cache -Licenses (Join-Path $dest 'licenses\intel-xess')
    if ($LASTEXITCODE -ne 0) { Warn "Intel XeSS not installed (xess-fetch.ps1 exit $LASTEXITCODE): XeSS SR and XeSS frame generation stay off" }
    else { $script:RuntimeSource = "$(if ($script:RuntimeSource) { $script:RuntimeSource } else { $Runtime.Asset }) + Intel XeSS SDK 3.0.2" }
}
# G11: RTX Video Super Resolution on AMD RX 7000 / 9000 through ZLUDA (pushcore's unlock ZludaVsr): NVIDIA's nvngx_vsr.dll
# from NVIDIA's own wheel (pinned, as for NVIDIA cards) into runtime\zluda-vsr; ZLUDA itself is the RX 7000 NR worker's
# (runtime\amd-nr-rdna3\zluda). pushcore self-tests the route before it uses it (FSR until then). Off switch: Unlocks
# ZludaVsr = 0 / PUSHMPC_DISABLE_ZLUDAVSR=1 (then nothing is fetched).
function Add-ZludaVsrFile([string]$dest) {
    if (-not (Test-ComponentPicked 'zluda-vsr')) { return }
    $fam = Get-GpuFamily (Get-GpuInfo)
    $fetch = Join-Path $PSScriptRoot 'nvidia-vfx-fetch.ps1'
    if (-not (Test-Path $fetch)) { Warn 'nvidia-vfx-fetch.ps1 is not next to the installer: RTX VSR on AMD is not installed (FSR upscaling)'; return }
    if ($DryRun) { Dry "would fetch nvngx_vsr.dll from NVIDIA's wheel into runtime\zluda-vsr (RTX VSR on $fam through ZLUDA)"; return }
    Step "RTX Video Super Resolution on $fam (through ZLUDA): nvngx_vsr.dll from NVIDIA's PyPI wheel (pinned SHA-256)"
    $cache = if ($PackageCache) { $PackageCache } else { Join-Path $InstallDir 'download' }
    & $fetch -Dest (Join-Path $dest 'runtime\zluda-vsr') -Cache $cache -Only 'nvngx_vsr.dll' -AcceptNvidiaLicense
    if ($LASTEXITCODE -ne 0) { Warn "RTX VSR on AMD not installed (nvidia-vfx-fetch.ps1 exit $LASTEXITCODE): FSR upscaling stays" }
    else { $script:RuntimeSource = "$(if ($script:RuntimeSource) { $script:RuntimeSource } else { $Runtime.Asset }) + nvngx_vsr (ZLUDA VSR)" }
}
# DLSS frame generation through the community port sdli1995/dlssg_for_sm86 on RTX 20 and GTX 16 (TU116 / TU117; unlock
# TuringDlssg) and on RTX 30 (unlock AmpereDlssg: next to DlssgTransfusion, pushcore picks one per open from what it
# measured; also FG Lite): the port's own files from its GitHub release (Save-PinnedMembers), into
# runtime\experimental\community\dlssg-sm75 (pins, version, folder: scripts\dlssg-port-pin.json), where pushcore looks for it; it runs on
# the runtime package's dlssg-lite DLSS-G runtime. pushcore's first DLSS-G open on the port is the
# self-test; a failure falls back to the next method. Off: -ExperimentalExtras No, PUSHMPC_DISABLE_TURINGDLSSG=1 /
# PUSHMPC_DISABLE_AMPEREDLSSG=1, or HKCU\Software\PushMPC\Unlocks TuringDlssg / AmpereDlssg = 0.
# The port's unlock on this GPU: the plan's dlssg-port row (its chip's row, GTX 16 Turing: TU116 / TU117, else its family's: schema/gpu.json
# dlssgPort, as the core's DlssgPortUnlock); '' when not fetched here.
function Add-DlssgPort([string]$dest) {
    $unlock = "$(((Get-ComponentPlan).want | Where-Object id -eq 'dlssg-port').unlock)"
    if (-not $unlock) { return }
    $pinFile = Join-Path $PSScriptRoot 'dlssg-port-pin.json'
    if (-not (Test-Path $pinFile)) { Warn 'dlssg-port-pin.json is not next to the installer: no DLSS-G on this card'; return }
    $pin = Read-Json $pinFile
    $port = "community port $($pin.repo) $($pin.version)"
    $exp = Join-Path $dest 'runtime\experimental'
    $target = Join-Path $exp ($pin.folder -replace '/', '\')
    if ($DryRun) { Dry "would add the $port (pinned) in $target"; return }
    # the port runs on the runtime package's dlssg-lite DLSS-G runtime (checked against the pin table above; pushcore checks the same row)
    $rt = Join-Path $exp ($pin.runtime.path -replace '/', '\')
    if (-not (Test-Path -LiteralPath $rt)) { Warn "The $port is not installed: it needs the DLSS-G runtime $($pin.runtime.version) in $rt, which this runtime package lacks"; return }
    Step "DLSS frame generation for RTX 20 / GTX 16 / RTX 30 ($port), from its GitHub release, pinned"
    $cache = Join-Path $(if ($PackageCache) { $PackageCache } else { Join-Path $InstallDir 'download' }) "dlssg-port-$($pin.version)"
    $err = Save-PinnedMembers (Get-PinnedRow $pin.zip @($pin.zip.files)) $target $cache   # the port's own files (zip.files)
    if ($err) { Warn "Community DLSS-G port not installed ($err): the other frame generation methods stay" }
    else {
        Info 'The community DLSS-G port turns on after a self-test on your card (during the first videos with DLSS-G)'
        $script:RuntimeSource = "$(if ($script:RuntimeSource) { $script:RuntimeSource } else { $Runtime.Asset }) + community DLSS-G port $($pin.version)"
    }
}
# HelixSR 3.4.1 (community, HelixSR Freeware License: free use; PushMPC does not redistribute it, Setup fetches the official
# release on this PC, its pinned files only: runtime-pins.json HelixSR) into runtime_local\community\helixsr:
#   its frame generation (2x-6x) on GPUs without DLSS-G / VFG (GTX, Radeon, Intel; unlock HelixFg);
#   HLX FSR 4 (AMD's FSR 4 network as compute shaders) as the FSR upscaler where schema/gpu.json says (RX 5000 and older Radeons
#   Full, GTX Lite; unlock HlxFsr4).
# pushcore runs each only after its self-test on the card; a failure falls back (FSR FG / PushFlow; AMD's FSR 3.1).
# Off: -ExperimentalExtras No, PUSHMPC_DISABLE_HELIXFG=1 / PUSHMPC_DISABLE_HLXFSR4=1, or HKCU\Software\PushMPC\Unlocks HelixFg / HlxFsr4 = 0.
# RIFE (Veyra's DirectML RIFE, SDR, 2X / 3X): the engine looks for DirectML.dll + onnxruntime.dll and the models only in
# <userData>\components\rife and <appRoot>\runtime\rife (RifeDmlBackend.cpp); no Veyra package ships them (Veyra's own UI downloads
# them, RifeDownload.cpp). PushMPC fills runtime\rife: the runtime's own ONNX Runtime 1.24.4 + DirectML 1.15.4 trio (AMD package:
# runtime\amd-vfg; NVIDIA package: runtime\vfg-dml; both checked against their pins on extraction), and the two models Veyra uses
# from vs-mlrt's external-models release (archive and model SHA-256 = RifeDownload.cpp's pins): 2X rife_v4.26, 3X rife_v4.22_lite.
$RifeDlls = @('DirectML.dll', 'onnxruntime.dll', 'onnxruntime_providers_shared.dll')
# The trio's sources in order: Veyra's ONNX Runtime 1.24.4 + DirectML 1.15.4 (pins: runtime-pins.json = Veyra's
# RifeDownload.cpp manifest). The runtime always ships Veyra's pinned files (the updater keeps it matched to the core), so
# there is no other source. The first source whose pinned files all match is used; the files it copies are those.
$RifeDllSources = @(@{ Dir = 'runtime\amd-vfg'; Vendor = 'AMD' }, @{ Dir = 'runtime\vfg-dml'; Vendor = 'NVIDIA' })
function Get-RifeDllSource([string]$dest) {
    foreach ($r in $RifeDllSources) {
        $pins = @{}; foreach ($n in $RifeDlls) { $p = $RuntimePins[$r.Vendor]["$($r.Dir)\$n"]; if ($p) { $pins[$n] = $p } }
        if ($pins.Count -ge 2 -and -not @($pins.Keys | Where-Object { -not (Test-PinnedFile (Join-Path (Join-Path $dest $r.Dir) $_) $pins[$_]) }).Count) { return @{ Dir = $r.Dir; Files = @($pins.Keys) } }
    }
    return $null
}
function Add-RifeRuntime([string]$dest) {
    $target = Join-Path $dest 'runtime\rife'
    if ($DryRun) { Dry "would fill runtime\rife: ONNX Runtime + DirectML from the runtime's own pair, $(@($RifeModels | ForEach-Object { $_.File }) -join ' + ') from vs-mlrt's release (pinned)"; return }
    $src = Get-RifeDllSource $dest
    if (-not $src) { Warn 'RIFE: the runtime has no pinned ONNX Runtime + DirectML pair; RIFE stays unavailable'; return }
    foreach ($n in $src.Files) { Copy-Existing (Join-Path (Join-Path $dest $src.Dir) $n) (Join-Path $target $n) }
    $cache = if ($PackageCache) { Join-Path $PackageCache 'rife-models' } else { Join-Path $InstallDir 'download\rife-models' }
    $prev = Join-Path $InstallDir 'runtime\runtime\rife'
    $ok = 0
    try { foreach ($m in $RifeModels) {
        $out = Join-Path $target $m.File
        $old = Join-Path $prev $m.File
        if ((Test-Path $old) -and (Test-PinnedFile $old $m.Pin)) { Copy-Item $old $out -Force; $ok++; continue }   # repair / update: the installed copy
        $arc = Join-Path $cache $m.Asset
        if (-not (Test-PinnedFile $arc $m.Sha256)) { Step "Downloading the RIFE model $($m.Asset) (vs-mlrt's release, pinned)" }
        $err = Save-PinnedUrl $m.Url $m.Sha256 $arc
        if ($err) { Warn "RIFE model: $err"; continue }
        if (Expand-RifeModel $m $arc $out) { $ok++ } else { Warn "$($m.Asset): $($m.File) could not be unpacked or does not match its pin" }
    } } finally { Remove-SevenZr }
    if ($ok -eq $RifeModels.Count) { Info "RIFE: runtime\rife ready (ONNX Runtime + DirectML from $($src.Dir); RIFE 4.26 for 2X, 4.22 lite for 3X)" }
    else { Warn "RIFE: $ok of $($RifeModels.Count) models in place; RIFE stays unavailable for the missing multiplier until the runtime is built again (its next update)" }
}
function Add-HelixSr([string]$dest) {
    $parts = @(Get-WantedParts 'helixsr-*')   # the plan's helixsr rows: Fg, Fsr4Lite / Fsr4Full (schema/gpu.json hlxFg, hlxFsr4)
    if (-not $parts.Count) { return }
    $h = $pinsJson.HelixSR
    $target = Join-Path $dest 'runtime_local\community\helixsr'
    $loader = Join-Path $dest 'runtime_local\amd\fidelityfx\amd_fidelityfx_loader_dx12.dll'   # goes next to each HLX FSR 4 DLL
    if ($DryRun) { Dry "would add HelixSR $($h.version) ($($parts -join ', '); pinned) in $target"; return }
    if (@($parts -match '^Fsr4').Count -and -not (Test-Path -LiteralPath $loader)) { Warn "HelixSR not installed (HLX FSR 4 needs AMD's FidelityFX loader, $loader): the other methods stay"; return }
    Step "HelixSR $($h.version) ($($parts -join ', ')), community work, from its GitHub release, pinned"
    $err = Save-PinnedMembers (Get-PinnedRow $h @(Get-WantedMaps 'helixsr-*')) $target (Join-Path $(if ($PackageCache) { $PackageCache } else { Join-Path $InstallDir 'download' }) "helixsr-$($h.version)")
    foreach ($d in @('fsr4-full', 'fsr4' | Where-Object { -not $err -and (Test-Path -LiteralPath (Join-Path $target $_)) })) {   # the loader follows the runtime's copy
        $to = Join-Path $target "$d\amd_fidelityfx_loader_dx12.dll"
        if (-not (Test-PinnedFile $to (Get-Sha256 $loader))) { try { Copy-Item -LiteralPath $loader $to -Force -ErrorAction Stop } catch { $err = "AMD's loader could not be placed in $d" } }
    }
    if ($err) { Warn "HelixSR not installed ($err): the other methods stay" }
    else {
        Info 'HelixSR turns on after a self-test on your card (during the first videos that use it)'
        $script:RuntimeSource = "$(if ($script:RuntimeSource) { $script:RuntimeSource } else { $Runtime.Asset }) + HelixSR $($h.version)"
    }
}
function Get-RuntimeDlls([string]$dir) {
    if (-not (Test-Path -LiteralPath $dir)) { return @() }
    $root = (Resolve-Path -LiteralPath $dir).Path.TrimEnd('\')
    @(Get-ChildItem -LiteralPath $root -Recurse -File -Filter *.dll | ForEach-Object { $_.FullName.Substring($root.Length + 1) })
}
# The runtime manifest's two lists for the updater's drop rule (|-separated relative paths):
#  optional = the DLLs the add-ons brought (present now, not in the package's set $Base): an add-on whose download fails or
#             that this PC skips may be missing from a later runtime, so the updater never counts such a DLL as dropped;
#  vendor-only = the package's DLLs that are not in every vendor's file list ($Common): the updater exempts them only when
#             the new runtime names another GPU vendor (a vendor change swaps them on purpose); same vendor -> still guarded;
#  removed  = DLLs of the previous release's runtime manifest ($Prev, a Read-Manifest result) that the new runtime does not
#             have and that neither marks optional (nor vendor-only when $Prev is another vendor's), plus this release's
#             deliberate drops ($Dropped = $RuntimeRemovedDlls) that are absent now: dropped on purpose (a required file that is
#             missing fails the packaging).
# The DLLs every vendor's runtime has (FFmpeg, FidelityFX).
function Get-CommonRuntimeDlls([hashtable]$ByVendor) {
    $common = $null
    foreach ($list in $ByVendor.Values) {
        $d = @($list | Where-Object { $_ -like '*.dll' })
        $common = if ($null -eq $common) { $d } else { @($common | Where-Object { $d -contains $_ }) }
    }
    @($common)
}
function Get-RuntimeManifestLists([string[]]$Now, [string[]]$Base, $Prev, [string[]]$Common, [string]$Vendor, [string[]]$Dropped) {
    $optional = @($Now | Where-Object { $Base -notcontains $_ } | Sort-Object)
    $vendorOnly = @($Now | Where-Object { $Base -contains $_ -and $Common -notcontains $_ } | Sort-Object)
    $removed = @()
    if ($Prev) {
        $prevOpt = @(if ($Prev.kv['optional']) { $Prev.kv['optional'].Split('|') })
        $prevVendor = if ($Prev.kv['vendor']) { $Prev.kv['vendor'] } else { 'NVIDIA' }
        $otherVendor = $Vendor -and $prevVendor -ne $Vendor
        foreach ($f in $Prev.files) {
            $r = $f.Rel
            if ($r -notlike '*.dll' -or $Now -contains $r -or $prevOpt -contains $r -or $optional -contains $r) { continue }
            if ($otherVendor -and $Common -notcontains $r) { continue }   # the other vendor's own DLLs: the updater's vendor rule
            $removed += $r
        }
    }
    foreach ($r in @($Dropped)) { if ($r -and $Now -notcontains $r -and $removed -notcontains $r) { $removed += $r } }
    [pscustomobject]@{ Optional = ($optional -join '|'); VendorOnly = ($vendorOnly -join '|'); Removed = (@($removed | Sort-Object) -join '|') }
}
function Write-RuntimeManifest([string]$dest, $pkg, [string]$extraNote, [string]$pushflow, [string[]]$baseDlls, [string]$unfetched) {
    $src = if ($script:RuntimeSource) { $script:RuntimeSource } else { $pkg.Asset }
    $pfNote = if ($pushflow) { $pushflow } else { 'not installed' }
    $prev = $null
    if ($PreviousRuntimeManifest) {
        $pd = if (Test-Path -LiteralPath $PreviousRuntimeManifest -PathType Leaf) { Split-Path -Parent $PreviousRuntimeManifest } else { $PreviousRuntimeManifest }
        $prev = Read-Manifest $pd
        if (-not $prev) { Fail "-PreviousRuntimeManifest: no manifest.txt in $pd" }
    }
    $lists = Get-RuntimeManifestLists -Now @(Get-RuntimeDlls $dest) -Base $baseDlls -Prev $prev -Common (Get-CommonRuntimeDlls $RuntimeFilesByVendor) -Vendor $pkg.Vendor -Dropped $RuntimeRemovedDlls
    Write-Manifest $dest @{ component = 'runtime'; version = $pkg.Version; vendor = $pkg.Vendor; subset = $Runtime.Subset; package = $pkg.Asset; 'package-url' = $pkg.Url
                            'package-sha256' = $pkg.Sha256; extras = $extraNote; source = $src; pushflow = $pfNote; overlay = (Get-OverlayPins $dest)
                            optional = $lists.Optional; 'vendor-only' = $lists.VendorOnly; removed = $lists.Removed
                            'data-only' = ($pinsJson.loadCheck.dataOnly -join '|').Replace('/', '\'); 'driver-dlls' = ($pinsJson.loadCheck.driverDlls -join '|'); unfetched = $unfetched   # the updater's load check
                            licence = 'LICENSE, THIRD_PARTY_NOTICES.md and licenses\ in this folder (NVIDIA components: licenses\nvidia-*; PushFlow: runtime\experimental\pushflow\licenses)' }
}
# The add-ons a runtime carries beside the package's files, one row each: Want = Setup fetches it on this PC (off switches included),
# Needs = what the runtime must already hold for its step to succeed (without it the add-on is not missing: no fetch that cannot
# succeed), Has = the files that show it is there, Add = its step; paths relative to the runtime. The one list read by
# Test-RuntimeCurrent, Prepare-Runtime's small fetch and the plan's fetches line. AMD's FSR SDK 2.4.0 is no row: it replaces package files.
function Get-RuntimeAddons {
    $w = @((Get-ComponentPlan).want); $ids = @($w | ForEach-Object id); $pin = Join-Path $PSScriptRoot 'dlssg-port-pin.json'
    $u = "$(($w | Where-Object id -eq 'dlssg-port').unlock)"; $hx = @(Get-WantedParts 'helixsr-*')
    $p = if ($u -and (Test-Path $pin)) { Read-Json $pin }; $pd = if ($p) { 'runtime\experimental\' + ($p.folder -replace '/', '\') }
    @([pscustomobject]@{ Name = 'XeSS'; Want = $ids -contains 'xess'; Needs = @(); Has = @('runtime_local\intel\experimental\libxess.dll'); Add = 'Add-XessSdk' }
      [pscustomobject]@{ Name = 'ZLUDA VSR'; Want = $ids -contains 'zluda-vsr'; Needs = @(); Has = @('runtime\zluda-vsr\nvngx_vsr.dll'); Add = 'Add-ZludaVsrFile' }
      [pscustomobject]@{ Name = "DLSS-G port ($u)"; Want = [bool]$p; Needs = @(if ($p) { 'runtime\experimental\' + ($p.runtime.path -replace '/', '\') })
                         Has = @(if ($p) { $p.zip.files.PSObject.Properties.Name | ForEach-Object { "$pd\$($_ -replace '/', '\')" } }); Add = 'Add-DlssgPort' }
      [pscustomobject]@{ Name = "HelixSR $($hx -join ' ')"; Want = [bool]$hx.Count; Needs = @(if ($hx -match '^Fsr4') { 'runtime_local\amd\fidelityfx\amd_fidelityfx_loader_dx12.dll' })
                         Has = @(Get-WantedMaps 'helixsr-*' | ForEach-Object { $_.PSObject.Properties.Name } | ForEach-Object { "runtime_local\community\helixsr\$($_ -replace '/', '\')" }); Add = 'Add-HelixSr' })
}
function Get-MissingAddons([string]$dir) {
    $absent = { param($rel) @($rel | Where-Object { -not (Test-Path -LiteralPath (Join-Path $dir $_)) }).Count }
    @(Get-RuntimeAddons | Where-Object { $_.Want -and -not (& $absent $_.Needs) -and (& $absent $_.Has) })
}
# Is the runtime in $dir this release's package with this installer's file list, the pins file's upstream overlays (manifest
# overlay=) and the add-ons wanted here? -Package: the package part only (the overlays and add-ons are then a small fetch, Prepare-Runtime).
function Test-RuntimeCurrent([string]$dir, $pkg = $Runtime, [switch]$Package) {
    $m = Read-Manifest $dir
    if (-not $m) { return $false }
    if ($m.kv['version'] -ne $pkg.Version -or $m.kv['package-sha256'] -ne $pkg.Sha256 -or $m.kv['subset'] -ne $Runtime.Subset) { return $false }
    if (-not $Package -and ("$($m.kv['overlay'])" -ne (Get-OverlayPins) -or @(Get-MissingAddons $dir).Count)) { return $false }
    return -not (Test-ComponentFiles $dir)
}
# the installed runtime's vendor= (NVIDIA or AMD), '' when there is none
function Get-InstalledRuntimeVendor {
    $m = Read-Manifest (Join-Path $InstallDir 'runtime')
    if ($m -and $m.kv['vendor'] -in @('NVIDIA', 'AMD')) { return $m.kv['vendor'] }
    return ''
}
# Before a runtime swap (update, the updater's prepare-runtime): a choices record without a vendor gets the installed runtime's
# vendor written into state.json, so a later Repair on the new runtime knows the choices were made for the other card.
function Set-ChoicesVendor {
    if ($DryRun -or -not (Test-Path (Join-Path $InstallDir $PmInstallRoot.kStateJson))) { return }
    try {   # never stops an update: without the stamp a later Repair only keeps the earlier choices
        $state = Read-State
        $c = Get-StateValue $state 'choices'
        if (-not $c -or $c.PSObject.Properties['vendor']) { return }
        $v = Get-InstalledRuntimeVendor
        if (-not $v) { return }
        $c | Add-Member -NotePropertyName vendor -NotePropertyValue $v -Force
        Write-State $state
        Info "earlier choices: recorded as made for the $v runtime"
    } catch { Info "earlier choices: the vendor could not be recorded ($($_.Exception.Message))" }
}
# A repair or update (quiet ones too) keeps what the first install chose and downloads only what it had: an optional
# download the caller left at Auto follows the recorded choice (state "choices", written by every install).
function Use-EarlierChoices($state) {
    $c = Get-StateValue $state 'choices'
    if (-not $c) { return }
    # choices made for the other vendor's card (FSR SDK offer, PushFlow runtime) are made again for this card, as on a fresh install
    # a record saved before choices had a vendor counts as made for the installed runtime's vendor (Set-ChoicesVendor stamps it
    # before an update swaps the runtime, so an updater-first swap followed by a Repair still makes them again)
    $was = if ($c.PSObject.Properties['vendor']) { "$($c.vendor)" } else { Get-InstalledRuntimeVendor }
    $again = [bool]($GpuVendorChange -or ($was -and $was -ne $GpuVendor))
    if ($again) { Info "graphics card changed: the FSR SDK and PushFlow runtime choices are made again for this PC's graphics card ($GpuVendor runtime package)" }
    # PushFlow's runtime: kept (and fetched again after a failed download) when the first install chose it for this card
    if (-not $again -and $Pmml -eq 'Auto' -and $c.pmml -ne 'Yes' -and -not (Get-StateValue $state 'pmmlInstalled')) { $script:Pmml = 'No'; Info 'PushFlow runtime: this install did not have it, so a repair or update does not download it (-Pmml Yes adds it)' }
    # an earlier record's FSR SDK No (made on an AMD card: other cards always recorded Package) becomes the engine's fsr-sdk removed/by:user
    # record at this install's save (Get-UserChoices); the choices record no longer holds it
    if ($was -eq 'AMD' -and -not $again -and $FidelityFx -eq 'Auto' -and $c.PSObject.Properties['fsr'] -and $c.fsr -eq 'Package') { $script:FidelityFx = 'Package' }
    if ($PlexSwap -eq 'Auto' -and $c.plex -eq 'No') { $script:PlexSwap = 'No' }
    if ($MpvBuild -eq 'Auto' -and $c.PSObject.Properties['mpvbuild'] -and $c.mpvbuild -eq 'No') { $script:MpvBuild = 'No' }
    if ($LibmpvSwap -eq 'Auto' -and $c.PSObject.Properties['libmpv'] -and $c.libmpv -eq 'No') { $script:LibmpvSwap = 'No' }
}
# the choices that have no catalogue row yet (PushFlow runtime, Plex, PushMPC's mpv, libmpv: CM5 / CM8); the catalogue rows' choices are
# the engine's by:user records (Get-ComponentPlan -Save)
function Save-Choices($state) {
    $gi = Get-GpuInfo
    $pm = if ($Pmml -ne 'No' -and @(Get-PmmlEps (Get-GpuFamily $gi) $gi).Count) { 'Yes' } else { 'No' }
    Set-StateValue $state 'choices' ([pscustomobject][ordered]@{ vendor = $GpuVendor; pmml = $pm; plex = $(if ($PlexSwap -eq 'No') { 'No' } else { 'Yes' })
        mpvbuild = $(if ($MpvBuild -eq 'No') { 'No' } else { 'Yes' }); libmpv = $(if ($LibmpvSwap -eq 'No') { 'No' } else { 'Yes' }) })
}
function Get-StagedRuntime($pkg) { Join-Path $InstallDir "staging\runtime-$($pkg.Version)" }
# The runtime for install/update: the first that is current, as it is: the installed one (nothing to do), the one an earlier run prepared
# (an update that waits for Microsoft's files), this setup's copy; else into staging\runtime-<version>: a runtime of this package already here (installed, then this setup's) with the upstream
# overlays it lacks laid over a copy (the add-ons wanted and missing added there, Get-MissingAddons), Microsoft's Visual C++ files it lacks added (a failed fetch: one warning, that runtime as it is), else an existing PushFPS / Veyra
# install's files or the package (cache, own download folder, or Veyra's release), completed by Complete-Runtime.
function Prepare-Runtime($pkg = $Runtime) {
    $dest = Get-StagedRuntime $pkg; $ours = @((Join-Path $InstallDir 'runtime'), (Join-Path $StageDir 'runtime'))   # (not $here: the script's folder, read by what this calls)
    foreach ($base in @($ours[0], $dest, $ours[1])) {
        if (Test-RuntimeCurrent $base $pkg) { Complete-RuntimeVc $base; Info "Runtime: $base"; return $base }   # in place, so nothing is fetched or copied again
    }
    foreach ($base in $ours) {
        if (-not (Test-RuntimeCurrent $base $pkg -Package)) { continue }
        Step "Runtime: $base with the upstream overlays"
        $missing = @(Get-MissingAddons $base)
        if ((Add-UpstreamOverlay $base -FetchOnly) -or $DryRun) { if ($DryRun) { foreach ($a in $missing) { & $a.Add $base }; return $null }; Complete-RuntimeVc $base; return $base }   # first into the cache: a failed fetch (warned) copies nothing, the package's copy stays
        if (Test-Path $dest) { Remove-Item $dest -Recurse -Force }
        $root = (Resolve-Path $base).Path.TrimEnd('\')
        foreach ($f in (Get-ChildItem $root -Recurse -File | Where-Object { $_.FullName -ne "$root\manifest.txt" })) { Copy-Existing $f.FullName (Join-Path $dest $f.FullName.Substring($root.Length + 1)) }
        [void](Add-UpstreamOverlay $dest)   # from the cache
        $had = @(Get-RuntimeDlls $dest); foreach ($a in $missing) { & $a.Add $dest }   # an add-on DLL: optional= (the updater's drop rule)
        $kv = (Read-Manifest $base).kv; $kv['overlay'] = Get-OverlayPins $dest
        $kv['optional'] = @(@("$($kv['optional'])" -split '\|') + @(Get-RuntimeDlls $dest | Where-Object { $had -notcontains $_ }) | Where-Object { $_ } | Sort-Object -Unique) -join '|'
        Write-Manifest $dest $kv   # a new file: manifest.txt is never a link into $base
        Complete-RuntimeVc $dest
        return $dest
    }
    if (-not $DryRun) { if (Test-Path $dest) { Remove-Item $dest -Recurse -Force }; New-Item -ItemType Directory -Force $dest | Out-Null }
    # an existing PushFPS / Veyra install with the pinned files first (no download), else the package
    if (Get-ExistingRuntime $dest $pkg) {
        if ($DryRun) { Add-PushFlow $dest | Out-Null; return $null }
        Complete-Runtime $dest $pkg 'none (from an existing install)'
        return $dest
    }
    $zip = Get-RuntimePackage $pkg
    if (-not $zip) { Add-PushFlow $dest | Out-Null; return $null }   # dry run without the package
    if ($DryRun) { Dry "would extract the runtime subset ($($RuntimeFiles.Count) files + licence texts) into $dest"; return $null }
    if (Test-Path $dest) { Remove-Item $dest -Recurse -Force }
    New-Item -ItemType Directory -Force $dest | Out-Null
    Build-RuntimeComponent $zip $dest $pkg
    return $dest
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
    # the anime upscalers: the pinned fetch and the graphs (no weights: Setup fetches those)
    foreach ($x in 'anime-models-fetch.ps1', 'anime-models-pin.json', 'content-model-pin.json') { if (Test-Path (Join-Path $here $x)) { Copy-Item (Join-Path $here $x) $f } }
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
# The optional Kodi component: the PushMPC Kodi add-on (inputstream.pushmpc for Kodi 21 and 22) and its installer
function Stage-Kodi([string]$version) {
    $v = Join-Path $StageDir 'kodi'
    if (Test-Path $v) { Remove-Item $v -Recurse -Force }
    $inst = Join-Path $repo 'routes\kodi\install\install.ps1'
    if (-not $KodiPackage -or -not (Test-Path -LiteralPath $KodiPackage) -or -not (Test-Path -LiteralPath $inst)) { Info 'kodi not staged (no -KodiPackage): Kodi plays through mpv as its external player'; return }
    New-Item -ItemType Directory -Force $v | Out-Null
    Copy-Item -Path (Join-Path $KodiPackage '*') -Destination $v -Recurse -Force
    Copy-Item -LiteralPath $inst, (Join-Path $here 'pm_names.ps1'), (Join-Path $here 'pm_players.ps1') $v -Force   # the installer and the names table it reads, from one tree
    Write-Manifest $v @{ component = 'kodi'; version = $version; 'kodi-api' = '21|22' }
}
# The optional Plex component: the proxy avfilter-8.dll that adds PushMPC's filter to Plex's own libmpv (FFmpeg 5.x
# builds per libavfilter release, the engine module) and its installer pushmpc-plex-native.ps1
function Stage-PlexNative([string]$version) {
    $v = Join-Path $StageDir 'plexnative'
    if (Test-Path $v) { Remove-Item $v -Recurse -Force }
    $inst = Join-Path $repo 'routes\mpv\install\pushmpc-plex-native.ps1'
    $ok = $PlexNative -and (Test-Path -LiteralPath $inst) -and (Test-Path -LiteralPath (Join-Path $PlexNative 'avfilter-8.dll')) -and
          (Test-Path -LiteralPath (Join-Path $PlexNative 'pushmpc_engine.dll')) -and @(Get-ChildItem -LiteralPath $PlexNative -Filter 'pushmpc-avfilter-8.*.dll' -ErrorAction SilentlyContinue).Count
    if (-not $ok) { Info 'plexnative not staged (no complete -PlexNative): Plex gets the libmpv swap'; return }
    New-Item -ItemType Directory -Force $v | Out-Null
    foreach ($f in @(Get-ChildItem -LiteralPath $PlexNative -File | Where-Object { $_.Name -in 'avfilter-8.dll', 'pushmpc_engine.dll', 'SOURCES.txt' -or $_.Name -like 'pushmpc-avfilter-8.*.dll' -or $_.Name -like 'pushmpc-selftest-*' })) { Copy-Item -LiteralPath $f.FullName $v -Force }
    Copy-Item -LiteralPath $inst $v -Force
    Write-Manifest $v @{ component = 'plexnative'; version = $version }
}
# The optional VLC component: the VLC 3 module (-VlcPlugin <libpushmpc_plugin.dll>, built by vlc-plugin.yml) and its
# installer pushmpc-vlc.ps1. Skipped when no plugin build is given.
function Stage-Vlc([string]$version) {
    $v = Join-Path $StageDir 'vlc'
    if (Test-Path $v) { Remove-Item $v -Recurse -Force }
    $inst = Join-Path $repo 'routes\vlc\install\pushmpc-vlc.ps1'
    if (-not $VlcPlugin -or -not (Test-Path -LiteralPath $VlcPlugin) -or -not (Test-Path -LiteralPath $inst)) { Info 'vlc not staged (no -VlcPlugin build): VLC is covered by capture mode'; return }
    New-Item -ItemType Directory -Force $v | Out-Null
    Copy-Item -LiteralPath $VlcPlugin (Join-Path $v 'libpushmpc_plugin.dll')
    Copy-Item -LiteralPath $inst $v
    $sign = @((Join-Path $v 'libpushmpc_plugin.dll'))
    # pushcore for VLC (VFG, DLSS-G, PushFlow, FSR FG, zero copy) and PushMPC's Direct3D 11 output (driver SR, else NIS)
    $d3 = if ($VlcD3d11) { $VlcD3d11 } else { Join-Path (Split-Path -Parent $VlcPlugin) 'libpushmpc_d3d11_plugin.dll' }
    $cd = if ($VlcBridge) { Join-Path (Split-Path -Parent $VlcBridge) 'pushmpc_content.dll' } else { '' }   # ContentDetect + the image model (vlc-plugin.yml's bridge-win64)
    foreach ($x in @(@($VlcBridge, 'pm_pushcore.dll', 'VLC gets the portable engine only'), @($d3, 'libpushmpc_d3d11_plugin.dll', 'VLC keeps its own output'), @($cd, 'pushmpc_content.dll', 'VLC measures no content'))) {
        if ($x[0] -and (Test-Path -LiteralPath $x[0])) { Copy-Item -LiteralPath $x[0] (Join-Path $v $x[1]); $sign += (Join-Path $v $x[1]) }
        else { Warn "vlc: no $($x[1]) staged ($($x[2]))" }
    }
    Invoke-CodeSign $sign
    Write-Manifest $v @{ component = 'vlc'; version = $version; 'vlc-api' = '3.0' }
}# The optional vsplugin component (the mpv route): pushmpc_vs.dll, pushmpc.vpy, mpv-integration.ps1 and the
# VapourSynth runtime pins. Skipped with a warning while pushmpc_vs.dll is not built (it needs the VapourSynth SDK headers).
function Stage-VsPlugin([string]$version) {
    $v = Join-Path $StageDir 'vsplugin'
    if (Test-Path $v) { Remove-Item $v -Recurse -Force }
    if ($NoMpv) { Info 'vsplugin not staged (-NoMpv)'; return }
    $dll = if ($VsPluginDll) { $VsPluginDll } else { Join-Path $repo 'routes\vapoursynth\bin\pushmpc_vs.dll' }
    $files = @($dll, (Join-Path $repo 'routes\vapoursynth\scripts\pushmpc.vpy'), (Join-Path $repo 'integrations\mpv\mpv-integration.ps1'), (Join-Path $repo 'integrations\mpv\pushmpc.lua'), (Join-Path $here 'vapoursynth-pin.json'), (Join-Path $here 'pm_names.ps1'), (Join-Path $here 'pm_players.ps1'))
    $missing = @($files | Where-Object { -not (Test-Path -LiteralPath $_ -PathType Leaf) })
    if ($missing.Count) {
        Warn "vsplugin (the mpv route) not staged: missing $($missing -join ', ') (pushmpc_vs.dll is built by routes\vapoursynth\build.cmd once the VapourSynth SDK headers are in routes\vapoursynth\third_party\vapoursynth)"
        return
    }
    New-Item -ItemType Directory -Force $v | Out-Null
    Copy-Item -LiteralPath $files -Destination $v
    if ((Split-Path $dll -Leaf) -ne 'pushmpc_vs.dll') { Rename-Item (Join-Path $v (Split-Path $dll -Leaf)) 'pushmpc_vs.dll' }
    # the ArtCNN upscaling shaders pushmpc.lua falls back to (generated from the pinned ONNX weights; Python 3, stdlib only)
    $py = @('py', 'python3', 'python') | ForEach-Object { Get-Command $_ -ErrorAction SilentlyContinue } | Where-Object { $_.Source -notmatch 'WindowsApps' } | Select-Object -First 1
    $gen = Join-Path $repo 'integrations\mpv\make-shaders.py'
    if ($py -and (Test-Path -LiteralPath $gen)) {
        $pyArgs = @(); if ($py.Name -like 'py*.exe' -and $py.Name -notlike 'python*') { $pyArgs = @('-3') }
        & $py.Source @pyArgs $gen (Join-Path $v 'shaders') | ForEach-Object { Info $_ }
        if ($LASTEXITCODE -ne 0) { Warn 'ArtCNN shaders not generated (make-shaders.py failed): the vsplugin component goes without them'; Remove-Item (Join-Path $v 'shaders') -Recurse -Force -ErrorAction SilentlyContinue }
    } else { Warn 'ArtCNN shaders not generated (no Python 3): the vsplugin component goes without them' }
    # the image model's helper for plain mpv (pushmpc-content.exe, integrations\mpv\content-helper), next to pushmpc.lua,
    # built with pushmpc_vs.dll (core-out\vsplugin-bin)
    $sign = @((Join-Path $v 'pushmpc_vs.dll'))
    $ch = Join-Path (Split-Path -Parent $dll) 'pushmpc-content.exe'
    if (Test-Path -LiteralPath $ch -PathType Leaf) { Copy-Item -LiteralPath $ch $v; $sign += (Join-Path $v 'pushmpc-content.exe') }
    else { Warn "vsplugin: no pushmpc-content.exe next to $(Split-Path -Leaf $dll): plain mpv measures animation with its fallback only" }
    Invoke-CodeSign $sign
    Write-Manifest $v @{ component = 'vsplugin'; version = $version; 'vapoursynth-api' = '4'; preview = 'yes' }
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
    $relVersion = if ($ReleaseVersion) { $ReleaseVersion.TrimStart('v') } else { $fv }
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
    foreach ($f in 'vlcRoute=vlc\pushmpc-vlc.ps1', 'plexNative=plexnative\pushmpc-plex-native.ps1', 'plexSwap=plex\plex.json', 'mpvBuild=mpv-native\mpv.exe', 'capture=capture\capture.json',
                   'pmmlInstalled=pmml\ort\manifest.txt', 'animeModels=pmml\graphs\anime-sr\manifest.txt') {
        $name, $file = $f.Split('='); $file = Join-Path $InstallDir $file
        if (-not (Get-StateValue $s $name) -and (Test-Path -LiteralPath $file)) { Set-StateValue $s $name (Split-Path $file) }
    }
    Set-StateValue $s 'fetched' ([string[]]@($PmmlRuntimeDirs + 'pmml\graphs\anime-sr', 'pmml\content-model' | Where-Object { Test-Path -LiteralPath (Join-Path $InstallDir "$_\manifest.txt") }))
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
# (PushCoreGpu.cpp familyOf), the filter's frame generation order (logic/auto/methods.h FgOrder), the unlocks (unlocks.h) and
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
function Get-GpuChip($g) { @($PmGpuChips | Where-Object { $_.Vendor -eq $g.Vendor -and $g.Device -ge $_.First -and $g.Device -le $_.Last })[0] }   # schema/gpu.json chips (the core's ChipOf)
function Test-Gtx16($g) { $g.Vendor -eq 0x10DE -and ((Get-GpuChip $g).Name -in 'TU116', 'TU117' -or "$($g.Name)" -match 'GTX ?16|MX[45]50') }
function Test-Nvofa($g, [string]$fam) {
    if ($g.Vendor -ne 0x10DE) { return $false }
    if ($fam -like 'RTX*') { return $true }
    $chip = (Get-GpuChip $g).Name
    if ($chip -eq 'TU117') { return $false }   # TU117 has no optical-flow unit
    return $chip -eq 'TU116' -or "$($g.Name)" -match 'GTX 1660|1650 SUPER'
}
# the pmml runtime (PushFlow on other ONNX Runtime EPs; optional): the order of pm::MlRuntimeFolder (pm_data_root.h) after
# the per-call -PmmlRuntime: a set -PmmlRuntime or PMML_RUNTIME is authoritative (that folder or none), HKCU MlRuntime,
# <InstallDir>\pmml. Usable = holds one of the marks: pushcore's ONNX Runtime (ort\core|directml) or the ml backends' graphs.
function Find-PmmlRuntime {
    $ok = { param($d) $d -and (@('ort\core\onnxruntime.dll', 'ort\directml\onnxruntime.dll', 'graphs\synth-yuv.onnx') | Where-Object { Test-Path -LiteralPath (Join-Path $d $_) }) }
    foreach ($o in @($PmmlRuntime, $env:PMML_RUNTIME)) { if ($o) { if (& $ok $o) { return $o }; return '' } }   # an explicit pick: it or none
    foreach ($d in @((Get-ItemProperty $PmKey -Name MlRuntime -ErrorAction SilentlyContinue).MlRuntime, (Join-Path $InstallDir 'pmml'))) { if (& $ok $d) { return $d } }
    return ''
}
# The pmml runtime Setup installs for this GPU (the quality path for PushFlow; default on, -Pmml No declines it):
# TensorRT-RTX on an NVIDIA RTX card, OpenVINO on Intel. Every other GPU keeps PushFlow on DirectML, pushcore's own
# zero-copy session: Radeon (the AMD GPU EP is not published as a plugin EP; MIGraphX is Linux / ROCm only),
# GeForce GTX (TensorRT-RTX needs RTX). Snapdragon: the QNN EP for PushMPC's ARM64 mpv (G15, below).
# GeForce GTX 16 / MX450 / MX550 (Turing, SM 7.5, the oldest TensorRT-RTX supports): TensorRT-RTX as on RTX
# (Get-PmmlChoice); pushcore keeps DirectML when the EP does not load or its session fails
# AMD Radeon (G11): AMD's AMDGPUExecutionProvider, which exists only through Windows ML's EP catalog (Windows 11 24H2+,
# Adrenalin 24.12.1+): Windows installs it on request and pmml_winml_ep.exe writes eps\amdgpu\ep.json with its path. The
# catalog decides which Radeons it serves; where it serves none, nothing is written and PushFlow stays on DirectML.
function Get-PmmlEps([string]$fam, $g = $null) {
    # G15: Snapdragon (Qualcomm: PCI vendor 0x5143, DXGI's "QCOM", or Adreno by name: its ACPI id has no VEN_) on Windows on
    # Arm: the QNN EP (Hexagon NPU / Adreno GPU) for the ARM64 mpv's ml engine (PushFlow through pmml, ARM64 in-process);
    # pushcore (x64 under emulation) keeps DirectML
    if ($g -and ([uint32]$g.Vendor -in 0x5143, 0x4D4F4351 -or "$($g.Name)" -match 'Adreno|Qualcomm|Snapdragon')) { return @('qnn') }
    switch -Wildcard ($fam) { 'RTX*' { return @('trt-rtx') } 'Intel' { return @('openvino') } 'GTX' { if ($g -and (Test-Gtx16 $g)) { return @('trt-rtx') }; return @() } 'RX *' { return @('amdgpu') } 'Radeon' { return @('amdgpu') } default { return @() } }
}
# EPs pinned with version "catalog" have no package: Windows ML's EP catalog provides them (pmml_winml_ep.exe, in core\)
function Test-CatalogEp($pins, [string]$ep) { return "$($pins.eps.$ep.version)" -eq 'catalog' }
function Get-CatalogEpTool { foreach ($d in @((Join-Path $InstallDir 'core'), (Join-Path $StageDir 'core'), $here)) { $t = Join-Path $d 'pmml_winml_ep.exe'; if (Test-Path -LiteralPath $t) { return $t } }; return '' }
# a catalog EP counts as installed while the library its ep.json names is on disk (Windows updates catalog EPs on its
# own; a moved library makes Repair or the next update ask the catalog again)
function Test-CatalogEpPresent([string]$dir, [string]$ep) {
    $j = Join-Path $dir "eps\$ep\ep.json"
    if (-not (Test-Path -LiteralPath $j)) { return $false }
    try { $lib = (Read-Json $j).library; return [bool]($lib -and (Test-Path -LiteralPath $lib)) } catch { return $false }
}
function Get-PmmlFetchFiles { foreach ($d in @((Join-Path $InstallDir 'filter'), (Join-Path $StageDir 'filter'), $here)) { $s = Join-Path $d 'pmml-fetch.ps1'; $p = Join-Path $d 'ml-runtime-pin.json'; if ((Test-Path -LiteralPath $s) -and (Test-Path -LiteralPath $p)) { return @($s, $p) } }; return @() }
# The folders a fetch step filled (relative to <InstallDir>), listed in state.json "fetched", each with a manifest.txt
# written right after the fetch: status [-Verify] checks them as it checks the components. -Drop (or a folder that is
# not there) takes a folder off the list.
function Set-Fetched($state, [string[]]$rel, [switch]$Drop) {
    if ($DryRun) { return }
    $list = @(@(Get-StateValue $state 'fetched') | Where-Object { $_ -and $_ -notin $rel })
    foreach ($r in $rel) { $d = Join-Path $InstallDir $r; if (-not $Drop -and (Test-Path -LiteralPath $d)) { Write-Manifest $d @{ component = $r }; $list += $r } }
    Set-StateValue $state 'fetched' ([string[]]$list)
}
# The anime upscalers' weights (ArtCNN, CuNNy, AnimeSR), fetched by anime-models-fetch.ps1 against anime-models-pin.json
# (size + SHA-256; a mismatch is refused) into <InstallDir>\pmml\graphs\anime-sr, with the graphs this release ships
# (filter\anime-sr-graphs). -AnimeUpscalers No removes what an earlier install put there.
function Install-AnimeUpscalers($state) {
    $dest = Join-Path $InstallDir 'pmml\graphs\anime-sr'
    if ($AnimeUpscalers -eq 'No') {
        if ((Get-StateValue $state 'animeModels') -and (Test-Path -LiteralPath $dest)) {
            if ($DryRun) { Dry "would remove $dest" } else { Remove-Item -LiteralPath $dest -Recurse -Force; Get-ChildItem -LiteralPath (Split-Path -Parent $dest) -Filter 'sr_*.onnx' -File | Remove-Item -Force; $state.PSObject.Properties.Remove('animeModels'); Set-Fetched $state 'pmml\graphs\anime-sr' -Drop; Info "removed $dest" }
        } else { Info 'anime upscalers: not installed (-AnimeUpscalers No)' }
        return
    }
    $fetch = $null; $pin = $null; $graphs = $null
    foreach ($d in @((Join-Path $InstallDir 'filter'), (Join-Path $StageDir 'filter'), $here)) {
        if (-not $fetch -and (Test-Path -LiteralPath (Join-Path $d 'anime-models-fetch.ps1')) -and (Test-Path -LiteralPath (Join-Path $d 'anime-models-pin.json'))) { $fetch = Join-Path $d 'anime-models-fetch.ps1'; $pin = Join-Path $d 'anime-models-pin.json' }
        if (-not $graphs -and (Test-Path -LiteralPath (Join-Path $d 'anime-sr-graphs\anime-sr'))) { $graphs = Join-Path $d 'anime-sr-graphs' }
    }
    if (-not $fetch -or -not $graphs) { Warn 'anime upscalers: anime-models-fetch.ps1 / its pins / the graphs are not in this release: not installed'; return }
    Info 'anime upscalers: ArtCNN (MIT, GitHub release), CuNNy (LGPL-3.0, its repository), AnimeSR v2 (Apache-2.0, the authors'' Google Drive), pinned by SHA-256'
    if ($DryRun) { Dry "would run anime-models-fetch.ps1 -Dest $dest -Graphs $graphs"; return }
    $out = & $fetch -Pin $pin -Dest $dest -Graphs $graphs -Cache (Join-Path $InstallDir 'download\anime-models') 2>&1
    $rc = $LASTEXITCODE
    foreach ($l in @($out)) { if ("$l" -match '^(ok|fetch|anime-models)') { Info "  $l" } }
    if ($rc -ne 0) { Warn "anime upscalers: some files were not installed (exit $rc); the ones that are run, Auto skips the rest; run Repair to try again" }
    Set-StateValue $state 'animeModels' ((Read-Json $pin).files.Count)
    Set-Fetched $state 'pmml\graphs\anime-sr'
}
# ContentDetect's image model (CLIP ViT-B/32 image encoder, MIT, 168 MB, pinned by size and SHA-256) into <InstallDir>\pmml\content-model:
# the drawn-vs-not evidence that makes Auto's animation detection reliable; without it the hand-built cues decide alone
function Install-ContentModel($state) {
    $dest = Join-Path $InstallDir 'pmml\content-model'
    $fetch = $null; $pin = $null
    foreach ($d in @((Join-Path $InstallDir 'filter'), (Join-Path $StageDir 'filter'), $here)) {
        if (-not $fetch -and (Test-Path -LiteralPath (Join-Path $d 'anime-models-fetch.ps1')) -and (Test-Path -LiteralPath (Join-Path $d 'content-model-pin.json'))) { $fetch = Join-Path $d 'anime-models-fetch.ps1'; $pin = Join-Path $d 'content-model-pin.json' }
    }
    if (-not $fetch) { Warn 'content model: the fetch script or its pin is not in this release: not installed (animation is detected with the hand-built cues)'; return }
    Info 'content model: CLIP ViT-B/32 image encoder (OpenAI, MIT), pinned by SHA-256'
    if ($DryRun) { Dry "would fetch the content model into $dest"; return }
    $out = & $fetch -Pin $pin -Dest $dest -Cache (Join-Path $InstallDir 'download\content-model') 2>&1
    $rc = $LASTEXITCODE
    foreach ($l in @($out)) { if ("$l" -match '^(ok|fetch|anime-models)') { Info "  $l" } }
    if ($rc -ne 0) { Warn "content model: not installed (exit $rc); animation is detected with the hand-built cues; run Repair to try again" }
    else { Set-StateValue $state 'contentModel' 1; Set-Fetched $state 'pmml\content-model' }
}
# pmml-fetch.ps1's folders in <InstallDir>\pmml (its other items are files); the rest of pmml has other owners
$PmmlRuntimeDirs = @('pmml\ort', 'pmml\eps', 'pmml\winml', 'pmml\licenses')
function Install-PmmlRuntime($state) {
    $dir = Join-Path $InstallDir 'pmml'
    $gi = Get-GpuInfo
    $fam = Get-GpuFamily $gi
    $eps = @(Get-PmmlEps $fam $gi)
    $ours = [bool](Get-StateValue $state 'pmmlInstalled')
    $flavors = @('core')
    if (($Pmml -eq 'No' -or -not $eps.Count) -and $AnimeUpscalers -ne 'No') {
        # no PushFlow runtime here, but the anime upscalers want ONNX Runtime: the DirectML build (any DirectX 12 GPU)
        $eps = @(); $flavors = @('directml')
        Info "pmml runtime for the anime upscalers: ONNX Runtime with DirectML ($fam)"
    } elseif ($Pmml -eq 'No' -or -not $eps.Count) {
        Info $(if ($Pmml -eq 'No') { 'PushFlow runtime: not installed (-Pmml No); PushFlow runs on DirectML' } else { "PushFlow runtime: none needed for $fam (PushFlow runs on DirectML, pushcore's own session)" })
        if ($ours -and (Test-Path -LiteralPath $dir)) { if ($DryRun) { Dry "would remove the PushFlow runtime from $dir" } else { $ff = @(Get-PmmlFetchFiles); if ($ff.Count) { & $ff[0] -Pin $ff[1] -Out $dir -Remove }; $state.PSObject.Properties.Remove('pmmlInstalled'); Set-Fetched $state $PmmlRuntimeDirs -Drop; Info "removed the PushFlow runtime from $dir" } }
        return
    }
    $ff = @(Get-PmmlFetchFiles)
    if (-not $ff.Count) { Warn 'PushFlow runtime: pmml-fetch.ps1 / ml-runtime-pin.json not found: not installed'; return }
    $pins = Read-Json $ff[1]
    # G11: catalog EPs (amdgpu) come from Windows ML's catalog, not from pmml-fetch; they need the pinned Windows ML DLL
    $catalog = @($eps | Where-Object { Test-CatalogEp $pins $_ })
    $pinned = @($eps | Where-Object { -not (Test-CatalogEp $pins $_) })
    $winml = $catalog.Count -and $pins.winmlCatalog -and ("$($pins.winmlCatalog.sha256)" -match '^[0-9a-fA-F]{64}$' -or "$($pins.winmlCatalog.sha512)" -match '^[0-9a-fA-F]{128}$') -and (Get-CatalogEpTool)
    if ($catalog.Count -and -not $winml) { Info "PushFlow runtime: $($catalog -join ', ') needs Windows ML's EP catalog, which this build does not carry yet: DirectML stays" }
    $want = (@($flavors | ForEach-Object { "ort/$_ $($pins.onnxruntime.$_.version)" }) + @($eps | Where-Object { $winml -or $_ -notin $catalog } | ForEach-Object { "eps/$_ $($pins.eps.$_.version)" })) -join ', '
    $have = ''
    if (Test-Path -LiteralPath (Join-Path $dir 'fetched.json')) {
        try { $f = Read-Json (Join-Path $dir 'fetched.json'); $have = (@($f.ort.PSObject.Properties | ForEach-Object { "ort/$($_.Name) $($_.Value.version)" }) + @($f.eps.PSObject.Properties | Where-Object { $_.Value.version -ne 'catalog' -or $_.Value.unavailable -or (Test-CatalogEpPresent $dir $_.Name) } | ForEach-Object { "eps/$($_.Name) $($_.Value.version)" })) -join ', ' } catch { }
    }
    if ($have -eq $want) { Info "PushFlow runtime ($want) is already installed"; if (-not $DryRun) { Set-StateValue $state 'pmmlInstalled' $want; Set-Fetched $state $PmmlRuntimeDirs; Complete-PmmlArm64 $dir $state }; return }
    Info "PushFlow runtime for $fam`: $want (ONNX Runtime and the EP from nuget.org / pypi.org, pinned by SHA-256$(if ($catalog.Count) { '; AMD''s EP from Windows ML''s catalog' }))"
    Progress 93 'Installing PushFlow''s runtime for this GPU'
    if ($DryRun) { Dry "would run pmml-fetch.ps1 -Out $dir -Flavors $($flavors -join ',') -Eps $($pinned -join ',')$(if ($winml) { " -WinMl, then pmml_winml_ep.exe for $($catalog -join ',')" })"; return }
    # Windows on Arm: the ARM64 libraries (ONNX Runtime arm64, the QNN EP's libs\arm64) for the ARM64 mpv's ml engine
    $plat = if ((Get-NativeArch) -eq 'ARM64') { 'win-arm64' } else { 'win-x64' }
    $fa = @{ Pin = $ff[1]; Out = $dir; Platform = $plat; Flavors = $flavors; Eps = $pinned; Cache = (Join-Path $InstallDir 'download\pmml') }
    if ($winml) { $fa.WinMl = $true }
    $out = & $ff[0] @fa 2>&1
    $rc = $LASTEXITCODE
    foreach ($l in @($out)) { if ("$l" -match '^(ok|fetch|cached|skip|pmml-fetch)') { Info "  $l" } }
    Remove-Item -LiteralPath (Join-Path $InstallDir 'download\pmml') -Recurse -Force -ErrorAction SilentlyContinue
    if ($rc -ne 0) { Warn "PushFlow runtime not installed (pmml-fetch exit $rc): PushFlow runs on DirectML; run Repair to try again"; return }
    if ($winml) {
        $tool = Get-CatalogEpTool
        $fj = Join-Path $dir 'fetched.json'
        $rec = try { Read-Json $fj } catch { $null }
        foreach ($ep in $catalog) {
            # Windows downloads and installs the EP here on its first request (Windows Update delivery; can take minutes)
            Progress 94 'Asking Windows ML for AMD''s AI engine'
            $o = & $tool --winml (Join-Path $dir 'winml') --out (Join-Path $dir "eps\$ep") --id $ep --ep $pins.eps.$ep.epName --fallback 'MIGraphXExecutionProvider' 2>&1
            $trc = $LASTEXITCODE
            foreach ($l in @($o)) { if ("$l" -match '^(RESULT|ensure)') { Info "  $l" } }
            if ($trc -eq 0 -and $rec) { $rec.eps | Add-Member -NotePropertyName $ep -NotePropertyValue ([pscustomobject]@{ version = 'catalog'; library = 'Windows ML catalog' }) -Force }
            elseif ($trc -ne 0) {
                Info "  eps/$ep`: not available from Windows ML on this PC (exit $trc): PushFlow stays on DirectML"
                if ($rec) { $rec.eps | Add-Member -NotePropertyName $ep -NotePropertyValue ([pscustomobject]@{ version = 'catalog'; unavailable = $true; exit = $trc }) -Force }
            }
        }
        if ($rec) { $rec | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $fj -Encoding ASCII }
    }
    Set-StateValue $state 'pmmlInstalled' $want
    Set-Fetched $state $PmmlRuntimeDirs
    Info "PushFlow runtime installed in $dir"
    Complete-PmmlArm64 $dir $state -Fresh   # a new ONNX Runtime / QNN EP: measure again, which also rebuilds the NPU graph cache
}
# G15, Windows on Arm with PushMPC's ARM64 mpv: the rest the ml engine (PushFlow through pmml, the QNN EP) needs next to
# ONNX Runtime and the EP: pmml's graphs (shipped in the mpv build), the PushFlow models (the installed runtime's, through
# the MlModels setting: no second copy), and the measurement Auto decides with (pmml_cli auto: every EP x tier on this
# PC, each in its own process, at the sizes the engine looks up; pmml-autobench.json). Without a measurement the engine
# leaves PushFlow out and the portable GPU engine runs. Runs at install and update only (never during playback).
function Complete-PmmlArm64([string]$dir, $state, [switch]$Fresh) {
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
    # (or, -Fresh, a new ONNX Runtime / QNN EP). Its probes also write the QNN EP context cache (<pmml>/ep-context: the
    # compiled NPU / GPU graphs, keyed by model, device + driver, EP and ONNX Runtime versions), so playback skips the compile
    Progress 95 'Measuring PushFlow on this PC (NPU and GPU)'
    # --vfg: VFG-EMA's candidates too (Experimental; pushcore's x64 route has no VFG off NVIDIA): pmml finds its weights in
    # the AMD package's runtime\amd-vfg (installed on every non-NVIDIA GPU); each candidate must pass its correctness gate
    foreach ($size in '1280x720', '1920x1080', '3840x2160') {
        $o = & $cli auto --runtime $dir --models $models --graphs (Join-Path $dir 'graphs') --size $size --fps 23.976 --mult 4 --cache $dir --vfg @(if ($Fresh) { '--refresh' }) 2>&1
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
    $rtx = $fam -like 'RTX*'
    $nvofa = Test-Nvofa $g $fam
    $fg = switch ($fam) {
        'RTX 50' { 'NVIDIA VFG (Medium, High when it fits; up to 16x), then DLSS-G, PushFlow, NVIDIA optical flow + warp, FSR 3.1 FG' }
        'RTX 40' { 'NVIDIA VFG (Medium, High when it fits; up to 16x), then DLSS-G, PushFlow, NVIDIA optical flow + warp, FSR 3.1 FG' }
        'RTX 30' { 'NVIDIA VFG (RTX 30 port, on by default), then DLSS-G (unlocked), PushFlow, NVIDIA optical flow + warp, FSR 3.1 FG' }
        'RTX 20' { 'DLSS-G, then PushFlow, NVIDIA optical flow + warp, FSR 3.1 FG' }
        'GTX' { if ($nvofa) { 'PushFlow, then NVIDIA optical flow + warp, FSR 3.1 FG (a slower card starts with the optical flow / FSR until PushFlow''s speed test has run)' } else { 'PushFlow, then FSR 3.1 FG (a slower card starts with FSR until PushFlow''s speed test has run)' } }
        'RX 9000' { 'PushFlow, then FSR 3.1 / FSR 4 frame generation, AMD FRC' }
        { $_ -in 'RX 7000', 'RX 6000', 'RX 5000', 'Radeon' } { 'PushFlow, then FSR 3.1 FG, AMD FRC' }
        'Intel' { 'PushFlow, then FSR 3.1 FG (XeSS-FG and Intel VPL interpolation after their self-tests)' }
        'other GPU' { 'PushFlow, then FSR 3.1 FG' }
        default { '' }
    }
    $sr = switch ($fam) {
        { $_ -like 'RTX*' } { 'RTX Video Super Resolution (and RTX Video HDR for SDR video on an HDR display)' }
        'GTX' { if (Test-Gtx16 $g) { 'RTX Video Super Resolution on GTX 16 (unlock, after its self-test), else NIS' } else { 'NIS' } }
        'RX 9000' { 'FSR 4.1 (RTX VSR through ZLUDA after its self-test)' }
        'RX 7000' { 'FSR 4.1 INT8 (RTX VSR through ZLUDA after its self-test)' }
        'RX 6000' { 'FSR 4.1 INT8 through AMD FSR SDK 2.4 (offered by Setup) with AMD driver 26.10.1 or newer; FSR 3.1 with an older driver or without the SDK' }
        { $_ -in 'RX 5000', 'Radeon' } { 'FSR' }
        'Intel' { 'NIS (Intel VPL super resolution after its self-test)' }
        'other GPU' { 'NIS' }
        default { '' }
    }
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
        pmmlRuntime = $rt; pmmlBackend = $pm.backend; pmmlWhy = $pm.why; pmmlEps = (@(Get-PmmlEps $fam $g) -join ',')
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
# what pending.json holds (apply-pending; -First: Setup and mpv-apply run it before their own apply, which must not write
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
