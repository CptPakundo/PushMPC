$pin = (Get-Content $env:PINS -Raw | ConvertFrom-Json).mesaWindows
$f = Join-Path $env:RUNNER_TEMP 'mesa.7z'
Invoke-WebRequest -Uri $pin.url -OutFile $f
$h = (Get-FileHash $f -Algorithm SHA256).Hash
if ($h -ne $pin.sha256.ToUpperInvariant()) { throw "SHA-256 mismatch for $($pin.url): $h" }
$d = Join-Path $env:RUNNER_TEMP 'mesa'; 7z x $f "-o$d" -y | Out-Null
$json = Get-ChildItem $d -Recurse -Filter 'lvp_icd.x86_64.json' | Where-Object { $_.FullName -like '*\x64\*' } | Select-Object -First 1
if (-not $json) { Get-ChildItem $d -Recurse -Filter '*.json' | ForEach-Object { Write-Host $_.FullName }; throw 'no lvp_icd.x86_64.json' }
Get-Content $json.FullName | Write-Host
# the loader ignores VK_ICD_FILENAMES / VK_DRIVER_FILES on an elevated runner: register the ICD in the
# runner VM's HKLM (an ephemeral machine)
reg add 'HKLM\SOFTWARE\Khronos\Vulkan\Drivers' /v $json.FullName /t REG_DWORD /d 0 /f
if (-not (Test-Path "$env:WINDIR\System32\vulkan-1.dll")) { Write-Host '::warning::no vulkan-1.dll on the runner' }
