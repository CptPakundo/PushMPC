$d = "$env:LOCALAPPDATA\pushmp-host"; New-Item -ItemType Directory $d | Out-Null; $exe = (Get-Item "$env:RUNNER_TEMP\app\bin\*.exe").FullName
Set-Content "$d\run.cmd" "@cd /d `"$PWD`" & node tests\app_host_test.js `"$exe`" `"$d\run`" > `"$d\out.txt`" 2>&1 & echo ended> `"$d\ended.txt`""
icacls $exe /setintegritylevel M | Out-Null
runas /trustlevel:0x20000 "cmd /c $d\run.cmd"
for ($n = 0; $n -lt 180 -and -not (Test-Path "$d\ended.txt"); $n++) { Start-Sleep 1 }
Get-Content "$d\out.txt"
if (-not (Select-String -LiteralPath "$d\out.txt" -SimpleMatch -Pattern 'app_host_test: all passed')) { Write-Host '::error::the host test did not pass'; exit 1 }
