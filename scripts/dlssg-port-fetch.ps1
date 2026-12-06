<#
  dlssg-port-fetch.ps1: DLSS frame generation for RTX 20 cards, through the community port sdli1995/dlssg_for_sm86
  (release 0.4.3-bugfix; its Turing kernels come from Coldwood1026/dlssg_for_sm75). PushMPC does not redistribute it: Setup
  downloads the pinned upstream release from GitHub, checks it, and keeps only what pushcore uses:
    dlssg_sm86\runtime\nvngx_dlssg.dll   NVIDIA's DLSS-G runtime 310.9.16.0, unmodified (NVIDIA-signed)
    dlssg_sm86\backend\sm86_backend.dll  the port's backend (MIT)
    dlssg_sm86\kernels\fg_kernels.dll    the port's kernel pack (SM75 / SM86 images)
    LICENSE.md, THIRD_PARTY_NOTICES.txt  the port's licence texts
  The upstream proxy (version.dll), its INI and the XeSS-FG / DLSS SR extras are not installed: pushcore loads the
  backend itself (pushmpc/src/PushCoreDlssgPort.h). Unlock name TuringDlssg (pushmpc/include/pushmpc/unlocks.h); the
  real self-test is pushcore's first DLSS-G open on the card (HKCU\Software\PushMPC\SelfTest\TuringDlssg).

  Checks (before anything is placed): the zip's size and SHA-256 (GitHub's asset digest), then each kept file's size and
  SHA-256, and NVIDIA's Authenticode signature on the runtime. The destination is replaced only when all pass.

    dlssg-port-fetch.ps1 -Dest <folder> [-Cache <folder>] [-DryRun]
  <folder> is the runtime's community folder: <runtime root>\runtime\experimental\community\dlssg-sm75.
  Exit codes: 0 ok, 1 failure (the destination is left as it was).
#>
param(
    [Parameter(Mandatory = $true)][string]$Dest,
    [string]$Cache = '',
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$Version = '0.4.3-bugfix'
$Url = "https://github.com/sdli1995/dlssg_for_sm86/releases/download/$Version/dlssg-release-$Version-x64.zip"
$ZipSize = 145648549
$ZipSha = 'E36771BE0C5E49B63CD54532D6ADCC99B285C1F8AB30CDCC8C2265F7E357AA44'
# the files kept (zip entry = path below the destination), pinned; the same pins as pushmpc/src/PushCoreDlssgPort.h
$Files = @(
    @{ Entry = 'dlssg_sm86/runtime/nvngx_dlssg.dll';   Size = 7506544;  Sha = 'CADEE1AA6DB3907BABDC3285DA2AEBC4553D92B89C38BA3EAE8ABD8BBA1BEA72'; Nvidia = $true },
    @{ Entry = 'dlssg_sm86/backend/sm86_backend.dll';  Size = 2794784;  Sha = '484EFF9962BF530BBF86090C8A54DABC0E5E3849618C78772B27ADB7CADEC9C0' },
    @{ Entry = 'dlssg_sm86/kernels/fg_kernels.dll';    Size = 19995936; Sha = 'E45559CE81282A0D6BDE0BD8771D401F6472B1FC353A99AAA87925E75F7CA949' },
    @{ Entry = 'LICENSE.md';                           Size = 1065;     Sha = '7537220F50C6430D953EDA8BFF01F0817014E604CB3607F3B62C786D070D8570' },
    @{ Entry = 'THIRD_PARTY_NOTICES.txt';              Size = 11299;    Sha = '4963071AAD4988B4B2323A35EB36AE0FBB23FABA3D50BE03CF0D85313F5206B9' }
)
function Die([string]$m) { Write-Host "dlssg-port: $m" -ForegroundColor Red; exit 1 }
if (-not $Cache) { $Cache = Join-Path $env:LOCALAPPDATA "PushMPC\download\dlssg-port-$Version" }
Write-Host "RTX 20 DLSS-G port $Version (sdli1995/dlssg_for_sm86) -> $Dest"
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
    if ($f.Nvidia) {
        $sig = Get-AuthenticodeSignature -FilePath $p
        if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch 'O=NVIDIA Corporation') {
            Remove-Item -LiteralPath $tmp -Recurse -Force; Die "$($f.Entry) is not validly signed by NVIDIA ($($sig.Status))"
        }
    }
}
if (Test-Path -LiteralPath $Dest) { Remove-Item -LiteralPath $Dest -Recurse -Force }
Move-Item -LiteralPath $tmp $Dest
Write-Host "dlssg-port: $Version installed in $Dest (pinned; NVIDIA's runtime 310.9.16.0 signed by NVIDIA)"
exit 0
