$log = "$env:RUNNER_TEMP\ux.txt"
. scripts/ci-players.ps1; Install-MpcHc | Tee-Object -Append $log
choco install vlc -y --no-progress --limit-output | Select-Object -Last 3
"VLC (Chocolatey): exit $LASTEXITCODE; vlc.exe $(Test-Path "$env:ProgramFiles\VideoLAN\VLC\vlc.exe")" | Tee-Object -Append $log
# a VLC that has played once (as MPC-HC above has run once): VLC writes its own files into %APPDATA%\vlc on its
# first run, which the uninstall check (that profile byte for byte as before Setup) must not count against Setup
Invoke-WebRequest $env:CLIP_URL -OutFile "$env:RUNNER_TEMP\first-run.mp4"
$v = Start-Process "$env:ProgramFiles\VideoLAN\VLC\vlc.exe" -PassThru -ArgumentList @('-I', 'dummy', '--no-audio', '--play-and-exit', '--run-time=2', "`"$env:RUNNER_TEMP\first-run.mp4`"")
if (-not $v.WaitForExit(60000)) { $v.Kill() }
"VLC's first run: exit $($v.ExitCode); its profile: $((Get-ChildItem "$env:APPDATA\vlc" -Recurse -File -Force -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName.Substring($env:APPDATA.Length) }) -join ', ')" | Tee-Object -Append $log
choco install kodi -y --no-progress --limit-output | Select-Object -Last 3
$kx = @("$env:ProgramFiles\Kodi\kodi.exe", "${env:ProgramFiles(x86)}\Kodi\kodi.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
"Kodi (Chocolatey): exit $LASTEXITCODE; $(if ($kx) { "$kx $((Get-Item $kx).VersionInfo.ProductVersion)" } else { 'not found' })" | Tee-Object -Append $log
choco install kmplayer -y --no-progress --limit-output | Select-Object -Last 3
$km = @("$env:ProgramFiles\KMPlayer 64X\KMPlayer64.exe", "${env:ProgramFiles(x86)}\KMPlayer\KMPlayer.exe") | Where-Object { Test-Path $_ }
"KMPlayer (Chocolatey): exit $LASTEXITCODE; $(if ($km) { $km -join ', ' } else { 'not found' })" | Tee-Object -Append $log
if (-not $km) {
  # the package can lag the vendor's download; a stand-in executable keeps the capture-mode check meaningful
  New-Item -ItemType Directory "$env:ProgramFiles\KMPlayer 64X" -Force | Out-Null
  Copy-Item "$env:SystemRoot\System32\notepad.exe" "$env:ProgramFiles\KMPlayer 64X\KMPlayer64.exe"
  "KMPlayer: stand-in executable (Chocolatey package not installed)" | Tee-Object -Append $log
  Write-Host '::warning title=KMPlayer::the Chocolatey package did not install; a stand-in executable is used for the capture-mode check'
}
exit 0   # a failed optional package (exit code of the last choco) is handled above
