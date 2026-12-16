# PushMPC Setup's runtime part: existing installs, the runtime package and its add-ons, own release assets, the component choices.
# Loaded by pushmpc-install.ps1 (pm_names.ps1 $PmShipFiles); runs in its scope, reads its parameters.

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
# line) and is remembered for the run ($OverlayLate: Get-RuntimeWord, the updater's overlay=failed). Returns the number of rows that failed.
function Add-UpstreamOverlay([string]$dest, [switch]$FetchOnly) {
    $cache = if ($PackageCache) { $PackageCache } else { Join-Path $InstallDir 'download' }
    $failed = 0
    foreach ($o in @($Overlays | Where-Object { $RuntimeFileHashes.ContainsKey($_.Rel) })) {
        $to = Join-Path $dest $o.Rel
        if (Test-PinnedFile $to $o.Pin) { continue }   # e.g. an existing Veyra / PushFPS install that already has it
        if ($DryRun) { Dry "would lay $($o.Name) from $($o.Url) over $($o.Rel) (pinned)"; continue }
        $file = Join-Path $cache ("overlay-$($o.Pin.Substring(0, 12))\" + (Split-Path $o.Rel -Leaf))
        $err = Save-PinnedUrl $o.Url $o.Pin $file
        if ($err) { Warn "$($o.Name): $err; the package's copy stays"; $failed++; $script:OverlayLate = $true; continue }
        if ($FetchOnly) { continue }
        Remove-Item -LiteralPath $to -Force -ErrorAction SilentlyContinue   # may be a hard link into an existing install (Copy-Existing): never write through it
        Copy-Item -LiteralPath $file $to -Force
        $script:RuntimeSource = "$(if ($script:RuntimeSource) { $script:RuntimeSource } else { $Runtime.Asset }) + $($o.Name) $($o.Url)"
    }
    return $failed
}
# How the runtime that stays in place is said: $whole, or what could not be fetched for it in this run
function Get-RuntimeWord([string]$whole) { if ($OverlayLate) { 'stays as it is: a newer file of it could not be fetched; it is tried again at the next check' } else { $whole } }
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
        # NVIDIA's Video Effects files the package does not carry: from NVIDIA's own wheel (the nvidia-vfx row; the same SHA-256 as $RuntimeFileHashes)
        $vfx = @($RuntimeFiles | Where-Object { $_ -like 'runtime\nvidia-vfg\*' })
        $vfxMissing = @($vfx | Where-Object { -not $got.ContainsKey($_) })
        if ($vfxMissing.Count) {
            Step "NVIDIA Video Effects files from NVIDIA's PyPI wheel (pinned SHA-256)"
            if ($err = Save-ComponentFiles 'nvidia-vfx' $dest) { Fail "The runtime package lacks $($vfxMissing -join ', '): $err" }
            foreach ($r in $vfx) { $got[$r] = $true }
            $script:RuntimeSource = "$($Runtime.Asset) + nvidia-vfx wheel"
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
    foreach ($a in @(Get-RuntimeAddons -All)) { Add-RuntimeAddon $a $dest }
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
# every unlock switched off here (PUSHMPC_DISABLE_<UNLOCK>=1, true, yes or on; or HKCU\Software\PushMPC\Unlocks <unlock> = 0; read whole: the names as given, the engine matches them in any case)
function Get-UnlocksOff {
    $e = @(Get-ChildItem Env: | Where-Object { $_.Name -like 'PUSHMPC_DISABLE_*' -and $_.Value -match '^(1|true|yes|on)$' } | ForEach-Object { $_.Name.Substring(16) })
    $r = @(try { $k = Get-Item "$PmKey\Unlocks" -ErrorAction Stop; $k.GetValueNames() | Where-Object { $k.GetValue($_) -eq 0 } } catch { })
    @($e + $r | Where-Object { $_ -match '^[A-Za-z0-9_]+$' } | Sort-Object -Unique)   # SwitchName: a name with a blank or comma is no switch
}
# The component engine's plan for this PC (logic/components over schema/components.json): PushMpcUpdater.exe --components plan --json
# for the adapter (Get-GpuInfo: the PUSHMPC_TEST_GPU stand-in or this PC's), the runtime package ($GpuVendor), the unlocks switched off
# the install folder's records (a damaged file: its .bak's user records) and the user's Setup choices over them (Get-UserChoices; -Save
# writes them there: install). The exe: -UpdaterExe, else the one next to this script (the package's), else the installed one; none, or
# no plan from it, stops Setup. One run per input.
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
    @('--components', $verb, '--json', '--gpu', ('{0:X4}:{1:X4}:{2}' -f [int]$g.Vendor, [int]$g.Device, $g.Name), '--package', "$GpuVendor") + @(if ($off) { '--unlocks-off', $off }) +
         @(if ($InstallDir) { '--install-dir', $InstallDir }) + @(if ($Choices) { '--user', $Choices })
}
function Invoke-ComponentEngine([string[]]$a) {
    $exe = @($UpdaterExe, (Join-Path $PSScriptRoot 'PushMpcUpdater.exe'), $(if ($InstallDir) { Join-Path $InstallDir 'PushMpcUpdater.exe' })) | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
    if (-not $exe) { Fail "PushMpcUpdater.exe not found (-UpdaterExe, next to Setup's script or in the install folder): Setup cannot plan the components" }
    $p = New-Object Diagnostics.Process
    $p.StartInfo = New-Object Diagnostics.ProcessStartInfo $exe, (($a | ForEach-Object { if ("$_" -match '[\s"]') { '"' + ("$_" -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"' } else { "$_" } }) -join ' ')
    $p.StartInfo.UseShellExecute = $false; $p.StartInfo.RedirectStandardOutput = $true; $p.StartInfo.CreateNoWindow = $true
    [void]$p.Start(); $out = $p.StandardOutput.ReadToEnd(); $p.WaitForExit()
    [pscustomobject]@{ Code = $p.ExitCode; Out = $out }
}
# The user's Setup choices as the engine's by:user records (id=removed|wanted|auto): -Xess Yes / No, -FidelityFx Sdk240 / Package,
# -ExperimentalExtras No = every community row of the catalogue removed, -Pmml No = the PushFlow runtime (EP) this card gets removed,
# -AnimeUpscalers No = the anime upscalers' models; Yes of these two, and -PlexSwap Yes = Auto decides again; Auto = no record (an earlier choice stays);
# -ComponentChoice = any row by its id, as the engine reads it.
function Get-UserChoices {
    $c = @(@(@{ Yes = 'xess=wanted'; No = 'xess=removed' }["$Xess"], @{ Sdk240 = 'fsr-sdk=wanted'; Package = 'fsr-sdk=removed' }["$FidelityFx"], @{ Yes = 'plexnative=auto' }["$PlexSwap"]) | Where-Object { $_ })
    if ($ExperimentalExtras -eq 'No') { $p = Get-ComponentPlan ''; $c += @(@($p.want) + @($p.skipped) | Where-Object community | ForEach-Object { "$($_.id)=removed" }) }
    foreach ($s in @($Pmml, '^pmml-'), @($AnimeUpscalers, "^($($AnimeRows -join '|'))$")) {
        if ($s[0] -in 'Yes', 'No') { $p = Get-ComponentPlan ''; $c += @(@($p.want) + @(if ($s[0] -eq 'Yes') { $p.skipped }) | Where-Object id -match $s[1] | ForEach-Object { "$($_.id)=$(if ($s[0] -eq 'Yes') { 'auto' } else { 'removed' })" }) }
    }
    if ($ComponentChoice) { $c += $ComponentChoice }
    $c -join ','
}
# These rows' pinned files into $dest, the folder being built (what the installed one has whole is taken from there), all or none,
# by the engine's one fetch (logic/components/files.h). '' or why not
function Save-ComponentFiles([string[]]$ids, [string]$dest) {
    $r = Invoke-ComponentEngine @('--components', 'fetch', '--ids', ($ids -join ','), '--into', $dest, '--install-dir', $InstallDir, '--pins', "$(if ($PinsFile) { $PinsFile } else { Find-ShippedFile 'pins.json' })")
    if ($r.Code) { "$($r.Out)".Trim() + " (exit $($r.Code))" } else { '' }
}
# the parts of the rows wanted on their own (not pulled by a row that requires them), by the last name of their member map (source
# "pin:<pin>#<key>.<part>"; helixsr-* -> Fg, Fsr4Lite, Fsr4Full), in catalogue order
function Get-WantedParts([string]$like) { @((Get-ComponentPlan).want | Where-Object { $_.id -like $like -and -not $_.requiredBy } | ForEach-Object { ($_.source -replace '\.files$' -split '\.')[-1] }) }
# the member maps of every wanted row (pulled ones too: helixsr-common), each the source's path walked in the runtime pins, in catalogue order
function Get-WantedMaps([string]$like) {
    @((Get-ComponentPlan).want | Where-Object id -like $like | ForEach-Object { $m = $pinsJson; foreach ($k in ($_.source -split '#')[1] -split '\.') { $m = $m.$k }; $m })
}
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
# The catalogue's parts Setup lays into the runtime it builds, one row each: Name = the add-on's (AMD's FSR SDK is none, it stands in for
# package files: -All only), Ids = its catalogue rows, Want = this PC gets it (off switches included: the component engine's plan), Needs = what the
# runtime must already hold for it (without it the add-on is not missing: no fetch that cannot succeed), Has = the files that show it is there
# (relative to the runtime), What / From = what is fetched and where from, Else = what runs without it, Test = its self-test record. Read by
# Complete-Runtime, Test-RuntimeCurrent, Prepare-Runtime's small fetch and the plan's fetches line. pushcore runs each only after its
# self-test on the card. Off: the user's choice (-Xess No, -FidelityFx Package, -ExperimentalExtras No) or the row's unlock.
#   XeSS: on Intel and on GPUs without a better method. ZLUDA VSR: NVIDIA's nvngx_vsr.dll for RX 7000 / 9000; ZLUDA itself is the NR worker's
#   (runtime\amd-nr-rdna3\zluda). DLSS-G port: sdli1995/dlssg_for_sm86 on RTX 20 and GTX 16 (TU116 / TU117; unlock TuringDlssg) and RTX 30
#   (AmpereDlssg), on the package's dlssg-lite runtime (schema/gpu.json dlssgPort, dlssg-port-pin.json). HelixSR (HelixSR Freeware License: not
#   redistributed, fetched here): frame generation without DLSS-G / VFG (HelixFg), HLX FSR 4 on RX 5000 and older Radeons (Full) and GTX (Lite).
function Get-RuntimeAddons([switch]$All) {
    $w = @((Get-ComponentPlan).want); $hx = @(Get-WantedParts 'helixsr-*'); $fx = 'runtime_local\amd\fidelityfx\amd_fidelityfx_loader_dx12.dll'
    $u = "$(($w | Where-Object id -eq 'dlssg-port').unlock)"; $p = Read-Json (Join-Path $PSScriptRoot 'dlssg-port-pin.json')
    @(@{ Name = ''; Ids = 'fsr-sdk'; What = "FSR SDK $($pinsJson.FidelityFX.version)"; From = "AMD's repository"; Else = "the package's FidelityFX 2.3.0 stays"; Test = 'Fsr4Int8', "fidelityfx-v$($pinsJson.FidelityFX.version)" }
      @{ Name = 'XeSS'; Ids = 'xess'; Has = 'runtime_local\intel\experimental\libxess.dll'; What = 'Intel XeSS SDK 3.0.2'; From = "Intel's repository"; Else = 'XeSS SR and XeSS frame generation stay off' }
      @{ Name = 'ZLUDA VSR'; Ids = 'zluda-vsr'; Has = 'runtime\zluda-vsr\nvngx_vsr.dll'; What = 'RTX VSR on AMD (nvngx_vsr, through ZLUDA)'; From = "NVIDIA's PyPI wheel"; Else = 'FSR upscaling stays' }
      @{ Name = "DLSS-G port ($u)"; Ids = 'dlssg-port'; Needs = 'runtime\experimental\' + ($p.runtime.path -replace '/', '\'); What = "community DLSS-G port $($p.repo) $($p.version)"; From = 'its GitHub release'
         Has = $p.zip.files.PSObject.Properties.Name | ForEach-Object { "runtime\experimental\$($p.folder)\$_" -replace '/', '\' }; Else = 'the other frame generation methods stay' }
      @{ Name = "HelixSR $($hx -join ' ')"; Ids = $w | Where-Object id -like 'helixsr-*' | ForEach-Object id; Needs = if ($hx -match '^Fsr4') { $fx }; What = "HelixSR $($pinsJson.HelixSR.version) ($($hx -join ', ')), community work"; From = 'its GitHub release'
         Has = Get-WantedMaps 'helixsr-*' | ForEach-Object { $_.PSObject.Properties.Name } | ForEach-Object { "runtime_local\community\helixsr\$($_ -replace '/', '\')" }; Else = 'the other methods stay' }) | ForEach-Object {
        $a = $_; [pscustomobject]@{ Name = $a.Name; Ids = @($a.Ids | Where-Object { $_ }); Want = [bool]@($w | Where-Object { @($a.Ids) -contains $_.id }).Count; Needs = @($a.Needs | Where-Object { $_ }); Has = @($a.Has | Where-Object { $_ }); What = $a.What; From = $a.From; Else = $a.Else; Test = $a.Test } } | Where-Object { $All -or $_.Name }
}
# One of them into the runtime being built, by the component engine (its pins and signers); a failure leaves it out, with one warning
function Add-RuntimeAddon($a, [string]$dest) {
    if (-not $a.Want) { return }
    if ($DryRun) { Dry "would add $($a.What) (pinned) to $dest"; return }
    if ($lack = @($a.Needs | Where-Object { -not (Test-Path -LiteralPath (Join-Path $dest $_)) })) { Warn "$($a.What) not installed: this runtime has no $($lack -join ', '): $($a.Else)"; return }
    Step "$($a.What), from $($a.From), pinned"
    $err = Save-ComponentFiles $a.Ids $dest
    if ($a.Test) { Set-SelfTestRecord $a.Test[0] $a.Test[1] (-not $err) $(if ($err) { $err } else { "$($a.What): pinned, signature checked" }) }
    if ($err) { Warn "$($a.What) not installed ($err): $($a.Else)" }
    else { $script:RuntimeSource = "$(if ($script:RuntimeSource) { $script:RuntimeSource } else { $Runtime.Asset }) + $($a.What)" }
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
    # an earlier record's PushFlow runtime No: becomes the engine's removed / by:user record at this install's save, as the FSR SDK's below
    if (-not $again -and $Pmml -eq 'Auto' -and $c.PSObject.Properties['pmml'] -and $c.pmml -ne 'Yes' -and @(Get-StateValue $state 'fetched') -notcontains 'pmml\ort') { $script:Pmml = 'No'; Info 'PushFlow runtime: this install did not have it, so a repair or update does not download it (-Pmml Yes adds it)' }
    # an earlier record's FSR SDK No (made on an AMD card: other cards always recorded Package) becomes the engine's fsr-sdk removed/by:user
    # record at this install's save (Get-UserChoices); the choices record no longer holds it
    if ($was -eq 'AMD' -and -not $again -and $FidelityFx -eq 'Auto' -and $c.PSObject.Properties['fsr'] -and $c.fsr -eq 'Package') { $script:FidelityFx = 'Package' }
    if ($PlexSwap -eq 'Auto' -and $c.plex -eq 'No') { $script:PlexSwap = 'No' }
    if ($MpvBuild -eq 'Auto' -and $c.PSObject.Properties['mpvbuild'] -and $c.mpvbuild -eq 'No') { $script:MpvBuild = 'No' }
    if ($LibmpvSwap -eq 'Auto' -and $c.PSObject.Properties['libmpv'] -and $c.libmpv -eq 'No') { $script:LibmpvSwap = 'No' }
}
# the choices that have no catalogue row yet (Plex, PushMPC's mpv, libmpv: CM5); the catalogue rows' choices are
# the engine's by:user records (Get-ComponentPlan -Save)
function Save-Choices($state) {
    Set-StateValue $state 'choices' ([pscustomobject][ordered]@{ vendor = $GpuVendor; plex = $(if ($PlexSwap -eq 'No') { 'No' } else { 'Yes' })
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
        if ((Add-UpstreamOverlay $base -FetchOnly) -or $DryRun) { if ($DryRun) { foreach ($a in $missing) { Add-RuntimeAddon $a $base }; return $null }; Complete-RuntimeVc $base; return $base }   # first into the cache: a failed fetch (warned) copies nothing, the package's copy stays
        if (Test-Path $dest) { Remove-Item $dest -Recurse -Force }
        $root = (Resolve-Path $base).Path.TrimEnd('\')
        foreach ($f in (Get-ChildItem $root -Recurse -File | Where-Object { $_.FullName -ne "$root\manifest.txt" })) { Copy-Existing $f.FullName (Join-Path $dest $f.FullName.Substring($root.Length + 1)) }
        [void](Add-UpstreamOverlay $dest)   # from the cache
        $had = @(Get-RuntimeDlls $dest); foreach ($a in $missing) { Add-RuntimeAddon $a $dest }   # an add-on DLL: optional= (the updater's drop rule)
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
