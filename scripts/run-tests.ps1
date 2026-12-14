# run-tests.ps1: the ONE CI test loop. Each test executable runs once; it passes when it exits 0 AND prints its pass
# marker (a run that stops early without its verdict line fails too; a listed test that is absent fails, named); one verdict over all of them. CI and local rounds
# both call it, so each test's marker, arguments and clock live here only (.js files run through node). Every suite has its own clock: one that
# runs over it is ended with its child processes and named "over its limit", the others still run. There is no clock over the whole run.
#   run-tests.ps1 <exe|js> [<exe|js>...]
param([Parameter(Mandatory, ValueFromRemainingArguments)][string[]]$Exe)
# the bridge tests: the bridge next to them, the stub core folder (PUSHCORE_STUB_DIR), a scratch folder of their own they create
$bridge = { param($d) "$d\pm_pushcore.dll", $env:PUSHCORE_STUB_DIR, "$(if ($env:PM_TEST_SCRATCH) { $env:PM_TEST_SCRATCH } else { $env:TEMP })\$n" }
# ok = the pass marker, args = the arguments, limit = the clock in seconds: about twice the slowest run measured on the shared PC at 100 % CPU (12-09):
# pm_pc_abi_test 472 s (14 s without the NVIDIA VRR query at every open); pm_pcsr_test 151 s, which gives the default. content_test has only a cloud time, 63 s: times 7 (pm_pcsr_test: 22 s there), times 2.
# Every verdict line shows the seconds used, so a better measurement replaces the number here.
$default = @{ ok = '^RESULT PASS'; limit = 300 }
$suites = @{
    auto_test      = @{ ok = '^auto_test: 0 failed' }
    logic_test     = @{ ok = '^logic_test: \d+ checks, 0 failed' }
    content_test   = @{ ok = '^\d+ passed, 0 failed'; limit = 900 }
    names_test     = @{ ok = '^names_test: all passed' }
    capture_test   = @{ ok = '^capture_test: all passed' }
    egress_contract_test = @{ ok = '^egress contract: 0 of \d+ rows failed' }
    zluda_vsr_test = @{ ok = '^zluda_vsr_test: \d+ passed, 0 failed'; args = { param($d) '--stub', "$d\zluda_vsr_stub_worker.exe", '--real', "$d\pushcore_zluda_vsr_worker.exe" } }
    pm_pc_zc_test  = @{ ok = '^OK$'; args = $bridge }
    pm_pc_abi_test = @{ ok = '^pm_pc_abi_test: \d+ checks passed'; args = $bridge; limit = 960 }
    pm_pcsr_test   = @{ ok = '^pm_pcsr_test: \d+ checks passed'; args = $bridge }
}
$bad = @(); $log = [IO.Path]::GetTempFileName()   # files, not pipes: a suite's orphaned child cannot hold the loop, and a suite that is cut keeps what it wrote
foreach ($e in $Exe) {
    $n = [IO.Path]::GetFileNameWithoutExtension($e); $s = $default.Clone(); if ($suites[$n]) { foreach ($k in $suites[$n].Keys) { $s[$k] = $suites[$n][$k] } }
    if (-not (Test-Path -LiteralPath $e)) { $bad += "$n (missing: $e)"; continue }
    $x = Convert-Path -LiteralPath $e; $a = @(if ($s.args) { & $s.args (Split-Path $x) }); if ($x -like '*.js') { $a = @($x) + $a; $x = 'node' }
    $run = @{ FilePath = $x; RedirectStandardOutput = $log; RedirectStandardError = "$log.err"; NoNewWindow = $true; PassThru = $true }
    if ($a) { $run.ArgumentList = ($a | ForEach-Object { "`"$_`"" }) -join ' ' }
    $t = [Diagnostics.Stopwatch]::StartNew(); $p = Start-Process @run; $null = $p.Handle   # the handle, taken now, keeps the exit code readable
    $cut = -not $p.WaitForExit($s.limit * 1000); if ($cut) { $null = taskkill /T /F /PID $p.Id 2>&1 }
    $p.WaitForExit(); $sec = [int]$t.Elapsed.TotalSeconds
    $out = @(Get-Content -LiteralPath $log, "$log.err" -Encoding UTF8)
    $ok = -not $cut -and $p.ExitCode -eq 0 -and ($out -match $s.ok); $rows = @($out -cmatch '\[FAIL\]|^\s*FAIL'); $rows
    if ($ok -or $rows) { $out | Select-Object -Last 3 } else { $out }   # red without a failing row (a crash, no verdict, cut off): the whole output
    "-- $($n): $sec s of $($s.limit) s"
    if (-not $ok) { $bad += "$n ($(if ($cut) { "over its limit of $($s.limit) s" } else { "exit $($p.ExitCode)" }))" }
}
Remove-Item -LiteralPath $log, "$log.err" -ErrorAction SilentlyContinue
if ($bad) { Write-Host "::error::failed: $($bad -join ', ')"; exit 1 }
"run-tests: $($Exe.Count) passed"
exit 0   # a caller that ran no program before this one has an empty $LASTEXITCODE, and empty -ne 0 is true: its step went red with every test passed
