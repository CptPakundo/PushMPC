<#
.SYNOPSIS
  No-GPU check of the community DLSS-G port's one pin source, scripts\dlssg-port-pin.json (read by the fetch script and
  the installer; pushcore's constants are generated from it at build): the port runs on the runtime package's dlssg-lite
  DLSS-G runtime, so the JSON's runtime pin must be the installer's pin-table entry for that file. Exit 0 = the same;
  1 = not (printed).

.EXAMPLE
  .\dlssg-port-pins.ps1 [-PinFile <json>]
#>
param([string]$PinFile = '')
$ErrorActionPreference = 'Stop'
if (-not $PinFile) { $PinFile = Join-Path $PSScriptRoot '..\scripts\dlssg-port-pin.json' }   # (one pattern: Windows PowerShell 5.1 leaves $PSScriptRoot empty in an advanced script's param block)
$pin = Get-Content -LiteralPath $PinFile -Raw | ConvertFrom-Json
$key = 'runtime\experimental\' + ($pin.runtime.path -replace '/', '\')
$want = "$($pin.runtime.sha256) $($pin.runtime.size)"
$inst = Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\scripts\pushmpc-install.ps1') -Raw
$got = [regex]::Match($inst, "'$([regex]::Escape($key))' = '([^']+)'").Groups[1].Value
if ($got -cne $want) { Write-Host "MISMATCH ${key}: dlssg-port-pin.json '$want', the installer's pin table '$got'" -ForegroundColor Red; exit 1 }
Write-Host "pins consistent: $key $want" -ForegroundColor Green
exit 0
