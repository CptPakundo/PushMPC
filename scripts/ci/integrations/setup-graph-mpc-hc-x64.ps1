"OS arch: $env:PROCESSOR_ARCHITECTURE; $((Get-CimInstance Win32_OperatingSystem).Caption) $((Get-CimInstance Win32_OperatingSystem).Version)" | Tee-Object "$env:RUNNER_TEMP\arm.txt"
. scripts/ci-players.ps1
# MPC Video Renderer first, so MPC-HC's first start finds it: PushMPC needs it downstream, MPC-HC's installer registers none
(Install-MpcVideoRenderer), (Install-MpcHc) | Tee-Object -Append "$env:RUNNER_TEMP\arm.txt"
Invoke-WebRequest $env:CLIP_URL -OutFile "$env:RUNNER_TEMP\clip.mp4"
