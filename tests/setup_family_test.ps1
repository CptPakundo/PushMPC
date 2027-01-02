# setup_family_test.ps1: Setup's GPU family per adapter name agrees with the core's family rule (logic/auto/caps.h FamilyOf, the one
# table schema/gpu.json; expected values = the core's answer); what Setup brings per adapter is the component engine's plan
# (PushMpcUpdater.exe --components plan, -UpdaterExe), and without that exe Setup stops; a folder an earlier Setup laid down in one piece becomes the
# engine's without a load; a first install's No is kept for a Repair (the engine's by:user records, written as install does in a temp folder). The one home of "Setup's family per name" (test-autoplan
# checks the routes per family). Exit 0 all rows pass, 1 a row fails.
# Run: powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\setup_family_test.ps1 -UpdaterExe <PushMpcUpdater.exe> (its own test key and temp folder apart, it reads only)
param([Parameter(Mandatory)][string]$UpdaterExe)
$ErrorActionPreference = 'Stop'
Remove-Item Env:PMML_RUNTIME -ErrorAction SilentlyContinue   # as test-autoplan: Setup's plan must not see this PC's own
$scripts = Join-Path (Split-Path -Parent $PSScriptRoot) 'scripts'
. (Join-Path $scripts 'pm_names.ps1'); . (Join-Path $scripts 'pm_gpu.ps1'); . (Join-Path $scripts 'pm_fetch.ps1'); foreach ($p in @($PmShip.app -like 'pm_install*.ps1')) { . (Join-Path $scripts $p) }   # as Setup loads them (its shared parts from the ship list)
$names = @(   # adapter name (as Win32_VideoController reports it), PCI vendor id, the core's family ('none': no hardware GPU)
    @('NVIDIA GeForce RTX 5090', 0x10DE, 'RTX 50'), @('NVIDIA GeForce RTX 4090', 0x10DE, 'RTX 40'), @('NVIDIA GeForce RTX 3090', 0x10DE, 'RTX 30'),
    @('NVIDIA GeForce RTX 2070 SUPER', 0x10DE, 'RTX 20'), @('NVIDIA GeForce GTX 1080', 0x10DE, 'GTX'), @('AMD Radeon RX 9070 XT', 0x1002, 'RX 9000'),
    @('AMD Radeon RX 7900 XTX', 0x1002, 'RX 7000'), @('AMD Radeon RX 6800 XT', 0x1002, 'RX 6000'), @('AMD Radeon RX 5700 XT', 0x1002, 'RX 5000'),
    @('AMD Radeon RX 580', 0x1002, 'Radeon'), @('AMD Radeon RX 640', 0x1002, 'Radeon'), @('Radeon RX Vega 64', 0x1002, 'Radeon'),
    @('Radeon RX 480', 0x1002, 'Radeon'), @('AMD Radeon 780M Graphics', 0x1002, 'Radeon'), @('Intel(R) Arc(TM) A770 Graphics', 0x8086, 'Intel'),
    @('Intel(R) Arc(TM) B580 Graphics', 0x8086, 'Intel'), @('Intel(R) UHD Graphics 770', 0x8086, 'Intel'), @('Intel(R) Iris(R) Xe Graphics', 0x8086, 'Intel'),
    @('Qualcomm(R) Adreno(TM) X1-85 GPU', 0x5143, 'other GPU'), @('Microsoft Basic Display Adapter', 0x1414, 'none'))
$planRows = @(   # stand-in (PUSHMPC_TEST_GPU), unlock switched off -> the parts beside the makers' own that Setup brings
    @('10DE:1B80:NVIDIA GeForce GTX 1080', '', 'xess helixsr-fg helixsr-fsr4lite'), @('10DE:2184:NVIDIA GeForce GTX 1660', '', 'xess dlssg-port helixsr-fg helixsr-fsr4lite'),
    @('10DE:2204:NVIDIA GeForce RTX 3090', '', 'dlssg-port'), @('10DE:2684:NVIDIA GeForce RTX 4090', '', ''),
    @('1002:744C:AMD Radeon RX 7900 XTX', '', 'zluda-vsr helixsr-fg'), @('1002:73BF:AMD Radeon RX 6800 XT', '', 'helixsr-fg'),
    @('1002:731F:AMD Radeon RX 5700 XT', '', 'xess helixsr-fg helixsr-fsr4full'), @('8086:56A0:Intel(R) Arc(TM) A770 Graphics', '', 'xess helixsr-fg'),
    @('1002:7550:AMD Radeon RX 9070 XT', 'ZLUDAVSR', 'helixsr-fg'))
function Get-Beside { @((Get-ComponentPlan).want | ForEach-Object id | Where-Object { $_ -match '^(xess|dlssg-port|zluda-vsr|helixsr-f)' }) -join ' ' }
$bad = 0
foreach ($r in $names) {
    $fam = Get-GpuFamily ([pscustomobject]@{ Name = $r[0]; Vendor = $r[1] })
    $ok = $fam -eq $r[2]; if (-not $ok) { $bad++ }
    '{0} {1,-34} family {2,-9} (core: {3})' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $r[0], $fam, $r[2]
}
$Xess = 'Auto'; $PmKey = 'HKCU:\Software\PushMPC-setup-family-test'   # never created
Get-ChildItem Env: | Where-Object { $_.Name -like 'PUSHMPC_DISABLE_*' } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
foreach ($r in $planRows) {
    $env:PUSHMPC_TEST_GPU = $r[0]; if ($r[1]) { Set-Item "Env:PUSHMPC_DISABLE_$($r[1])" '1' }
    $got = Get-Beside; $ok = $got -eq $r[2]; if (-not $ok) { $bad++ }
    if ($r[1]) { Remove-Item "Env:PUSHMPC_DISABLE_$($r[1])" }
    '{0} {1,-44} off {2,-10} brings {3} (want {4})' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $r[0], "'$($r[1])'", "'$got'", "'$($r[2])'"
}
$env:PUSHMPC_TEST_GPU = '8086:56A0:Intel(R) "Arc" A770 --user xess=removed\'; ${env:PUSHMPC_DISABLE_X --SAVE} = '1'   # a card's name or a switch's name is never an option
$got = try { "$((Get-ComponentPlan).want | Where-Object id -eq 'xess' | ForEach-Object id)/$(@(Get-UnlocksOff) -join ',')" } catch { "$_" }; $ok = $got -eq 'xess/'; if (-not $ok) { $bad++ }; ${env:PUSHMPC_DISABLE_X --SAVE} = $null
'{0} a card name with a quote, an option and a last backslash stays one argument: {1} (want xess/)' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), "'$got'"
foreach ($r in @(@('PushMPC 1.5 installs when the player is closed (in use by mpv.exe (pid 7)). The core 1.4.0 went in without a passed self-test: it did not end in time (here).', 'in use by mpv.exe (pid 7)'),   # who holds the files, also where more is said behind it
        @('PushMPC 1.5 installs when the player is closed (in use by kodi.exe).', 'in use by kodi.exe'), @('PushMPC 1.5 could not be installed yet (its self-test did not end in time); it is tried again later.', 'in use'))) {
    $got = Get-Holder $r[0]; $ok = $got -eq $r[1]; if (-not $ok) { $bad++ }
    '{0} the holder in a message: {1} (want {2})' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), "'$got'", "'$($r[1])'"
}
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
# Per card: gpu.json family, the methods the engine never offers there (engine/src/gpu_caps.cpp) and so are not named
$schema = Join-Path (Split-Path -Parent $PSScriptRoot) 'schema'
$policy = Read-Json (Join-Path $schema 'auto/types.json'); $needs = Read-Json (Join-Path $schema 'auto/needs.json'); $upscalers = ([IO.File]::ReadAllLines((Join-Path $schema 'settings.json')) -match '"field": "upscaler"').Trim().TrimEnd(',') | ConvertFrom-Json   # its row alone: 5.1 cannot read the whole file
$autoRows = @(@('10DE:2B85:NVIDIA GeForce RTX 5090', 'kRtx50', 'intel.xefg intel.vpl helix.fg amd.frc intel.vsr'), @('10DE:2684:NVIDIA GeForce RTX 4090', 'kRtx40', 'intel.xefg intel.vpl helix.fg amd.frc intel.vsr'), @('10DE:2204:NVIDIA GeForce RTX 3090', 'kRtx30', 'intel.xefg intel.vpl helix.fg amd.frc intel.vsr'),
    @('10DE:1E84:NVIDIA GeForce RTX 2070 SUPER', 'kRtx20', 'intel.xefg intel.vpl helix.fg amd.frc intel.vsr'), @('10DE:2184:NVIDIA GeForce GTX 1660', 'kGtx', 'intel.vsr intel.vpl amd.frc'),
    @('10DE:1F82:NVIDIA GeForce GTX 1650', 'kGtx', 'nvidia.nvof intel.vsr intel.vpl amd.frc'), @('10DE:1B80:NVIDIA GeForce GTX 1080', 'kGtx', 'nvidia.dlssg nvidia.nvof nvidia.vsr intel.vsr intel.vpl amd.frc'),
    @('1002:7550:AMD Radeon RX 9070 XT', 'kRdna4', 'intel.xefg nvidia.dlssg intel.vpl nvidia.nvof intel.vsr'), @('1002:744C:AMD Radeon RX 7900 XTX', 'kRdna3', 'intel.xefg nvidia.dlssg intel.vpl nvidia.nvof intel.vsr'), @('1002:73BF:AMD Radeon RX 6800 XT', 'kRdna2', 'intel.xefg nvidia.dlssg intel.vpl nvidia.nvof nvidia.vsr intel.vsr'),
    @('1002:731F:AMD Radeon RX 5700 XT', 'kRdna1', 'nvidia.dlssg nvidia.nvof intel.vpl nvidia.vsr intel.vsr'), @('1002:164E:AMD Radeon(TM) Graphics', 'kAmdOther', 'nvidia.dlssg nvidia.nvof intel.vpl nvidia.vsr intel.vsr'),
    @('8086:56A0:Intel(R) Arc(TM) A770 Graphics', 'kIntel', 'nvidia.dlssg nvidia.nvof amd.frc nvidia.vsr'), @('8086:9A49:Intel(R) Iris(R) Xe Graphics', 'kIntel', 'nvidia.dlssg nvidia.nvof amd.frc nvidia.vsr'),
    @('5143:0C36:Qualcomm(R) Adreno(TM) X1-85 GPU', 'kOtherGpu', 'nvidia.dlssg nvidia.nvof intel.vpl nvidia.vsr intel.vsr'))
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
function Find-PlayerFile { '' }   # no player here
foreach ($r in $autoRows) {
    $env:PUSHMPC_TEST_GPU = $r[0]; $card = $r[0].Split(':')[2]
    $f = @{ family = $r[1]; core = $true; animation = $false; vfgAvailable = $true; xess = [bool]$PmGpuFamilies[(Get-GpuFamily (Get-GpuInfo))].xess }
    $line = (Get-AutoPlan).directshow -replace '^pushcore: ', ''; $cut = $line.LastIndexOf('; upscaling: '); $said = @($line.Substring(0, $cut) -split '; ')
    $want = @((Get-PolicyOrder 'fg.method' $f $r[2]), (Get-PolicyOrder 'upscale.method' $f $r[2])); $got = @((Get-NamedOrder 'fg.method' $said[0]), (Get-NamedOrder 'upscale.method' $line.Substring($cut + 13)))
    $ok = ($got -join ' | ') -eq ($want -join ' | '); if (-not $ok) { $bad++ }
    '{0} {1} order: {2}' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $card, $line; if (-not $ok) { "       names $($got -join ' | ')"; "       policy $($want -join ' | ')" }
}
$InstallDir = ''
$InstallDir = Join-Path ([IO.Path]::GetTempPath()) "pm-setup-family-state-$PID"   # the first install's No holds at a Repair (the engine's by:user records)
$env:PUSHMPC_TEST_GPU = '8086:56A0:Intel(R) Arc(TM) A770 Graphics'
$Xess = 'No'; $ExperimentalExtras = 'No'; $null = Get-ComponentPlan -Save; $Xess = 'Auto'; $ExperimentalExtras = 'Yes'   # install's save, then a Repair at Auto
$got = Get-Beside; $ok = $got -eq ''; if (-not $ok) { $bad++ }
$ep = @(foreach ($v in 'No', 'Auto', 'Yes', 'Auto') { $Pmml = $v; $null = Get-ComponentPlan -Save; "$(Get-WantedParts 'pmml-*')" }) -join ','; $okEp = $ep -eq ',,openvino,openvino'; if (-not $okEp) { $bad++ }
$pin = { param($id, $dir) $f = Join-Path $InstallDir "src-$id"; [IO.File]::WriteAllText($f, $id); '"{0}": {{ "files": [ {{ "rel": "{1}/{0}.bin", "url": "file:///{2}", "sha256": "{3}", "size": {4} }} ] }}' -f $id, $dir, ($f -replace '\\', '/'), (Get-Sha256 $f), $id.Length }   # the engine's own rows, from file:// stand-ins
# a list names every part that is wanted, else Setup's run ends as not done (the row of the list that lacks one); the others bring no file here. FFmpeg counts
# as installed only while its marker is there
function Get-OtherRows([string[]]$but) { $null = New-Item -Force (Join-Path $InstallDir 'runtime\avutil-61.dll'); @((Get-ComponentPlan '').want | ForEach-Object id | Where-Object { $_ -notin $but } | ForEach-Object { '"{0}": {{ "files": [] }}' -f $_ }) }
[IO.File]::WriteAllText((Join-Path $InstallDir 'pins.json'), "{ $((@($GraphRows | ForEach-Object { & $pin $_ 'pmml/graphs/anime-sr' }) + (& $pin 'content-model' 'pmml/content-model') + (Get-OtherRows ($GraphRows + 'content-model'))) -join ', ') }")
$mr = @(foreach ($v in '', 'artcnn=removed', 'artcnn=auto') { $r = Invoke-ComponentEngine (@(Get-EngineArgs provision $v) + '--pins', (Join-Path $InstallDir 'pins.json'), '--test-loopback')
    "$($r.Code):$(@(Get-ChildItem (Join-Path $InstallDir 'pmml') -Recurse -File | Sort-Object Name | ForEach-Object BaseName) -join '+')" }) -join ' '
$okMr = $mr -eq '0:animesr+artcnn+content-model+cunny 0:animesr+content-model+cunny 0:animesr+artcnn+content-model+cunny'; if (-not $okMr) { $bad++ }
Remove-Item $InstallDir -Recurse -Force -ErrorAction SilentlyContinue; $InstallDir = ''
'{0} -Xess No at install holds at Repair (A770, -ExperimentalExtras No too): fetches {1} (want '''')' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), "'$got'"
'{0} -Pmml No holds at a later Auto, Yes takes it back: {1} (want '',,openvino,openvino'')' -f $(if ($okEp) { '[PASS]' } else { '[FAIL]' }), "'$ep'"
'{0} the engine installs its own rows, removes one by the user''s choice and brings it back: {1}' -f $(if ($okMr) { '[PASS]' } else { '[FAIL]' }), $mr
function Fail([string]$t) { throw $t }   # Setup's own stops the script; here it is the row's answer
$keep = $UpdaterExe; $UpdaterExe = Join-Path ([IO.Path]::GetTempPath()) "pm-no-updater-$PID.exe"; $ComponentPlans.Clear()
$got = try { Get-ComponentPlan | Out-Null; 'a plan' } catch { "$($_.Exception.Message)" }
$ok = $got -like 'PushMPC''s updater was not found*'; if (-not $ok) { $bad++ }; $UpdaterExe = $keep
'{0} no PushMpcUpdater.exe: Setup stops ({1})' -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $got
Remove-Item Env:PUSHMPC_TEST_GPU
$g = Get-GpuInfo; $f = Get-GpuFamily $g
"this PC: $($g.Name) (vendor $('{0:X4}' -f [int]$g.Vendor)): family $f"
$n = $names.Count + $planRows.Count + $epRows.Count + $autoRows.Count + 8
# RULING CM-4: a part Setup could not bring is named as absent (Setup then ends with exit 1); one whose old file still works is only warned about
$InstallDir = Join-Path ([IO.Path]::GetTempPath()) "pm-absent-$PID"; $DryRun = $false; $env:PUSHMPC_TEST_GPU = '10DE:2684:NVIDIA GeForce RTX 4090'
$model = 'pmml\content-model\model.onnx'; New-Item -ItemType Directory -Force (Split-Path (Join-Path $InstallDir $model)) | Out-Null
$stand = Join-Path $InstallDir 'pins.json'; $ComponentPlans.Clear()
'{' + ((@('"content-model": {"files": [{"rel": "pmml/content-model/model.onnx", "url": "file:///none", "sha256": "' + ('0' * 64) + '", "size": 1}]}') + (Get-OtherRows 'content-model')) -join ', ') + '}' | Set-Content $stand
$PartPins = $stand; $StageDir = $InstallDir
function Info([string]$t) {}
$warned = 0; function Warn([string]$t) { if ($t -like 'content-model: install failed*') { $script:warned++ } }
try {
    foreach ($old in $false, $true) {
        if ($old) { 'the old one' | Set-Content (Join-Path $InstallDir $model) }
        $script:AbsentParts = @(); $script:warned = 0; $ComponentPlans.Clear(); Install-ComponentRows ([pscustomobject]@{})
        $got = "warned $warned, absent '$($AbsentParts -contains 'content-model')'"; $want = "warned 1, absent '$(-not $old)'"; $n++; if ($got -ne $want) { $bad++ }
        "{0} a newer file that cannot be fetched, the old one there: {1}: {2} (want {3})" -f $(if ($got -eq $want) { '[PASS]' } else { '[FAIL]' }), $old, $got, $want
    }
    # a folder an earlier Setup laid down in one piece: what its part names stays (no address is asked: file:///none), Microsoft's and the user's files too, the rest goes
    $d = Split-Path (Join-Path $InstallDir $model); $text = [IO.File]::ReadAllText($stand).Replace('0' * 64, (Get-Sha256 (Join-Path $InstallDir $model))); [IO.File]::WriteAllText($stand, $text)
    foreach ($x in 'old.bin', 'msvcp140.dll') { $x | Set-Content (Join-Path $d $x) }; Write-Manifest $d @{ component = 'pmml\content-model' }; 'mine' | Set-Content (Join-Path $d 'mine.txt')
    $left = Join-Path $InstallDir 'pmml\taken-out'   # what lay beside two parts that were taken out
    foreach ($x in 'a\msvcp140.dll', 'b\msvcp140.dll', 'b\pmml.txt') { New-Item -ItemType Directory -Force (Split-Path (Join-Path $left $x)) | Out-Null; $x | Set-Content (Join-Path $left $x) }
    $script:AbsentParts = @(); $ComponentPlans.Clear(); $st = [pscustomobject]@{ fetched = @('pmml\content-model') }; Install-ComponentRows $st
    $got = "$(@(Get-ChildItem $d | Sort-Object Name | ForEach-Object Name) -join ' '), record '$(@((Get-PartRecords)['content-model'].files | ForEach-Object path) -join ' ')', top '$((Get-PartTops $st) -join ' ')', fetched $(@($st.fetched).Count), beside taken-out parts $(@(Get-ChildItem $left -Recurse | ForEach-Object Name) -join ' ')"
    $want = "mine.txt model.onnx msvcp140.dll, record 'pmml/content-model/model.onnx', top 'pmml', fetched 0, beside taken-out parts b pmml.txt"; $n++; if ($got -ne $want) { $bad++ }
    "{0} an earlier Setup's folder becomes the engine's: {1} (want {2})" -f $(if ($got -eq $want) { '[PASS]' } else { '[FAIL]' }), $got, $want
    # a list that lacks a part this PC should have: the person hears which one and why, it counts as absent (exit 1), and the other parts are there all the same
    $InstallDir = Join-Path $InstallDir 'short'; $at = Join-Path $InstallDir $model; New-Item -ItemType Directory -Force (Split-Path $at) | Out-Null; 'the model' | Set-Content $at; $ComponentPlans.Clear()
    '{' + ((@('"content-model": {"files": [{"rel": "pmml/content-model/model.onnx", "url": "file:///none", "sha256": "' + (Get-Sha256 $at) + '", "size": 1}]}') + (Get-OtherRows 'content-model', 'artcnn')) -join ', ') + '}' | Set-Content $stand
    $told = New-Object Collections.ArrayList; function Warn([string]$t) { [void]$told.Add($t) }
    $script:AbsentParts = @(); $ComponentPlans.Clear(); Install-ComponentRows ([pscustomobject]@{})
    $got = "$($told -join ' | '), absent '$AbsentParts', the others: content-model $((Get-PartRecords)['content-model'].status)"
    $want = "artcnn: install failed (no pinned files for artcnn: PushMPC's list of parts does not name it. Run Setup to repair PushMPC); run Repair to try again, absent 'artcnn', the others: content-model installed"; $n++; if ($got -ne $want) { $bad++ }
    "{0} a list that lacks a part: {1} (want {2})" -f $(if ($got -eq $want) { '[PASS]' } else { '[FAIL]' }), $got, $want
    $InstallDir = Split-Path $InstallDir
} finally { Remove-Item -LiteralPath $InstallDir -Recurse -Force; Remove-Item Env:PUSHMPC_TEST_GPU }
# the one way Setup makes a registry key: what is there keeps all it has, a refused one is an error, and keys that other programs make and delete beside it do not matter
$reg = "$(if ($env:PUSHMPC_REG_ROOT) { $env:PUSHMPC_REG_ROOT } else { 'Software' })\PushMPC-Test-$PID"; $cu = [Microsoft.Win32.Registry]::CurrentUser; $stop = [hashtable]::Synchronized(@{ now = $false }); $other = $null
try {
    foreach ($form in "HKCU:\$reg\kept", "Registry::HKEY_CURRENT_USER\$reg\kept", "HKCU:\$reg\[1] kept*") {
        $at = "$reg\$(Split-Path -Leaf $form)"; $k = $cu.CreateSubKey("$at\below"); $k.SetValue('v', 2); $k.Dispose(); $k = $cu.CreateSubKey($at); $k.SetValue('v', 1); $k.Dispose()
        New-RegKey $form; New-RegKey "$form\new\er"; $k = $cu.OpenSubKey($at); $got = "$($k.GetValue('v')) $($k.OpenSubKey('below').GetValue('v')) $($null -ne $k.OpenSubKey('new\er'))"; $k.Dispose(); $n++; if ($got -ne '1 2 True') { $bad++ }
        "{0} a key that is there keeps what it has, a new one comes below it: {1}: {2}" -f $(if ($got -eq '1 2 True') { '[PASS]' } else { '[FAIL]' }), $form.Replace($reg, '...'), $got
    }
    $got = try { New-RegKey 'HKLM:\SECURITY\pushmpc-test'; 'no error' } catch { 'an error' }; $n++; if ($got -ne 'an error') { $bad++ }   # Windows' own: no program may, an administrator's neither, and Test-Path calls it there
    "{0} a key that is refused: {1}" -f $(if ($got -eq 'an error') { '[PASS]' } else { '[FAIL]' }), $got
    # neighbours that come and go all the time, 150 at once: whoever counts and lists them is caught at every second try
    $other = [powershell]::Create().AddScript({ param($at, $stop) $k = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($at); while (-not $stop.now) { foreach ($i in 1..150) { $k.CreateSubKey("comes$i").Dispose() }; foreach ($i in 1..150) { $k.DeleteSubKey("comes$i") } } }).AddArgument("$reg\busy").AddArgument($stop); $runs = $other.BeginInvoke()
    $tries = 0; $lost = 0; $why = ''; $w = [Diagnostics.Stopwatch]::StartNew(); while ($tries -lt 200 -and $w.Elapsed.TotalSeconds -lt 15) { $tries++; try { New-RegKey "HKCU:\$reg\busy\mine\k$tries" } catch { $lost++; $why = $_.Exception.Message } }
    $ok = $lost -eq 0 -and $tries -ge 20 -and -not $other.HadErrors -and -not $runs.IsCompleted; $n++; if (-not $ok) { $bad++ }
    "{0} keys made while another program makes and deletes keys beside them: {1} of {2} lost {3}" -f $(if ($ok) { '[PASS]' } else { '[FAIL]' }), $lost, $tries, $why
} finally { $stop.now = $true; if ($other) { $null = $other.EndInvoke($runs); $other.Dispose() }; $cu.DeleteSubKeyTree($reg, $false) }
"setup_family_test: $($n - $bad) of $n rows pass"
exit [int]($bad -ne 0)
