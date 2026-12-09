<#
  engine-sdks.ps1: the ONE SDK-resolution step of the core build (CI and local builds alike). The SDK pins are read from
  the engine's own CI list at the pinned tag (sdk.source in scripts/engine-pin.json, today Veyra's
  scripts/ci/fetch-sdks.ps1; the file is read as text, never run), with sdk.overrides (by repository: a commit; only for
  what the engine does not pin right) and sdk.extra (pins that file does not have) from the pin file.
  Prints NAME=value lines (DLSS_COMMIT, NVCODEC_COMMIT, XESS_COMMIT, FFX2_COMMIT, AMF_COMMIT, ..., CUDART_ZIP, FFX1_TAG,
  VCPKG_COMMIT); without -EngineRoot only the pin file's own sources instead (today mpcvr: MPCVR_COMMIT, the filter build's
  MPC Video Renderer source). -EnvFile also appends them to that file (GITHUB_ENV on CI, the build tree's sdk.env locally).
  -FetchTo <dir>: also fetches every SDK the core build takes from the engine pins, by commit (git fetch of the exact
  commit, checked), into <dir>\sdk-<name>-<version>, one folder per version: a folder that exists is used as it is, never
  overwritten (a new pin = a new folder); an archive pin in sdk.extra (<NAME>_ZIP) is unpacked the same way. Adds
  <NAME>_ROOT=<folder the core build points CMake at> lines. An own source goes into <dir>\<key>-<commit8> with its
  submodule at the recorded commit; PUSHMPC_<NAME>_DIR (e.g. PUSHMPC_MPCVR_DIR) names a checkout of your own instead. Every
  folder must hold the pinned commit, a full (own source) one also no local changes, else exit 1.
    engine-sdks.ps1 [-EngineRoot <engine tree>] [-Pin <file>] [-EnvFile <file>] [-FetchTo <dir>]
  A repository the engine pins that has no name here is printed as SDK_<REPO>_COMMIT with a warning (a Veyra bump
  that adds an SDK shows up this way). Exit code 0 = all pins found (and fetched), 1 = otherwise.
#>
param([string]$EngineRoot = '', [string]$Pin = '', [string]$EnvFile = '', [string]$FetchTo = '')
$ErrorActionPreference = 'Stop'
if (-not $Pin) { $Pin = Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) 'engine-pin.json' }
$p = Get-Content -LiteralPath $Pin -Raw | ConvertFrom-Json
function Fail([string]$m) { Write-Host "engine-sdks: $m"; exit 1 }

# repository -> the variable the core build reads, and (for what -FetchTo fetches) the folder name, the paths the core
# build needs from the repository (sparse checkout) and the root below the folder that CMake is pointed at
$names = [ordered]@{
    'NVIDIA/DLSS'                              = @{ v = 'DLSS';    dir = 'dlss';    paths = @('include', 'lib/Windows_x86_64/x64'); root = '' }
    'FFmpeg/nv-codec-headers'                  = @{ v = 'NVCODEC'; dir = 'nvcodec'; paths = @('include'); root = '' }
    'intel/xess'                               = @{ v = 'XESS';    dir = 'xess';    paths = @('inc'); root = '' }
    'GPUOpen-LibrariesAndSDKs/FidelityFX-SDK' = @{ v = 'FFX2';    dir = 'ffx2';    paths = @('Kits/FidelityFX/api/include', 'Kits/FidelityFX/framegeneration/include', 'Kits/FidelityFX/upscalers/include'); root = 'Kits/FidelityFX' }
    'GPUOpen-LibrariesAndSDKs/AMF'             = @{ v = 'AMF';     dir = 'amf';     paths = @('amf/public/include'); root = 'amf/public' }
    'mbucchia/Optical-Flow-SDK'                = @{ v = 'NVOF' }
    'quietvoid/dovi_tool'                      = @{ v = 'DOVI' }
}
# the pin file's own sources (key in engine-pin.json -> variable, the submodule the build needs), full checkouts
$own = [ordered]@{ mpcvr = @{ v = 'MPCVR'; sub = 'external/BaseClasses' } }

$src = "$($p.sdk.source)"
$found = [ordered]@{}
if ($EngineRoot) {
    if (-not $src.StartsWith('engine:')) { Fail "sdk.source '$src' is not engine:<path>" }
    $file = Join-Path $EngineRoot $src.Substring(7)
    if (-not (Test-Path -LiteralPath $file)) { Fail "$file not found" }
    foreach ($m in [regex]::Matches((Get-Content -LiteralPath $file -Raw), "@\{\s*Name\s*=\s*'([^']*)'\s*;\s*Repo\s*=\s*'([^']+)'\s*;\s*Commit\s*=\s*'([0-9a-f]{40})'\s*\}")) {
        $found[$m.Groups[2].Value] = @{ name = $m.Groups[1].Value; commit = $m.Groups[3].Value }
    }
    if (-not $found.Count) { Fail "no pins found in $file" }
}

# one SDK at its commit into <FetchTo>\sdk-<dir>-<version> (version = the first dotted number of the engine's name for
# it, else the short commit); fetched into a temporary folder and renamed, so a cut-off fetch never leaves a used folder
function Get-Sdk([string]$Repo, [hashtable]$d, [string]$Commit, [string]$Label) {
    $ver = if ($Label -match '\d+(\.\d+)+') { $Matches[0] } else { $Commit.Substring(0, 12) }
    $dir = if ($d.at) { $d.at } elseif ($d.name) { Join-Path $FetchTo $d.name } else { Join-Path $FetchTo "sdk-$($d.dir)-$ver" }
    if (-not (Test-Path -LiteralPath $dir)) {
        if ($d.at) { Fail "PUSHMPC_$($d.v)_DIR=$dir does not exist" }
        $tmp = "$dir.part"
        if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Recurse -Force }
        $env:GIT_LFS_SKIP_SMUDGE = '1'
        git init -q $tmp; git -C $tmp remote add origin "https://github.com/$Repo.git"
        git -C $tmp fetch -q --depth 1 --filter=blob:none origin $Commit
        if ($LASTEXITCODE -ne 0) { Fail "fetch of $Repo $Commit failed" }
        if ($d.paths) { git -C $tmp sparse-checkout set @($d.paths) }
        git -C $tmp -c advice.detachedHead=false -c core.autocrlf=false -c core.eol=lf checkout -q FETCH_HEAD
        if ($LASTEXITCODE -ne 0) { Fail "checkout of $Repo $Commit failed" }
        if ($d.sub) { git -C $tmp submodule update -q --init --depth 1 $d.sub; if ($LASTEXITCODE -ne 0) { Fail "submodule $($d.sub) of $Repo failed" } }
        Rename-Item -LiteralPath $tmp -NewName (Split-Path -Leaf $dir)
        Write-Host "engine-sdks: fetched $Repo $Commit -> $dir"
    }
    $head = "$(git -C $dir rev-parse HEAD)".Trim()
    if ($head -ne $Commit) { Fail "$dir holds $Repo '$head', not the commit pinned in engine-pin.json ($Commit)" }
    if (-not $d.dir) {
        if ($d.sub -and -not (Get-ChildItem -LiteralPath (Join-Path $dir $d.sub) -File -ErrorAction SilentlyContinue)) { Fail "$dir\$($d.sub) is empty (submodule not checked out)" }
        if ("$(git -C $dir status --porcelain --untracked-files=no)") { Fail "$dir has local changes (git status); the build takes only the pinned commit as it is" }
    }
    if ($d.root) { Join-Path $dir $d.root } else { $dir }
}

$out = [ordered]@{}
$from = @{}
foreach ($k in @(if (-not $EngineRoot) { $own.Keys })) {
    $d = $own[$k]; $c = "$($p.$k.commit)"; $n = "$($d.v)_COMMIT"
    if ($c -notmatch '^[0-9a-f]{40}$') { Fail "$k.commit in the pin file is not a 40-digit commit" }
    $out[$n] = $c; $from[$n] = 'pin file'
    $d.at = [Environment]::GetEnvironmentVariable("PUSHMPC_$($d.v)_DIR"); $d.name = "$k-$($c.Substring(0, 8))"
    if ($FetchTo -or $d.at) { $out["$($d.v)_ROOT"] = (Get-Sdk $p.$k.repository $d $c '') -replace '\\', '/'; $from["$($d.v)_ROOT"] = 'fetched' }
}
if ($EngineRoot) { $out['UPSTREAM_REPO'] = $p.engine.repository; $out['UPSTREAM_TAG'] = $p.engine.tag }
$ov = $p.sdk.overrides
foreach ($repo in @(if ($EngineRoot) { @($names.Keys) + @($found.Keys | Where-Object { -not $names.Contains($_) }) })) {
    $d = if ($names.Contains($repo)) { $names[$repo] } else { @{ v = 'SDK_' + ($repo -replace '[^A-Za-z0-9]', '_').ToUpperInvariant() } }
    $n = "$($d.v)_COMMIT"
    $o = if ($ov) { $ov.PSObject.Properties[$repo] } else { $null }
    if ($o -and $o.Value.commit) { $out[$n] = $o.Value.commit; $from[$n] = 'override'; $label = "$($o.Value.version)" }
    elseif ($found.Contains($repo)) { $out[$n] = $found[$repo].commit; $from[$n] = "engine ($($found[$repo].name))"; $label = $found[$repo].name }
    else { Fail "$repo ($n) is pinned neither by $src nor by sdk.overrides (by commit)" }
    if (-not $names.Contains($repo)) { Write-Host "::warning::engine-sdks: $repo is new in $src (printed as $n; the core build does not fetch it)" }
    if ($FetchTo -and $d.dir) { $out["$($d.v)_ROOT"] = (Get-Sdk $repo $d $out[$n] $label) -replace '\\', '/'; $from["$($d.v)_ROOT"] = 'fetched' }
}
foreach ($e in @(if ($EngineRoot) { $p.sdk.extra.PSObject.Properties })) {
    $out[$e.Name] = "$($e.Value)"; $from[$e.Name] = 'extra'
    # an archive pin (<NAME>_ZIP, today CUDART_ZIP): its one top folder into <FetchTo>\sdk-<name>-<version> as <NAME>_ROOT
    if (-not ($FetchTo -and $e.Name -match '^(.+)_ZIP$')) { continue }
    $n = $Matches[1]; $leaf = Split-Path -Leaf "$($e.Value)"
    if ($leaf -notmatch '\d+(\.\d+)+') { Fail "$($e.Name): no version in $leaf" }
    $dir = Join-Path $FetchTo "sdk-$($n.ToLowerInvariant())-$($Matches[0])"
    if (-not (Test-Path -LiteralPath $dir)) {
        $tmp = "$dir.part"
        if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Recurse -Force }
        New-Item -ItemType Directory -Path $tmp | Out-Null
        curl.exe -sSfL "$($e.Value)" -o "$tmp\a.zip"
        if ($LASTEXITCODE -ne 0) { Fail "download of $($e.Value) failed" }
        Expand-Archive -LiteralPath "$tmp\a.zip" -DestinationPath "$tmp\x"
        $top = @(Get-ChildItem -LiteralPath "$tmp\x" -Directory)
        if ($top.Count -ne 1) { Fail "$leaf has $($top.Count) top folders, expected 1" }
        Move-Item -LiteralPath $top[0].FullName -Destination $dir; Remove-Item -LiteralPath $tmp -Recurse -Force
        Write-Host "engine-sdks: fetched $leaf -> $dir"
    }
    if ($n -eq 'CUDART' -and -not (Test-Path -LiteralPath "$dir\include\cuda.h")) { Fail "$dir has no include\cuda.h" }
    $out["$($n)_ROOT"] = $dir -replace '\\', '/'; $from["$($n)_ROOT"] = 'fetched'
}

foreach ($k in $out.Keys) {
    Write-Host ("  {0,-14} {1,-20} {2}" -f $k, $(if ($from[$k]) { $from[$k] } else { 'engine pin' }), $out[$k])
}
$lines = foreach ($k in $out.Keys) { "$k=$($out[$k])" }
if ($EnvFile) { $lines | Out-File -Append -Encoding utf8 $EnvFile }
$lines
exit 0
