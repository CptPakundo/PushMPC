# The ONE home of the pinned downloads: hash and pin check, download, pinned members, and the RIFE models with their unpacking.
# Dot-source it after the caller has set $InstallDir (staging; Get-SevenZr and Expand-7zMember only) and, optionally, $Machine
# (quiet curl). Loaded by scripts/pushmpc-install.ps1 (beside it in every package, as pm_names.ps1), by pushmpc-plex.ps1 (which
# travels in the same folder) and by the workflows that check the pins with the installer's own code (pins.yml,
# intel-video.yml, vendor-paths.yml).
if (-not (Get-Command Step -ErrorAction SilentlyContinue)) { function Step([string]$t) { Write-Host "  $t" } }   # the installer brings its own
if (-not (Get-Command Warn -ErrorAction SilentlyContinue)) { function Warn([string]$t) { Write-Host "    $t" } }
function Get-Sha256([string]$path) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $s = [System.IO.File]::OpenRead($path)
    try { return ([System.BitConverter]::ToString($sha.ComputeHash($s))).Replace('-', '') } finally { $s.Dispose(); $sha.Dispose() }
}
function Test-PinnedFile([string]$path, [string]$pin) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { return $false }
    $sha, $size = $pin.Split(' ')   # '<SHA-256> <size>' or '<SHA-256>'
    if ($size -and (Get-Item -LiteralPath $path).Length -ne [int64]$size) { return $false }
    return (Get-Sha256 $path) -ieq $sha
}
# The ONE download of a pinned file: $url through <out>.part (resumable) to $out, moved into place only when it matches $pin
# (Test-PinnedFile's form); a mismatch deletes it. Returns '' or one error line; the caller decides Fail or Warn.
function Save-PinnedUrl([string]$url, [string]$pin, [string]$out) {
    if (Test-PinnedFile $out $pin) { return '' }
    New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null
    $part = "$out.part"; $eap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'   # Windows PowerShell 5.1: curl's stderr is no error
    $curl = Join-Path $env:SystemRoot 'System32\curl.exe'
    try {
        if (Test-Path $curl) { & $curl -L --fail --retry 3 --retry-delay 5 $(if ($Machine) { '-sS' } else { '-#' }) -C - -o $part $url; $rc = "curl exit $LASTEXITCODE" }
        else { try { Invoke-WebRequest -Uri $url -OutFile $part -UseBasicParsing; $rc = 'curl exit 0' } catch { $rc = $_.Exception.Message } }
    } finally { $ErrorActionPreference = $eap }
    if ($rc -ne 'curl exit 0') { return "Download of $url failed ($rc)" }
    if (-not (Test-PinnedFile $part $pin)) { Remove-Item -LiteralPath $part -Force; return "$url does not match its pinned SHA-256 / size (deleted)" }
    Move-Item -LiteralPath $part $out -Force
    return ''
}
# Pinned members ($row: Members { '<path under dest>' = pin }, optional From { same path = source } (default: the same path), optional
# Signer = a subject pattern its DLLs / EXEs must be validly signed by; Url + Pin = an archive whose entries the sources are, else
# each source is the member's own URL): every download through Save-PinnedUrl into $cache, the members into <dest>.new, each
# checked, then <dest> replaced as a whole; all members already at pin = nothing to do. Returns '' or one error line.
function Save-PinnedMembers($row, [string]$dest, [string]$cache) {
    if (-not @($row.Members.Keys | Where-Object { -not (Test-PinnedFile (Join-Path $dest $_) $row.Members[$_]) }).Count) { return '' }
    $z = $null
    if ($row.Url) {
        $zip = Join-Path $cache (Split-Path $row.Url -Leaf)
        $err = Save-PinnedUrl $row.Url $row.Pin $zip
        if ($err) { return $err }
        Add-Type -AssemblyName System.IO.Compression.FileSystem; $z = [IO.Compression.ZipFile]::OpenRead($zip)
    }
    $tmp = "$dest.new"; Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
    try {
        foreach ($m in $row.Members.Keys) {
            $src = if ($row.From) { $row.From[$m] } else { $m }; $out = Join-Path $tmp $m
            New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null
            if ($z) { $e = $z.GetEntry($src); if (-not $e) { $err = "$zip has no $m"; break }; [IO.Compression.ZipFileExtensions]::ExtractToFile($e, $out, $true) }
            else { $f = Join-Path $cache (Split-Path $src -Leaf); $err = Save-PinnedUrl $src $row.Members[$m] $f; if ($err) { break }; Copy-Item -LiteralPath $f $out }
            if (-not (Test-PinnedFile $out $row.Members[$m])) { $err = "$m does not match its pin"; break }
            $s = if ($row.Signer -and $m -match '\.(dll|exe)$') { Get-AuthenticodeSignature -FilePath $out }
            if ($s -and ($s.Status -ne 'Valid' -or $s.SignerCertificate.Subject -notmatch $row.Signer)) { $err = "$m is not validly signed by $($row.Signer) ($($s.Status))"; break }
        }
    } finally { if ($z) { $z.Dispose() } }
    if ($err) { Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue; return $err }
    # <dest> moves aside whole (members may be hard links: never written through, never half-deleted); Windows refuses the move
    # while a file in it is open (a player holding a DLL): then nothing changes and the line says so
    $old = "$dest.old"; Remove-Item -LiteralPath $old -Recurse -Force -ErrorAction SilentlyContinue
    try {
        if (Test-Path -LiteralPath $old) { throw "$old is left from an earlier run and in use" }
        if (Test-Path -LiteralPath $dest) { [IO.Directory]::Move($dest, $old) }
        try { [IO.Directory]::Move($tmp, $dest) } catch { if (Test-Path -LiteralPath $old) { [IO.Directory]::Move($old, $dest) }; throw }
    } catch { Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue; return "$dest could not be replaced ($($_.Exception.GetBaseException().Message.Trim())): left as it was" }
    Remove-Item -LiteralPath $old -Recurse -Force -ErrorAction SilentlyContinue
    return ''
}
# ---- Microsoft's Visual C++ runtime, beside every DLL that needs it. ONNX Runtime, NVIDIA's and AMD's DLLs and VapourSynth are
# loaded from their own folders, where Windows looks beside the DLL and in System32, and a clean Windows has no such files.
# What a program file imports, read from its header (nothing is loaded): { Arch; Needs = its VC++ runtime DLLs }, or nothing
function Get-VcNeeds([string]$path) {
    $s = [IO.File]::Open($path, 'Open', 'Read', 'ReadWrite, Delete'); $r = New-Object IO.BinaryReader($s)
    function At([int64]$p) { $s.Position = $p; $r.ReadUInt32() }
    try {
        if ($s.Length -lt 512 -or ((At 0) -band 0xFFFF) -ne 0x5A4D) { return }
        $pe = At 60
        if ((At $pe) -ne 0x4550) { return }
        $arch = switch ($r.ReadUInt16()) { 0x8664 { 'x64' } 0xAA64 { 'arm64' } default { 'x86' } }
        $n = $r.ReadUInt16(); $opt = $pe + 24; $sec = $opt + ((At ($pe + 20)) -band 0xFFFF)
        $dirs = $opt + $(if (((At $opt) -band 0xFFFF) -eq 0x20B) { 112 } else { 96 })
        $map = @(for ($i = 0; $i -lt $n; $i++) { $va = At ($sec + 40 * $i + 12); $size = $r.ReadUInt32(); , @($va, $size, $r.ReadUInt32()) })
        if (@($map | Where-Object { $_[2] -and $_[1] + $_[2] -gt $s.Length }).Count) { throw 'the file is cut short' }
        function Off([int64]$rva) { foreach ($m in $map) { if ($rva -ge $m[0] -and $rva -lt $m[0] + $m[1]) { return $rva - $m[0] + $m[2] } } }
        $names = foreach ($t in @(8, 20, 12), @(104, 32, 4)) {   # the import and the delay-import table: directory, entry size, name field
            $rva = At ($dirs + $t[0]); if (-not $rva) { continue }
            for ($e = Off $rva; $nm = At ($e + $t[2]); $e += $t[1]) { $s.Position = Off $nm; [Text.Encoding]::ASCII.GetString($r.ReadBytes(64)).Split([char]0)[0] }   # 64: longer than any name asked for below
        }
        [pscustomobject]@{ Arch = $arch; Needs = @($names | Where-Object { $_ -match '^(msvcp|vcruntime|concrt|vccorlib|vcomp)\d+(_\w+)?\.dll$' } | ForEach-Object { $_.ToLowerInvariant() } | Sort-Object -Unique) }
    } finally { $r.Dispose() }
}
# The VC++ runtime DLLs that files under $paths need and do not have beside them, as rows { Folder; Arch; Name; By; Text }, Text
# = the row in words. A file that cannot be read (damaged, in use) is a row of its own, without an Arch, and the walk goes on. System32 is
# never asked: this PC may have Microsoft's runtime installed, another may not. VapourSynth loads every DLL of its plugins folder as
# a plugin, after its own DLLs: there the folder above counts.
function Get-VcGaps([string[]]$paths) {
    $files = @(Get-ChildItem -LiteralPath $paths -Recurse -File -Force | Where-Object { $_.Extension -in '.dll', '.exe', '.ax', '.pyd' } | ForEach-Object {
        $bad = ''; $v = try { Get-VcNeeds $_.FullName } catch { $bad = $_.Exception.GetBaseException().Message }
        if ($v -or $bad) { [pscustomobject]@{ Bad = $bad; Path = $_.FullName; Dir = ($_.DirectoryName -replace '(\\vapoursynth)\\plugins$', '$1'); Own = $_.DirectoryName; Name = $_.Name; Arch = $v.Arch; Needs = $v.Needs } } })
    $have = @{}; foreach ($f in $files) { $have["$($f.Own)|$($f.Arch)|$($f.Name)"] = $true }
    foreach ($f in $files) {
        if ($f.Bad) { [pscustomobject]@{ Folder = $f.Own; Arch = ''; Name = $f.Name; By = $f.Name; Text = "$($f.Path) cannot be read, it may be damaged ($($f.Bad))" } }
        foreach ($n in $f.Needs) {
        $k = "$($f.Dir)|$($f.Arch)|$n"
        if (-not $have[$k]) { $have[$k] = $true; [pscustomobject]@{ Folder = $f.Dir; Arch = $f.Arch; Name = $n; By = $f.Name; Text = "$($f.Name) needs $n ($($f.Arch)), which is not in $($f.Dir)" } }
    } }
}
# One file of the pinned package ($s, $size bytes) to $out: written beside it as <out>.vcpart, read back against those bytes, then renamed. A
# file already there is replaced only when it is the beginning of this one (a write that was cut off). '' or why not.
function Expand-VcFile([IO.Stream]$s, [int64]$size, [string]$out) {
    $m = New-Object IO.MemoryStream; $s.CopyTo($m)
    $new = $m.ToArray(); $part = "$out.vcpart"
    if (Test-Path -LiteralPath $out) {
        $old = [IO.File]::ReadAllBytes($out)
        if ($old.Length -ge $new.Length -or [BitConverter]::ToString($old) -cne [BitConverter]::ToString($new, 0, $old.Length)) { return "$out is there, but not the one from Microsoft's package" }
    }
    try {
        [IO.File]::WriteAllBytes($part, $new)
        if (-not (Test-PinnedFile $part "$([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($new)).Replace('-', '')) $size")) { throw 'the written file differs' }
        Move-Item -LiteralPath $part $out -Force
    } finally { Remove-Item -LiteralPath $part -Force -ErrorAction SilentlyContinue }
    return ''
}
# Fills those gaps under $dir from Microsoft's own redistributable package ($pins: runtime-pins.json VcRuntime, one version for x64
# and arm64; its archive's SHA-256 is the pin of every file in it), or without it from a copy under $have (the installed runtime) that
# is the same file by its own pin there (files): only a file this PC does not have needs Microsoft's server. What cannot be filled is left and said: { Error = '' or one
# line; Added = the files that came; Unfetched = the names of those whose download or write failed ('|'-joined): another try may bring them }.
function Add-VcRuntime($pins, [string]$dir, [string]$cache, [string]$have) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    Get-ChildItem -LiteralPath $dir -Recurse -File -Force -Filter '*.vcpart' | Remove-Item -Force   # of a run that was stopped
    $got = @{}; $err = @{}; $late = @{}; $added = @()   # per processor: the package's fetch, '' = there (one try each); per row of the walk: why not
    while ($gaps = @(Get-VcGaps $dir | Where-Object { -not $err["$($_.Folder)|$($_.Name)|$($_.Arch)"] })) {   # again after a round: these DLLs need each other
        foreach ($g in @($gaps | Sort-Object Arch)) {   # a damaged file's own row first: the row of what needs it may mend it
            $k = "$($g.Folder)|$($g.Name)|"
            if (-not $g.Arch) { $err[$k] = $g.Text; continue }
            $p = $pins.$($g.Arch); $out = Join-Path $g.Folder $g.Name
            if ($p) { $zip = Join-Path $cache (Split-Path $p.url -Leaf) }
            $pin = "$($p.files.$($g.Name))"; $z = $s = $null
            $e = if ($pin -and $have) { Get-ChildItem -LiteralPath $have -Recurse -File -Filter $g.Name -ErrorAction SilentlyContinue | Where-Object { Test-PinnedFile $_.FullName $pin } | Select-Object -First 1 }
            if (-not $e -and -not $got.ContainsKey($g.Arch)) { $got[$g.Arch] = if ($p) { Save-PinnedUrl $p.url $p.pin $zip } else { "no pinned package for $($g.Arch) ($($g.By))" } }
            $why = if (-not $e) { $got[$g.Arch] }; $again = $why -and $p
            if (-not $why) {
                try {
                    if ($e) { $s = $e.OpenRead() } else { $z = [IO.Compression.ZipFile]::OpenRead($zip); $e = $z.GetEntry($p.folder + $g.Name); if ($e) { $s = $e.Open() } }
                    $why = if ($s) { Expand-VcFile $s $e.Length $out } else { "$($g.By) needs $($g.Name), which Microsoft's package $($pins.version) lacks" }
                } catch { $why = "$out could not be written ($($_.Exception.GetBaseException().Message.Trim()))"; $again = $true } finally { foreach ($o in $s, $z) { if ($o) { $o.Dispose() } } }
            }
            if ($again) { $late[$g.Name] = $true }
            if ($why) { $err[$k + $g.Arch] = $why } else { $added += $out; $err.Remove($k) }
        }
    }
    return [pscustomobject]@{ Error = @($err.Values | Sort-Object -Unique) -join '; '; Added = $added; Unfetched = @($late.Keys | Sort-Object) -join '|' }
}
# A Save-PinnedMembers row from a runtime-pins.json entry (url / pin of an archive if any, signer) and its file sets { <path> = [<source>, pin] }
function Get-PinnedRow($j, $sets) {
    $row = @{ Url = $j.url; Pin = $j.pin; Signer = $j.signer; Members = @{}; From = @{} }
    foreach ($f in @($sets | ForEach-Object { $_.PSObject.Properties })) { $row.Members[$f.Name] = $f.Value[1]; $row.From[$f.Name] = $f.Value[0] }
    $row
}
# A member of an LZMA 7z archive is unpacked by, in order: Windows' tar.exe (bsdtar, as Veyra does; reads 7z only where it was
# built with liblzma: this Windows 11 build's does; older Windows 10 / Server 2022 / Windows 11 builds are believed not to), an
# installed 7-Zip, else the official 7-Zip console extractor 7zr.exe (the 7-Zip project's GitHub release, which 7-zip.org links; pinned below, SHA-256 checked before it runs), fetched into the
# installer's staging folder, used only here and deleted afterwards; 7-Zip is never installed. PUSHMPC_RIFE_UNPACK and
# PUSHMPC_PLEX_UNPACK = tar|7zip|7zr force that one tool (tests and CI). A failure leaves RIFE unavailable or Plex as it was.
$SevenZr = @{ Url = 'https://github.com/ip7z/7zip/releases/download/26.06/7zr.exe'   # its banner: "7-Zip (r) 26.06 (x86)", 2026-11-06
              Pin = 'E80DB2DAD715A6C5ADABE292D31ED54E11F4E9B99CA349827B50573B175891BC 600064' }
$script:SevenZrDir = ''
# RIFE's two models (what they are for: pushmpc-install.ps1 Add-RifeRuntime's tables)
$RifeModels = @(
    @{ File = 'rife_v4.26.onnx'; Asset = 'rife_v4.26.7z'; Member = 'rife_v2/rife_v4.26.onnx'
       Url = 'https://github.com/AmusementClub/vs-mlrt/releases/download/external-models/rife_v4.26.7z'
       Sha256 = 'DFDABD84A2A3DB773F87604B8CC255E94A6A72F13550D910CCD3B4EE2606CD4F'   # 19,591,599 B
       Pin = 'AF25762DFEC02A4BBB949DECEA63988B01FA56C46C0FF9DC66AC8E2F12CBB661 22748049' }
    @{ File = 'rife_v4.22_lite.onnx'; Asset = 'rife_v4.22_lite.7z'; Member = 'rife_v2/rife_v4.22_lite.onnx'
       Url = 'https://github.com/AmusementClub/vs-mlrt/releases/download/external-models/rife_v4.22_lite.7z'
       Sha256 = 'E7C3872FD217663911F0B89A5940BDC314F5A061FD5FA8639FD1674D31D2F1CF'   # 16,745,789 B
       Pin = '2A1ECA144923E6F5D9B10C07F8355883361AE378D67539E50BBA1616EFFAA0CC 19539632' }
)
function Get-SevenZr {
    # the pinned official 7zr.exe in a private staging folder (fetched once per run; Remove-SevenZr deletes it); '' when unavailable
    if (-not $script:SevenZrDir) { $script:SevenZrDir = Join-Path $InstallDir ('staging\7zr-' + [guid]::NewGuid().ToString('N')) }
    $e = Join-Path $script:SevenZrDir '7zr.exe'
    if (Test-PinnedFile $e $SevenZr.Pin) { return $e }
    Step 'Downloading 7-Zip''s console extractor 7zr.exe to unpack a pinned archive (official release, pinned; removed afterwards)'
    $err = Save-PinnedUrl $SevenZr.Url $SevenZr.Pin $e
    if ($err) { Warn "7zr.exe: $err; not run"; return '' }
    return $e
}
function Remove-SevenZr {
    if ($script:SevenZrDir) { Remove-Item $script:SevenZrDir -Recurse -Force -ErrorAction SilentlyContinue; $script:SevenZrDir = '' }
}
function Expand-RifeModel($m, [string]$arc, [string]$out) { Expand-7zMember $arc $m.Member $out $m.Pin $env:PUSHMPC_RIFE_UNPACK }
# $member of the (already checked) archive $arc to $out; $pin: the member's own pin, '' = the archive's is enough; $only: one
# tool (tar | 7zip | 7zr). $true when $out is there. The caller ends with Remove-SevenZr.
function Expand-7zMember([string]$arc, [string]$member, [string]$out, [string]$pin, [string]$only) {
    $x = Join-Path $InstallDir ('staging\7z-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Force $x | Out-Null
    try {
        $ErrorActionPreference = 'Continue'   # Windows PowerShell 5.1 turns a native tool's stderr into a terminating error
        $force = $only.Trim().ToLowerInvariant()
        $f = Join-Path $x $member.Replace('/', '\')
        if (-not $force -or $force -eq 'tar') {
            try { & (Join-Path $env:SystemRoot 'System32\tar.exe') -xf $arc -C $x $member 2>&1 | Out-Null } catch { }
        }
        if (-not (Test-Path -LiteralPath $f) -and (-not $force -or $force -eq '7zip')) {
            $sz = @("$env:ProgramFiles\7-Zip\7z.exe", "${env:ProgramFiles(x86)}\7-Zip\7z.exe") | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
            if ($sz) { try { & $sz x -y "-o$x" $arc $member 2>&1 | Out-Null } catch { } }   # no -bso/-bsp: 7-Zip 9.20 lacks them
        }
        if (-not (Test-Path -LiteralPath $f) -and (-not $force -or $force -eq '7zr')) {
            $zr = Get-SevenZr
            if ($zr) { try { & $zr x -y -bso0 -bsp0 "-o$x" $arc $member 2>&1 | Out-Null } catch { } }
        }
        $ErrorActionPreference = 'Stop'
        if (-not $(if ($pin) { Test-PinnedFile $f $pin } else { Test-Path -LiteralPath $f -PathType Leaf })) { return $false }
        New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null
        Move-Item -LiteralPath $f $out -Force
        return $true
    } finally { $ErrorActionPreference = 'Stop'; Remove-Item $x -Recurse -Force -ErrorAction SilentlyContinue }
}
