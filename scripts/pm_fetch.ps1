# The scripts' one way to a pinned download: hash and pin check, download, a member out of a .7z archive. (Every optional part and the
# video engines' files come through the component engine, PushMpcUpdater.exe --components, not through this.)
# Dot-source it after the caller has set $InstallDir (staging; Get-SevenZr and Expand-7zMember only) and, optionally, $Machine
# (quiet curl). Loaded by scripts/pushmpc-install.ps1 (beside it in every package, as pm_names.ps1), by pushmpc-plex.ps1 (which
# travels in the same folder) and by the workflows that check the pins with the installer's own code (pins.yml,
# vendor.yml, checks.yml).
if (-not (Get-Command Step -ErrorAction SilentlyContinue)) { function Step([string]$t) { Write-Host "  $t" } }   # the installer brings its own
if (-not (Get-Command Warn -ErrorAction SilentlyContinue)) { function Warn([string]$t) { Write-Host "    $t" } }
# A file of the lists part (the pins), the one lookup: $ListsDir (the updater names the release's own), else the part beside this one's
# folder (<install or stage>\lists, so a script reads the lists of its own release), else the folder of this file (a source checkout)
function Get-ListFile([string]$name) {
    foreach ($d in @($ListsDir, (Join-Path (Split-Path $PSScriptRoot) 'lists'), $PSScriptRoot)) { if ($d -and (Test-Path -LiteralPath (Join-Path $d $name))) { return (Join-Path $d $name) } }
    throw "$name is missing (lists part): run the Setup again"
}
# .NET looks for a relative path from the process's folder, PowerShell from its own: every path that goes to .NET here is made whole first
function Get-FullPath([string]$path) { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($path) }
function Get-Sha256([string]$path) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $s = [System.IO.File]::OpenRead((Get-FullPath $path))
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
# The ONE way a .zip is unpacked, into a folder of its own ($to: made new, what an older run left there goes). By .NET itself: Windows PowerShell
# started below PowerShell 7 gets that one's Archive module, which calls what .NET Framework does not have.
function Expand-Zip([string]$zip, [string]$to) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    if (Test-Path -LiteralPath $to) { Remove-Item -LiteralPath $to -Recurse -Force }
    [IO.Compression.ZipFile]::ExtractToDirectory((Get-FullPath $zip), (Get-FullPath $to))
}
# ---- Microsoft's Visual C++ runtime, beside every DLL that needs it. ONNX Runtime, NVIDIA's and AMD's DLLs and VapourSynth are
# loaded from their own folders, where Windows looks beside the DLL and in System32, and a clean Windows has no such files.
$VcRuntimeName = '^(msvcp|vcruntime|concrt|vccorlib|vcomp)\d+(_\w+)?\.dll$'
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
        [pscustomobject]@{ Arch = $arch; Needs = @($names | Where-Object { $_ -match $VcRuntimeName } | ForEach-Object { $_.ToLowerInvariant() } | Sort-Object -Unique) }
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
# A member of an LZMA 7z archive is unpacked by, in order: Windows' tar.exe (bsdtar, as Veyra does; reads 7z only where it was
# built with liblzma: this Windows 11 build's does; older Windows 10 / Server 2022 / Windows 11 builds are believed not to), an
# installed 7-Zip, else the official 7-Zip console extractor 7zr.exe (pm_names.ps1 $PmUnpacker; SHA-256 checked before it runs), fetched into the
# installer's staging folder, used only here and deleted afterwards; 7-Zip is never installed.
# PUSHMPC_PLEX_UNPACK = tar|7zip|7zr forces that one tool (tests and CI). A failure leaves Plex as it was.
if (-not (Get-Variable PmUnpacker -ErrorAction SilentlyContinue)) { . (Join-Path $PSScriptRoot 'pm_names.ps1') }   # beside this script in every package and in the repository
$script:SevenZrDir = ''
function Get-SevenZr {
    # the pinned official 7zr.exe in a private staging folder (fetched once per run; Remove-SevenZr deletes it); '' when unavailable
    if (-not $script:SevenZrDir) { $script:SevenZrDir = Join-Path $InstallDir ('staging\7zr-' + [guid]::NewGuid().ToString('N')) }
    $e = Join-Path $script:SevenZrDir '7zr.exe'
    if (Test-PinnedFile $e $PmUnpacker.Pin) { return $e }
    Step 'Downloading 7-Zip''s console extractor 7zr.exe to unpack a pinned archive (official release, pinned; removed afterwards)'
    $err = Save-PinnedUrl $PmUnpacker.Url $PmUnpacker.Pin $e
    if ($err) { Warn "7zr.exe: $err; not run"; return '' }
    return $e
}
function Remove-SevenZr {
    if ($script:SevenZrDir) { Remove-Item $script:SevenZrDir -Recurse -Force -ErrorAction SilentlyContinue; $script:SevenZrDir = '' }
}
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
