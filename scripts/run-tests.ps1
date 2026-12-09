# run-tests.ps1: the ONE CI test loop. Each test executable runs once; it passes when it exits 0 AND prints its pass
# marker (a run that stops early without its verdict line fails too; a listed test that is absent fails, named); one verdict over all of them. CI and local rounds
# both call it, so each test's marker and arguments live here only (.js files run through node).
#   run-tests.ps1 <exe|js> [<exe|js>...]
param([Parameter(Mandatory, ValueFromRemainingArguments)][string[]]$Exe)
$marker = @{ auto_test = '^auto_test: 0 failed'; logic_test = '^logic_test: \d+ checks, 0 failed'; content_test = '^\d+ passed, 0 failed'
    zluda_vsr_test = '^zluda_vsr_test: \d+ passed, 0 failed'; names_test = '^names_test: all passed'
    pm_pc_abi_test = '^pm_pc_abi_test: \d+ checks passed'; pm_pcsr_test = '^pm_pcsr_test: \d+ checks passed'; pm_pc_zc_test = '^OK$' }
# the bridge tests: the bridge next to them, the stub core folder (PUSHCORE_STUB_DIR), a scratch folder of their own they create
$bridge = { param($d) "$d\pm_pushcore.dll", $env:PUSHCORE_STUB_DIR, "$(if ($env:PM_TEST_SCRATCH) { $env:PM_TEST_SCRATCH } else { $env:TEMP })\$n" }
$argsOf = @{ zluda_vsr_test = { param($d) '--stub', "$d\zluda_vsr_stub_worker.exe", '--real', "$d\pushcore_zluda_vsr_worker.exe" }
    pm_pc_abi_test = $bridge; pm_pcsr_test = $bridge; pm_pc_zc_test = $bridge }
$bad = @()
foreach ($e in $Exe) {
    $n = [IO.Path]::GetFileNameWithoutExtension($e); $m = if ($marker[$n]) { $marker[$n] } else { '^RESULT PASS' }; if (-not (Test-Path -LiteralPath $e)) { $bad += "$n (missing: $e)"; continue }
    $a = @(if ($argsOf[$n]) { & $argsOf[$n] (Split-Path $e) })
    $x = $e; if ($e -like '*.js') { $x = 'node'; $a = @($e) + $a }
    $out = (& $x @a 2>&1 | Out-String).TrimEnd() -split "\r?\n"; $rc = $LASTEXITCODE
    $ok = $rc -eq 0 -and ($out -match $m); $rows = @($out -cmatch '\[FAIL\]|^\s*FAIL'); $rows
    if ($ok -or $rows) { $out | Select-Object -Last 3 } else { $out }   # red without a failing row (a crash, no verdict): the whole output
    if (-not $ok) { $bad += "$n (exit $rc)" }
}
if ($bad) { Write-Host "::error::failed: $($bad -join ', ')"; exit 1 }
"run-tests: $($Exe.Count) passed"
