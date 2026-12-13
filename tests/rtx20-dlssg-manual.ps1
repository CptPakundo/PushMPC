<#
.SYNOPSIS
  Manual check of DLSS frame generation on a GeForce RTX 20 or GTX 16 card (unlock TuringDlssg, the community port
  sdli1995/dlssg_for_sm86), for RTX 20 owners, and GTX 1650 / 1660 owners (unproven there: the self-test decides).

.DESCRIPTION
  Setup downloads the port on RTX 20 cards (Add-DlssgPort in scripts/pushmpc-install.ps1). pushcore runs its self-test the first time
  a video plays with DLSS-G on this card and driver: the port installs, DLSS-G starts and 240 generated frames come out
  valid = pass; anything else = fail, and PushMPC falls back to PushFlow / NVIDIA optical flow / FSR frame generation.

  Steps:
    1. Run this script once with -Before: it shows the card, the port's files and the current self-test state.
    2. In MPC-HC, open a 24 or 30 fps video, PushMPC's settings: frame generation method DLSS-G (or Auto), multiplier
       2x or more; play at least 30 seconds.
    3. Run this script again (no switch): it prints the self-test result, what pushcore chose, and the port's log.
  Paste the whole output into the issue (no personal data: adapter name, device ID, driver version, log lines only).

  Undo / switch off: HKCU\Software\PushMPC\Unlocks  TuringDlssg (DWORD) = 0, or PUSHMPC_DISABLE_TURINGDLSSG=1. To test
  again, delete HKCU\Software\PushMPC\SelfTest\TuringDlssg.

.PARAMETER Root
  PushMPC's install folder (default %LOCALAPPDATA%\PushMPC).
#>
param(
    [string]$Root = (Join-Path $env:LOCALAPPDATA 'PushMPC'),
    [switch]$Before
)
$ErrorActionPreference = 'Stop'
$gpu = Get-CimInstance Win32_VideoController | Where-Object { $_.PNPDeviceID -match 'VEN_10DE' } | Select-Object -First 1
if (-not $gpu) { Write-Host 'No NVIDIA GPU found.' -ForegroundColor Red; exit 1 }
$dev = if ("$($gpu.PNPDeviceID)" -match 'DEV_([0-9A-Fa-f]{4})') { $Matches[1] } else { '?' }
Write-Host ("GPU: {0}  device {1}  driver {2}" -f $gpu.Name, $dev, $gpu.DriverVersion)
$rtx30 = $gpu.Name -match 'RTX 30|RTX A'
if ($rtx30) { Write-Host 'RTX 30: the port runs next to DlssgTransfusion; PushMPC tries it after Transfusion has run once (force it with HKCU\Software\PushMPC\Unlocks AmpereDlssg = 1). Records: HKCU\Software\PushMPC\DlssgRoute.' -ForegroundColor Yellow }
elseif ($gpu.Name -notmatch 'RTX 20|TITAN RTX|Quadro RTX|GTX 16|GTX 1650|GTX 1660') { Write-Host 'Note: this is not an RTX 20, GTX 16 or RTX 30 card; the port is used on those only.' -ForegroundColor Yellow }

$backend = @(Get-ChildItem -LiteralPath $Root -Recurse -Filter 'sm86_backend.dll' -ErrorAction SilentlyContinue | Where-Object { $_.FullName -match '\\community\\dlssg-sm75\\dlssg_sm86\\backend\\' })
if (-not $backend.Count) { Write-Host "The port is not installed under $Root (Setup fetches it on RTX 20 cards; check Setup's output)." -ForegroundColor Red; exit 1 }
$port = $backend[0].Directory.Parent.Parent.FullName
Write-Host "Port folder: $port"
# the pins, from Setup's copies in the filter folder (the repository's scripts folder second): the port's own files in
# dlssg-port-pin.json; the DLSS-G runtime it runs on (the package's dlssg-lite copy) is its NVIDIA row in runtime-pins.json
$pins = foreach ($n in 'dlssg-port-pin.json', 'runtime-pins.json') {
    $p = @((Join-Path $Root "routes\dshow\$n"), (Join-Path $PSScriptRoot "..\scripts\$n")) | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if (-not $p) { Write-Host "$n not found (filter folder or the repository's scripts folder)." -ForegroundColor Red; exit 1 }
    Get-Content -LiteralPath $p -Raw | ConvertFrom-Json
}
$pin = $pins[0]
$rt = "$($pins[1].NVIDIA.('runtime/experimental/' + $pin.runtime.path))".Split(' ')[0]   # '<SHA-256> <size>'; no row = BAD below
$exp = Split-Path -Parent (Split-Path -Parent $port)   # <runtime>\experimental: the port is in its community\dlssg-sm75
foreach ($f in @(@{ P = Join-Path $exp $pin.runtime.path; Name = $pin.runtime.path; Sha = $rt }, @{ P = Join-Path $port $pin.backend.path; Name = $pin.backend.path; Sha = $pin.backend.sha256 }, @{ P = Join-Path $port $pin.kernels.path; Name = $pin.kernels.path; Sha = $pin.kernels.sha256 })) {
    $ok = $f.Sha -and (Test-Path -LiteralPath $f.P) -and (Get-FileHash -LiteralPath $f.P -Algorithm SHA256).Hash -eq $f.Sha
    Write-Host ("  {0} {1}" -f $(if ($ok) { 'ok  ' } else { 'BAD ' }), $f.Name)
}

$unlock = if ($rtx30) { 'AmpereDlssg' } else { 'TuringDlssg' }
$key = "HKCU:\Software\PushMPC\SelfTest\$unlock"
$st = Get-ItemProperty -LiteralPath $key -ErrorAction SilentlyContinue
$mode = (Get-ItemProperty 'HKCU:\Software\PushMPC\Unlocks' -Name $unlock -ErrorAction SilentlyContinue).$unlock
Write-Host ("Unlock {0}: {1}" -f $unlock, $(if ($null -eq $mode) { 'Auto' } elseif ($mode -eq 0) { 'off' } else { 'forced on' }))
if ($st) { Write-Host ("Self-test: {0}  key {1}  {2}  {3}{4}" -f $st.Result, $st.Key, $st.When, $st.Reason, $(if ($st.Running) { "  (running: $($st.Running))" } else { '' })) }
else { Write-Host 'Self-test: not run yet' }
if ($rtx30) {
    foreach ($r in 'Transfusion', 'Port') {
        $rec = Get-ItemProperty -LiteralPath "HKCU:\Software\PushMPC\DlssgRoute\$r" -ErrorAction SilentlyContinue
        if ($rec) { Write-Host ("Backend {0}: runs {1}, fails {2}, crashes {3}, {4} ms per generated frame at 4K" -f $r, $rec.Runs, $rec.Fails, $rec.Crashes, $rec.MsPerGen) }
        else { Write-Host "Backend ${r}: no record yet" }
    }
}
if ($Before) { Write-Host "`nNow play a video with DLSS-G (or Auto) at 2x or more for 30 seconds, then run this script again without -Before."; exit 0 }

$logs = @(Get-ChildItem -LiteralPath $Root -Recurse -Include '*.log' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 20)
Write-Host "`n=== pushcore lines ==="
foreach ($l in $logs) {
    Select-String -LiteralPath $l.FullName -Pattern 'TuringDlssg|dlssg-port|RTX 20 DLSS-G|frame generation fallback|DLSS-G did not start' -ErrorAction SilentlyContinue |
        Select-Object -Last 15 | ForEach-Object { Write-Host "$($l.Name): $($_.Line)" }
}
$portLog = $logs | Where-Object { $_.Name -eq 'dlssg-port.log' } | Select-Object -First 1
if ($portLog) { Write-Host "`n=== the port's log (last 40 lines) ==="; Get-Content -LiteralPath $portLog.FullName -Tail 40 | ForEach-Object { Write-Host $_ } }
if ($st -and $st.Result -eq 'pass') { Write-Host "`nPASS: DLSS-G runs on this card; Auto uses it where it fits the frame budget." -ForegroundColor Green; exit 0 }
if ($st -and $st.Result -eq 'fail') { Write-Host "`nFAIL: $($st.Reason). PushMPC uses the next method on this card." -ForegroundColor Red; exit 1 }
Write-Host "`nNo result yet: play a video with DLSS-G at 2x or more for at least 30 seconds." -ForegroundColor Yellow
exit 2
