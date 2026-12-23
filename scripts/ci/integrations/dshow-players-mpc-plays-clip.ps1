$logs = "$env:LOCALAPPDATA\PushMPC\logs"
Get-ChildItem 'HKCU:\Software\MPC-BE\External Filters' -ErrorAction SilentlyContinue | ForEach-Object { $q = Get-ItemProperty $_.PSPath; "MPC-BE entry $($_.PSChildName): $($q.Name) enabled $($q.Enabled) load type $($q.LoadType)" } | Tee-Object -Append "$env:OUT\run.txt"
Remove-Item "$logs\filter-*.log" -ErrorAction SilentlyContinue
$m = Start-Process $env:MPCBE_EXE -ArgumentList "`"$env:RUNNER_TEMP\clip.mp4`"", '/play' -PassThru; Start-Sleep 20
if (-not $m.HasExited) { [void]$m.CloseMainWindow(); if (-not $m.WaitForExit(15000)) { $m.Kill() } }
Start-Sleep 2
$f = @(Get-ChildItem $logs -Filter 'filter-*.log' -ErrorAction SilentlyContinue)
"MPC-BE: filter log $(if ($f.Count) { $f[0].Name } else { 'none' })" | Tee-Object -Append "$env:OUT\run.txt"
if ($f.Count) { Copy-Item $f[0].FullName "$env:OUT\filter-mpcbe.log"; Get-Content $f[0].FullName | Select-Object -First 30 | Tee-Object -Append "$env:OUT\run.txt" }
"MPCBE_FILTER=$($f.Count -gt 0)" >> $env:GITHUB_ENV
