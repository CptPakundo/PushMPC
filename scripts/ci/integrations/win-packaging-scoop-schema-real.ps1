Set-ExecutionPolicy RemoteSigned -Scope CurrentUser -Force
Invoke-RestMethod -Uri https://get.scoop.sh -OutFile "$env:RUNNER_TEMP\install-scoop.ps1"
& "$env:RUNNER_TEMP\install-scoop.ps1" -RunAsAdmin | Out-Null
$env:PATH = "$env:USERPROFILE\scoop\shims;$env:PATH"
$schema = "$env:USERPROFILE\scoop\apps\scoop\current\schema.json"
$ok = Test-Json -Json (Get-Content packaging/scoop/pushmpc.json -Raw) -SchemaFile $schema
"scoop schema: $ok" | Tee-Object -Append "$env:RUNNER_TEMP\pack.txt"
if (-not $ok) { exit 1 }
# serve the CI release on localhost and point the manifest at it
$zip = Get-ChildItem "$env:RUNNER_TEMP\release" -Filter 'PushMPC-?.*.zip' | Where-Object Name -notmatch '-(filter|core|vsplugin)-' | Select-Object -First 1
$job = Start-Job { param($d) python -m http.server 8765 --directory $d } -ArgumentList $zip.DirectoryName
Start-Sleep 3
$j = Get-Content packaging/scoop/pushmpc.json -Raw | ConvertFrom-Json
$j.architecture.'64bit'.url = "http://127.0.0.1:8765/$($zip.Name)"; $j.architecture.'64bit'.hash = (Get-FileHash $zip.FullName).Hash.ToLower()
$j | ConvertTo-Json -Depth 10 | Set-Content "$env:RUNNER_TEMP\pushmpc.json"
scoop install "$env:RUNNER_TEMP\pushmpc.json" 2>&1 | Tee-Object -Append "$env:RUNNER_TEMP\pack.txt"
$installed = Test-Path "$env:LOCALAPPDATA\PushMPC\filter\PushMpcFilter.ax"
$reg = Test-Path 'HKCU:\Software\Classes\CLSID\{798D4EC3-E59C-4A4E-A2EE-C804AEAE04CC}\InprocServer32'
"scoop install: filter installed $installed, registered $reg" | Tee-Object -Append "$env:RUNNER_TEMP\pack.txt"
scoop uninstall pushmpc 2>&1 | Tee-Object -Append "$env:RUNNER_TEMP\pack.txt"
$gone = -not (Test-Path 'HKCU:\Software\Classes\CLSID\{798D4EC3-E59C-4A4E-A2EE-C804AEAE04CC}')
"scoop uninstall: registration removed $gone" | Tee-Object -Append "$env:RUNNER_TEMP\pack.txt"
Stop-Job $job -ErrorAction SilentlyContinue
@('## win-packaging', '', '```') + (Get-Content "$env:RUNNER_TEMP\pack.txt" | Select-Object -Last 40) + @('```') -join "`n" >> $env:GITHUB_STEP_SUMMARY
if (-not ($installed -and $reg -and $gone)) { exit 1 }
