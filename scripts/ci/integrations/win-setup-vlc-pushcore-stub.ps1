$log = "$env:RUNNER_TEMP\ux.txt"; $bad = @()
$pd = "$env:LOCALAPPDATA\PushMPC\vlc"; $vlcrc = Get-Content "$env:APPDATA\vlc\vlcrc" -Raw -ErrorAction SilentlyContinue
foreach ($x in 'libpushmpc_plugin.dll', 'pm_pushcore.dll', 'libpushmpc_d3d11_plugin.dll') { if (-not (Test-Path "$pd\$x")) { $bad += "VLC: $x not installed" } }
if ("$vlcrc" -notmatch '(?m)^vout=pushmpc_d3d11\r?$') { $bad += 'VLC: vout=pushmpc_d3d11 not set in vlcrc' }
"VLC files: $((Get-ChildItem $pd -File -ErrorAction SilentlyContinue).Name -join ', '); vlcrc vout $([regex]::Match("$vlcrc", '(?m)^vout=.*$').Value)" | Tee-Object -Append $log
$stub = Get-ChildItem "$env:RUNNER_TEMP\bridge" -Recurse -Filter pushcore.dll -ErrorAction SilentlyContinue | Select-Object -First 1
$clip = Get-ChildItem "$env:RUNNER_TEMP\vlcclips" -Recurse -Filter clip720.mkv -ErrorAction SilentlyContinue | Select-Object -First 1
$core = "$env:LOCALAPPDATA\PushMPC\core\pushcore.dll"
if (-not $stub -or -not $clip) { $bad += 'no bridge-win64 / clips artifact for the pushcore run' }
elseif (-not (Test-Path $core)) { $bad += 'no installed core' }
else {
  Copy-Item $core "$env:RUNNER_TEMP\pushcore.real.dll" -Force; Copy-Item $stub.FullName $core -Force
  try {
    $env:VLC_PLUGIN_PATH = [Environment]::GetEnvironmentVariable('VLC_PLUGIN_PATH', 'User')
    $vl = "$env:RUNNER_TEMP\vlc-pushcore.log"
    # what this VLC run itself writes into VLC's profile (the uninstall check compares that profile with the
    # one before Setup)
    function VlcProfile { @(Get-ChildItem "$env:APPDATA\vlc" -Recurse -File -Force -ErrorAction SilentlyContinue | Sort-Object FullName | ForEach-Object { "$((Get-FileHash $_.FullName).Hash.Substring(0, 12)) $($_.Length) $($_.FullName.Substring($env:APPDATA.Length))" }) }
    $prof0 = VlcProfile
    $p = Start-Process "$env:ProgramFiles\VideoLAN\VLC\vlc.exe" -PassThru -ArgumentList @('-I', 'dummy', '--no-audio', '--play-and-exit', '--avcodec-hw=none',
           '--pushmpc-engine=2', '--pushmpc-warp', '--pushmpc-smoother=2', '--file-logging', "--logfile=$vl", '--log-verbose=2', "`"$($clip.FullName)`"")
    if (-not $p.WaitForExit(90000)) { $p.Kill() }
    $pdiff = @(Compare-Object @($prof0 + '') @((VlcProfile) + '') | Where-Object { $_.InputObject })
    "VLC's profile, written by this VLC run: $(if ($pdiff.Count) { ($pdiff | ForEach-Object { "$($_.SideIndicator) $($_.InputObject)" }) -join ' ; ' } else { 'nothing' })" | Tee-Object -Append $log
    $lines = @(Select-String -Path $vl -Pattern 'PushMPC 0|using vout display module|PushMPC: close' -ErrorAction SilentlyContinue | ForEach-Object Line)
    $lines | Select-Object -First 6 | Tee-Object -Append $log
    if (-not ($lines -match 'PushMPC 0.*-> x2 \(pushcore: ')) { $bad += 'VLC: the installed module did not run on pushcore' }
    if (-not ($lines -match 'using vout display module "pushmpc_d3d11"')) { $bad += 'VLC: PushMPC''s Direct3D 11 output did not open' }
  } finally { Copy-Item "$env:RUNNER_TEMP\pushcore.real.dll" $core -Force }
}
if ($bad) { foreach ($b in $bad) { Write-Host "::error::$b" }; exit 1 }
'VLC: pushcore and the Direct3D 11 output from Setup''s install' | Tee-Object -Append $log
exit 0
