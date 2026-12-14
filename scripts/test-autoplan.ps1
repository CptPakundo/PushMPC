<#
  Headless checks of Setup's Auto plan and capture mode (pushmpc-install.ps1 autoplan, pushmpc-capture.ps1), in a scratch
  folder: no GPU, no player, nothing of the user's touched (HKCU writes are skipped with -NoRegister).
    test-autoplan.ps1 -UpdaterExe <PushMpcUpdater.exe: the component engine Setup reads> [-Scratch <dir>]
  Checks: the frame generation order and upscaler per family (the family per adapter name is tests/setup_family_test.ps1's),
  the AMD FSR SDK 2.4 offer, pmml.txt from the TensorRT-RTX EP, from a pmml-autobench.json measurement, removed
  again when DirectML is the choice, and capture mode's Start menu entry made and removed.
#>
# -NoWindow: skip the two checks that open a charmap window (a run that must show nothing on screen)
param([Parameter(Mandatory)][string]$UpdaterExe, [string]$Scratch = (Join-Path ([IO.Path]::GetTempPath()) "pushmpc-autoplan-$PID"), [switch]$NoWindow)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$inst = Join-Path $here 'pushmpc-install.ps1'; $ux = @('-UpdaterExe', $UpdaterExe)   # every Setup run below reads that engine
$cap = Join-Path $here 'pushmpc-capture.ps1'
$ps = (Get-Process -Id $PID).Path
$fail = 0; $n = 0
# the plans must not see this PC's own settings: a key that is never created, and no PMML_RUNTIME / PUSHMPC_DISABLE_* from outside
$env:PUSHMPC_REG_ROOT = "Software\PushMPC-autoplan-test-$PID"
Remove-Item Env:PMML_RUNTIME -ErrorAction SilentlyContinue
Get-ChildItem Env: | Where-Object { $_.Name -like 'PUSHMPC_DISABLE_*' } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
function Test-That([bool]$ok, [string]$what) { $script:n++; if ($ok) { Write-Host "ok   $what" } else { Write-Host "FAIL $what" -ForegroundColor Red; $script:fail++ } }
function Get-Plan([string]$gpu, [string]$dir, [string[]]$more = @()) {
    $env:PUSHMPC_TEST_GPU = $gpu
    $lines = & $ps -NoProfile -ExecutionPolicy Bypass -File $inst autoplan -Machine -NoRegister @ux -InstallDir $dir @more
    $h = @{}; foreach ($l in $lines) { if ("$l" -match '^@@plan\|([^=]+)=(.*)$') { $h[$Matches[1]] = $Matches[2] } }
    return $h
}
if (Test-Path $Scratch) { Remove-Item $Scratch -Recurse -Force }
New-Item -ItemType Directory -Force $Scratch | Out-Null

# 1. route per adapter (vendor:device:name as Win32_VideoController reports them); the family column only names the case
#    and keys the FSR SDK 2.4 offer (setup_family_test.ps1 checks the family itself)
$cases = @(
    @('10DE:2B85:NVIDIA GeForce RTX 5090', 'RTX 50', 'NVIDIA VFG', 'RTX Video Super Resolution'),
    @('10DE:2684:NVIDIA GeForce RTX 4090', 'RTX 40', 'NVIDIA VFG', 'RTX Video Super Resolution'),
    @('10DE:2204:NVIDIA GeForce RTX 3090', 'RTX 30', 'RTX 30 port', 'RTX Video Super Resolution'),
    @('10DE:1E84:NVIDIA GeForce RTX 2070 SUPER', 'RTX 20', 'DLSS-G', 'RTX Video Super Resolution'),
    @('10DE:2184:NVIDIA GeForce GTX 1660', 'GTX', 'optical flow', 'GTX 16'),
    @('10DE:1F82:NVIDIA GeForce GTX 1650', 'GTX', 'PushFlow, then FSR 3.1 FG', 'GTX 16'),
    @('10DE:1B80:NVIDIA GeForce GTX 1080', 'GTX', 'PushFlow', 'NIS'),
    @('1002:7550:AMD Radeon RX 9070 XT', 'RX 9000', 'FSR 4', 'FSR 4.1'),
    @('1002:744C:AMD Radeon RX 7900 XTX', 'RX 7000', 'AMD FRC', 'ZLUDA'),
    @('1002:73BF:AMD Radeon RX 6800 XT', 'RX 6000', 'AMD FRC', 'FSR SDK 2.4'),
    @('1002:731F:AMD Radeon RX 5700 XT', 'RX 5000', 'AMD FRC', 'FSR'),
    @('1002:164E:AMD Radeon(TM) Graphics', 'Radeon', 'AMD FRC', 'FSR'),
    @('8086:56A0:Intel(R) Arc(TM) A770 Graphics', 'Intel', 'XeSS-FG', 'NIS'),
    @('5143:0C36:Qualcomm(R) Adreno(TM) X1-85 GPU', 'other GPU', 'PushFlow', 'NIS'),
    @('1414:008C:Microsoft Basic Display Adapter', 'none', '', '')
)
foreach ($c in $cases) {
    $p = Get-Plan $c[0] (Join-Path $Scratch 'none')
    if ($c[2]) { Test-That ($p['directshow'] -like "*$($c[2])*" -and $p['directshow'] -like "*$($c[3])*") "$($c[0].Split(':')[2]) ($($c[1])) route: $($p['directshow'])" }
    else { Test-That ($p['directshow'] -like '*none found*' -and $p['mpv'] -like 'portable*') "$($c[0].Split(':')[2]): no hardware GPU: $($p['directshow']) / $($p['mpv'])" }
    $offer = $c[1] -in 'RX 6000', 'RX 7000', 'RX 9000'
    Test-That (($p['fsrSdk240'] -like 'on:*') -eq $offer) "  FSR SDK 2.4: $($p['fsrSdk240'])"
}
$p = Get-Plan '1002:73BF:AMD Radeon RX 6800 XT' (Join-Path $Scratch 'none') @('-FidelityFx', 'Package')
Test-That ($p['fsrSdk240'] -like 'offered, declined*') "RX 6000 with -FidelityFx Package: $($p['fsrSdk240'])"

# 2. pmml.txt: a fake install (PushFlow's folder) and a fake pmml runtime with the TensorRT-RTX EP
$id = Join-Path $Scratch 'install'
$pf = Join-Path $id 'runtime\runtime\experimental\pushflow'
$rt = Join-Path $Scratch 'pmml'
New-Item -ItemType Directory -Force $pf, (Join-Path $rt 'graphs'), (Join-Path $rt 'eps\trt-rtx') | Out-Null
Set-Content (Join-Path $rt 'graphs\synth-yuv.onnx') 'stub'
Set-Content (Join-Path $rt 'eps\trt-rtx\ep.json') '{"name": "trt-rtx"}'
$p = Get-Plan '10DE:2684:NVIDIA GeForce RTX 4090' $id @('-PmmlRuntime', $rt, '-Apply')
$txt = Join-Path $pf 'pmml.txt'
Test-That ($p['pmmlBackend'] -eq 'ort:core:trt-rtx:0') "RTX 4090 + TensorRT-RTX EP: backend $($p['pmmlBackend'])"
Test-That ((Test-Path $txt) -and (Get-Content $txt -Raw) -match "(?m)^backend=ort:core:trt-rtx:0" -and (Get-Content $txt -Raw) -match [regex]::Escape("runtime=$rt")) "pmml.txt written: $((Get-Content $txt -ErrorAction SilentlyContinue) -join ' | ')"
Test-That (Test-Path (Join-Path $id 'auto-plan.json')) 'auto-plan.json written'
# GTX 16 (Turing, SM 7.5): TensorRT-RTX as on RTX (pushcore falls back to DirectML when its session fails)
$p = Get-Plan '10DE:2184:NVIDIA GeForce GTX 1660' $id @('-PmmlRuntime', $rt)
Test-That ($p['pmmlEps'] -eq 'trt-rtx' -and $p['pmmlBackend'] -eq 'ort:core:trt-rtx:0') "GTX 1660: candidate $($p['pmmlEps']), backend '$($p['pmmlBackend'])' ($($p['pmmlWhy']))"
$p = Get-Plan '10DE:1B80:NVIDIA GeForce GTX 1080' $id @('-PmmlRuntime', $rt)
Test-That (-not $p['pmmlEps']) "GTX 1080: no runtime candidate ('$($p['pmmlEps'])')"
# G15: Snapdragon (Adreno; DXGI's vendor "QCOM"): the QNN EP for the ARM64 mpv's ml engine
$p = Get-Plan '4D4F4351:0C36:Qualcomm(R) Adreno(TM) X1-85 GPU' $id @('-PmmlRuntime', $rt)
Test-That ($p['pmmlEps'] -eq 'qnn') "Snapdragon X: candidate '$($p['pmmlEps'])' (QNN EP)"
# an AMD card keeps DirectML (pmml's order without a measurement): pmml.txt goes again
$p = Get-Plan '1002:744C:AMD Radeon RX 7900 XTX' $id @('-PmmlRuntime', $rt, '-Apply')
Test-That (-not $p['pmmlBackend'] -and -not (Test-Path $txt)) "RX 7900 XTX without a measurement: DirectML, pmml.txt removed ($($p['pmmlWhy']))"
# G11: a Radeon is offered AMD's GPU EP from Windows ML's catalog (Auto's measurement then picks it or DirectML)
Test-That ($p['pmmlEps'] -eq 'amdgpu') "RX 7900 XTX: candidate '$($p['pmmlEps'])' (AMD GPU EP from Windows ML's catalog)"
# a measurement on this card picks the fastest network that ran
$cache = @'
{
  "schema": 1,
  "entries": {
    "AMD Radeon RX 7900 XTX|1002:744C|test|1920x1080": {"time": 1, "pmml": "1", "results": {
      "a": {"candidate": "ort:directml:dml:0|balanced|pert", "ok": 1, "error": "", "initMs": 1, "packMs": 1, "netMs": 9.5, "synthMs": 1, "netW": 960, "netH": 544, "describe": ""},
      "b": {"candidate": "ort:core:amdgpu:0|balanced|pert", "ok": 1, "error": "", "initMs": 1, "packMs": 1, "netMs": 6.25, "synthMs": 1, "netW": 960, "netH": 544, "describe": ""},
      "c": {"candidate": "ort:core:openvino:0|balanced|pert", "ok": 0, "error": "no device", "initMs": 0, "packMs": 0, "netMs": 0, "synthMs": 0, "netW": 0, "netH": 0, "describe": ""}
    }}
  }
}
'@
Set-Content (Join-Path $rt 'pmml-autobench.json') $cache
$p = Get-Plan '1002:744C:AMD Radeon RX 7900 XTX' $id @('-PmmlRuntime', $rt, '-Apply')
Test-That ($p['pmmlBackend'] -eq 'ort:core:amdgpu:0' -and (Get-Content $txt -Raw) -match '(?m)^backend=ort:core:amdgpu:0') "measured: $($p['pmmlWhy'])"

# 2b. the pmml folder has several owners: pmml-fetch.ps1 swaps in only its own items (offline: a pinned stand-in package
#     already in the cache), so the content model and the anime upscalers fetched before it stay; an old runtime's items
#     and its measurement go
$po = Join-Path $Scratch 'pmmlown'; $pc = Join-Path $Scratch 'pmmlown-cache'
New-Item -ItemType Directory -Force (Join-Path $po 'content-model'), (Join-Path $po 'graphs\anime-sr'), (Join-Path $po 'ort\old'), $pc | Out-Null
foreach ($f in 'content-model\vision_model_fp16.onnx', 'graphs\anime-sr\ArtCNN_C4F16.onnx', 'graphs\sr_in.onnx', 'ort\old\onnxruntime.dll', 'pmml-autobench.json') { Set-Content (Join-Path $po $f) 'stub' }
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$zp = Join-Path $pc 'stand-in.ort.1.0.0.nupkg'
$z = [IO.Compression.ZipFile]::Open($zp, 'Create')
try { $w = New-Object IO.StreamWriter(($z.CreateEntry('runtimes/win-x64/native/onnxruntime.dll')).Open()); $w.Write('stub'); $w.Dispose() } finally { $z.Dispose() }
$pinFile = Join-Path $Scratch 'pmmlown-pin.json'
@{ onnxruntime = @{ core = @{ version = '1.0.0'; platforms = @{ 'win-x64' = @{ url = 'https://example.invalid/stand-in.ort.1.0.0.nupkg'; sha256 = (Get-FileHash $zp -Algorithm SHA256).Hash; extract = @('runtimes/win-x64/native/*.dll') } } } }; eps = @{} } | ConvertTo-Json -Depth 6 | Set-Content $pinFile
$o = @(& $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $here 'pmml-fetch.ps1') -Pin $pinFile -Out $po -Flavors core -Cache $pc 2>&1)
$rc = $LASTEXITCODE
$kept = @('content-model\vision_model_fp16.onnx', 'graphs\anime-sr\ArtCNN_C4F16.onnx', 'graphs\sr_in.onnx' | Where-Object { Test-Path (Join-Path $po $_) })
Test-That ($rc -eq 0 -and (Test-Path (Join-Path $po 'ort\core\onnxruntime.dll')) -and (Test-Path (Join-Path $po 'fetched.json'))) "pmml-fetch (cached stand-in): exit $rc, ort\core + fetched.json in place ($($o -join ' | '))"
Test-That ($kept.Count -eq 3) "pmml-fetch keeps the folder's other owners: $($kept.Count)/3 ($($kept -join ', '))"
Test-That (-not (Test-Path (Join-Path $po 'ort\old')) -and -not (Test-Path (Join-Path $po 'pmml-autobench.json')) -and -not (Test-Path "$po.part")) 'pmml-fetch drops the old runtime''s items and its measurement'

# 2c. status -Verify checks every folder state.json says a fetch step filled (its manifest.txt), like the components
$vi = Join-Path $Scratch 'verify'; $cm = Join-Path $vi 'pmml\content-model'
New-Item -ItemType Directory -Force $cm | Out-Null
Set-Content (Join-Path $cm 'vision_model_fp16.onnx') 'stub'
$fi = Get-Item (Join-Path $cm 'vision_model_fp16.onnx')
[IO.File]::WriteAllLines((Join-Path $cm 'manifest.txt'), [string[]]@('component=pmml\content-model', "file $((Get-FileHash $fi.FullName -Algorithm SHA256).Hash) $($fi.Length) vision_model_fp16.onnx"))
'{ "fetched": [ "pmml\\content-model" ] }' | Set-Content (Join-Path $vi 'state.json')
$good = (@(& $ps -NoProfile -ExecutionPolicy Bypass -File $inst status -Verify -NoRegister @ux -InstallDir $vi 2>&1) -join ' | ')
Remove-Item $fi.FullName
$bad = (@(& $ps -NoProfile -ExecutionPolicy Bypass -File $inst status -Verify -NoRegister @ux -InstallDir $vi 2>&1) -join ' | ')
$line = { param($t) ($t -split ' \| ' | Where-Object { $_ -match 'content-model' }) -join '' }
Test-That ($good -match 'pmml\\content-model.*all hashes match' -and $bad -match 'pmml\\content-model.*PROBLEM: vision_model_fp16\.onnx missing') "status -Verify over state.json's fetched folders: intact '$(& $line $good)', file gone '$(& $line $bad)'"

# 3. capture mode: the Start menu entry made and removed (scratch Start menu, no PushFPS download)
$sm = Join-Path $Scratch 'startmenu'
$ci = Join-Path $Scratch 'capinstall'
& $cap enable -InstallDir $ci -StartMenu $sm -Players @('KMPlayer 64X', 'Plex for Windows (native upscaling only)')
Test-That (Test-Path (Join-Path $sm 'PushMPC Capture.lnk')) 'capture enable: Start menu entry'
$st = Get-Content (Join-Path $ci 'capture\capture.json') -Raw | ConvertFrom-Json
Test-That ($st.enabled -and @($st.players).Count -eq 2) "capture state: $(@($st.players) -join ', ')"
$o = @(& $ps -NoProfile -ExecutionPolicy Bypass -File $cap launch -InstallDir $ci -DryRun -Machine -PushFpsDir (Join-Path $Scratch 'no-pushfps'))
Test-That (($o -join ' ') -match 'would ask, then install PushFPS') "capture launch without its PushFPS: asks first ($($o -join ' | '))"
# the player's window opened directly (a stand-in PushFPS 4.5.3 and a charmap window as the player)
$fake = Join-Path $Scratch 'fake-pushfps'; New-Item -ItemType Directory -Force $fake | Out-Null
Copy-Item "$env:SystemRoot\System32\notepad.exe" (Join-Path $fake 'PushFPS.exe'); Set-Content (Join-Path $fake 'PushFPS-VERSION.txt') 'PushFPS 4.5.3'
$np = $null; if (-not $NoWindow) { try { $np = Start-Process (Join-Path $env:SystemRoot 'System32\charmap.exe') -PassThru; Start-Sleep 3; $np.Refresh() } catch { } }
if ($np -and -not $np.HasExited -and $np.MainWindowHandle -and $np.MainWindowHandle -ne [IntPtr]::Zero) {
    $o = @(& $ps -NoProfile -ExecutionPolicy Bypass -File $cap launch -InstallDir $ci -DryRun -Machine -PushFpsDir $fake -Player charmap)
    $uri = "screen:0:$([uint64]$np.MainWindowHandle.ToInt64()):0:0:2:0:0:0:0"
    Test-That (($o -join ' ') -match [regex]::Escape("--page min $uri")) "capture launch: the player's window as the last argument ($($o -join ' | '))"
    Set-Content (Join-Path $fake 'PushFPS-VERSION.txt') 'PushFPS 9.9.9'
    $o = @(& $ps -NoProfile -ExecutionPolicy Bypass -File $cap launch -InstallDir $ci -DryRun -Machine -PushFpsDir $fake -Player charmap)
    Test-That (($o -join ' ') -match '--dialog screen' -and ($o -join ' ') -notmatch 'screen:0:') "capture launch with an untested PushFPS: the window picker ($($o -join ' | '))"
} else { Write-Host 'skip window start checks: -NoWindow, or no desktop window on this machine' }
if ($np) { Stop-Process -Id $np.Id -Force -ErrorAction SilentlyContinue }
& $ps -NoProfile -ExecutionPolicy Bypass -File $cap disable -InstallDir $ci -StartMenu $sm
Test-That (-not (Test-Path $sm) -and -not (Test-Path (Join-Path $ci 'capture'))) 'capture disable: entry and folder removed'

# 4. the VLC installer's version check (file versions come as "3,0,24,0" or "3.0.24.0")
$vlcInst = Join-Path (Split-Path $here) 'routes\vlc\install\pushmpc-vlc.ps1'
if (Test-Path $vlcInst) {
    foreach ($c in @(@('3,0,24,0', 'VLC 3.0'), @('3.0.24.0', 'VLC 3.0'), @('3.0.21', 'VLC 3.0'), @('4.0.0', 'not VLC 3.0'), @('3,1,0,0', 'not VLC 3.0'), @('13.0.1', 'not VLC 3.0'))) {
        $r = "$(& $ps -NoProfile -ExecutionPolicy Bypass -File $vlcInst -TestVersion $c[0])".Trim()
        Test-That ($r -eq $c[1]) "pushmpc-vlc.ps1 version '$($c[0])': $r (want $($c[1]))"
    }
}

# 5. the runtime package's vendor (Resolve-GpuVendor, action gpu-vendor): kept while a card of the installed vendor is there,
#    switched after a swap to the other vendor (update and Setup's Repair follow it)
$nv = '10DE:2B85:NVIDIA GeForce RTX 5090'; $amd = '1002:7550:AMD Radeon RX 9070 XT'; $igpu = '1002:13C0:AMD Radeon(TM) Graphics'
$intel = '8086:7D55:Intel(R) Arc(TM) Graphics'; $basic = '1414:008C:Microsoft Basic Display Adapter'
$vd = Join-Path $Scratch 'vendor'
foreach ($c in @(
        @('', $nv, 'NVIDIA', 'fresh install, NVIDIA card'), @('', $amd, 'AMD', 'fresh install, AMD card'), @('', $intel, 'AMD', 'fresh install, Intel only'),
        @('', "$igpu;$nv", 'NVIDIA', 'fresh install, AMD iGPU + NVIDIA'),
        @('NVIDIA', $nv, 'NVIDIA', 'NVIDIA installed, NVIDIA card'), @('NVIDIA', $amd, 'AMD', 'NVIDIA installed, swapped to AMD'),
        @('NVIDIA', "$igpu;$nv", 'NVIDIA', 'NVIDIA installed, AMD iGPU + NVIDIA'), @('NVIDIA', $intel, 'AMD', 'NVIDIA installed, Intel only'),
        @('NVIDIA', $basic, 'NVIDIA', 'NVIDIA installed, only a software adapter'), @('NVIDIA', '', 'NVIDIA', 'NVIDIA installed, no controller'),
        @('NVIDIA', '1AB8:0001:Remote Display Adapter', 'NVIDIA', 'NVIDIA installed, only an unknown adapter'),
        @('AMD', $amd, 'AMD', 'AMD installed, AMD card'), @('AMD', $nv, 'NVIDIA', 'AMD installed, swapped to NVIDIA'),
        @('AMD', "$amd;$nv", 'AMD', 'AMD installed, AMD + NVIDIA'), @('AMD', $intel, 'AMD', 'AMD installed, Intel only'),
        @('AMD', "$intel;$nv", 'NVIDIA', 'AMD installed (Intel PC), NVIDIA card added'))) {
    if (Test-Path $vd) { Remove-Item $vd -Recurse -Force }
    New-Item -ItemType Directory -Force (Join-Path $vd 'runtime') | Out-Null
    if ($c[0]) { [IO.File]::WriteAllLines((Join-Path $vd 'runtime\manifest.txt'), [string[]]@('component=runtime', "vendor=$($c[0])")) }
    $env:PUSHMPC_TEST_CONTROLLERS = if ($c[1]) { $c[1] } else { ';' }   # ';' = a list with no controller in it
    $lines = @(& $ps -NoProfile -ExecutionPolicy Bypass -File $inst gpu-vendor -Machine -NoRegister @ux -InstallDir $vd)
    $got = ($lines | Where-Object { "$_" -match '^@@plan\|vendor=' } | ForEach-Object { "$_" -replace '^@@plan\|vendor=', '' }) -join ','
    $said = @($lines | Where-Object { "$_" -match 'graphics card changed' }).Count
    $wantSaid = [int]($c[0] -and $c[0] -ne $c[2])
    # the change line names the cards present now (Intel too), not a fixed package pair
    $cards = @(@($c[1].Split(';') | Where-Object { $_ } | ForEach-Object { @{ '10DE' = 'NVIDIA'; '1002' = 'AMD'; '8086' = 'Intel' }[$_.Split(':')[0]] }) | Where-Object { $_ } | Sort-Object -Unique) -join ' + '
    $named = -not $wantSaid -or @($lines | Where-Object { "$_" -match [regex]::Escape("graphics card changed (now $cards)") }).Count -eq 1
    Test-That ($got -eq $c[2] -and $said -eq $wantSaid -and $named) "runtime vendor, $($c[3]): $got (want $($c[2])), change line $said (want $wantSaid)$(if ($wantSaid) { ", names '$cards': $named" })"
}
$env:PUSHMPC_TEST_CONTROLLERS = $amd
$got = "$(& $ps -NoProfile -ExecutionPolicy Bypass -File $inst gpu-vendor -Machine -NoRegister @ux -InstallDir $vd -Gpu NVIDIA)"
Test-That ($got -match '@@plan\|vendor=NVIDIA') "runtime vendor, -Gpu NVIDIA on an AMD card: $got"
Remove-Item Env:PUSHMPC_TEST_CONTROLLERS -ErrorAction SilentlyContinue

Remove-Item Env:PUSHMPC_TEST_GPU -ErrorAction SilentlyContinue
Remove-Item Env:PUSHMPC_REG_ROOT -ErrorAction SilentlyContinue
Remove-Item $Scratch -Recurse -Force -ErrorAction SilentlyContinue
Write-Host "$($n - $fail)/$n passed"
if ($fail) { exit 1 }
