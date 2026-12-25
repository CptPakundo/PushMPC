$logs = "$env:LOCALAPPDATA\PushMPC\logs"
$gate = @{}; $said = @{}
foreach ($r in 'evr', 'mpcvr', 'vmr9', 'madvr', 'null') {
  Remove-Item "$logs\filter-*.log" -ErrorAction SilentlyContinue
  $line = & "$env:RUNNER_TEMP\dshow_graph_test.exe" "$env:RUNNER_TEMP\clip.mp4" $r 8 2>&1 | Out-String
  $code = $LASTEXITCODE
  $f = @(Get-ChildItem $logs -Filter 'filter-*.log' -ErrorAction SilentlyContinue)
  $key = if ($f.Count) { (Get-Content $f[0].FullName | Select-String -Pattern 'input type|output type|status:|pass-through|multiplier|renderer|downstream' | Select-Object -First 6 | ForEach-Object { ($_.Line -replace '^\S+ \[\d+\] qpc [\d.]+ ', '') }) -join ' / ' } else { 'no filter log' }
  "$r (exit $code): $($line.Trim()) | filter: $key" | Tee-Object -Append "$env:OUT\run.txt"
  Write-Host "::notice title=graph + $r::exit $code $($line.Trim())"
  $gate[$r] = $code -eq 0
  $said[$r] = $line
  if ($f.Count) { Copy-Item $f[0].FullName "$env:OUT\filter-graph-$r.log" }
}
"GRAPH_EVR=$($gate['evr'])" >> $env:GITHUB_ENV
"GRAPH_MPCVR=$($gate['mpcvr'])" >> $env:GITHUB_ENV
# VMR-9 is required only where it plays behind the decoder alone: when the filter's connection fails, the tool's
# "control (no PushMPC)" line gives the decoder's own choice; a failed HRESULT there (0x8...) = this runner's VMR-9
# shows nothing at all (integrations 45956590495: not even the decoder's own choice connected)
$vmr9 = if ($gate['vmr9']) { 'True' } elseif ($said['vmr9'] -match "decoder's own choice -> 0x8[0-9A-Fa-f]{7}") { 'NoControl' } else { 'False' }
"GRAPH_VMR9=$vmr9" >> $env:GITHUB_ENV
