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
. (Join-Path $scripts 'pm_names.ps1'); . (Join-Path $scripts 'pm_gpu.ps1'); . (Join-Path $scripts 'pm_fetch.ps1'); foreach ($p in @($PmShipFiles -like 'pm_install*.ps1')) { . (Join-Path $scripts $p) }; $pinsJson = Read-Json (Join-Path $scripts 'runtime-pins.json')   # as Setup loads them (its shared parts from the ship list)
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
$env:PUSHMPC_TEST_GPU = '8086:56A0:Intel(R) "Arc" A770 --package NVIDIA\'; $GpuVendor = 'AMD'; ${env:PUSHMPC_DISABLE_X --SAVE} = '1'   # a card's name or a switch's name is never an option
$got = try { "$((Get-ComponentPlan).want | Where-Object id -eq 'xess' | ForEach-Object id)/$(@(Get-UnlocksOff) -join ',')" } catch { "$_" }; $ok = $got -eq 'xess/'; if (-not $ok) { $bad++ }; ${env:PUSHMPC_DISABLE_X --SAVE} = $null
'{0} a card name with a quote, an option and a last backslash stays one argument: {1} (want xess/)' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), "'$got'"
$epRows = @(   # stand-in -> the PushFlow runtime (pmml EP) Setup installs: one per key of schema/gpu.json pmmlEp (family, chip, adapter row)
    @('10DE:2B85:NVIDIA GeForce RTX 5090', 'trt-rtx'), @('10DE:1B80:NVIDIA GeForce GTX 1080', ''), @('10DE:1FB9:Quadro T1000', 'trt-rtx'), @('10DE:2184:', 'trt-rtx'), @('10DE:1F0A:NVIDIA GeForce GTX 1650', 'trt-rtx'),
    @('10DE:0000:nvidia geforce gtx1660 ti', 'trt-rtx'), @('10DE:0000:NVIDIA GeForce MX450', 'trt-rtx'), @('10DE:1D01:NVIDIA GeForce MX150', ''), @('1002:7550:AMD Radeon RX 9070 XT', 'amdgpu'), @('1002:164E:AMD Radeon(TM) Graphics', 'amdgpu'),
    @('8086:7D55:Intel(R) Arc(TM) Graphics', 'openvino'), @('5143:0001:', 'qnn'), @('4D4F4351:0001:', 'qnn'), @('0000:0000:Qualcomm(R) Adreno(TM) 8cx Gen 3', 'qnn'), @('1AB8:0001:Remote Display Adapter', ''), @('1414:008C:Microsoft Basic Display Adapter', ''))
$Pmml = 'Auto'; $AnimeUpscalers = 'Auto'; $ComponentChoice = ''
foreach ($r in $epRows) {
    $env:PUSHMPC_TEST_GPU = $r[0]; $got = @(Get-WantedParts 'pmml-*') -join ','; $ok = $got -eq $r[1]; if (-not $ok) { $bad++ }
    '{0} {1,-48} PushFlow runtime {2} (want {3})' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $r[0], "'$got'", "'$($r[1])'"
}
# R9: Setup names what Auto tries on a card in the policy's own order (schema/auto/types.json "orders", walked here by this test's own few lines).
# Per card: gpu.json family, the methods the engine never offers there (engine/src/gpu_caps.cpp) and so are not named, and whether it starts with the cold start order
$schema = Join-Path (Split-Path -Parent $PSScriptRoot) 'schema'
$policy = Read-Json (Join-Path $schema 'auto/types.json'); $needs = Read-Json (Join-Path $schema 'auto/needs.json'); $upscalers = ([IO.File]::ReadAllLines((Join-Path $schema 'settings.json')) -match '"field": "upscaler"').Trim().TrimEnd(',') | ConvertFrom-Json   # its row alone: 5.1 cannot read the whole file
$autoRows = @(@('10DE:2B85:NVIDIA GeForce RTX 5090', 'kRtx50', 'intel.vsr', $false), @('10DE:2684:NVIDIA GeForce RTX 4090', 'kRtx40', 'intel.vsr', $false), @('10DE:2204:NVIDIA GeForce RTX 3090', 'kRtx30', 'intel.vsr', $false),
    @('10DE:1E84:NVIDIA GeForce RTX 2070 SUPER', 'kRtx20', 'intel.vsr', $false), @('10DE:2184:NVIDIA GeForce GTX 1660', 'kGtx', 'intel.vsr intel.vpl amd.frc', $true),
    @('10DE:1F82:NVIDIA GeForce GTX 1650', 'kGtx', 'nvidia.nvof intel.vsr intel.vpl amd.frc', $true), @('10DE:1B80:NVIDIA GeForce GTX 1080', 'kGtx', 'nvidia.dlssg nvidia.nvof nvidia.vsr intel.vsr intel.vpl amd.frc', $true),
    @('1002:7550:AMD Radeon RX 9070 XT', 'kRdna4', 'intel.vsr', $false), @('1002:744C:AMD Radeon RX 7900 XTX', 'kRdna3', 'intel.vsr', $false), @('1002:73BF:AMD Radeon RX 6800 XT', 'kRdna2', 'nvidia.vsr intel.vsr', $false),
    @('1002:731F:AMD Radeon RX 5700 XT', 'kRdna1', 'nvidia.nvof intel.vpl nvidia.vsr intel.vsr', $true), @('1002:164E:AMD Radeon(TM) Graphics', 'kAmdOther', 'nvidia.nvof intel.vpl nvidia.vsr intel.vsr', $true),
    @('8086:56A0:Intel(R) Arc(TM) A770 Graphics', 'kIntel', 'nvidia.vsr', $false), @('8086:9A49:Intel(R) Iris(R) Xe Graphics', 'kIntel', 'nvidia.nvof amd.frc nvidia.vsr', $true),
    @('5143:0C36:Qualcomm(R) Adreno(TM) X1-85 GPU', 'kOtherGpu', 'nvidia.nvof intel.vpl nvidia.vsr intel.vsr', $true))
function Test-When($when, $facts) { -not @($when.PSObject.Properties | Where-Object { $_.Value -notcontains $facts[$_.Name] }).Count }
function Get-PolicyOrder([string]$type, $facts, [string]$never) {
    $row = @($policy.orders | Where-Object { $_.type -eq $type -and (-not $_.when -or (Test-When $_.when $facts)) })[0]
    @($row.order | Where-Object { $_ -is [string] -or -not $_.when -or (Test-When $_.when $facts) } | ForEach-Object { if ($_ -is [string]) { $_ } else { $_.provider } } | Where-Object { ($never -split ' ') -notcontains $_ }) -join ', '
}
function Get-NamedOrder([string]$type, [string]$text) {   # the methods a text names, in its order
    $at = foreach ($i in @($policy.types | Where-Object id -eq $type)[0].impls) {
        $w = if ($type -eq 'fg.method') { $needs.types.$type.names.($i.provider).PSObject.Properties.Value } else { $upscalers.words | Where-Object { $_[0] -eq $i.native } | ForEach-Object { if ($upscalers.say.($_[0])) { $upscalers.say.($_[0]) } else { $_[0] } } }
        $p = @($w | Where-Object { $_ } | ForEach-Object { ", $text".IndexOf(", $_", [StringComparison]::Ordinal) } | Where-Object { $_ -ge 0 }); if ($p.Count) { [pscustomobject]@{ provider = $i.provider; at = $p[0] } }
    }
    @($at | Sort-Object at | ForEach-Object provider) -join ', '
}
$InstallDir = Join-Path ([IO.Path]::GetTempPath()) "pm-setup-family-auto-$PID"   # never made
function Find-VlcExe { '' }   # the VLC route's, in its own script: no VLC here
foreach ($r in $autoRows) {
    $env:PUSHMPC_TEST_GPU = $r[0]; $GpuVendor = $(if ($r[0] -like '10DE*') { 'NVIDIA' } else { 'AMD' }); $card = $r[0].Split(':')[2]
    $f = @{ family = $r[1]; core = $true; animation = $false; vfgAvailable = $true; fsr4Fg = $r[1] -eq 'kRdna4'; coldStart = $false; vplGate = $false; xess = [bool]$PmGpuFamilies[(Get-GpuFamily (Get-GpuInfo))].xess }
    $line = (Get-AutoPlan).directshow -replace '^pushcore: ', ''; $cut = $line.LastIndexOf('; upscaling: '); $said = @($line.Substring(0, $cut) -split '; ')
    $want = @((Get-PolicyOrder 'fg.method' $f $r[2]), (Get-PolicyOrder 'upscale.method' $f $r[2])); $got = @((Get-NamedOrder 'fg.method' $said[0]), (Get-NamedOrder 'upscale.method' $line.Substring($cut + 13)))
    foreach ($s in 'coldStart', 'vplGate') {   # the order before or after a measurement of the card, behind its own words
        $g = $f.Clone(); $g[$s] = $true; $o = Get-PolicyOrder 'fg.method' $g $r[2]; if ($o -eq $want[0] -or ($s -eq 'coldStart' -and -not $r[3])) { $o = '' }
        $w = @($needs.situations | Where-Object fact -eq $s)[0].words; $want += $o; $got += Get-NamedOrder 'fg.method' "$(@($said | Where-Object { $w -and $_.StartsWith("${w}: ") })[0] -replace '^[^:]*: ', '')"
    }
    $ok = ($got -join ' | ') -eq ($want -join ' | '); if (-not $ok) { $bad++ }
    '{0} {1} order: {2}' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $card, $line; if (-not $ok) { "       names $($got -join ' | ')"; "       policy $($want -join ' | ')" }
}
$InstallDir = ''
$InstallDir = Join-Path ([IO.Path]::GetTempPath()) "pm-setup-family-state-$PID"   # the first install's No holds at a Repair (the engine's by:user records)
$env:PUSHMPC_TEST_GPU = '8086:56A0:Intel(R) Arc(TM) A770 Graphics'; $GpuVendor = 'AMD'
$Xess = 'No'; $ExperimentalExtras = 'No'; $null = Get-ComponentPlan -Save; $Xess = 'Auto'; $ExperimentalExtras = 'Yes'   # install's save, then a Repair at Auto
$got = @(Get-RuntimeAddons | Where-Object Want | ForEach-Object Name) -join ', '; $ok = $got -eq ''; if (-not $ok) { $bad++ }
$ep = @(foreach ($v in 'No', 'Auto', 'Yes', 'Auto') { $Pmml = $v; $null = Get-ComponentPlan -Save; "$(Get-WantedParts 'pmml-*')" }) -join ','; $okEp = $ep -eq ',,openvino,openvino'; if (-not $okEp) { $bad++ }
$pin = { param($id, $dir) $f = Join-Path $InstallDir "src-$id"; [IO.File]::WriteAllText($f, $id); '"{0}": {{ "files": [ {{ "rel": "{1}/{0}.bin", "url": "file:///{2}", "sha256": "{3}", "size": {4} }} ] }}' -f $id, $dir, ($f -replace '\\', '/'), (Get-Sha256 $f), $id.Length }   # the engine's own rows, from file:// stand-ins
[IO.File]::WriteAllText((Join-Path $InstallDir 'pins.json'), "{ $((@($AnimeRows | ForEach-Object { & $pin $_ 'pmml/graphs/anime-sr' }) + (& $pin 'content-model' 'pmml/content-model')) -join ', ') }")
$mr = @(foreach ($v in '', 'artcnn=removed', 'artcnn=auto') { $r = Invoke-ComponentEngine (@(Get-EngineArgs provision $v) + '--pins', (Join-Path $InstallDir 'pins.json'), '--test-loopback')
    "$($r.Code):$(@(Get-ChildItem (Join-Path $InstallDir 'pmml') -Recurse -File | Sort-Object Name | ForEach-Object BaseName) -join '+')" }) -join ' '
$okMr = $mr -eq '0:animesr+artcnn+content-model+cunny 0:animesr+content-model+cunny 0:animesr+artcnn+content-model+cunny'; if (-not $okMr) { $bad++ }
Remove-Item $InstallDir -Recurse -Force -ErrorAction SilentlyContinue; $InstallDir = ''
'{0} -Xess No at install holds at Repair (A770, -ExperimentalExtras No too): fetches {1} (want '''')' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), "'$got'"
'{0} -Pmml No holds at a later Auto, Yes takes it back: {1} (want '',,openvino,openvino'')' -f $(if ($okEp) { '[PASS]' } else { '[FAIL]' }), "'$ep'"
'{0} the engine installs its own rows, removes one by the user''s choice and brings it back: {1}' -f $(if ($okMr) { '[PASS]' } else { '[FAIL]' }), $mr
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
$g = Get-GpuInfo; $f = Get-GpuFamily $g
"this PC: $($g.Name) (vendor $('{0:X4}' -f [int]$g.Vendor)): family $f"
$n = $names.Count + $planRows.Count + $epRows.Count + $autoRows.Count + 6 + $rtRows.Count
# RULING CM-4: a part Setup could not bring is named as absent (Setup then ends with exit 1); one whose old file still works is only warned about
$InstallDir = Join-Path ([IO.Path]::GetTempPath()) "pm-absent-$PID"; $DryRun = $false; $env:PUSHMPC_TEST_GPU = '10DE:2684:NVIDIA GeForce RTX 4090'; $GpuVendor = 'NVIDIA'
$model = 'pmml\content-model\model.onnx'; New-Item -ItemType Directory -Force (Split-Path (Join-Path $InstallDir $model)) | Out-Null
$stand = Join-Path $InstallDir 'pins.json'; '{"content-model": {"files": [{"rel": "pmml/content-model/model.onnx", "url": "file:///none", "sha256": "' + ('0' * 64) + '", "size": 1}]}}' | Set-Content $stand
function Find-ShippedFile([string]$n) { if ($n -eq 'pins.json') { $stand } }
function Info([string]$t) {}
$warned = 0; function Warn([string]$t) { if ($t -like 'content-model: install failed*') { $script:warned++ } }
try {
    foreach ($old in $false, $true) {
        if ($old) { 'the old one' | Set-Content (Join-Path $InstallDir $model) }
        $script:AbsentParts = @(); $script:warned = 0; $ComponentPlans.Clear(); Install-ComponentRows ([pscustomobject]@{})
        $got = "warned $warned, absent '$($AbsentParts -contains 'content-model')'"; $want = "warned 1, absent '$(-not $old)'"; $n++; if ($got -ne $want) { $bad++ }
        "{0} a newer file that cannot be fetched, the old one there: {1}: {2} (want {3})" -f $(if ($got -eq $want) { '[PASS]' } else { '[FAIL]' }), $old, $got, $want
    }
} finally { Remove-Item -LiteralPath $InstallDir -Recurse -Force; Remove-Item Env:PUSHMPC_TEST_GPU }
"setup_family_test: $($n - $bad) of $n rows pass"
exit [int]($bad -ne 0)
