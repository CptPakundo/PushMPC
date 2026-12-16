$pm = "$env:LOCALAPPDATA\PushMPC"; New-Item -ItemType Directory "$pm\mpv-native" -Force | Out-Null
Copy-Item "$env:RUNNER_TEMP\mpvwin\PushMPC-mpv-windows\*" "$pm\mpv-native" -Recurse
foreach ($f in 'libmpv-2.dll', 'pushmpc-libmpv-forward.dll', 'pushmpc.lua') { if (-not (Test-Path "$pm\mpv-native\$f")) { throw "$f missing from the mpv build" } }
$log = "$env:RUNNER_TEMP\players.txt"; $dl = "$env:RUNNER_TEMP\dl"; New-Item -ItemType Directory $dl -Force | Out-Null
function Get-Zip([string]$repo, [string]$rx, [string]$dest, [string]$exe) {
  try {
    $rel = gh api "repos/$repo/releases/latest" | ConvertFrom-Json
    $a = $rel.assets | Where-Object { $_.name -match $rx } | Select-Object -First 1
    $f = Join-Path $dl $a.name; Invoke-WebRequest $a.browser_download_url -OutFile $f
    7z x $f "-o$dest" -y | Out-Null
    $e = Get-ChildItem $dest -Recurse -Filter $exe | Select-Object -First 1
    if ($e.DirectoryName -ne $dest) { Get-ChildItem $e.DirectoryName | Move-Item -Destination $dest -Force }
    "$repo $($rel.tag_name) $($a.name)" | Tee-Object -Append $log
  } catch { "${repo}: not installed ($_)" | Tee-Object -Append $log }
}
Get-Zip 'mpvnet-player/mpv.net' 'portable.*x64.*\.zip$|x64.*portable.*\.zip$' "$env:LOCALAPPDATA\Programs\mpv.net" 'mpvnet.exe'
Get-Zip 'mpc-qt/mpc-qt' 'win-x64.*\.zip$' "$env:LOCALAPPDATA\Programs\mpc-qt" 'mpc-qt.exe'
Remove-Item "$env:LOCALAPPDATA\Programs\mpc-qt\portable.txt" -ErrorAction SilentlyContinue
# Jellyfin Desktop: its Inno Setup installer, per user
try {
  $rel = gh api repos/jellyfin/jellyfin-desktop/releases/latest | ConvertFrom-Json
  $a = $rel.assets | Where-Object { $_.name -match 'windows-x64\.exe$' } | Select-Object -First 1
  Invoke-WebRequest $a.browser_download_url -OutFile "$dl\$($a.name)"
  $p = Start-Process "$dl\$($a.name)" -ArgumentList '/VERYSILENT', '/CURRENTUSER', '/SUPPRESSMSGBOXES', '/NORESTART' -PassThru; $p.WaitForExit(300000) | Out-Null
  "Jellyfin Desktop $($rel.tag_name) $($a.name), installer exit $($p.ExitCode)" | Tee-Object -Append $log
} catch { "Jellyfin Desktop: not installed ($_)" | Tee-Object -Append $log }
# Stremio: its official installer, per user
try {
  $v = (gh api repos/Stremio/stremio-shell-ng/releases/latest | ConvertFrom-Json).tag_name.TrimStart('v')
  $file = "StremioSetup-v${v}_x64.exe"; $got = $null
  foreach ($u in @("https://dl.strem.io/stremio-shell-ng/v$v/$file", "https://dl.strem.io/shell-win/v$v/$file", "https://github.com/Stremio/stremio-shell-ng/releases/download/v$v/$file")) {
    try { Invoke-WebRequest $u -OutFile "$dl\$file"; $got = $u; break } catch { }
  }
  if ($got) { $p = Start-Process "$dl\$file" -ArgumentList '/VERYSILENT', '/CURRENTUSER', '/SUPPRESSMSGBOXES', '/NORESTART' -PassThru; $p.WaitForExit(300000) | Out-Null; "Stremio $v, installer exit $($p.ExitCode)" | Tee-Object -Append $log }
  else { "Stremio ${v}: installer not found" | Tee-Object -Append $log }
} catch { "Stremio: not installed ($_)" | Tee-Object -Append $log }
Get-Process 'Jellyfin Desktop', 'stremio-shell-ng', 'stremio-runtime' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
