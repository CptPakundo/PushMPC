<#
  xess-fetch.ps1: Intel's signed XeSS runtime DLLs from the Intel XeSS SDK 3.0.2 release (XeSS SR libxess.dll 2.0.2.68,
  XeSS frame generation libxess_fg.dll 1.3.1.78, XeLL libxell.dll 1.3.2.10), downloaded file by file from Intel's own
  repository (github.com/intel/xess, tag v3.0.2, bin/) and pinned by SHA-256 and size. PushMPC does not redistribute them.
  pushcore loads them from <runtime>\runtime_local\intel\experimental (the folder PushFPS's own XeSS presenter uses).
  Unlocks XessFg / XessSr (pushmpc/include/pushmpc/unlocks.h): pushcore runs their self-tests once per GPU and driver.

  pushmpc-install.ps1 calls this script (-Xess Auto = on an Intel GPU unless both unlocks are switched off; Yes = any GPU,
  XeSS runs on every Shader Model 6.4 GPU; No = never). The libxess_fg.dll build is also the one the MFG unlock (XeFG above
  4x) is audited for; another build keeps XeFG at the runtime's own multipliers.

  Checks before anything is installed: the SHA-256 and size pins, an Authenticode signature from Intel Corporation, the file
  versions below. Intel's terms ask that its licence and notices go with the files: LICENSE.txt and third-party-programs.txt
  of the same tag (pinned too) are installed into -Licenses (Setup: runtime\licenses\intel-xess).

    xess-fetch.ps1 -Dest <folder> [-Licenses <folder>] [-Cache <folder>] [-DryRun]
  Exit codes: 0 ok, 1 failure (the destination is left as it was).
#>
param(
    [Parameter(Mandatory = $true)][string]$Dest,
    [string]$Licenses = '',
    [string]$Cache = '',
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
# the pins (url, SHA-256 + size, file version, signer, notices): xess-pin.json beside this script, the one copy
$Pin = Get-Content (Join-Path $PSScriptRoot 'xess-pin.json') -Raw | ConvertFrom-Json
$Tag = $Pin.tag
function Get-Pinned($set) { foreach ($p in $set.PSObject.Properties) { $s, $n = "$($p.Value[1])" -split ' '; @{ Name = $p.Name; Url = $p.Value[0]; Sha = $s; Size = [long]$n; Version = "$($Pin.versions.($p.Name))" } } }
$Files = @(Get-Pinned $Pin.files); $Notices = @(Get-Pinned $Pin.notices)
function Die([string]$m) { Write-Host "xess: $m" -ForegroundColor Red; exit 1 }
if (-not "$($Pin.signer)".Trim()) { Die 'signer is empty in xess-pin.json' }   # an empty signer would pass the Subject match below
foreach ($f in $Files) { if (-not $f.Version) { Die "versions has no entry for $($f.Name)" } }
if (-not $Cache) { $Cache = Join-Path $env:LOCALAPPDATA "PushMPC\download\xess-$Tag" }
Write-Host "Intel XeSS SDK $Tag runtime DLLs -> $Dest"
if ($DryRun) { $Files | ForEach-Object { Write-Host "[dry run] $($_.Url) $($_.Size) $($_.Sha)" }; exit 0 }
New-Item -ItemType Directory -Force $Cache | Out-Null
$curl = Join-Path $env:SystemRoot 'System32\curl.exe'
foreach ($f in $Files) {
    $p = Join-Path $Cache $f.Name
    if (-not (Test-Path $p) -or (Get-FileHash $p -Algorithm SHA256).Hash -ne $f.Sha) {
        Write-Host "downloading $($f.Name) ($([math]::Round($f.Size / 1MB, 1)) MB)"
        if (Test-Path $curl) { & $curl -L --fail --retry 3 --retry-delay 5 -s -S -o $p $f.Url; if ($LASTEXITCODE -ne 0) { Die "download of $($f.Name) failed (curl $LASTEXITCODE)" } }
        else { Invoke-WebRequest -Uri $f.Url -OutFile $p -UseBasicParsing }
    }
    $i = Get-Item $p
    if ($i.Length -ne $f.Size -or (Get-FileHash $p -Algorithm SHA256).Hash -ne $f.Sha) { Remove-Item $p -Force; Die "$($f.Name) does not match its pin" }
    if ($i.VersionInfo.FileVersion -notlike "$($f.Version)*") { Die "$($f.Name) has version $($i.VersionInfo.FileVersion), expected $($f.Version)" }
    $sig = Get-AuthenticodeSignature -FilePath $p
    if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch [regex]::Escape($Pin.signer)) { Die "$($f.Name) is not validly signed by $($Pin.signer) ($($sig.Status))" }
}
foreach ($f in $Notices) {
    $p = Join-Path $Cache $f.Name
    if (-not (Test-Path $p) -or (Get-FileHash $p -Algorithm SHA256).Hash -ne $f.Sha) {
        if (Test-Path $curl) { & $curl -L --fail --retry 3 --retry-delay 5 -s -S -o $p $f.Url; if ($LASTEXITCODE -ne 0) { Die "download of $($f.Name) failed (curl $LASTEXITCODE)" } }
        else { Invoke-WebRequest -Uri $f.Url -OutFile $p -UseBasicParsing }
    }
    if ((Get-Item $p).Length -ne $f.Size -or (Get-FileHash $p -Algorithm SHA256).Hash -ne $f.Sha) { Remove-Item $p -Force; Die "$($f.Name) does not match its pin" }
}
New-Item -ItemType Directory -Force $Dest | Out-Null
foreach ($f in $Files) { Copy-Item (Join-Path $Cache $f.Name) (Join-Path $Dest $f.Name) -Force }
$lic = if ($Licenses) { $Licenses } else { $Dest }
New-Item -ItemType Directory -Force $lic | Out-Null
foreach ($f in $Notices) { Copy-Item (Join-Path $Cache $f.Name) (Join-Path $lic "XeSS-$($f.Name)") -Force }
Write-Host "xess: Intel XeSS SDK ${Tag}: XeSS SR 2.0.2.68, frame generation 1.3.1.78, XeLL 1.3.2.10 (pinned, Intel-signed) installed in $Dest"
exit 0
