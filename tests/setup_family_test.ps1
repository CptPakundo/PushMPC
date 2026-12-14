# setup_family_test.ps1: Setup's GPU family per adapter name agrees with the core's family rule (logic/auto/caps.h FamilyOf, the one
# table schema/gpu.json; expected values = the core's answer); the add-ons Setup fetches per adapter are the component engine's plan
# (PushMpcUpdater.exe --components plan, -UpdaterExe), and without that exe Setup stops; a runtime that lacks only wanted add-ons is
# current for its package part (they are then a small fetch, not a rebuild); a first install's No is kept for a Repair (the engine's by:user
# records, written as install does in a temp folder) and state.json's old FSR SDK choice migrates to one only when made on AMD. The one home of "Setup's family per name" (test-autoplan
# checks the routes per family). Exit 0 all rows pass, 1 a row fails.
# Run: powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\setup_family_test.ps1 -UpdaterExe <PushMpcUpdater.exe> (reads only)
param([Parameter(Mandatory)][string]$UpdaterExe)
$ErrorActionPreference = 'Stop'
$scripts = Join-Path (Split-Path -Parent $PSScriptRoot) 'scripts'
. (Join-Path $scripts 'pm_names.ps1'); . (Join-Path $scripts 'pm_gpu.ps1'); . (Join-Path $scripts 'pm_install.ps1'); $pinsJson = Read-Json (Join-Path $scripts 'runtime-pins.json')   # as Setup loads them
$names = @(   # adapter name (as Win32_VideoController reports it), PCI vendor id, the core's family ('none': no hardware GPU)
    @('NVIDIA GeForce RTX 5090', 0x10DE, 'RTX 50'), @('NVIDIA GeForce RTX 4090', 0x10DE, 'RTX 40'), @('NVIDIA GeForce RTX 3090', 0x10DE, 'RTX 30'),
    @('NVIDIA GeForce RTX 2070 SUPER', 0x10DE, 'RTX 20'), @('NVIDIA GeForce GTX 1080', 0x10DE, 'GTX'), @('AMD Radeon RX 9070 XT', 0x1002, 'RX 9000'),
    @('AMD Radeon RX 7900 XTX', 0x1002, 'RX 7000'), @('AMD Radeon RX 6800 XT', 0x1002, 'RX 6000'), @('AMD Radeon RX 5700 XT', 0x1002, 'RX 5000'),
    @('AMD Radeon RX 580', 0x1002, 'Radeon'), @('AMD Radeon RX 640', 0x1002, 'Radeon'), @('Radeon RX Vega 64', 0x1002, 'Radeon'),
    @('Radeon RX 480', 0x1002, 'Radeon'), @('AMD Radeon 780M Graphics', 0x1002, 'Radeon'), @('Intel(R) Arc(TM) A770 Graphics', 0x8086, 'Intel'),
    @('Intel(R) Arc(TM) B580 Graphics', 0x8086, 'Intel'), @('Intel(R) UHD Graphics 770', 0x8086, 'Intel'), @('Intel(R) Iris(R) Xe Graphics', 0x8086, 'Intel'),
    @('Qualcomm(R) Adreno(TM) X1-85 GPU', 0x5143, 'other GPU'), @('Microsoft Basic Display Adapter', 0x1414, 'none'))
$planRows = @(   # stand-in (PUSHMPC_TEST_GPU), package, unlock switched off -> the add-ons Setup fetches (Get-RuntimeAddons Want; = CM2's identity at 128dbc7c)
    @('10DE:1B80:NVIDIA GeForce GTX 1080', 'NVIDIA', '', 'XeSS, HelixSR Fg Fsr4Lite'), @('10DE:2184:NVIDIA GeForce GTX 1660', 'NVIDIA', '', 'XeSS, DLSS-G port (TuringDlssg), HelixSR Fg Fsr4Lite'),
    @('10DE:2204:NVIDIA GeForce RTX 3090', 'NVIDIA', '', 'DLSS-G port (AmpereDlssg)'), @('10DE:2684:NVIDIA GeForce RTX 4090', 'NVIDIA', '', ''),
    @('1002:744C:AMD Radeon RX 7900 XTX', 'AMD', '', 'ZLUDA VSR, HelixSR Fg'), @('1002:73BF:AMD Radeon RX 6800 XT', 'AMD', '', 'HelixSR Fg'),
    @('1002:731F:AMD Radeon RX 5700 XT', 'AMD', '', 'XeSS, HelixSR Fg Fsr4Full'), @('8086:56A0:Intel(R) Arc(TM) A770 Graphics', 'AMD', '', 'XeSS, HelixSR Fg'),
    @('1002:7550:AMD Radeon RX 9070 XT', 'AMD', 'ZLUDAVSR', 'HelixSR Fg'))
$bad = 0
foreach ($r in $names) {
    $fam = Get-GpuFamily ([pscustomobject]@{ Name = $r[0]; Vendor = $r[1] })
    $ok = $fam -eq $r[2]; if (-not $ok) { $bad++ }
    '{0} {1,-34} family {2,-9} (core: {3})' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $r[0], $fam, $r[2]
}
$Xess = 'Auto'; $PmKey = 'HKCU:\Software\PushMPC-setup-family-test'   # never created
Get-ChildItem Env: | Where-Object { $_.Name -like 'PUSHMPC_DISABLE_*' } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
foreach ($r in $planRows) {
    $env:PUSHMPC_TEST_GPU = $r[0]; $GpuVendor = $r[1]; if ($r[2]) { Set-Item "Env:PUSHMPC_DISABLE_$($r[2])" '1' }
    $got = @(Get-RuntimeAddons | Where-Object Want | ForEach-Object Name) -join ', '; $ok = $got -eq $r[3]; if (-not $ok) { $bad++ }
    if ($r[2]) { Remove-Item "Env:PUSHMPC_DISABLE_$($r[2])" }
    '{0} {1,-44} {2,-6} off {3,-9} fetches {4} (want {5})' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $r[0], $r[1], "'$($r[2])'", "'$got'", "'$($r[3])'"
}
$InstallDir = Join-Path ([IO.Path]::GetTempPath()) "pm-setup-family-state-$PID"   # the first install's No holds at a Repair (the engine's by:user records)
$env:PUSHMPC_TEST_GPU = '8086:56A0:Intel(R) Arc(TM) A770 Graphics'; $GpuVendor = 'AMD'
$Xess = 'No'; $ExperimentalExtras = 'No'; $null = Get-ComponentPlan -Save; $Xess = 'Auto'; $ExperimentalExtras = 'Yes'   # install's save, then a Repair at Auto
$got = @(Get-RuntimeAddons | Where-Object Want | ForEach-Object Name) -join ', '; $ok = $got -eq ''; if (-not $ok) { $bad++ }
Remove-Item $InstallDir -Recurse -Force -ErrorAction SilentlyContinue; $InstallDir = ''
'{0} -Xess No at install holds at Repair (A770, -ExperimentalExtras No too): fetches {1} (want '''')' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), "'$got'"
foreach ($m in @('AMD', 'fsr-sdk=removed', 'AMD fsr=Package migrates to fsr-sdk removed'), @('NVIDIA', '', 'NVIDIA fsr=Package is not migrated')) {   # state.json's old choices
    $GpuVendor = $m[0]; $FidelityFx = 'Auto'; Use-EarlierChoices ([pscustomobject]@{ choices = [pscustomobject]@{ vendor = $m[0]; fsr = 'Package' } })
    $got = Get-UserChoices; $ok = $got -eq $m[1]; if (-not $ok) { $bad++ }
    '{0} {1}: user choices {2} (want ''{3}'')' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $m[2], "'$got'", $m[1]
}
$FidelityFx = 'Auto'
function Fail([string]$t) { throw $t }   # Setup's own stops the script; here it is the row's answer
$keep = $UpdaterExe; $UpdaterExe = Join-Path ([IO.Path]::GetTempPath()) "pm-no-updater-$PID.exe"; $ComponentPlans.Clear()
$got = try { Get-ComponentPlan | Out-Null; 'a plan' } catch { "$($_.Exception.Message)" }
$ok = $got -like 'PushMpcUpdater.exe not found*'; if (-not $ok) { $bad++ }; $UpdaterExe = $keep
'{0} no PushMpcUpdater.exe: Setup stops ({1})' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $got
$files = @{   # the add-on files an installed runtime holds (the pins' kept files), by letter
    X = @('runtime_local\intel\experimental\libxess.dll'); Z = @('runtime\zluda-vsr\nvngx_vsr.dll'); L = @('runtime\experimental\dlssg-lite\nvngx_dlssg.dll')
    P = @('backend\sm86_backend.dll', 'kernels\fg_kernels.dll' | ForEach-Object { "runtime\experimental\community\dlssg-sm75\dlssg_sm86\$_" }) + @('LICENSE.md', 'THIRD_PARTY_NOTICES.txt' | ForEach-Object { "runtime\experimental\community\dlssg-sm75\$_" })
    H = @('LICENSE', 'THIRD_PARTY_NOTICES.md', 'SOURCE.md', 'anr\nvngx_dlssg.dll', 'anr\helixsr.ini' | ForEach-Object { "runtime_local\community\helixsr\$_" }) }
$rtRows = @(   # an installed runtime of this package (no file lines, no overlays) with the add-on files named -> Test-RuntimeCurrent: package part, whole
    @('NVIDIA GeForce GTX 1080', 0x10DE, 0x1B80, '', '', $true, $false), @('NVIDIA GeForce GTX 1080', 0x10DE, 0x1B80, 'X', '', $true, $true),   # a wanted add-on missing: a small fetch, not a rebuild
    @('NVIDIA GeForce RTX 5090', 0x10DE, 0x2B85, '', '', $true, $true), @('AMD Radeon RX 6800 XT', 0x1002, 0x73BF, 'H', '', $true, $true),   # (HLX FSR 4 needs AMD's loader: GTX 1080's HelixSR waits for it)
    @('AMD Radeon RX 6800 XT', 0x1002, 0x73BF, '', '', $true, $false), @('AMD Radeon RX 7900 XTX', 0x1002, 0x744C, 'H', '', $true, $false),
    @('AMD Radeon RX 7900 XTX', 0x1002, 0x744C, 'HZ', '', $true, $true), @('AMD Radeon RX 7900 XTX', 0x1002, 0x744C, 'H', 'ZLUDAVSR', $true, $true),   # switched off: not wanted
    @('NVIDIA GeForce RTX 2070 SUPER', 0x10DE, 0x1E84, 'L', '', $true, $false), @('NVIDIA GeForce RTX 2070 SUPER', 0x10DE, 0x1E84, 'LP', '', $true, $true),
    @('NVIDIA GeForce RTX 2070 SUPER', 0x10DE, 0x1E84, '', '', $true, $true))   # the port without the package's DLSS-G runtime: never a fetch that cannot succeed
$rt = Join-Path ([IO.Path]::GetTempPath()) "pm-setup-family-$PID"; $Runtime = @{ Version = 't'; Sha256 = 't'; Subset = 't' }; $Overlays = @(); $RuntimeFileHashes = @{}
foreach ($r in $rtRows) {   # (name, vendor, device, add-on files, PUSHMPC_DISABLE_ switch, package, whole)
    if (Test-Path $rt) { Remove-Item $rt -Recurse -Force }
    New-Item -ItemType Directory -Force $rt | Out-Null; [IO.File]::WriteAllText((Join-Path $rt 'manifest.txt'), "version=t`r`npackage-sha256=t`r`nsubset=t`r`n")
    foreach ($p in @($r[3].ToCharArray() | ForEach-Object { $files["$_"] })) { New-Item -ItemType Directory -Force (Split-Path (Join-Path $rt $p)) | Out-Null; [IO.File]::WriteAllText((Join-Path $rt $p), 'x') }
    $env:PUSHMPC_TEST_GPU = '{0:X4}:{1:X4}:{2}' -f $r[1], $r[2], $r[0]; $GpuVendor = $(if ($r[1] -eq 0x10DE) { 'NVIDIA' } else { 'AMD' }); if ($r[4]) { Set-Item "Env:PUSHMPC_DISABLE_$($r[4])" '1' }
    $got = @([bool](Test-RuntimeCurrent $rt -Package), [bool](Test-RuntimeCurrent $rt)); $ok = $got[0] -eq $r[5] -and $got[1] -eq $r[6]; if (-not $ok) { $bad++ }
    if ($r[4]) { Remove-Item "Env:PUSHMPC_DISABLE_$($r[4])" }
    '{0} {1,-34} add-ons {2,-3} off {3,-8} runtime current: package {4,-5} whole {5,-5} (want {6} {7})' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $r[0], "'$($r[3])'", "'$($r[4])'", $got[0], $got[1], $r[5], $r[6]
}
Remove-Item $rt -Recurse -Force; Remove-Item Env:PUSHMPC_TEST_GPU
$steps = @(Get-RuntimeAddons | Where-Object { -not (Get-Command $_.Add -CommandType Function -ErrorAction SilentlyContinue) } | ForEach-Object Add)   # the small fetch calls each row's step by name
$ok = -not $steps.Count; if (-not $ok) { $bad++ }
'{0} every add-on row''s step is a function Setup has{1}' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $(if ($ok) { '' } else { " (missing: $($steps -join ', '))" })
$g = Get-GpuInfo; $f = Get-GpuFamily $g
"this PC: $($g.Name) (vendor $('{0:X4}' -f [int]$g.Vendor)): family $f"
$n = $names.Count + $planRows.Count + 4 + $rtRows.Count + 1
"setup_family_test: $($n - $bad) of $n rows pass"
exit [int]($bad -ne 0)
