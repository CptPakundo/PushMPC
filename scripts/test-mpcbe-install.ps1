<#
  Headless test of pushmpc-install.ps1's MPC-BE and MPC-HC steps (neither needed, nothing outside the test keys is written).
  Uses a fake registry root HKCU:\Software\PushMPC-Test-<pid>, a fake mpc-be64.exe in a temporary folder and the
  actions step-install / step-uninstall -Part mpc-be and mpc-hc. Prints PASS/FAIL per check; exit code = number of failures.

    powershell -ExecutionPolicy Bypass -File scripts\test-mpcbe-install.ps1
#>
$ErrorActionPreference = 'Stop'
$script = Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) 'pushmpc-install.ps1'
foreach ($shared in 'pm_names.ps1', 'pm_install.ps1') { . (Join-Path (Split-Path -Parent $script) $shared) }   # New-RegKey: Setup's own way to make a key
$testRoot = "HKCU:\Software\PushMPC-Test-$PID"   # of this run: the install tests may run beside each other
$root = "$testRoot\Software\MPC-BE"; $bk = "$testRoot\$(if ($env:PUSHMPC_REG_ROOT) { $env:PUSHMPC_REG_ROOT } else { 'Software\PushMPC' })\MpcBeBackup"
$filters = "$root\ExternalFilters"; $dec = "$root\Filters\MPC Video Decoder"
$tmp = Join-Path $env:TEMP ("PushMPC-Test-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
$exeDir = Join-Path $tmp 'MPC-BE x64'; $exe = Join-Path $exeDir 'mpc-be64.exe'; $state = Join-Path $tmp 'install'
$clsid = '{798D4EC3-E59C-4A4E-A2EE-C804AEAE04CC}'; $vsClsid = '{3AB7506B-FC4A-4144-8EE3-A97FAB4F9CB3}'
$fails = 0
function Check([string]$what, [bool]$ok) { if ($ok) { Write-Host "  PASS  $what" } else { Write-Host "  FAIL  $what" -ForegroundColor Red; $script:fails++ } }
function Run([string]$action, [string[]]$more = @()) {
    $a = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script, $action, '-InstallDir', $state, '-PlayerRegRoot', $testRoot) + $more
    $out = & powershell.exe @a 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) { Write-Host $out; throw "$action exited $LASTEXITCODE" }
    return $out
}
function Val([string]$k, [string]$n) { (Get-ItemProperty -Path $k -Name $n -ErrorAction SilentlyContinue).$n }
function Reset-Fake {
    if (Test-Path $testRoot) { Remove-Item $testRoot -Recurse -Force }
    if (Test-Path $state) { Remove-Item $state -Recurse -Force }
    New-RegKey "$filters\000"
    New-ItemProperty "$filters\000" -Name Name -Value 'Some filter' -PropertyType String | Out-Null
    New-ItemProperty "$filters\000" -Name CLSID -Value '{00000000-1111-2222-3333-444444444444}' -PropertyType String | Out-Null
    New-ItemProperty "$filters\000" -Name Enabled -Value 1 -PropertyType DWord | Out-Null
    New-RegKey "$filters\001"
    New-ItemProperty "$filters\001" -Name Name -Value 'VapourSynth Filter' -PropertyType String | Out-Null
    New-ItemProperty "$filters\001" -Name CLSID -Value $vsClsid -PropertyType String | Out-Null
    New-ItemProperty "$filters\001" -Name Enabled -Value 1 -PropertyType DWord | Out-Null
    New-RegKey $dec
    New-ItemProperty $dec -Name HwDecoder -Value 1 -PropertyType DWord | Out-Null
}
try {
    New-Item -ItemType Directory -Force $exeDir | Out-Null
    Set-Content -Path $exe -Value 'fake' -Encoding ASCII

    Write-Host 'MPC-BE not installed (this machine''s real detection, real default keys, dry run: never a real write)'
    $realBefore = Test-Path 'HKCU:\Software\MPC-BE'
    $o = & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $script step-install -Part mpc-be -InstallDir $state -DryRun 2>&1 | Out-String
    Check 'reports "not installed"' ($o -match 'MPC-BE is not installed')
    Check 'HKCU\Software\MPC-BE not created' ((Test-Path 'HKCU:\Software\MPC-BE') -eq $realBefore)
    Check 'no MpcBeBackup key' (-not (Test-Path 'HKCU:\Software\PushMPC\MpcBeBackup'))

    Write-Host 'dry run against the fake root'
    Reset-Fake
    $o = Run 'step-install' @('-Part', 'mpc-be', '-MpcBeExe', $exe, '-DryRun')
    Check 'dry run lists the entry 002' ($o -match 'would write .*ExternalFilters\\002')
    Check 'dry run changes nothing' (-not (Test-Path "$filters\002") -and (Val $dec HwDecoder) -eq 1 -and -not (Test-Path $bk) -and (Val "$filters\001" Enabled) -eq 1)

    Write-Host 'apply'
    $o = Run 'step-install' @('-Part', 'mpc-be', '-MpcBeExe', $exe)
    $e = Get-ItemProperty "$filters\002" -ErrorAction SilentlyContinue
    Check 'entry 002 added' ($null -ne $e)
    Check 'entry values (Name, CLSID, SourceType 0, Enabled 1, LoadType 0 Prefer, Merit)' ($e.Name -eq 'PushMPC Filter' -and $e.CLSID -eq $clsid -and $e.SourceType -eq 0 -and $e.Enabled -eq 1 -and $e.LoadType -eq 0 -and $e.Merit -eq 0x00200001)
    Check 'DisplayName is the registered-filter moniker' ($e.DisplayName -eq "@device:sw:{083863F1-70DE-11D0-BD40-00A0C911CE86}\$clsid")
    Check 'MT_000 NV12, MT_001 P010 (76 chars each)' ($e.MT_000 -eq '{73646976-0000-0010-8000-00AA00389B71}{3231564E-0000-0010-8000-00AA00389B71}' -and $e.MT_001 -eq '{73646976-0000-0010-8000-00AA00389B71}{30313050-0000-0010-8000-00AA00389B71}' -and $e.MT_000.Length -eq 76)
    Check 'VapourSynth 001 disabled' ((Val "$filters\001" Enabled) -eq 0)
    Check 'HwDecoder 2, backup 1' ((Val $dec HwDecoder) -eq 2 -and (Val $bk HwDecoder) -eq 1)
    $st = Get-Content (Join-Path $state 'state.json') -Raw | ConvertFrom-Json
    Check 'state.json mpcBeDisabledVapourSynth 001' ($st.mpcBeDisabledVapourSynth -eq '001')

    Write-Host 'apply again (repair)'
    $o = Run 'step-install' @('-Part', 'mpc-be', '-MpcBeExe', $exe)
    Check 'updates 002, no 003' ($o -match 'updating entry 002' -and -not (Test-Path "$filters\003"))
    Check 'backup still holds the first value (1)' ((Val $bk HwDecoder) -eq 1)

    Write-Host 'remove, with a later entry after ours (renumbered)'
    New-RegKey "$filters\003"
    New-ItemProperty "$filters\003" -Name Name -Value 'Later filter' -PropertyType String | Out-Null
    $o = Run 'step-uninstall' @('-Part', 'mpc-be')
    Check 'ours removed, 003 renumbered to 002' (-not (Test-Path "$filters\003") -and (Val "$filters\002" Name) -eq 'Later filter')
    Check '000 and 001 kept, VapourSynth enabled again' ((Val "$filters\000" Name) -eq 'Some filter' -and (Val "$filters\001" Enabled) -eq 1)
    Check 'HwDecoder restored to 1, backup removed' ((Val $dec HwDecoder) -eq 1 -and -not (Test-Path $bk))
    $st = Get-Content (Join-Path $state 'state.json') -Raw | ConvertFrom-Json
    Check 'state.json without the MPC-BE value' (-not $st.PSObject.Properties['mpcBeDisabledVapourSynth'])

    Write-Host 'HwDecoder absent before: absent after'
    Reset-Fake; Remove-ItemProperty $dec -Name HwDecoder
    Run 'step-install' @('-Part', 'mpc-be', '-MpcBeExe', $exe) | Out-Null
    Check 'backup "absent"' ((Val $bk HwDecoder) -eq 'absent')
    Run 'step-uninstall' @('-Part', 'mpc-be') | Out-Null
    Check 'value removed again' ($null -eq (Val $dec HwDecoder))

    Write-Host 'user changed HwDecoder after install: kept'
    Reset-Fake
    Run 'step-install' @('-Part', 'mpc-be', '-MpcBeExe', $exe) | Out-Null
    Set-ItemProperty $dec -Name HwDecoder -Value 4
    $o = Run 'step-uninstall' @('-Part', 'mpc-be')
    Check 'HwDecoder 4 kept' ((Val $dec HwDecoder) -eq 4 -and $o -match 'left at 4')
    Reset-Fake
    Run 'step-install' @('-Part', 'mpc-be', '-MpcBeExe', $exe) | Out-Null
    Set-ItemProperty $dec -Name HwDecoder -Value 4
    Run 'step-install' @('-Part', 'mpc-be', '-MpcBeExe', $exe) | Out-Null
    $set = Val $dec HwDecoder
    Run 'step-uninstall' @('-Part', 'mpc-be') | Out-Null
    Check 'changed between two installs: the second sets ours, and the user''s 4 comes back' ($set -eq 2 -and (Val $dec HwDecoder) -eq 4)

    Write-Host 'INI mode'
    Reset-Fake
    Set-Content -Path (Join-Path $exeDir 'mpc-be64.ini') -Value '[Settings]' -Encoding ASCII
    $o = Run 'step-install' @('-Part', 'mpc-be', '-MpcBeExe', $exe)
    Check 'INI mode warned' ($o -match 'INI mode')
    Check 'nothing written in INI mode' (-not (Test-Path "$filters\002") -and (Val $dec HwDecoder) -eq 1 -and -not (Test-Path $bk))
    Remove-Item (Join-Path $exeDir 'mpc-be64.ini')

    # MPC-HC reads its entries up to the first missing number (CAppSettings::LoadExternalFilters); MPC Video Renderer's two HDR values, one set to something else since
    Write-Host 'MPC-HC'
    Reset-Fake
    $hc = "$testRoot\Software\MPC-HC\MPC-HC\Filters\x64"; $vr = "$testRoot\Software\MPC-BE Filters\MPC Video Renderer"
    function Add-Hc([string]$name, [string]$what, [string]$id) { New-RegKey "$hc\$name"; foreach ($v in @(@('Name', $what, 'String'), @('CLSID', $id, 'String'), @('Enabled', 1, 'DWord'))) { New-ItemProperty "$hc\$name" -Name $v[0] -Value $v[1] -PropertyType $v[2] | Out-Null } }
    function Get-Hc { @(Get-ChildItem $hc | Sort-Object PSChildName | ForEach-Object { "$($_.PSChildName) $(Val $_.PSPath Name) $(Val $_.PSPath Enabled)" }) -join ', ' }
    Add-Hc '0000' 'First' '{00000000-1111-2222-3333-444444444444}'
    New-RegKey $vr; New-ItemProperty $vr -Name HdrLocalToneMappingType -Value 3 -PropertyType DWord | Out-Null
    Run 'step-install' @('-Part', 'mpc-hc') | Out-Null
    Check 'ours is added, HDR tone mapping set' ((Get-Hc) -eq '0000 First 1, 0001 PushMPC Filter 1' -and (Val $vr HdrLocalToneMapping) -eq 1 -and (Val $vr HdrLocalToneMappingType) -eq 7)
    Add-Hc '0002' 'Later' '{00000000-1111-2222-3333-555555555555}'; Add-Hc '0003' 'SVP' $vsClsid
    Run 'step-install' @('-Part', 'mpc-hc') | Out-Null   # a repair switches SVP's off
    $between = Get-Hc
    Set-ItemProperty $vr -Name HdrLocalToneMapping -Value 0
    Run 'step-uninstall' @('-Part', 'mpc-hc') | Out-Null
    Check "ours goes, the later ones close the gap, SVP's is on again: $between -> $(Get-Hc)" ($between -match '0003 SVP 0' -and (Get-Hc) -eq '0000 First 1, 0001 Later 1, 0002 SVP 1')
    Check "tone mapping the user switched off stays off, its type goes back: $(Val $vr HdrLocalToneMapping), $(Val $vr HdrLocalToneMappingType)" ((Val $vr HdrLocalToneMapping) -eq 0 -and (Val $vr HdrLocalToneMappingType) -eq 3)

    Write-Host '-NoMpcBe'
    $o = Run 'step-install' @('-Part', 'mpc-be', '-MpcBeExe', $exe, '-NoMpcBe')
    Check 'skipped' ($o -match 'MPC-BE: left out, as chosen' -and -not (Test-Path "$filters\002"))
} finally {
    if (Test-Path $testRoot) { Remove-Item $testRoot -Recurse -Force }
    if (Test-Path $tmp) { Remove-Item $tmp -Recurse -Force }
}
Write-Host ''
Write-Host ("{0} failure(s)" -f $fails)
exit $fails
