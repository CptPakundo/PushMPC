. scripts/ci-players.ps1; Install-MpcBe | Tee-Object -Append "$env:OUT\run.txt"
# Setup finds MPC-BE by its ExePath (Find-MpcBeExe)
New-Item 'HKCU:\Software\MPC-BE' -Force | Out-Null; Set-ItemProperty 'HKCU:\Software\MPC-BE' -Name ExePath -Value $env:MPCBE_EXE
