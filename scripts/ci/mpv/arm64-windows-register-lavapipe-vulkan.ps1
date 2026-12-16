if (-not (Test-Path $env:LVP_ICD)) { throw "no lavapipe ICD at $env:LVP_ICD" }
reg add 'HKLM\SOFTWARE\Khronos\Vulkan\Drivers' /v $env:LVP_ICD /t REG_DWORD /d 0 /f
if ($LASTEXITCODE) { throw 'reg add failed' }
reg query 'HKLM\SOFTWARE\Khronos\Vulkan\Drivers'
exit 0
