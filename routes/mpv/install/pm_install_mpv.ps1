# PushMPC Setup's mpv part: the VapourSynth route, PushMPC's own mpv, players with their own libmpv.
# Loaded by pushmpc-install.ps1 (pm_names.ps1 $PmShipFiles); runs in its scope, reads its parameters.

# ------------------------------------------------------------------------------------------------ mpv route (preview)
function Get-MpvIntegrationScript {
    foreach ($p in @((Join-Path $InstallDir 'vsplugin\mpv-integration.ps1'), $(if ($StageDir) { Join-Path $StageDir 'vsplugin\mpv-integration.ps1' }), (Join-Path $repo 'integrations\mpv\mpv-integration.ps1'))) {
        if ($p -and (Test-Path -LiteralPath $p)) { return $p }
    }
    return ''
}
# Runs mpv-integration.ps1 in this process (dot-sourced here, so its param variables stay in this function: the
# parameters below must not share their names: Action, Root, ScriptPath, MpvExe, NoSmplayer, RuntimeOnPath).
function Invoke-MpvIntegration([string]$mpvAction, [switch]$onPath, [switch]$noSm) {
    $mi = Get-MpvIntegrationScript
    if (-not $mi) { Warn 'mpv-integration.ps1 not found'; return @() }
    . $mi
    if ($mpvAction -eq 'Detect') { return (Find-PmPlayers (Get-PmEnv $MpvRoot) @()) }
    return @(Invoke-PmMpvIntegration -Action $mpvAction -Root $MpvRoot -ScriptPath (Join-Path $InstallDir 'vsplugin\pushmpc.vpy') -MpvExe @() `
        -NoSmplayer:$noSm -RuntimeOnPath:$onPath -WhatIf:$DryRun)
}
# 'ours' (installed or fetched), 'user' (a VapourSynth already on the PATH), 'dry', or '' (not available)
# the folder with VSScript.dll in a runtime folder: its root (older portables) or the wheel's package folder (R7x+)
function Get-VsScriptDir([string]$root) {
    foreach ($d in @($root, (Join-Path $root 'lib\site-packages\vapoursynth'))) { if (Test-Path -LiteralPath (Join-Path $d 'VSScript.dll')) { return $d } }
    return ''
}
# RC2 F5: SVP puts its mpv64 folder (with SVP's own VSScript.dll and Python) on the user PATH. That VapourSynth belongs
# to SVP (its version, its plugins, updated by SVP): it never counts as the user's own; PushMPC fetches its own runtime.
function Test-InSvpFolder([string]$dir) {
    $d = $dir.Trim().Trim('"').TrimEnd('\')
    if (-not $d) { return $false }
    $roots = if ($MpvRoot) { @("$MpvRoot\Program Files\SVP 4", "$MpvRoot\Program Files (x86)\SVP 4") } else { @("$env:ProgramFiles\SVP 4", "${env:ProgramFiles(x86)}\SVP 4") }
    foreach ($r in $roots) { if ($r -and ($d -ieq $r -or $d.StartsWith("$r\", [StringComparison]::OrdinalIgnoreCase))) { return $true } }
    return $d -match '\\SVP ?4(\\|$)'
}
# the PATH searched for a VapourSynth of the user's own: the process PATH; with -MpvRoot (tests) the fake root's
# user-path.txt, as mpv-integration.ps1 keeps it
function Get-VsSearchPath {
    if (-not $MpvRoot) { return @($env:PATH -split ';' | Where-Object { $_ }) }
    $f = Join-Path $MpvRoot 'user-path.txt'
    if (-not (Test-Path -LiteralPath $f)) { return @() }
    return @([IO.File]::ReadAllText($f) -split ';' | ForEach-Object { $_.Trim() } | Where-Object { $_ })
}
# our VapourSynth, new or from an earlier Setup, with Microsoft's files: 'ours', or '' when it cannot start on this PC. Starting it
# loads the programs of Python's folder and of the one with VSScript.dll: what these lack must be in Windows' own folder, where the
# loader looks next. A plugin that lacks a file only stays out itself.
function Complete-VapourSynth {
    if (-not (Add-VcFiles $VsRuntimeDir).Error) { return 'ours' }
    $start = @($VsRuntimeDir, (Get-VsScriptDir $VsRuntimeDir) | Sort-Object -Unique | ForEach-Object { Get-ChildItem -LiteralPath $_ -File } | ForEach-Object FullName)
    if (@(Get-VcGaps $start | Where-Object { -not $_.Arch -or -not (Test-Path -LiteralPath "$env:SystemRoot\System32\$($_.Name)") }).Count) { return '' }
    return 'ours'
}
function Get-VapourSynthRuntime {
    if (Get-VsScriptDir $VsRuntimeDir) { Info "VapourSynth runtime: $VsRuntimeDir"; return (Complete-VapourSynth) }
    foreach ($d in (Get-VsSearchPath)) {
        if (-not (Test-Path -LiteralPath (Join-Path $d 'VSScript.dll'))) { continue }
        if ((Join-Path $d '.').TrimEnd('.\') -ieq $VsRuntimeDir.TrimEnd('\')) { continue }
        if (Test-InSvpFolder $d) { Info "VapourSynth on the PATH in $d belongs to SVP (left alone): PushMPC uses its own runtime"; continue }
        Info "VapourSynth runtime: your own installation ($d)"; return 'user'
    }
    if (@((Get-ComponentPlan).skipped | Where-Object { $_.id -eq 'vapoursynth' -and $_.why -eq 'removed by the user' }).Count) { Info 'VapourSynth runtime: you removed it in PushMPC, so it stays out (add it again there)'; return '' }
    if ($DryRun) { Dry "would bring VapourSynth and its Python (pinned) into $VsRuntimeDir"; return 'dry' }
    $stage = Join-Path $InstallDir 'staging\vapoursynth'
    if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
    if ($err = Save-ComponentFiles @('vapoursynth-python', 'vapoursynth') $stage) { Warn "VapourSynth could not be brought: $err"; return '' }
    Write-Manifest $stage @{ component = 'vapoursynth' }
    if (Test-Path $VsRuntimeDir) { Remove-Item $VsRuntimeDir -Recurse -Force }
    New-Item -ItemType Directory -Force (Split-Path $VsRuntimeDir) | Out-Null
    Move-Item $stage $VsRuntimeDir
    Info "VapourSynth runtime installed: $VsRuntimeDir"
    return (Complete-VapourSynth)
}
function Install-MpvRoute($state) {
    if ($NoMpv) { Info 'mpv route skipped (-NoMpv)'; return }
    $src = Join-Path $StageDir 'vsplugin'
    if (-not (Read-Manifest $src)) { Info 'mpv route: not in this build (the vsplugin component is not staged; pushmpc_vs.dll is not built yet)'; return }
    $bad = Test-ComponentFiles $src
    if ($bad) { Warn "mpv route skipped: $src is not complete ($bad)"; return }
    $players = @(Invoke-MpvIntegration 'Detect')
    foreach ($p in $players) { Info ("{0}: {1} ({2})" -f $p.Player, $p.Exe, $p.Note) }
    if (-not @($players | Where-Object { $_.Managed }).Count) { Info 'mpv route: no mpv or SMPlayer found, nothing changed (run setup again after installing one)'; return }
    $new = Read-Manifest $src
    $diff = Get-ComponentDifference (Join-Path $InstallDir 'vsplugin') $src
    if (-not $diff) { Info "vsplugin $($new.kv['version']) is already installed (every file matches this setup's)" }
    elseif ((Invoke-UpdaterApply @([pscustomobject]@{ name = 'vsplugin'; version = $new.kv['version']; staging = $src })) -eq 2) { Warn "$UpdMessage Only the files move then: run Setup again afterwards so mpv and SMPlayer use them."; return }
    else { Info "vsplugin $($new.kv['version']) installed" }
    $rt = Get-VapourSynthRuntime
    if (-not $rt) {
        Warn 'PushMPC stays off in mpv and SMPlayer: VapourSynth, which it needs there, cannot start on this PC yet. Run Setup again with an internet connection.'
        if ((Test-Path $MpvStateFile) -and -not $DryRun) { foreach ($r in (Invoke-MpvIntegration 'Uninstall')) { Info ("{0}: {1} ({2})" -f $r.Player, $r.Result, $r.Config) } }   # an earlier Setup had switched it on
        return
    }
    $smRunning = -not $DryRun -and (Get-PlayerProcesses 'smplayer').Count
    if ($smRunning) { Warn 'SMPlayer is running: its smplayer.ini is left alone (SMPlayer rewrites it when it closes); run setup again with SMPlayer closed.' }
    $rows = Invoke-MpvIntegration 'Install' -onPath:($rt -ne 'user') -noSm:$smRunning
    foreach ($r in $rows) { Info ("{0}: {1} ({2}){3}" -f $r.Player, $r.Result, $r.Config, $(if ($r.Note) { "; $($r.Note)" } else { '' })) }
    if (-not $DryRun) { Set-StateValue $state 'mpvRoute' (Get-Date).ToString('s') }
}
function Show-MpvStatus {
    $vs = Join-Path $InstallDir 'vsplugin'
    if (-not (Read-Manifest $vs)) { Info 'vsplugin (mpv route): not installed'; return }
    $line = Component-Summary $vs; $bad = Test-ComponentFiles $vs -Hash:$Verify; if ($bad) { $line += " - PROBLEM: $bad" }
    Info ("{0,-8} {1}" -f 'vsplugin', $line)
    Info "VapourSynth runtime: $(if (Get-VsScriptDir $VsRuntimeDir) { $VsRuntimeDir } else { 'not installed' })"
    if (Get-MpvIntegrationScript) { foreach ($r in (Invoke-MpvIntegration 'Status')) { Info ("{0}: installed {1} ({2}){3}" -f $r.Player, $r.Installed, $(if ($r.Config) { $r.Config } else { $r.Exe }), $(if ($r.Note) { "; $($r.Note)" } else { '' })) } }
}
function Uninstall-MpvRoute($state) {
    if ($NoMpv) { Info 'mpv and SMPlayer settings left as they are (-NoMpv)'; return }
    $vs = Join-Path $InstallDir 'vsplugin'
    $ours = Read-Manifest $VsRuntimeDir
    $ours = $ours -and $ours.kv['component'] -eq 'vapoursynth'
    if (-not (Test-Path $MpvStateFile) -and -not (Test-Path $vs) -and -not $ours) { return }   # the mpv route was never set up
    if (Get-MpvIntegrationScript) {
        foreach ($r in (Invoke-MpvIntegration 'Uninstall')) { Info ("{0}: {1} ({2})" -f $r.Player, $r.Result, $r.Config) }
    } else { Warn "mpv-integration.ps1 not found: mpv.conf / smplayer.ini changes (recorded in $MpvStateFile) are not undone" }
    foreach ($d in @($vs, $(if ($ours -and $Action -ne 'step-uninstall') { $VsRuntimeDir }))) {   # this part alone taken out: VapourSynth is a part of its own
        if (-not $d -or -not (Test-Path $d)) { continue }
        $h = @(Get-Holders $d)
        if ($h.Count) { Warn "$d is in use (close $((@($PmPlayers | Where-Object { $_.os -eq 'win' -and @($_.detect.proc | Where-Object { $h.ProcessName -contains $_ }).Count }).name) -join ', ')): not removed"; continue }
        if ($DryRun) { Dry "would remove $d" } else { Remove-Item $d -Recurse -Force; Info "removed $d" }
    }
    if ($state.PSObject.Properties['mpvRoute']) { $state.PSObject.Properties.Remove('mpvRoute') }
}


# ------------------------------------------------------------------------------------------------ PushMPC's own mpv (optional)
# The mpv build from the release (mpvbuild.json in the filter component: URL and SHA-256), installed by
# routes\mpv\install\pushmpc-native.ps1 into <InstallDir>\mpv-native, with a Start menu entry ($PmStartMenu row mpv). The user's own
# mpv keeps the VapourSynth route.
# an mpv-family player on this PC (MpvBuild Auto): mpv, or a player with its own libmpv
function Test-MpvFamily {
    if (@(Get-Command mpv.exe, mpvnet.exe -ErrorAction SilentlyContinue).Count) { return $true }
    $roots = @("$env:ProgramFiles", ${env:ProgramFiles(x86)}, (Join-Path $env:LOCALAPPDATA 'Programs'), (Join-Path $env:USERPROFILE 'scoop\apps')) | Where-Object { $_ }
    $rel = @('mpv\mpv.exe', 'mpv\current\mpv.exe', 'mpv.net\mpvnet.exe', 'mpv.net\current\mpvnet.exe', 'mpc-qt\mpc-qt.exe', 'mpc-qt\current\mpc-qt.exe',
             'Jellyfin Desktop\Jellyfin Desktop.exe', 'Jellyfin Media Player\JellyfinMediaPlayer.exe', 'Stremio\stremio-shell-ng.exe', 'LNV\Stremio-5\stremio-shell-ng.exe')
    foreach ($r in $roots) { foreach ($x in $rel) { if (Test-Path -LiteralPath (Join-Path $r $x)) { return $true } } }
    return $false
}
# The OS's own architecture (ARM64 / AMD64 / x86), also from an emulated process: an x64 process under Prism sees
# PROCESSOR_ARCHITECTURE=AMD64 and no PROCESSOR_ARCHITEW6432, so IsWow64Process2 first, then the variables, then WMI
function Get-NativeArch {
    try {
        if (-not ('PushMpcArch.Native' -as [type])) {
            Add-Type -Namespace PushMpcArch -Name Native -MemberDefinition '[DllImport("kernel32.dll", SetLastError = true)] public static extern bool IsWow64Process2(IntPtr process, out ushort processMachine, out ushort nativeMachine);' -ErrorAction Stop
        }
        [uint16]$pm = 0; [uint16]$nm = 0
        if ([PushMpcArch.Native]::IsWow64Process2([Diagnostics.Process]::GetCurrentProcess().Handle, [ref]$pm, [ref]$nm)) {
            switch ($nm) { 0xAA64 { return 'ARM64' } 0x8664 { return 'AMD64' } 0x014C { return 'x86' } }
        }
    } catch {}
    $a = if ($env:PROCESSOR_ARCHITEW6432) { $env:PROCESSOR_ARCHITEW6432 } else { $env:PROCESSOR_ARCHITECTURE }
    if ($a -eq 'ARM64') { return 'ARM64' }
    try { if (@(Get-CimInstance Win32_Processor -ErrorAction Stop)[0].Architecture -eq 12) { return 'ARM64' } } catch {}
    return $a
}
# NVIDIA's Video Effects runtime for the ARM64 mpv's NVIDIA engine (RTX Spark): the component row nvidia-vfx-arm64, with that mpv and an NVIDIA GPU only
function Invoke-MpvVfxArm64([string]$op) {
    if ($DryRun) { Dry "would $op nvidia-vfx-arm64"; return '' }
    $r = Invoke-ComponentEngine @('--components', 'run', '--op', $op, '--id', 'nvidia-vfx-arm64', '--json', '--install-dir', $InstallDir, '--pins', "$(Find-ShippedFile 'pins.json')")
    if ($r.Code) { "$((@($r.Out -split '\r?\n' | Where-Object { $_ -like '{"op"*' }) | Select-Object -Last 1 | ConvertFrom-Json).why) (exit $($r.Code))" } else { '' }
}
function Install-MpvVfxArm64($state) {
    $nv = @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | Where-Object { $_.Name -match 'NVIDIA' -or $_.AdapterCompatibility -match 'NVIDIA' })
    if (-not $nv.Count) { Info "PushMPC's mpv: no NVIDIA GPU, so no NVIDIA runtime (the portable GPU engine runs on this GPU's Vulkan driver)"; return }
    Step "NVIDIA Video Effects runtime for Windows on Arm (NVIDIA's PyPI wheel, pinned SHA-256)"
    if ($err = Invoke-MpvVfxArm64 install) { Warn "PushMPC's mpv: the NVIDIA runtime was not installed ($err): the portable GPU engine runs instead"; return }
    if (-not $DryRun) { Set-StateValue $state 'mpvBuildVfx' $true }
}
function Install-MpvBuild($state) {
    if ($MpvBuild -eq 'No') { return }
    Step "PushMPC's own mpv"
    if ($MpvBuild -eq 'Auto' -and -not (Get-StateValue $state 'mpvBuild') -and -not (Test-MpvFamily)) { Info "PushMPC's mpv: not needed (no mpv-family player found; -MpvBuild Yes installs it anyway)"; return }
    $arm = (Get-NativeArch) -eq 'ARM64'
    $fd = @((Join-Path $StageDir 'filter'), (Join-Path $InstallDir 'filter')) | Where-Object { (Test-Path -LiteralPath (Join-Path $_ 'mpvbuild.json')) -or (Test-Path -LiteralPath (Join-Path $_ 'mpvbuild-arm64.json')) } | Select-Object -First 1
    if (-not $fd -or -not (Test-Path -LiteralPath (Join-Path $fd 'pushmpc-native.ps1'))) { Warn "PushMPC's mpv: this build has none"; return }
    # Windows on Arm: the native ARM64 build when the release has it (else the x64 build under Prism)
    $mbName = if ($arm -and (Test-Path -LiteralPath (Join-Path $fd 'mpvbuild-arm64.json'))) { 'mpvbuild-arm64.json' } else { 'mpvbuild.json' }
    if (-not (Test-Path -LiteralPath (Join-Path $fd $mbName))) { Warn "PushMPC's mpv: this build has none for this Windows"; return }
    if ($arm) { Info "Windows on Arm: $(if ($mbName -eq 'mpvbuild-arm64.json') { "PushMPC's native ARM64 mpv" } else { "the x64 mpv build (emulated): this release has no ARM64 build" })" }
    $mb = Read-Json (Join-Path $fd $mbName)
    # already installed from this very build (a repair, or an update without a new mpv): nothing to download
    if ((Get-StateValue $state 'mpvBuildSha') -ieq $mb.sha256 -and (Test-Path -LiteralPath (Join-Path $InstallDir 'mpv-native\mpv.exe'))) { Info "PushMPC's mpv is installed (this build)"; return }
    $zip = Join-Path $InstallDir "download\$($mb.asset)"
    if ($DryRun) { Dry "would download $($mb.url) (SHA-256 $($mb.sha256)) and install it into $InstallDir\mpv-native"; return }
    New-Item -ItemType Directory -Force (Split-Path $zip) | Out-Null
    # the release asset already on disk: next to the stage, or PUSHMPC_MPVBUILD_ZIP (tests); its SHA-256 is checked either way
    $local = if ($env:PUSHMPC_MPVBUILD_ZIP -and (Test-Path -LiteralPath $env:PUSHMPC_MPVBUILD_ZIP)) { $env:PUSHMPC_MPVBUILD_ZIP } else { Join-Path $StageDir $mb.asset }
    if (Test-Path -LiteralPath $local) { Copy-Item -LiteralPath $local $zip -Force }
    if (-not (Test-PinnedFile $zip $mb.sha256)) { Info "Downloading PushMPC's mpv ($([math]::Round($mb.size / 1MB)) MB)" }
    $err = Save-PinnedUrl $mb.url $mb.sha256 $zip
    if ($err) { Warn "PushMPC's mpv: $err; not installed"; return }
    $x = Join-Path $InstallDir 'staging\mpvbuild'
    if (Test-Path -LiteralPath $x) { Remove-Item -LiteralPath $x -Recurse -Force }
    Expand-Archive -LiteralPath $zip -DestinationPath $x -Force
    $from = (Get-ChildItem -LiteralPath $x -Recurse -Filter 'mpv.exe' | Select-Object -First 1).DirectoryName
    if (-not $from) { Warn "PushMPC's mpv: the archive has no mpv.exe"; return }
    $ni = Join-Path $InstallDir 'mpv-native-installer.ps1'
    Copy-Item -LiteralPath (Join-Path $fd 'pushmpc-native.ps1') $ni -Force
    $rc = Invoke-SetupScript 'mpv' $ni @('install', '-From', $from, '-Dest', (Join-Path $InstallDir 'mpv-native'), '-Json')
    Remove-Item -LiteralPath $x, $zip -Recurse -Force -ErrorAction SilentlyContinue
    if ($rc -ne 0) { Warn "PushMPC's mpv: its installer returned $rc"; return }
    Set-StateValue $state 'mpvBuild' (Get-Date).ToString('s')
    Set-StateValue $state 'mpvBuildSha' "$($mb.sha256)"
    Info "PushMPC's mpv is installed (Start menu: $($PmStartMenu.mpv.Name))"
    if ($mbName -eq 'mpvbuild-arm64.json') { Install-MpvVfxArm64 $state }
}
# Players with their own libmpv (mpv.net, MPC-QT, Jellyfin Desktop, Stremio): PushMPC's libmpv in their folder after a
# self-test there (pushmpc-libmpv.ps1; it keeps its own state; after a player update "recheck" swaps again)
function Invoke-LibmpvSwap([string]$verb) {
    $s = Find-ShippedFile 'pushmpc-libmpv.ps1'
    if (-not $s) { if ($verb -eq 'restore' -and (Test-Path -LiteralPath (Join-Path $InstallDir 'libmpv-swap'))) { Warn "pushmpc-libmpv.ps1 not found: the players' own libmpv is not put back (backups in $InstallDir\libmpv-swap\backup)" }; return }
    $a = @{ InstallDir = $InstallDir; Machine = $Machine; DryRun = $DryRun }
    if ($NoTask) { $a.NoTask = $true }
    $out = & $s $verb @a
    foreach ($l in @($out)) { if ($l) { [Console]::Out.WriteLine($l) } }
}
function Install-LibmpvSwap($state) {
    if ($LibmpvSwap -eq 'No') { if (Test-Path -LiteralPath (Join-Path $InstallDir 'libmpv-swap')) { Invoke-LibmpvSwap 'restore' }; Info 'Players with their own libmpv: left as they are (-LibmpvSwap No)'; return }
    if (-not (Test-Path -LiteralPath (Join-Path $InstallDir 'mpv-native\libmpv-2.dll'))) { return }
    Step "Players with their own libmpv (mpv.net, MPC-QT, Jellyfin Desktop, Stremio)"
    Invoke-LibmpvSwap 'apply'
}
function Uninstall-LibmpvSwap($state) { Invoke-LibmpvSwap 'restore' }
function Invoke-LibmpvSwapCheck($state) { if (Test-Path -LiteralPath (Join-Path $InstallDir 'libmpv-swap\libmpv.json')) { Invoke-LibmpvSwap 'check' } }
function Uninstall-MpvBuild($state) {
    if (-not (Get-StateValue $state 'mpvBuild') -and -not (Test-Path -LiteralPath (Join-Path $InstallDir 'mpv-native'))) { return }
    if ($DryRun) { Dry "would remove PushMPC's mpv"; return }
    $ni = Join-Path $InstallDir 'mpv-native-installer.ps1'
    if (Test-Path -LiteralPath $ni) {
        [void](Invoke-SetupScript 'mpv' $ni @('uninstall', '-Dest', (Join-Path $InstallDir 'mpv-native')))
        Remove-Item -LiteralPath $ni -Force -ErrorAction SilentlyContinue
    }
    Remove-Item -LiteralPath (Join-Path $InstallDir 'mpv-native') -Recurse -Force -ErrorAction SilentlyContinue
    if ($state.PSObject.Properties['mpvBuild']) { $state.PSObject.Properties.Remove('mpvBuild') }
    # the ARM64 build's NVIDIA runtime, when this installer put it there
    if (Get-StateValue $state 'mpvBuildVfx') {
        if ($err = Invoke-MpvVfxArm64 uninstall) { Warn "PushMPC's mpv: its NVIDIA runtime was not removed ($err)" } else { $state.PSObject.Properties.Remove('mpvBuildVfx') }
    }
}

# The optional vsplugin component (the mpv route): pushmpc_vs.dll, pushmpc.vpy, mpv-integration.ps1 and the
# VapourSynth runtime pins. Skipped with a warning while pushmpc_vs.dll is not built (it needs the VapourSynth SDK headers).
function Stage-VsPlugin([string]$version) {
    $v = Join-Path $StageDir 'vsplugin'
    if (Test-Path $v) { Remove-Item $v -Recurse -Force }
    if ($NoMpv) { Info 'vsplugin not staged (-NoMpv)'; return }
    $dll = if ($VsPluginDll) { $VsPluginDll } else { Join-Path $repo 'routes\vapoursynth\bin\pushmpc_vs.dll' }
    $files = @($dll) + @($PmShipVsPlugin | ForEach-Object { Join-Path $here $_ })   # the list: names.json ship.vsplugin
    $missing = @($files | Where-Object { -not (Test-Path -LiteralPath $_ -PathType Leaf) })
    if ($missing.Count) {
        Warn "vsplugin (the mpv route) not staged: missing $($missing -join ', ') (pushmpc_vs.dll is built by routes\vapoursynth\build.cmd once the VapourSynth SDK headers are in routes\vapoursynth\third_party\vapoursynth)"
        return
    }
    New-Item -ItemType Directory -Force $v | Out-Null
    Copy-Item -LiteralPath $files -Destination $v
    if ((Split-Path $dll -Leaf) -ne 'pushmpc_vs.dll') { Rename-Item (Join-Path $v (Split-Path $dll -Leaf)) 'pushmpc_vs.dll' }
    # the ArtCNN upscaling shaders pushmpc.lua falls back to (generated from the pinned ONNX weights; Python 3, stdlib only)
    $py = @('py', 'python3', 'python') | ForEach-Object { Get-Command $_ -ErrorAction SilentlyContinue } | Where-Object { $_.Source -notmatch 'WindowsApps' } | Select-Object -First 1
    $gen = Join-Path $repo 'integrations\mpv\make-shaders.py'
    if ($py -and (Test-Path -LiteralPath $gen)) {
        $pyArgs = @(); if ($py.Name -like 'py*.exe' -and $py.Name -notlike 'python*') { $pyArgs = @('-3') }
        & $py.Source @pyArgs $gen (Join-Path $v 'shaders') | ForEach-Object { Info $_ }
        if ($LASTEXITCODE -ne 0) { Warn 'ArtCNN shaders not generated (make-shaders.py failed): the vsplugin component goes without them'; Remove-Item (Join-Path $v 'shaders') -Recurse -Force -ErrorAction SilentlyContinue }
    } else { Warn 'ArtCNN shaders not generated (no Python 3): the vsplugin component goes without them' }
    # the image model's helper for plain mpv (pushmpc-content.exe, integrations\mpv\content-helper), next to pushmpc.lua,
    # built with pushmpc_vs.dll (core-out\vsplugin-bin)
    $sign = @((Join-Path $v 'pushmpc_vs.dll'))
    $ch = Join-Path (Split-Path -Parent $dll) 'pushmpc-content.exe'
    if (Test-Path -LiteralPath $ch -PathType Leaf) { Copy-Item -LiteralPath $ch $v; $sign += (Join-Path $v 'pushmpc-content.exe') }
    else { Warn "vsplugin: no pushmpc-content.exe next to $(Split-Path -Leaf $dll): plain mpv measures animation with its fallback only" }
    Invoke-CodeSign $sign
    Write-Manifest $v @{ component = 'vsplugin'; version = $version; 'vapoursynth-api' = '4'; preview = 'yes' }
}
