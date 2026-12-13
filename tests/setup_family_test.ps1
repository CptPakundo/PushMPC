# setup_family_test.ps1: Setup's GPU family and HelixSR parts for a list of adapter names agree with the core's family rule
# (logic/auto/caps.h FamilyOf; expected values = the core's answer, auto_test's HLX row). Exit 0 all rows pass, 1 a row fails.
# Run: powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\setup_family_test.ps1 (prints this PC's adapter too; reads only)
$ErrorActionPreference = 'Stop'
$scripts = Join-Path (Split-Path -Parent $PSScriptRoot) 'scripts'
. (Join-Path $scripts 'pm_gpu.ps1'); . (Join-Path $scripts 'pm_install.ps1')   # as Setup loads them
$rows = @(   # name, PCI vendor id, the core's family, the HelixSR parts that family uses
    @('AMD Radeon RX 580', 0x1002, 'Radeon', 'Fg Fsr4Full'), @('AMD Radeon RX 640', 0x1002, 'Radeon', 'Fg Fsr4Full'),
    @('Radeon RX Vega 64', 0x1002, 'Radeon', 'Fg Fsr4Full'), @('Radeon RX 480', 0x1002, 'Radeon', 'Fg Fsr4Full'),
    @('AMD Radeon 780M Graphics', 0x1002, 'Radeon', 'Fg Fsr4Full'), @('AMD Radeon RX 7900 XTX', 0x1002, 'RX 7000', 'Fg'),
    @('AMD Radeon RX 9070', 0x1002, 'RX 9000', 'Fg'), @('NVIDIA GeForce RTX 5090', 0x10DE, 'RTX 50', ''),
    @('NVIDIA GeForce GTX 1080', 0x10DE, 'GTX', 'Fg Fsr4Lite'))
$bad = 0
foreach ($r in $rows) {
    $fam = Get-GpuFamily ([pscustomobject]@{ Name = $r[0]; Vendor = $r[1] })
    $parts = (@(Get-HelixSrParts $fam) -join ' ')
    $ok = $fam -eq $r[2] -and $parts -eq $r[3]; if (-not $ok) { $bad++ }
    '{0} {1,-26} family {2,-8} parts {3,-12} (core: {4}, {5})' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $r[0], $fam, "'$parts'", $r[2], "'$($r[3])'"
}
$g = Get-GpuInfo; $f = Get-GpuFamily $g
"this PC: $($g.Name) (vendor $('{0:X4}' -f [int]$g.Vendor)): family $f, HelixSR parts '$(@(Get-HelixSrParts $f) -join ' ')'"
"setup_family_test: $($rows.Count - $bad) of $($rows.Count) rows pass"
exit [int]($bad -ne 0)
