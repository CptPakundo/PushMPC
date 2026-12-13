# setup_family_test.ps1: Setup's GPU family per adapter name, HelixSR parts per family and XeSS fetch agree with the core's family rule
# (a runtime that lacks only wanted add-ons is current for its package part: they are then a small fetch, not a rebuild)
# (logic/auto/caps.h FamilyOf, the one table schema/gpu.json; expected values = the core's answer, auto_test's HLX row). The one
# home of "Setup's family per name" (test-autoplan checks the routes per family). Exit 0 all rows pass, 1 a row fails.
# Run: powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\setup_family_test.ps1 (prints this PC's adapter too; reads only)
$ErrorActionPreference = 'Stop'
$scripts = Join-Path (Split-Path -Parent $PSScriptRoot) 'scripts'
. (Join-Path $scripts 'pm_gpu.ps1'); . (Join-Path $scripts 'pm_install.ps1'); $pinsJson = Read-Json (Join-Path $scripts 'runtime-pins.json')   # as Setup loads them
$names = @(   # adapter name (as Win32_VideoController reports it), PCI vendor id, the core's family ('none': no hardware GPU)
    @('NVIDIA GeForce RTX 5090', 0x10DE, 'RTX 50'), @('NVIDIA GeForce RTX 4090', 0x10DE, 'RTX 40'), @('NVIDIA GeForce RTX 3090', 0x10DE, 'RTX 30'),
    @('NVIDIA GeForce RTX 2070 SUPER', 0x10DE, 'RTX 20'), @('NVIDIA GeForce GTX 1080', 0x10DE, 'GTX'), @('AMD Radeon RX 9070 XT', 0x1002, 'RX 9000'),
    @('AMD Radeon RX 7900 XTX', 0x1002, 'RX 7000'), @('AMD Radeon RX 6800 XT', 0x1002, 'RX 6000'), @('AMD Radeon RX 5700 XT', 0x1002, 'RX 5000'),
    @('AMD Radeon RX 580', 0x1002, 'Radeon'), @('AMD Radeon RX 640', 0x1002, 'Radeon'), @('Radeon RX Vega 64', 0x1002, 'Radeon'),
    @('Radeon RX 480', 0x1002, 'Radeon'), @('AMD Radeon 780M Graphics', 0x1002, 'Radeon'), @('Intel(R) Arc(TM) A770 Graphics', 0x8086, 'Intel'),
    @('Intel(R) Arc(TM) B580 Graphics', 0x8086, 'Intel'), @('Intel(R) UHD Graphics 770', 0x8086, 'Intel'), @('Intel(R) Iris(R) Xe Graphics', 0x8086, 'Intel'),
    @('Qualcomm(R) Adreno(TM) X1-85 GPU', 0x5143, 'other GPU'), @('Microsoft Basic Display Adapter', 0x1414, 'none'))
$xessRows = @(   # adapter -> Setup's Auto fetches XeSS (the core's answer: Auto tries XeSS SR there, methods.h kUpRanks), as on that PC
    @('Intel(R) Arc(TM) A770 Graphics', 0x8086, $true), @('Intel(R) Arc(TM) B580 Graphics', 0x8086, $true), @('Intel(R) UHD Graphics 770', 0x8086, $true),
    @('Intel(R) Iris(R) Xe Graphics', 0x8086, $true), @('NVIDIA GeForce GTX 1080', 0x10DE, $true), @('AMD Radeon RX 6800 XT', 0x1002, $false))
$parts = [ordered]@{   # family -> the HelixSR parts Setup fetches there (Fg off RTX; the HLX FSR 4 network by gpu.json's hlxFsr4)
    'RTX 50' = ''; 'RTX 40' = ''; 'RTX 30' = ''; 'RTX 20' = ''; 'GTX' = 'Fg Fsr4Lite'; 'RX 9000' = 'Fg'; 'RX 7000' = 'Fg'; 'RX 6000' = 'Fg'
    'RX 5000' = 'Fg Fsr4Full'; 'Radeon' = 'Fg Fsr4Full'; 'Intel' = 'Fg'; 'other GPU' = 'Fg'; 'none' = '' }
$bad = 0
foreach ($r in $names) {
    $fam = Get-GpuFamily ([pscustomobject]@{ Name = $r[0]; Vendor = $r[1] })
    $ok = $fam -eq $r[2]; if (-not $ok) { $bad++ }
    '{0} {1,-34} family {2,-9} (core: {3})' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $r[0], $fam, $r[2]
}
foreach ($f in $parts.Keys) {
    $got = (@(Get-HelixSrParts $f) -join ' '); $ok = $got -eq $parts[$f]; if (-not $ok) { $bad++ }
    '{0} {1,-10} HelixSR parts {2,-14} (want {3})' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $f, "'$got'", "'$($parts[$f])'"
}
$Xess = 'Auto'; $PmKey = 'HKCU:\Software\PushMPC-setup-family-test'; Remove-Item Env:PUSHMPC_DISABLE_XESS* -ErrorAction SilentlyContinue   # never created
foreach ($r in $xessRows) {
    $env:PUSHMPC_TEST_GPU = '{0:X4}:0000:{1}' -f $r[1], $r[0]; $GpuVendor = $(if ($r[1] -eq 0x10DE) { 'NVIDIA' } else { 'AMD' })   # Resolve-GpuVendor
    $got = [bool](Test-XessWanted); $ok = $got -eq $r[2]; if (-not $ok) { $bad++ }
    '{0} {1,-34} XeSS fetched {2,-5} (core: {3})' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $r[0], $got, $r[2]
}
$addRows = @(   # adapter (name, vendor, device) -> the DLSS-G port's unlock and ZLUDA VSR Setup fetches for (the core: PushCoreGpu.cpp portUnlockFor, unlocks.h ZludaEligibleFamily)
    @('NVIDIA GeForce RTX 2070 SUPER', 0x10DE, 0x1E84, 'TuringDlssg', $false), @('NVIDIA GeForce GTX 1660 Ti', 0x10DE, 0x2182, 'TuringDlssg', $false),
    @('NVIDIA GeForce GTX 1650', 0x10DE, 0x1F82, 'TuringDlssg', $false), @('NVIDIA GeForce RTX 3090', 0x10DE, 0x2204, 'AmpereDlssg', $false),
    @('NVIDIA GeForce GTX 1080', 0x10DE, 0x1B80, '', $false), @('NVIDIA GeForce RTX 4090', 0x10DE, 0x2684, '', $false),
    @('AMD Radeon RX 7900 XTX', 0x1002, 0x744C, '', $true), @('AMD Radeon RX 9070 XT', 0x1002, 0x7550, '', $true), @('AMD Radeon RX 6800 XT', 0x1002, 0x73BF, '', $false))
foreach ($r in $addRows) {
    $env:PUSHMPC_TEST_GPU = '{0:X4}:{1:X4}:{2}' -f $r[1], $r[2], $r[0]; $GpuVendor = $(if ($r[1] -eq 0x10DE) { 'NVIDIA' } else { 'AMD' })
    $got = @("$(Get-DlssgPortUnlock)", [bool](Test-ZludaVsrWanted)); $ok = $got[0] -eq $r[3] -and $got[1] -eq $r[4]; if (-not $ok) { $bad++ }
    '{0} {1,-34} DLSS-G port {2,-13} ZLUDA VSR {3,-5} (core: {4} {5})' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $r[0], "'$($got[0])'", $got[1], "'$($r[3])'", $r[4]
}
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
"this PC: $($g.Name) (vendor $('{0:X4}' -f [int]$g.Vendor)): family $f, HelixSR parts '$(@(Get-HelixSrParts $f) -join ' ')', XeSS fetched $([bool](Test-XessWanted))"
$n = $names.Count + $parts.Count + $xessRows.Count + $addRows.Count + $rtRows.Count + 1
"setup_family_test: $($n - $bad) of $n rows pass"
exit [int]($bad -ne 0)
