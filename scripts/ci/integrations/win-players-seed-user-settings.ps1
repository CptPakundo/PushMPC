$seed = @{
  "$env:APPDATA\mpv\mpv.conf" = "# mine`r`nvolume=70`r`n"
  "$env:APPDATA\mpv.net\mpv.conf" = "keep-open=no`r`n"
  "$env:APPDATA\mpc-qt\settings.json" = "{`n    `"playerOpenMode`": 0,`n    `"tweaksMpvOptionsFileChkBox`": false,`n    `"tweaksMpvOptionsFilePath`": `"`"`n}`n"
  "$env:APPDATA\jellyfin-mpv-shim\conf.json" = "{`n    `"mpv_ext`": false,`n    `"mpv_ext_path`": null`n}"
}
foreach ($k in $seed.Keys) { New-Item -ItemType Directory (Split-Path $k) -Force | Out-Null; [IO.File]::WriteAllText($k, $seed[$k]) }
$files = @($seed.Keys) + @("$env:APPDATA\Kodi\userdata\playercorefactory.xml", "$env:APPDATA\jellyfin-mpv-shim\mpv.conf", "$env:LOCALAPPDATA\PushMPC\mpc-qt-mpv.conf")
$snap = foreach ($f in $files) { if (Test-Path $f) { "$f=$((Get-FileHash $f).Hash)" } else { "$f=absent" } }
$snap += "PATH=" + [Environment]::GetEnvironmentVariable('Path', 'User')
$snap | Set-Content "$env:RUNNER_TEMP\before.txt"
$files -join "`n" | Set-Content "$env:RUNNER_TEMP\files.txt"
