$env:PUSHMPC_BUILD_DIR = "$env:RUNNER_TEMP\fb"; $env:PUSHMPC_FILTER_CMAKE_ARGS = "-DPUSHMPC_FETCH_LAV=ON"; cmd /c "scripts\build-pushmpc.cmd filter" 2>&1 | Tee-Object "$env:RUNNER_TEMP\fb-build.log"; if ($LASTEXITCODE) { exit 1 }
# LAV Video's settings interface: fetched and hash-checked (configure), compiled in (the filter's pragma), and
# the parts of it the deinterlace path relies on (a non-saving runtime mode, the hardware deinterlacer's options)
$lavh = "$env:RUNNER_TEMP\fb\lav-include\LAVVideoSettings.h"
if (-not (Test-Path $lavh)) { Write-Host '::error::LAVVideoSettings.h was not fetched'; exit 1 }
Select-String -Path $lavh -Pattern 'RuntimeConfig|HWAccelDeint|HWDeint|SWDeint|DeintOutput|DeintMode|DeintFieldOrder|STDMETHOD.*HWAccel\b|HWAccel_' | ForEach-Object { Write-Host "  LAVVideoSettings.h:$($_.LineNumber): $($_.Line.Trim())" }
if (-not (Select-String -Path "$env:RUNNER_TEMP\fb-build.log" -SimpleMatch "compiled with LAV Video's settings interface" -Quiet)) { Write-Host '::error::the filter was compiled without the LAV path'; exit 1 }
Write-Host "LAV path compiled in; LAVVideoSettings.h SHA-256 $((Get-FileHash $lavh -Algorithm SHA256).Hash.ToLower())"
cmake -S routes/vapoursynth -B "$env:RUNNER_TEMP\vb" -G Ninja -DCMAKE_BUILD_TYPE=Release; if ($LASTEXITCODE) { exit 1 }
cmake --build "$env:RUNNER_TEMP\vb" --target pushmpc_vs --parallel; if ($LASTEXITCODE) { exit 1 }
$o = "$env:RUNNER_TEMP\bits"; New-Item -ItemType Directory $o | Out-Null
Copy-Item "$env:RUNNER_TEMP\fb\bin\PushMpcFilter.ax", "$env:RUNNER_TEMP\fb\bin\PushMpcExit.dll", routes/vapoursynth/bin/pushmpc_vs.dll $o
Get-ChildItem $o | Format-Table Name, Length
