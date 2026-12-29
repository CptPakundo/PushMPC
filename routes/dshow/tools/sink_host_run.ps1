# One sink_host run on its own registry root, with the user's logs backed up and put back (PushMPC test tool). The filter
# writes its settings key during a run (Learned costs, Shows, Session), and its log retention (PushMpcLogs.h, the last 20
# sessions within 50 MB) deletes the oldest files in %LOCALAPPDATA%\PushMPC\logs when it starts, so every sink_host run
# goes through this script:
#   1. the logs folder (-LogsDir, default %LOCALAPPDATA%\PushMPC\logs) copied to <Out>\logs-before with a SHA256 manifest
#      (<Out>\logs-before.csv); the copy is hash-checked and the run refused (exit 3) if it does not match
#   2. then the run's root HKCU\Software\PushMPC-run\sink_host-<pid>@<unix time> (env PUSHMPC_REG_ROOT, which sink_host and
#      the filter follow; the time lets the stale run-key sweep judge its age) is copied from -Seed (default: the settings
#      key in this process's view); the settings key is never written
#   3. -Set Name=Value (string values in the run's root, e.g. Smoother=Off), applied after the copy
#   4. %LOCALAPPDATA%\PushMPC listed (path, size, time)
#   5. sink_host.exe <ax> <clip> <seconds> <trace> [--start=<-StartSec>]  (its output -> <Out>\host.out)
#   6. always (finally): reg delete of the run's root; every logs file that went
#      missing is copied back from logs-before with its creation and write times; a file that is present but differs is
#      only reported (it may be a running player's log); "LOGS INTACT" when every file of the manifest is present with
#      the same hash, length and write time, else "LOGS NOT INTACT"; added files (the run's own) are listed and left;
#      %LOCALAPPDATA%\PushMPC listed again and the added / changed / removed files printed; the run's filter log copied to <Out>
# Note: restored files are the oldest by write time, and the run's new session stays, so the next filter start (any
# player) may prune them again. -MoveNewLogs avoids that: after LOGS INTACT, the added files whose name ends in
# "-<pid>" of this run's sink_host (pid from the log= line of host.out) are MOVED to <Out>\logs-added (never
# overwritten; hash checked before and after, source gone); any other added file (e.g. a player started meanwhile) is
# left and reported; then "LOGS EQUAL BEFORE" when the folder holds exactly the manifest (every file equal, 0 others).
# Nothing is moved when the logs are not intact.
# Exit: sink_host's exit code when the cleanup is good; 4 when the run's root could not be deleted ("RUN KEY LEFT");
# 5 when the logs are not intact (with -MoveNewLogs: also when the folder is not equal to its before state); 3 when the
# run was refused. reg.exe writes to stderr, so native calls run with ErrorActionPreference Continue.
# -SelfTestLogs <scratch folder>: tests only the logs copy / restore path on a scratch folder (made and removed here);
#   with -MoveNewLogs it tests the restore + move + equality path instead (own file moved, foreign file left, changed
#   file -> nothing moved).
# PushMpcExit.dll must sit next to -Ax (as in the installed package); when it does not, "EXIT HELPER MISSING" is printed
#   before the run and again after "sink_host exit" (warning only). -SelfTestExitHelper tests that check on a scratch folder.
# Example:
#   powershell -NoProfile -ExecutionPolicy Bypass -File routes\dshow\tools\sink_host_run.ps1 -Clip <clip> -Out <results folder>
#       -Trace <results folder>\trace.csv -Set Smoother=Off [-Seed <HKCU key>]
param(
    [string]$Clip = '',
    [string]$ClipList = '',    # alternative to -Clip: a text file, line -ClipIndex (1-based) is the clip
    [int]$ClipIndex = 0,
    [string]$Ax = '',          # default: the filter part's, <repo>\build\filter\bin\PushMpcFilter.ax
    [string]$HostExe = '',     # default: the filter part's, <repo>\build\filter\sink_host.exe
    [int]$Seconds = 15,
    [double]$StartSec = 0,     # > 0: sink_host --start=<seconds> (seek before Run)
    [string]$Trace = '',
    [Parameter(Mandatory = $true)][string]$Out,
    [string[]]$Set = @(),
    [string]$Seed = '',        # default: HKCU\<the settings key>; copied into the run's own root
    [string]$LogsDir = '',     # default: %LOCALAPPDATA%\PushMPC\logs (the filter's log folder)
    [string]$SelfTestLogs = '',
    [switch]$MoveNewLogs,      # move this run's added logs to <Out>\logs-added so the folder ends as it was
    [switch]$SelfTestExitHelper  # tests only the PushMpcExit.dll check on a scratch folder under -Out
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\..\..\scripts\pm_names.ps1')   # the names table: $PmNames.kRegRoot, kDataRootWin
if (-not $PmNames -or -not $PmNames.kRegRoot) { throw "scripts\pm_names.ps1 did not load: nothing was changed" }
# the run's own registry root (the one override, env PUSHMPC_REG_ROOT): seeded, run, deleted; the settings key stays as it is
if (-not $Seed) { $Seed = "HKCU\$($PmNames.kRegRoot)" }
$env:PUSHMPC_REG_ROOT = "$($PmNames.kRegRoot)-run\sink_host-$PID@$([DateTimeOffset]::UtcNow.ToUnixTimeSeconds())"; $Key = "HKCU\$env:PUSHMPC_REG_ROOT"
$PmDataRoot = [Environment]::ExpandEnvironmentVariables($PmNames.kDataRootWin)
function Invoke-Native([string]$exe, [string[]]$argv, [string]$what) {
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { $o = & $exe @argv 2>&1 | ForEach-Object { "$_" }; $rc = $LASTEXITCODE } finally { $ErrorActionPreference = $old }
    "  $what -> exit $rc$(if ($rc -ne 0 -and $o) { ': ' + ($o -join ' ') })"
    $script:lastRc = $rc
}
function List-Folder([string]$dir) {
    $m = @{}
    if (Test-Path -LiteralPath $dir) { Get-ChildItem -LiteralPath $dir -Recurse -File -Force | ForEach-Object { $m[$_.FullName] = "$($_.Length) $($_.LastWriteTimeUtc.Ticks)" } }
    $m
}
# copy $dir to $copy, manifest (relative path, length, times, SHA256) to $csv; $script:logsSaved = copy verified
function Save-Logs([string]$dir, [string]$copy, [string]$csv) {
    $script:logsSaved = $false; $script:logsManifest = @()
    New-Item -ItemType Directory -Force $copy | Out-Null
    $rows = @()
    if (Test-Path -LiteralPath $dir) {
        foreach ($f in Get-ChildItem -LiteralPath $dir -Recurse -File -Force) {
            $rel = $f.FullName.Substring($dir.TrimEnd('\').Length + 1)
            $dst = Join-Path $copy $rel
            New-Item -ItemType Directory -Force (Split-Path -Parent $dst) | Out-Null
            Copy-Item -LiteralPath $f.FullName -Destination $dst -Force
            $rows += [pscustomobject]@{ Rel = $rel; Length = $f.Length; CreationUtc = $f.CreationTimeUtc.Ticks; LastWriteUtc = $f.LastWriteTimeUtc.Ticks
                                        Sha256 = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash }
        }
    }
    $rows | Export-Csv -LiteralPath $csv -Encoding UTF8
    $bad = @($rows | Where-Object { -not (Test-Path -LiteralPath (Join-Path $copy $_.Rel)) -or (Get-FileHash -LiteralPath (Join-Path $copy $_.Rel) -Algorithm SHA256).Hash -ne $_.Sha256 })
    $script:logsManifest = $rows
    $script:logsSaved = $bad.Count -eq 0
    "logs saved: $($rows.Count) files from $dir -> $copy, copy hash-checked: $(if ($script:logsSaved) { 'OK' } else { "$($bad.Count) BAD" })"
}
# put back missing files (never overwrite a present one), list added / changed, $script:logsIntact = every manifest file equal
function Restore-Logs([string]$dir, [string]$copy) {
    $script:logsIntact = $false
    $known = @{}
    $restored = 0; $changed = 0; $missing = 0
    foreach ($r in $script:logsManifest) {
        $known[$r.Rel.ToLowerInvariant()] = $true
        $p = Join-Path $dir $r.Rel
        if (-not (Test-Path -LiteralPath $p)) {
            New-Item -ItemType Directory -Force (Split-Path -Parent $p) | Out-Null
            Copy-Item -LiteralPath (Join-Path $copy $r.Rel) -Destination $p
            $i = Get-Item -LiteralPath $p -Force
            $i.CreationTimeUtc = [datetime]::new([int64]$r.CreationUtc, [System.DateTimeKind]::Utc); $i.LastWriteTimeUtc = [datetime]::new([int64]$r.LastWriteUtc, [System.DateTimeKind]::Utc)
            "LOGS restored: $($r.Rel)"; $restored++
        }
    }
    foreach ($r in $script:logsManifest) {
        $p = Join-Path $dir $r.Rel
        if (-not (Test-Path -LiteralPath $p)) { "LOGS missing after restore: $($r.Rel)"; $missing++; continue }
        $i = Get-Item -LiteralPath $p -Force
        if ($i.Length -ne [int64]$r.Length -or $i.LastWriteTimeUtc.Ticks -ne [int64]$r.LastWriteUtc -or (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash -ne $r.Sha256) {
            "LOGS changed (left alone): $($r.Rel)"; $changed++
        }
    }
    $added = 0
    if (Test-Path -LiteralPath $dir) {
        foreach ($f in Get-ChildItem -LiteralPath $dir -Recurse -File -Force) {
            $rel = $f.FullName.Substring($dir.TrimEnd('\').Length + 1)
            if (-not $known.ContainsKey($rel.ToLowerInvariant())) { "LOGS added (left): $rel"; $added++ }
        }
    }
    $script:logsIntact = $missing -eq 0 -and $changed -eq 0
    "$(if ($script:logsIntact) { 'LOGS INTACT' } else { 'LOGS NOT INTACT' }): $($script:logsManifest.Count) before, $restored restored, $changed changed, $missing missing, $added added"
}
# after Restore-Logs: move the added files of process $ownPid to $dest (only when intact; never overwrite)
function Move-NewLogs([string]$dir, [string]$dest, [string]$ownPid) {
    if (-not $script:logsIntact) { "LOGS NOT MOVED: the logs are not intact"; return }
    $known = @{}; foreach ($r in $script:logsManifest) { $known[$r.Rel.ToLowerInvariant()] = $true }
    $moved = 0; $left = 0
    foreach ($f in @(Get-ChildItem -LiteralPath $dir -Recurse -File -Force)) {
        $rel = $f.FullName.Substring($dir.TrimEnd('\').Length + 1)
        if ($known.ContainsKey($rel.ToLowerInvariant())) { continue }
        if (-not $ownPid -or [System.IO.Path]::GetFileNameWithoutExtension($f.Name) -notmatch "-$ownPid`$") { "LOGS added NOT moved (not this run's pid $ownPid): $rel"; $left++; continue }
        $dst = Join-Path $dest $rel
        if (Test-Path -LiteralPath $dst) { "LOGS added NOT moved (already in $dest): $rel"; $left++; continue }
        $h = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash
        New-Item -ItemType Directory -Force (Split-Path -Parent $dst) | Out-Null
        Move-Item -LiteralPath $f.FullName -Destination $dst
        if (-not (Test-Path -LiteralPath $f.FullName) -and (Get-FileHash -LiteralPath $dst -Algorithm SHA256).Hash -eq $h) { "LOGS moved: $rel ($h)"; $moved++ }
        else { "LOGS move FAILED: $rel"; $left++ }
    }
    "LOGS MOVED: $moved to $dest, $left added left in place"
}
# the folder holds exactly the manifest: every file present with the same hash, length and write time, and nothing else
function Test-LogsEqual([string]$dir) {
    $known = @{}; $bad = 0
    foreach ($r in $script:logsManifest) {
        $known[$r.Rel.ToLowerInvariant()] = $true
        $p = Join-Path $dir $r.Rel
        $i = Get-Item -LiteralPath $p -Force -ErrorAction SilentlyContinue
        if (-not $i -or $i.Length -ne [int64]$r.Length -or $i.LastWriteTimeUtc.Ticks -ne [int64]$r.LastWriteUtc -or (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash -ne $r.Sha256) { $bad++ }
    }
    $extra = @(Get-ChildItem -LiteralPath $dir -Recurse -File -Force | Where-Object { -not $known.ContainsKey($_.FullName.Substring($dir.TrimEnd('\').Length + 1).ToLowerInvariant()) }).Count
    $script:logsEqual = $bad -eq 0 -and $extra -eq 0
    "$(if ($script:logsEqual) { 'LOGS EQUAL BEFORE' } else { 'LOGS NOT EQUAL BEFORE' }): $($script:logsManifest.Count) manifest files, $bad differ or missing, $extra other files"
}
# PushMpcExit.dll (the exit helper) next to the .ax: without it a sink_host exit runs pushcore's DLL detach after
# D3D12Core's and can crash (0xC0000005, notes-exit1), unlike a player with the installed package. Warn only.
function Test-ExitHelper([string]$ax) {
    $h = Join-Path (Split-Path -Parent ([System.IO.Path]::GetFullPath($ax))) 'PushMpcExit.dll'
    if (Test-Path -LiteralPath $h) { "exit helper: present ($h)" }
    else { "!!!!! EXIT HELPER MISSING: no PushMpcExit.dll next to $ax - this run's process exit differs from a player's and may crash (0xC0000005); copy PushMpcExit.dll from the filter build's bin folder next to the .ax !!!!!" }
}
New-Item -ItemType Directory -Force $Out | Out-Null
if ($SelfTestExitHelper) {
    $s = Join-Path $Out 'selftest-exit-helper'
    New-Item -ItemType Directory -Force (Join-Path $s 'with'), (Join-Path $s 'without') | Out-Null
    foreach ($d in 'with', 'without') { Set-Content -LiteralPath (Join-Path $s "$d\PushMpcFilter.ax") -Value 'x' -Encoding ASCII }
    Set-Content -LiteralPath (Join-Path $s 'with\PushMpcExit.dll') -Value 'x' -Encoding ASCII
    $ow = Test-ExitHelper (Join-Path $s 'with\PushMpcFilter.ax'); $oo = Test-ExitHelper (Join-Path $s 'without\PushMpcFilter.ax'); $ow; $oo
    $ok = $ow -like 'exit helper: present*' -and $oo -like '*EXIT HELPER MISSING*'
    Remove-Item -LiteralPath $s -Recurse -Force
    "exit helper self-test: present seen $($ow -like 'exit helper: present*'), missing warned $($oo -like '*EXIT HELPER MISSING*') -> $(if ($ok) { 'PASS' } else { 'FAIL' })"
    exit $(if ($ok) { 0 } else { 1 })
}
if (-not $LogsDir) { $LogsDir = Join-Path $PmDataRoot 'logs' }
if ($SelfTestLogs -and $MoveNewLogs) {
    $real = $PmDataRoot.TrimEnd('\')
    $full = [System.IO.Path]::GetFullPath($SelfTestLogs).TrimEnd('\')
    if ($full.StartsWith($real, [System.StringComparison]::OrdinalIgnoreCase) -or (Test-Path -LiteralPath $full)) { throw "-SelfTestLogs must be a new scratch folder outside %LOCALAPPDATA%\PushMPC" }
    New-Item -ItemType Directory -Force $full | Out-Null
    foreach ($n in 'a', 'b', 'c') { Set-Content -LiteralPath (Join-Path $full "$n-111.log") -Value $n -Encoding ASCII }
    $copy = Join-Path $Out 'selftest-move-copy'; $dest = Join-Path $Out 'selftest-logs-added'
    Save-Logs $full $copy (Join-Path $Out 'selftest-move.csv')
    # A: one deleted (pruned), one own file added -> restored + moved, folder equal, moved hash equal
    Remove-Item -LiteralPath (Join-Path $full 'a-111.log')
    Set-Content -LiteralPath (Join-Path $full 'e-777.log') -Value 'own' -Encoding ASCII
    $eh = (Get-FileHash -LiteralPath (Join-Path $full 'e-777.log') -Algorithm SHA256).Hash
    $oa = @(Restore-Logs $full $copy; Move-NewLogs $full $dest '777'; Test-LogsEqual $full); $oa
    $okA = $script:logsEqual -and -not (Test-Path -LiteralPath (Join-Path $full 'e-777.log')) -and (Get-FileHash -LiteralPath (Join-Path $dest 'e-777.log') -Algorithm SHA256).Hash -eq $eh -and ($oa -contains 'LOGS restored: a-111.log')
    # B: a foreign added file (other pid) and an own one -> own moved, foreign left, not equal
    Set-Content -LiteralPath (Join-Path $full 'f-888.log') -Value 'foreign' -Encoding ASCII
    Set-Content -LiteralPath (Join-Path $full 'g-777.log') -Value 'own2' -Encoding ASCII
    $ob = @(Restore-Logs $full $copy; Move-NewLogs $full $dest '777'; Test-LogsEqual $full); $ob
    $okB = -not $script:logsEqual -and (Test-Path -LiteralPath (Join-Path $full 'f-888.log')) -and (Test-Path -LiteralPath (Join-Path $dest 'g-777.log')) -and -not (Test-Path -LiteralPath (Join-Path $full 'g-777.log'))
    Remove-Item -LiteralPath (Join-Path $full 'f-888.log')
    # C: a manifest file changed + an own file added -> not intact, nothing moved, not equal
    Set-Content -LiteralPath (Join-Path $full 'b-111.log') -Value 'changed' -Encoding ASCII
    Set-Content -LiteralPath (Join-Path $full 'h-777.log') -Value 'own3' -Encoding ASCII
    $oc = @(Restore-Logs $full $copy; Move-NewLogs $full $dest '777'; Test-LogsEqual $full); $oc
    $okC = -not $script:logsIntact -and -not $script:logsEqual -and (Test-Path -LiteralPath (Join-Path $full 'h-777.log')) -and -not (Test-Path -LiteralPath (Join-Path $dest 'h-777.log')) -and ($oc -contains 'LOGS NOT MOVED: the logs are not intact')
    Remove-Item -LiteralPath $full -Recurse -Force
    "move self-test: A restore+move+equal $okA, B foreign left + not equal $okB, C changed -> nothing moved $okC -> $(if ($okA -and $okB -and $okC) { 'PASS' } else { 'FAIL' })"
    exit $(if ($okA -and $okB -and $okC) { 0 } else { 1 })
}
if ($SelfTestLogs) {
    $real = $PmDataRoot.TrimEnd('\')
    $full = [System.IO.Path]::GetFullPath($SelfTestLogs).TrimEnd('\')
    if ($full.StartsWith($real, [System.StringComparison]::OrdinalIgnoreCase) -or (Test-Path -LiteralPath $full)) { throw "-SelfTestLogs must be a new scratch folder outside %LOCALAPPDATA%\PushMPC" }
    New-Item -ItemType Directory -Force $full | Out-Null
    Set-Content -LiteralPath (Join-Path $full 'a.log') -Value 'one' -Encoding ASCII
    Set-Content -LiteralPath (Join-Path $full 'b.log') -Value 'two' -Encoding ASCII
    Set-Content -LiteralPath (Join-Path $full 'c.log') -Value 'three' -Encoding ASCII
    $t0 = [datetime]::new(2020, 1, 2, 3, 4, 5, [System.DateTimeKind]::Utc)
    (Get-Item -LiteralPath (Join-Path $full 'a.log')).LastWriteTimeUtc = $t0
    $aHash = (Get-FileHash -LiteralPath (Join-Path $full 'a.log') -Algorithm SHA256).Hash
    Save-Logs $full (Join-Path $Out 'selftest-logs-copy') (Join-Path $Out 'selftest-logs.csv')
    Remove-Item -LiteralPath (Join-Path $full 'a.log')
    Set-Content -LiteralPath (Join-Path $full 'b.log') -Value 'changed' -Encoding ASCII
    Set-Content -LiteralPath (Join-Path $full 'd.log') -Value 'new' -Encoding ASCII
    $o = @(Restore-Logs $full (Join-Path $Out 'selftest-logs-copy')); $o
    $a = Get-Item -LiteralPath (Join-Path $full 'a.log') -ErrorAction SilentlyContinue
    $ok = $script:logsSaved -and $a -and (Get-FileHash -LiteralPath $a.FullName -Algorithm SHA256).Hash -eq $aHash -and $a.LastWriteTimeUtc -eq $t0 -and
          (Get-Content -LiteralPath (Join-Path $full 'b.log')) -eq 'changed' -and ($o -contains 'LOGS restored: a.log') -and ($o -contains 'LOGS changed (left alone): b.log') -and
          ($o -contains 'LOGS added (left): d.log') -and -not $script:logsIntact
    Remove-Item -LiteralPath $full -Recurse -Force
    "logs self-test: deleted one restored, changed one reported and left, added one listed, verdict not intact -> $(if ($ok) { 'PASS' } else { 'FAIL' })"
    exit $(if ($ok) { 0 } else { 1 })
}
if ($ClipList) { $Clip = @(Get-Content -LiteralPath $ClipList -Encoding UTF8 | Where-Object { $_.Trim() })[$ClipIndex - 1] }
if (-not $Ax) { $Ax = Join-Path $PSScriptRoot '..\..\..\build\filter\bin\PushMpcFilter.ax' }
if (-not $HostExe) { $HostExe = Join-Path $PSScriptRoot '..\..\..\build\filter\sink_host.exe' }
foreach ($p in @($Clip, $Ax, $HostExe)) { if (-not $p -or -not (Test-Path -LiteralPath $p)) { throw "missing: $p" } }
$helperLine = Test-ExitHelper $Ax; $helperLine
$sets = @(foreach ($s in $Set) { $i = $s.IndexOf('='); if ($i -lt 1) { throw "-Set needs Name=Value: $s" }; [pscustomobject]@{ N = $s.Substring(0, $i); V = $s.Substring($i + 1) } })
$logsCopy = Join-Path $Out 'logs-before'
Save-Logs $LogsDir $logsCopy (Join-Path $Out 'logs-before.csv')
if (-not $script:logsSaved) { "logs copy not verified: nothing changed, nothing run"; exit 3 }
Invoke-Native reg @('copy', $Seed, $Key, '/s', '/f') "reg copy $Seed -> $Key"
if ($script:lastRc -ne 0) { "cannot seed ${Key}: nothing run"; exit 3 }
$la = $PmDataRoot
$filesBefore = List-Folder $la
$rc = 1
$script:regClean = $false; $script:logsIntact = $false
try {
    foreach ($s in $sets) { Invoke-Native reg @('add', $Key, '/v', $s.N, '/t', 'REG_SZ', '/d', $s.V, '/f') "set $($s.N) = $($s.V)" }
    $argv = @($Ax, $Clip, "$Seconds"); if ($Trace) { $argv += $Trace }
    if ($StartSec -gt 0) { $argv += ('--start=' + $StartSec.ToString([System.Globalization.CultureInfo]::InvariantCulture)) }
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { & $HostExe @argv 2>&1 | ForEach-Object { "$_" } | Set-Content -LiteralPath (Join-Path $Out 'host.out') -Encoding UTF8; $rc = $LASTEXITCODE } finally { $ErrorActionPreference = $old }
    "sink_host exit $rc"
    if ($helperLine -like '*EXIT HELPER MISSING*') { $helperLine }
    Get-Content -LiteralPath (Join-Path $Out 'host.out') | Where-Object { $_ -like 'result *' -or $_ -like 'stop took*' -or $_ -like 'start: *' }
} finally {
    Invoke-Native reg @('delete', $Key, '/f') "reg delete $Key"
    $script:regClean = $script:lastRc -eq 0; if (-not $script:regClean) { "RUN KEY LEFT: $Key" }
    try {
        $filesAfter = List-Folder $la
        foreach ($f in $filesAfter.Keys | Sort-Object) {
            if (-not $filesBefore.ContainsKey($f)) { "LOCALAPPDATA added: $f" } elseif ($filesBefore[$f] -ne $filesAfter[$f]) { "LOCALAPPDATA changed: $f" }
        }
        foreach ($f in $filesBefore.Keys | Sort-Object) { if (-not $filesAfter.ContainsKey($f)) { "LOCALAPPDATA removed (before the logs restore): $f" } }
    } catch { "LOCALAPPDATA listing threw: $_" }
    try { Restore-Logs $LogsDir $logsCopy } catch { "LOGS NOT INTACT (logs restore threw: $_)" }
    $log = (Get-Content -LiteralPath (Join-Path $Out 'host.out') -ErrorAction SilentlyContinue | Select-String -Pattern ' log=(.+?\.log)' | Select-Object -First 1)
    if ($log) { Copy-Item -LiteralPath $log.Matches[0].Groups[1].Value -Destination $Out -ErrorAction SilentlyContinue }
    if ($MoveNewLogs) {
        $script:logsEqual = $false
        try {
            $ownPid = ''; if ($log -and $log.Matches[0].Groups[1].Value -match '-(\d+)\.log$') { $ownPid = $Matches[1] }
            Move-NewLogs $LogsDir (Join-Path $Out 'logs-added') $ownPid
            Test-LogsEqual $LogsDir
        } catch { "LOGS NOT EQUAL BEFORE (move threw: $_)" }
    }
}
if (-not $script:regClean) { exit 4 }
if (-not $script:logsIntact) { exit 5 }
if ($MoveNewLogs -and -not $script:logsEqual) { exit 5 }
exit $rc
