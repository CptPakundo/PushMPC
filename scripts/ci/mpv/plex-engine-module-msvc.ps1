cmake -S routes/mpv/engine -B build-engine -A x64 -DPME_VULKAN=OFF
if ($LASTEXITCODE) { throw 'configure' }
cmake --build build-engine --config Release --target pushmpc_engine --parallel
if ($LASTEXITCODE) { throw 'build' }
node schema/parts.js check mpv-engine=build-engine   # the parts' maps name every file this build read
if ($LASTEXITCODE) { throw 'a part''s map' }
$p = "$env:RUNNER_TEMP\plexlibs"
Copy-Item build-engine/out/pushmpc_engine.dll, routes/mpv/install/pushmpc-plex-native.ps1, scripts/pm_modules.ps1, routes/mpv/ci/SOURCES.txt $p
Get-ChildItem $p | ForEach-Object { "{0,10:N0}  {1}" -f $_.Length, $_.Name }
