. scripts/ci-players.ps1
$out = "$env:RUNNER_TEMP\mpcbe-registry"; New-Item -ItemType Directory $out -Force | Out-Null
Install-MpcBe
reg export 'HKCU\Software\MPC-BE' "$out\before.reg" /y | Out-Null
$clsid = (Select-String -Path scripts/pushmpc-install.ps1 -Pattern '^\$FilterClsid\s*=\s*''([^'']+)''' | Select-Object -First 1).Matches[0].Groups[1].Value
Write-Host "filter CLSID $clsid"
$state = "$env:RUNNER_TEMP\pmstate"
$fails = 0
function Check($name, $ok) { if ($ok) { Write-Host "PASS $name" } else { Write-Host "FAIL $name"; $script:fails++ } }
$before = (Get-ItemProperty 'HKCU:\Software\MPC-BE\Filters\MPC Video Decoder' -Name HwDecoder -ErrorAction SilentlyContinue).HwDecoder
./scripts/pushmpc-install.ps1 step-install -Part mpc-be -InstallDir $state -MpcBeExe $env:MPCBE_EXE 2>&1 | Tee-Object "$out\apply.txt"
reg export 'HKCU\Software\MPC-BE' "$out\after-apply.reg" /y | Out-Null
$ours = Get-ChildItem 'HKCU:\Software\MPC-BE\ExternalFilters' -ErrorAction SilentlyContinue | Where-Object { (Get-ItemProperty $_.PSPath).CLSID -eq $clsid }
Check 'External Filters entry with our CLSID' ($null -ne $ours)
if ($ours) { $p = Get-ItemProperty $ours.PSPath; Check 'entry Name/Enabled/LoadType Prefer' ($p.Name -eq 'PushMPC Filter' -and $p.Enabled -eq 1 -and $p.LoadType -eq 0) }
Check 'HwDecoder = 2 (D3D11 copy-back)' ((Get-ItemProperty 'HKCU:\Software\MPC-BE\Filters\MPC Video Decoder' -Name HwDecoder -ErrorAction SilentlyContinue).HwDecoder -eq 2)
./scripts/pushmpc-install.ps1 step-uninstall -Part mpc-be -InstallDir $state 2>&1 | Tee-Object "$out\remove.txt"
$left = Get-ChildItem 'HKCU:\Software\MPC-BE\ExternalFilters' -ErrorAction SilentlyContinue | Where-Object { (Get-ItemProperty $_.PSPath).CLSID -eq $clsid }
Check 'entry removed' ($null -eq $left)
$after = (Get-ItemProperty 'HKCU:\Software\MPC-BE\Filters\MPC Video Decoder' -Name HwDecoder -ErrorAction SilentlyContinue).HwDecoder
Check "HwDecoder restored ($before -> $after)" ("$before" -eq "$after")
Check 'backup key removed' (-not (Test-Path 'HKCU:\Software\PushMPC\MpcBeBackup'))
"MPC-BE step failures: $fails"
exit $fails
