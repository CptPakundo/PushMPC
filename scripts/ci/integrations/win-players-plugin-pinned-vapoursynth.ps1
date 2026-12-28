. scripts/ci-players.ps1
Install-VsRuntime "$env:RUNNER_TEMP\vsdll\pushmpc_vs.dll" "$env:RUNNER_TEMP\dl"
python integrations/mpv/make-shaders.py "$env:LOCALAPPDATA\PushMPC\vsplugin\shaders"; if ($LASTEXITCODE) { throw "make-shaders.py failed" }
$clip = Get-Pinned $env:CLIP_URL '' "$env:RUNNER_TEMP\dl"
"CLIP=$clip" >> $env:GITHUB_ENV
Write-Host "clip $clip ($((Get-Item $clip).Length) bytes)"
