<#
  engine-sdks.ps1: the SDK pins of the core build, read from the engine's own CI list at the pinned tag (sdk.source in
  scripts/engine-pin.json, today Veyra's scripts/ci/fetch-sdks.ps1), with sdk.overrides (by repository: a tag or a
  commit) and sdk.extra (pins that file does not have) from the pin file. The file is read as text, never run.
  Prints NAME=value lines in the names the core build uses (DLSS_TAG, NVCODEC_TAG, XESS_TAG, FFX2_TAG, AMF_COMMIT,
  CUDART_ZIP, FFX1_TAG, VCPKG_COMMIT, ...); -EnvFile also appends them to that file (GITHUB_ENV on CI).
    engine-sdks.ps1 -EngineRoot <engine tree> [-Pin <file>] [-EnvFile <file>]
  A repository the engine pins that has no name here is printed as SDK_<REPO>_COMMIT with a warning (a Veyra bump
  that adds an SDK shows up this way). Exit code 0 = all pins found, 1 = a pin is missing or the list cannot be read.
#>
param([Parameter(Mandatory)][string]$EngineRoot, [string]$Pin = '', [string]$EnvFile = '')
$ErrorActionPreference = 'Stop'
if (-not $Pin) { $Pin = Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) 'engine-pin.json' }
$p = Get-Content -LiteralPath $Pin -Raw | ConvertFrom-Json
function Fail([string]$m) { Write-Host "engine-sdks: $m"; exit 1 }

# repository -> the variable the core build reads (a tag when the build fetches by tag, the commit otherwise)
$names = [ordered]@{
    'NVIDIA/DLSS'                              = 'DLSS_TAG'
    'FFmpeg/nv-codec-headers'                  = 'NVCODEC_TAG'
    'intel/xess'                               = 'XESS_TAG'
    'GPUOpen-LibrariesAndSDKs/FidelityFX-SDK' = 'FFX2_TAG'
    'GPUOpen-LibrariesAndSDKs/AMF'             = 'AMF_COMMIT'
    'mbucchia/Optical-Flow-SDK'                = 'NVOF_COMMIT'
    'quietvoid/dovi_tool'                      = 'DOVI_COMMIT'
}

$src = "$($p.sdk.source)"
if (-not $src.StartsWith('engine:')) { Fail "sdk.source '$src' is not engine:<path>" }
$file = Join-Path $EngineRoot $src.Substring(7)
if (-not (Test-Path -LiteralPath $file)) { Fail "$file not found" }
$found = [ordered]@{}
foreach ($m in [regex]::Matches((Get-Content -LiteralPath $file -Raw), "@\{\s*Name\s*=\s*'([^']*)'\s*;\s*Repo\s*=\s*'([^']+)'\s*;\s*Commit\s*=\s*'([0-9a-f]{40})'\s*\}")) {
    $found[$m.Groups[2].Value] = @{ name = $m.Groups[1].Value; commit = $m.Groups[3].Value }
}
if (-not $found.Count) { Fail "no pins found in $file" }

$out = [ordered]@{ UPSTREAM_REPO = $p.engine.repository; UPSTREAM_TAG = $p.engine.tag }
$from = @{}
$ov = $p.sdk.overrides
foreach ($repo in @($names.Keys) + @($found.Keys | Where-Object { -not $names.Contains($_) })) {
    $n = if ($names.Contains($repo)) { $names[$repo] } else { 'SDK_' + ($repo -replace '[^A-Za-z0-9]', '_').ToUpperInvariant() + '_COMMIT' }
    $o = if ($ov) { $ov.PSObject.Properties[$repo] } else { $null }
    if ($o -and $o.Value.tag) { $out[$n] = $o.Value.tag; $from[$n] = 'override (tag)' }
    elseif ($o -and $o.Value.commit) { $out[$n] = $o.Value.commit; $from[$n] = 'override (commit)' }
    elseif ($found.Contains($repo)) { $out[$n] = $found[$repo].commit; $from[$n] = "engine ($($found[$repo].name))" }
    else { Fail "$repo ($n) is pinned neither by $src nor by sdk.overrides" }
    if (-not $names.Contains($repo)) { Write-Host "::warning::engine-sdks: $repo is new in $src (printed as $n; the core build does not fetch it)" }
}
foreach ($e in $p.sdk.extra.PSObject.Properties) { $out[$e.Name] = "$($e.Value)"; $from[$e.Name] = 'extra' }

foreach ($k in $out.Keys) {
    Write-Host ("  {0,-14} {1,-20} {2}" -f $k, $(if ($from[$k]) { $from[$k] } else { 'engine pin' }), $out[$k])
}
$lines = foreach ($k in $out.Keys) { "$k=$($out[$k])" }
if ($EnvFile) { $lines | Out-File -Append -Encoding utf8 $EnvFile }
$lines
exit 0
