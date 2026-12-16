New-Item -ItemType Directory $env:OUT -Force | Out-Null
cl /nologo /std:c++20 /O2 /EHsc /W3 /utf-8 /DUNICODE /D_UNICODE /DNOMINMAX routes\dshow\tools\dshow_graph_test.cpp /Fe:"$env:RUNNER_TEMP\dshow_graph_test.exe" /link strmiids.lib ole32.lib oleaut32.lib user32.lib uuid.lib mfuuid.lib
if ($LASTEXITCODE -ne 0) { throw 'dshow_graph_test did not build' }
# LAV Filters: the system decoder the graph's Intelligent Connect finds (as in KMPlayer / GOM setups)
. scripts/ci-players.ps1
$a = Get-LatestAsset Nevcairiel/LAVFilters 'Installer\.exe$'
"LAV Filters $($a.Tag): installer exit $(Install-Silent $a.File)", (Install-MpcVideoRenderer), (Install-MadVr) | Tee-Object -Append "$env:OUT\run.txt"
Invoke-WebRequest $env:CLIP_URL -OutFile "$env:RUNNER_TEMP\clip.mp4"
