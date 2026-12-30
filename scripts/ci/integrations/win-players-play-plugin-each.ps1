$env:PATH = "$env:VSSCRIPT_DIR;$env:PATH"
$res = [ordered]@{}
# the plugin keeps its log open: read with shared access
function Read-Logs([string]$dir) { (Get-ChildItem $dir -Filter *.log -ErrorAction SilentlyContinue | ForEach-Object {
  try { $fs = [IO.File]::Open($_.FullName, 'Open', 'Read', 'ReadWrite, Delete'); try { (New-Object IO.StreamReader($fs)).ReadToEnd() } finally { $fs.Dispose() } } catch { "(log locked: $($_.Exception.Message))" } }) -join "`n" }
function Test-Player([string]$name, [scriptblock]$start, [int]$wait = 30) {
  $logDir = "$env:RUNNER_TEMP\vslog-$($name -replace '\W', '')"; New-Item -ItemType Directory $logDir -Force | Out-Null
  $env:PUSHMPC_VS_LOG_DIR = $logDir
  $p = & $start
  # the plugin's log is locked while the player runs: wait, stop the player, then read it
  if ($p) { [void]$p.WaitForExit($wait * 1000) }
  if ($p -and -not $p.HasExited) { $p | Stop-Process -Force -ErrorAction SilentlyContinue }
  Get-Process mpv, mpvnet, mpc-qt, kodi -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
  Start-Sleep 3
  Get-Process mpv, mpvnet, mpc-qt, kodi -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
  $t = Read-Logs $logDir
  $ok = $t -match 'backend: '
  $line = ($t -split "`n" | Where-Object { $_ -match 'backend: |portable: output|portable: x1|create failed' } | Select-Object -First 3) -join ' | '
  $script:res[$name] = "$(if ($ok) { 'PLUGIN RAN' } else { 'no plugin log' }): $line"
  Write-Host "== $name : $($script:res[$name])"
}
Test-Player 'mpv' { Start-Process "$env:LOCALAPPDATA\Programs\mpv\mpv.com" -ArgumentList '--vo=null', '--ao=null', '--length=4', "`"$env:CLIP`"" -PassThru -RedirectStandardOutput "$env:RUNNER_TEMP\mpv-out.txt" -RedirectStandardError "$env:RUNNER_TEMP\mpv-err.txt" }
Get-Content "$env:RUNNER_TEMP\mpv-out.txt", "$env:RUNNER_TEMP\mpv-err.txt" -ErrorAction SilentlyContinue | Select-Object -Last 15
Test-Player 'mpv.net' { Start-Process "$env:LOCALAPPDATA\Programs\mpv.net\mpvnet.exe" -ArgumentList '--ao=null', "`"$env:CLIP`"" -PassThru }
Test-Player 'MPC-QT' { Start-Process "$env:LOCALAPPDATA\Programs\mpc-qt\mpc-qt.exe" -ArgumentList "`"$env:CLIP`"" -PassThru }
if (Test-Path "$env:ProgramFiles\Kodi\kodi.exe") { Test-Player 'Kodi (external mpv)' { Start-Process "$env:ProgramFiles\Kodi\kodi.exe" -ArgumentList "`"$env:CLIP`"" -PassThru } 60 }
$res.GetEnumerator() | ForEach-Object { "$($_.Key): $($_.Value)" } | Tee-Object "$env:RUNNER_TEMP\play.txt"
@('## win-players', '', '```') + (Get-Content "$env:RUNNER_TEMP\players.txt") + @('') + (Get-Content "$env:RUNNER_TEMP\play.txt") + @('```') -join "`n" >> $env:GITHUB_STEP_SUMMARY
if ($res['mpv'] -notmatch '^PLUGIN RAN') { Write-Host '::error::mpv did not run the plugin'; exit 1 }
