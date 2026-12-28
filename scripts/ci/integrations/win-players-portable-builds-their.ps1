$dl = "$env:RUNNER_TEMP\dl"; $pin = Get-Content scripts/vapoursynth-pin.json -Raw | ConvertFrom-Json
$log = "$env:RUNNER_TEMP\players.txt"
# shinchiro mpv (pinned) where PushMPC looks for it
$f = Join-Path $dl (Split-Path $pin.shinchiroMpv.url -Leaf); if (-not (Test-Path $f)) { Invoke-WebRequest $pin.shinchiroMpv.url -OutFile $f }
if ((Get-FileHash $f).Hash -ne $pin.shinchiroMpv.sha256) { throw 'mpv sha' }
7z x $f "-o$env:LOCALAPPDATA\Programs\mpv" -y | Out-Null
"mpv: $($pin.shinchiroMpv.tag)" | Tee-Object -Append $log
# mpv.net (latest release, portable zip)
$rel = gh api repos/mpvnet-player/mpv.net/releases/latest | ConvertFrom-Json
$a = $rel.assets | Where-Object { $_.name -match 'portable.*x64.*\.zip$|x64.*portable.*\.zip$' } | Select-Object -First 1
if (-not $a) { $a = $rel.assets | Where-Object { $_.name -match '\.zip$' -and $_.name -notmatch 'arm' } | Select-Object -First 1 }
$f = Join-Path $dl $a.name; if (-not (Test-Path $f)) { Invoke-WebRequest $a.browser_download_url -OutFile $f }
$d = "$env:LOCALAPPDATA\Programs\mpv.net"; 7z x $f "-o$d" -y | Out-Null
$exe = Get-ChildItem $d -Recurse -Filter mpvnet.exe | Select-Object -First 1
if ($exe.DirectoryName -ne $d) { Get-ChildItem $exe.DirectoryName | Move-Item -Destination $d -Force }
"mpv.net: $($rel.tag_name) $($a.name) sha256 $((Get-FileHash $f).Hash)" | Tee-Object -Append $log
Get-ChildItem $d -Filter '*mpv*.dll' | ForEach-Object { "  mpv.net libmpv: $($_.Name) $($_.Length)" | Tee-Object -Append $log }
# MPC-QT (latest release, portable zip)
$rel = gh api repos/mpc-qt/mpc-qt/releases/latest | ConvertFrom-Json
$a = $rel.assets | Where-Object { $_.name -match 'win-x64.*\.zip$' } | Select-Object -First 1
$f = Join-Path $dl $a.name; if (-not (Test-Path $f)) { Invoke-WebRequest $a.browser_download_url -OutFile $f }
$d = "$env:LOCALAPPDATA\Programs\mpc-qt"; 7z x $f "-o$d" -y | Out-Null
$exe = Get-ChildItem $d -Recurse -Filter mpc-qt.exe | Select-Object -First 1
if ($exe.DirectoryName -ne $d) { Get-ChildItem $exe.DirectoryName | Move-Item -Destination $d -Force }
Remove-Item "$d\portable.txt" -ErrorAction SilentlyContinue
"MPC-QT: $($rel.tag_name) $($a.name) sha256 $((Get-FileHash $f).Hash)" | Tee-Object -Append $log
# Kodi (latest stable Windows x64 installer from the official mirror, silent NSIS install)
try {
  $all = (Invoke-WebRequest 'https://mirrors.kodi.tv/releases/windows/win64/' -UseBasicParsing).Links.href | Where-Object { $_ -match '^kodi-[\d.]+-\w+-x64\.exe$' }
  $stable = @($all | Where-Object { $_ -notmatch '(?i)rc\d|beta|alpha' }); if ($stable.Count) { $all = $stable }
  $idx = $all | Sort-Object { [version](($_ -replace '^kodi-([\d.]+)-.*', '$1')) } | Select-Object -Last 1
  $f = Join-Path $dl $idx; if (-not (Test-Path $f)) { Invoke-WebRequest "https://mirrors.kodi.tv/releases/windows/win64/$idx" -OutFile $f }
  $p = Start-Process $f -ArgumentList '/S' -PassThru; if (-not $p.WaitForExit(300000)) { $p.Kill(); throw 'Kodi installer timed out' }
  "Kodi: $idx sha256 $((Get-FileHash $f).Hash), installer exit $($p.ExitCode)" | Tee-Object -Append $log
} catch { "Kodi: not installed ($_)" | Tee-Object -Append $log }
