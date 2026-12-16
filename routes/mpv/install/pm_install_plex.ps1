# PushMPC Setup's Plex part: the proxy, or the libmpv swap.
# Loaded by pushmpc-install.ps1 (pm_names.ps1 $PmShipFiles); runs in its scope, reads its parameters.

# ------------------------------------------------------------------------------------------------ Plex (proxy, or the libmpv swap)
# Plex HTPC / Plex for Windows, two routes, never both:
#  1. the proxy (plexnative component, routes\mpv\install\pushmpc-plex-native.ps1): a proxy avfilter-8.dll adds PushMPC's
#     filter to Plex's OWN libmpv; lighter, Plex keeps its player. Its install ends with a self-test through Plex's libmpv.
#  2. the libmpv swap (pushmpc-plex.ps1): only when the proxy is not in this build or its self-test fails; the proxy is
#     uninstalled first.
# Uninstall reverses whichever ran (state plexNative / plexSwap). PUSHMPC_TEST_PLEX_PROXY=fail (tests) treats the proxy's
# result as a failed self-test, so the fallback runs.
function Invoke-PlexNative([string]$dir, [string]$verb, [string[]]$more = @()) {
    $script = Join-Path $dir 'pushmpc-plex-native.ps1'
    # Windows PowerShell 5.1, which every Windows has (a pwsh found on PATH can be the Store's alias stub)
    $exe = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $q = { param($x) "'" + ($x -replace "'", "''") + "'" }
    $rf = Join-Path ([IO.Path]::GetTempPath()) "pushmpc-plexnative-$PID.txt"
    if (Test-Path -LiteralPath $rf) { Remove-Item -LiteralPath $rf -Force }
    # an elevated process has no pipes to this one: a wrapper runs the installer as a child (its JSON lines on stdout and
    # its log on stderr are written by [Console], so only a process pipe catches them), into one file, and passes its exit code
    # refresh (new proxy files from an update): uninstall, then install with the new files, in one elevation
    $run = { param($v, $m, $how) "& $(& $q $exe) -NoProfile -ExecutionPolicy Bypass -File $(& $q $script) $v -From $(& $q $dir) -Json $($m -join ' ') 2>&1 | ForEach-Object { [string]`$_ } | $how -Encoding UTF8 -LiteralPath $(& $q $rf)" }
    if ($verb -eq 'refresh') { $wrapped = (& $run 'uninstall' @() 'Set-Content') + '; ' + (& $run 'install' $more 'Add-Content') + "; `$rc = `$LASTEXITCODE" }
    else { $wrapped = (& $run $verb $more 'Set-Content') + "; `$rc = `$LASTEXITCODE" }
    if ($verb -eq 'uninstall') {
        # the installer removes its per-app backup folders; their parents in ProgramData (made elevated) go here when empty
        $pd = $PmMachineRoot
        $wrapped += "; foreach (`$x in $(& $q (Join-Path $pd 'plex-native')), $(& $q $pd)) { if ((Test-Path -LiteralPath `$x) -and -not (Get-ChildItem -LiteralPath `$x -Force)) { Remove-Item -LiteralPath `$x -Force } }"
    }
    $wrapped += "; exit `$rc"
    $argv = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-EncodedCommand', [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($wrapped)))
    $admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    try {
        if ($admin) { $p = Start-Process -FilePath $exe -ArgumentList $argv -WindowStyle Hidden -Wait -PassThru }
        else { $p = Start-Process -FilePath $exe -ArgumentList $argv -Verb RunAs -WindowStyle Hidden -Wait -PassThru }
        $rc = $p.ExitCode
    } catch { Warn 'Plex: administrator permission was not given, so Plex is not changed (capture mode gives it frame generation)'; return @{ rc = -1; rows = @() } }
    $rows = @()
    if (Test-Path -LiteralPath $rf) {
        foreach ($l in @(Get-Content -LiteralPath $rf)) {
            $t = "$l".Trim(); if (-not $t) { continue }
            if ($t.StartsWith('{')) { try { $rows += ($t | ConvertFrom-Json); continue } catch { } }
            Info "Plex: $t"
        }
        Remove-Item -LiteralPath $rf -Force -ErrorAction SilentlyContinue
    }
    foreach ($r in $rows) { Info ("Plex ({0}, {1}): {2}{3}" -f $r.target, $r.action, $r.state, $(if ($r.detail) { " ($($r.detail))" } else { '' })) }
    if ($verb -eq 'refresh') { $rows = @($rows | Where-Object { $_.action -ne 'uninstall' }) }
    return @{ rc = $rc; rows = $rows }
}
function Invoke-PlexSwap([string]$verb) {
    $s = Find-ShippedFile 'pushmpc-plex.ps1'
    if (-not $s) { if ($verb -eq 'restore') { Warn "pushmpc-plex.ps1 not found: Plex's own libmpv is not put back (its backup is in $InstallDir\plex\backup)" }; return }
    $a = @{ InstallDir = $InstallDir; Machine = $Machine; DryRun = $DryRun }
    if ($PlexRoot) { $a.PlexRoot = $PlexRoot }
    if ($NoTask) { $a.NoTask = $true }
    & $s $verb @a
}
# every Plex app with its libmpv still has PushMPC's proxy (the hash its installer recorded), read without elevation
function Test-PlexNativeInPlace {
    $any = $false
    foreach ($a in @(@{ Key = 'htpc'; Dir = "$env:ProgramFiles\Plex\Plex HTPC" }, @{ Key = 'desktop'; Dir = "$env:ProgramFiles\Plex\Plex" })) {
        if (-not (Test-Path -LiteralPath (Join-Path $a.Dir 'libmpv-2.dll'))) { continue }
        $rec = Join-Path $PmMachineRoot "plex-native\$($a.Key)\proxy.sha256"
        if (-not (Test-Path -LiteralPath $rec)) { continue }   # an app the proxy did not take (unsupported)
        $any = $true
        if (-not (Test-Path -LiteralPath (Join-Path $a.Dir 'avfilter-8-plex.dll'))) { return $false }
        if ((Get-Sha256 (Join-Path $a.Dir 'avfilter-8.dll')) -ne (Get-Content -LiteralPath $rec -Raw).Trim().ToUpperInvariant()) { return $false }
    }
    return $any
}
function Get-PlexNativeBuild([string]$dir) { $m = Join-Path $dir 'manifest.txt'; if (Test-Path -LiteralPath $m) { return Get-Sha256 $m }; return '' }
function Invoke-PlexCheck($state) {
    if (-not (Get-StateValue $state 'plexNative')) { return }
    $dst = Join-Path $InstallDir 'plexnative'
    if (-not (Test-Path -LiteralPath (Join-Path $dst 'pushmpc-plex-native.ps1'))) { return }
    # an update brought new proxy files (another plexnative build than the one set up into Plex): refresh
    $refresh = (Get-PlexNativeBuild $dst) -ne (Get-StateValue $state 'plexNativeBuild')
    if (-not $refresh -and (Test-PlexNativeInPlace)) { return }
    if ((Get-PlayerProcesses 'plex', 'plex-htpc').Count) { Info 'Plex is running: the proxy is set up again the next time a PushMPC player starts'; return }
    if (Test-RecheckDeclined) { Info 'Plex: the proxy needs setting up again, but administrator permission was declined recently: run Setup''s Repair'; return }
    # refresh (uninstall, then install) rather than reapply: after a Plex update its installer's record of what it added
    # would otherwise miss the builds still in the folder, and uninstall would leave them
    $r = Invoke-PlexNative $dst 'refresh' @('-AllowBoth')
    if ($r.rc -eq -1) { Set-RecheckDeclined; return }
    $active = @($r.rows | Where-Object { $_.state -eq 'installed' })
    $other = @($r.rows | Where-Object { $_.state -notin 'installed', 'unsupported' })
    if ($active.Count -and -not $other.Count -and $r.rc -in 0, 3) { Set-StateValue $state 'plexNativeBuild' (Get-PlexNativeBuild $dst); Info 'Plex: the proxy is in place (again)'; return }
    if (-not $active.Count -and -not $other.Count) { Info 'Plex: no Plex app the proxy can serve any more'; return }
    # never both: the proxy out, then the swap (re-checked at player start like the proxy)
    Info 'Plex: the proxy does not pass with this Plex version: Plex''s files go back and the libmpv swap is tried'
    $u = Invoke-PlexNative $dst 'uninstall'
    if ($u.rc -ne 0 -and $u.rc -ne 3) { Warn "Plex: the proxy uninstall returned $($u.rc); left as it is"; return }
    Remove-Item -LiteralPath $dst -Recurse -Force -ErrorAction SilentlyContinue
    $state.PSObject.Properties.Remove('plexNative'); if ($state.PSObject.Properties['plexNativeBuild']) { $state.PSObject.Properties.Remove('plexNativeBuild') }
    if (-not (Read-Manifest (Join-Path $InstallDir 'vsplugin'))) { return }
    Invoke-PlexSwap 'apply'
    if (Test-Path -LiteralPath (Join-Path $InstallDir 'plex\plex.json')) {
        Set-StateValue $state 'plexSwap' (Get-Date).ToString('s')
        # the swapped libmpv plays through the mpv route's block (mpv-integration's Kind plexvs)
        $rt = Get-VapourSynthRuntime
        if ($rt) { foreach ($x in @(Invoke-MpvIntegration 'Install' -onPath:($rt -ne 'user') -noSm)) { if ($x.Player -like 'Plex*') { Info ("{0}: {1}" -f $x.Player, $x.Result) } } }
    }
}
function Invoke-PlexSwapCheck($state) { if ((Get-StateValue $state 'plexSwap') -and (Test-Path -LiteralPath (Join-Path $InstallDir 'plex\plex.json'))) { Invoke-PlexSwap 'check' } }
function Install-PlexRoute($state) {
    if ($PlexSwap -eq 'No') { Info 'Plex: declined (-PlexSwap No): capture mode gives Plex frame generation'; return }
    if ($NoMpv) { Info 'Plex skipped (-NoMpv)'; return }
    $swapOn = (Get-StateValue $state 'plexSwap') -or (Test-Path -LiteralPath (Join-Path $InstallDir 'plex\plex.json'))
    $src = Join-Path $StageDir 'plexnative'
    $dst = Join-Path $InstallDir 'plexnative'
    if (-not $swapOn -and -not $PlexRoot -and (Test-Path -LiteralPath (Join-Path $src 'pushmpc-plex-native.ps1'))) {
        if ($DryRun) { Dry "would copy the Plex proxy to $dst and run pushmpc-plex-native.ps1 install"; return }
        if ((Resolve-Path $src).Path -ne (Join-Path (Resolve-Path $InstallDir).Path 'plexnative')) {
            if (Test-Path -LiteralPath $dst) { Remove-Item -LiteralPath $dst -Recurse -Force }
            Copy-Item -LiteralPath $src $dst -Recurse -Force
        }
        # -AllowBoth: the swap is not in place (checked above); the guard would otherwise trip over a block that
        # mpv-integration wrote for Plex earlier (with the proxy in place mpv-integration leaves Plex alone)
        # a repair keeps it (reapply), an update with other proxy files puts the new ones in (refresh)
        $verb = if (-not (Get-StateValue $state 'plexNative')) { 'install' } elseif ((Get-PlexNativeBuild $dst) -ne (Get-StateValue $state 'plexNativeBuild') -or -not (Test-PlexNativeInPlace)) { 'refresh' } else { 'reapply' }
        $r = Invoke-PlexNative $dst $verb @('-AllowBoth')
        if ($r.rc -eq -1) { Remove-Item -LiteralPath $dst -Recurse -Force -ErrorAction SilentlyContinue; return }
        if (@($r.rows | Where-Object { $_.state -eq 'unsupported' -and $_.target -notin 'htpc', 'desktop' }).Count) {
            Info 'Plex HTPC / Plex for Windows: not found'; Remove-Item -LiteralPath $dst -Recurse -Force -ErrorAction SilentlyContinue; return
        }
        $active = @($r.rows | Where-Object { $_.state -eq 'installed' })
        if ($env:PUSHMPC_TEST_PLEX_PROXY -eq 'fail') { Info 'Plex: the proxy result is treated as a failed self-test (PUSHMPC_TEST_PLEX_PROXY)'; $active = @() }
        # an app the proxy cannot serve (no separate FFmpeg DLLs) stays as it is; any other result means the fallback
        $other = @($r.rows | Where-Object { $_.state -notin 'installed', 'unsupported' })
        if ($active.Count -and -not $other.Count -and $r.rc -in 0, 3) {
            Set-StateValue $state 'plexNative' (Get-Date).ToString('s')
            Set-StateValue $state 'plexNativeBuild' (Get-PlexNativeBuild $dst)
            Info "Plex: smoother motion through PushMPC's filter inside Plex's own player (after a Plex update it is set up again when a PushMPC player starts)"
            return
        }
        # never both: the proxy comes out before the swap is tried
        Info "Plex: the proxy did not pass its self-test; Plex's files go back and the libmpv swap is tried instead"
        # only the apps the proxy may have touched (not the ones it refused or could not serve: their files are as before)
        $skip = @($r.rows | Where-Object { $_.state -in 'unsupported', 'refused' } | ForEach-Object { $_.target })
        if (-not $skip.Count) { $u = Invoke-PlexNative $dst 'uninstall' }
        else { $u = @{ rc = 0 }; foreach ($k in @('htpc', 'desktop' | Where-Object { $_ -notin $skip })) { $x = Invoke-PlexNative $dst 'uninstall' @('-App', $k); if ($x.rc -ne 0 -and $x.rc -ne 3) { $u = $x } } }
        if ($u.rc -ne 0 -and $u.rc -ne 3) { Warn "Plex: the proxy uninstall returned $($u.rc); the libmpv swap is not tried"; Set-StateValue $state 'plexNative' (Get-Date).ToString('s'); return }
        Remove-Item -LiteralPath $dst -Recurse -Force -ErrorAction SilentlyContinue
        if ($state.PSObject.Properties['plexNative']) { $state.PSObject.Properties.Remove('plexNative'); if ($state.PSObject.Properties['plexNativeBuild']) { $state.PSObject.Properties.Remove('plexNativeBuild') } }
    }
    if (-not (Read-Manifest (Join-Path $StageDir 'vsplugin'))) { Info 'Plex: this build has no mpv route (vsplugin): Plex is not changed'; return }
    Invoke-PlexSwap 'apply'
    if (Test-Path -LiteralPath (Join-Path $InstallDir 'plex\plex.json')) { Set-StateValue $state 'plexSwap' (Get-Date).ToString('s') }
}
function Uninstall-PlexRoute($state) {
    $dst = Join-Path $InstallDir 'plexnative'
    if ((Get-StateValue $state 'plexNative') -or (Test-Path -LiteralPath (Join-Path $dst 'pushmpc-plex-native.ps1'))) {
        if ($DryRun) { Dry 'would run pushmpc-plex-native.ps1 uninstall (Plex''s own avfilter-8.dll back)' }
        else {
            $r = Invoke-PlexNative $dst 'uninstall'
            if ($r.rc -eq 0 -or $r.rc -eq 3) { Remove-Item -LiteralPath $dst -Recurse -Force -ErrorAction SilentlyContinue; if ($state.PSObject.Properties['plexNative']) { $state.PSObject.Properties.Remove('plexNative'); if ($state.PSObject.Properties['plexNativeBuild']) { $state.PSObject.Properties.Remove('plexNativeBuild') } } }
            else { Warn "Plex: the proxy uninstall returned $($r.rc); its files stay in $dst (run Setup's uninstall again)" }
        }
    }
    if ((Get-StateValue $state 'plexSwap') -or (Test-Path -LiteralPath (Join-Path $InstallDir 'plex'))) {
        Invoke-PlexSwap 'restore'
        if ($state.PSObject.Properties['plexSwap']) { $state.PSObject.Properties.Remove('plexSwap') }
    }
}

# The optional Plex component: the proxy avfilter-8.dll that adds PushMPC's filter to Plex's own libmpv (FFmpeg 5.x
# builds per libavfilter release, the engine module) and its installer pushmpc-plex-native.ps1
function Stage-PlexNative([string]$version) {
    $v = Join-Path $StageDir 'plexnative'
    if (Test-Path $v) { Remove-Item $v -Recurse -Force }
    $inst = Join-Path $repo 'routes\mpv\install\pushmpc-plex-native.ps1'
    $ok = $PlexNative -and (Test-Path -LiteralPath $inst) -and (Test-Path -LiteralPath (Join-Path $PlexNative 'avfilter-8.dll')) -and
          (Test-Path -LiteralPath (Join-Path $PlexNative 'pushmpc_engine.dll')) -and @(Get-ChildItem -LiteralPath $PlexNative -Filter 'pushmpc-avfilter-8.*.dll' -ErrorAction SilentlyContinue).Count
    if (-not $ok) { Info 'plexnative not staged (no complete -PlexNative): Plex gets the libmpv swap'; return }
    New-Item -ItemType Directory -Force $v | Out-Null
    foreach ($f in @(Get-ChildItem -LiteralPath $PlexNative -File | Where-Object { $_.Name -in 'avfilter-8.dll', 'pushmpc_engine.dll', 'SOURCES.txt' -or $_.Name -like 'pushmpc-avfilter-8.*.dll' -or $_.Name -like 'pushmpc-selftest-*' })) { Copy-Item -LiteralPath $f.FullName $v -Force }
    Copy-Item -LiteralPath $inst $v -Force
    Write-Manifest $v @{ component = 'plexnative'; version = $version }
}
