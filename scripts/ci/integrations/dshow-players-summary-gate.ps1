@('## dshow-players', '', '```') + (Get-Content "$env:OUT\run.txt" -ErrorAction SilentlyContinue) + @('```') -join "`n" >> $env:GITHUB_STEP_SUMMARY
if ($env:GRAPH_EVR -ne 'True') { Write-Host '::error::the filter did not play in front of EVR (KMPlayer / GOM / Zoom Player route)'; exit 1 }
if ($env:GRAPH_MPCVR -ne 'True') { Write-Host '::error::the filter did not play in front of MPC Video Renderer in a plain graph'; exit 1 }
if ($env:GRAPH_VMR9 -eq 'False') { Write-Host '::error::the filter did not play in front of VMR-9, although VMR-9 plays behind the decoder alone'; exit 1 }
if ($env:GRAPH_VMR9 -eq 'NoControl') { Write-Host '::notice::VMR-9 not gated: it plays nothing on this runner, not even behind the decoder alone' }
if ($env:MPCBE_FILTER -ne 'True') { Write-Host '::error::MPC-BE did not create the filter'; exit 1 }
