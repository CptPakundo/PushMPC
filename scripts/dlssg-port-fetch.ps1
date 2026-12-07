<#
  dlssg-port-fetch.ps1: DLSS frame generation for RTX 20 / GTX 16 / RTX 30 cards, through the community port
  sdli1995/dlssg_for_sm86 (its Turing kernels come from Coldwood1026/dlssg_for_sm75). PushMPC does not redistribute it:
  Setup downloads the upstream release pinned in dlssg-port-pin.json from GitHub, checks it, and keeps only the port's
  own files (the pin's backend, kernels and texts):
    dlssg_sm86\backend\sm86_backend.dll  the port's backend (MIT)
    dlssg_sm86\kernels\fg_kernels.dll    the port's kernel pack (SM75 / SM86 images)
    LICENSE.md, THIRD_PARTY_NOTICES.txt  the port's licence texts
  NVIDIA's DLSS-G runtime the port runs on is not taken from the zip: it is the runtime package's dlssg-lite copy (the same
  file, the pin's runtime). The upstream proxy (version.dll), its INI and the XeSS-FG / DLSS SR extras are not installed:
  pushcore loads the backend itself (pushmpc/src/PushCoreDlssgPort.h). The real self-test is pushcore's first DLSS-G open.

  Checks (before anything is placed): the zip's size and SHA-256 (GitHub's asset digest), then each kept file's size and
  SHA-256. The destination is replaced only when all pass.

    dlssg-port-fetch.ps1 -Dest <folder> [-Cache <folder>] [-PinFile <json>] [-DryRun]
  <folder> is the runtime's community folder: <runtime root>\runtime\experimental\community\dlssg-sm75.
  Exit codes: 0 ok, 1 failure (the destination is left as it was).
#>
param(
    [Parameter(Mandatory = $true)][string]$Dest,
    [string]$Cache = '',
    [string]$PinFile = '',
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
if (-not $PinFile) { $PinFile = Join-Path $PSScriptRoot 'dlssg-port-pin.json' }   # (Windows PowerShell 5.1 leaves $PSScriptRoot empty in this param block)
$Pin = Get-Content -LiteralPath $PinFile -Raw | ConvertFrom-Json
$Version = $Pin.version
$Url = $Pin.zip.url
$ZipSize = [long]$Pin.zip.size
$ZipSha = $Pin.zip.sha256
$Files = @($Pin.backend, $Pin.kernels) + @($Pin.texts) | ForEach-Object { @{ Entry = $_.path; Size = [long]$_.size; Sha = $_.sha256 } }
function Die([string]$m) { Write-Host "dlssg-port: $m" -ForegroundColor Red; exit 1 }
if (-not $Cache) { $Cache = Join-Path $env:LOCALAPPDATA "PushMPC\download\dlssg-port-$Version" }
Write-Host "DLSS-G port $Version ($($Pin.repo)) -> $Dest"
if ($DryRun) {
    Write-Host "[dry run] $Url $ZipSize $ZipSha"
    $Files | ForEach-Object { Write-Host "[dry run]   $($_.Entry) $($_.Size) $($_.Sha)" }
    exit 0
}
New-Item -ItemType Directory -Force $Cache | Out-Null
$zip = Join-Path $Cache "dlssg-release-$Version-x64.zip"
$okZip = { (Test-Path -LiteralPath $zip) -and (Get-Item -LiteralPath $zip).Length -eq $ZipSize -and (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -eq $ZipSha }
if (-not (& $okZip)) {
    Write-Host "downloading $Url"
    $curl = Join-Path $env:SystemRoot 'System32\curl.exe'
    if (Test-Path $curl) { & $curl -L --fail --retry 3 --retry-delay 5 -s -S -o $zip $Url; if ($LASTEXITCODE -ne 0) { Die "download failed (curl $LASTEXITCODE)" } }
    else { Invoke-WebRequest -Uri $Url -OutFile $zip -UseBasicParsing }
    if (-not (& $okZip)) { Remove-Item -LiteralPath $zip -Force -ErrorAction SilentlyContinue; Die "the download does not match its pin (size $ZipSize, SHA-256 $ZipSha)" }
}
# extract only the pinned entries into a fresh folder next to the destination, check them, then swap it in
Add-Type -AssemblyName System.IO.Compression.FileSystem
$parent = Split-Path -Parent $Dest
New-Item -ItemType Directory -Force $parent | Out-Null
$tmp = "$Dest.new"
if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Recurse -Force }
New-Item -ItemType Directory -Force $tmp | Out-Null
$z = [System.IO.Compression.ZipFile]::OpenRead($zip)
try {
    foreach ($f in $Files) {
        $e = $z.GetEntry($f.Entry)
        if (-not $e) { Die "the release has no $($f.Entry)" }
        $out = Join-Path $tmp ($f.Entry -replace '/', '\')
        New-Item -ItemType Directory -Force (Split-Path -Parent $out) | Out-Null
        [System.IO.Compression.ZipFileExtensions]::ExtractToFile($e, $out, $true)
    }
} finally { $z.Dispose() }
foreach ($f in $Files) {
    $p = Join-Path $tmp ($f.Entry -replace '/', '\')
    if ((Get-Item -LiteralPath $p).Length -ne $f.Size -or (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash -ne $f.Sha) {
        Remove-Item -LiteralPath $tmp -Recurse -Force; Die "$($f.Entry) does not match its pin"
    }
}
if (Test-Path -LiteralPath $Dest) { Remove-Item -LiteralPath $Dest -Recurse -Force }
Move-Item -LiteralPath $tmp $Dest
Write-Host "dlssg-port: $Version installed in $Dest (pinned; it runs on the dlssg-lite DLSS-G runtime $($Pin.runtime.version))"
exit 0
