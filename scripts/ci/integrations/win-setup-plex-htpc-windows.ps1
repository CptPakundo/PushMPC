$log = "$env:RUNNER_TEMP\plex.txt"
. scripts/ci-players.ps1; Install-WinGet
foreach ($id in 'Plex.PlexHTPC', 'Plex.Plex') {
  winget install --id $id -e --silent --accept-package-agreements --accept-source-agreements --disable-interactivity 2>&1 | Select-Object -Last 3
  "winget $id`: exit $LASTEXITCODE" | Tee-Object -Append $log
}
Get-Process -Name 'Plex', 'Plex HTPC' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$dumpbin = Get-ChildItem "$vs\VC\Tools\MSVC" -Recurse -Filter dumpbin.exe -ErrorAction SilentlyContinue | Where-Object FullName -match 'Hostx64\\x64' | Select-Object -First 1
foreach ($d in "$env:ProgramFiles\Plex\Plex HTPC", "$env:ProgramFiles\Plex\Plex") {
  if (-not (Test-Path $d)) { "$d`: not installed" | Tee-Object -Append $log; continue }
  $exe = Get-ChildItem $d -Filter 'Plex*.exe' | Select-Object -First 1
  "== $d ($($exe.Name) $($exe.VersionInfo.ProductVersion))" | Tee-Object -Append $log
  Get-ChildItem $d -File | Sort-Object Name | ForEach-Object { "  {0,12:N0}  {1}" -f $_.Length, $_.Name } | Tee-Object -Append $log
  $dll = Get-ChildItem $d -Filter '*mpv*.dll' | Select-Object -First 1
  if ($dll -and $dumpbin) {
    "  -- dumpbin /imports $($dll.Name):" | Tee-Object -Append $log
    & $dumpbin.FullName /nologo /imports $dll.FullName | Select-String -Pattern '^\s+\S+\.dll\s*$' | ForEach-Object { "    $($_.Line.Trim())" } | Tee-Object -Append $log
  }
  if ($dll) { "  $($dll.Name) SHA-256 $((Get-FileHash $dll.FullName).Hash)" | Tee-Object -Append $log }
}
Get-ChildItem 'HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall', 'HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall' -ErrorAction SilentlyContinue | ForEach-Object { Get-ItemProperty $_.PSPath } | Where-Object { "$($_.DisplayName)" -like 'Plex*' } | ForEach-Object { "Apps entry: $($_.DisplayName) $($_.DisplayVersion) [$(([int[]][char[]]"$($_.DisplayVersion)") -join ",")] ($($_.InstallLocation)) icon $($_.DisplayIcon)" } | Tee-Object -Append $log
pwsh -NoProfile -File scripts/pushmpc-plex.ps1 status -InstallDir "$env:RUNNER_TEMP\plex-probe" 2>&1 | Tee-Object -Append $log
@('## Plex on the runner', '', '```') + (Get-Content $log) + @('```') -join "`n" >> $env:GITHUB_STEP_SUMMARY
exit 0
