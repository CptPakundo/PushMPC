# run-tests.ps1: the ONE CI test loop. Each test executable runs once; it passes when it exits 0 AND prints its pass
# marker (a run that stops early without its verdict line fails too); one verdict over all of them.
#   run-tests.ps1 <exe> [<exe>...]
param([Parameter(Mandatory, ValueFromRemainingArguments)][string[]]$Exe)
$marker = @{ auto_test = '^auto_test: 0 failed'; logic_test = '^logic_test: \d+ checks, 0 failed'; content_test = '^\d+ passed, 0 failed' }
$bad = @()
foreach ($e in $Exe) {
    $n = [IO.Path]::GetFileNameWithoutExtension($e); $m = if ($marker[$n]) { $marker[$n] } else { '^RESULT PASS' }
    $out = (& $e 2>&1 | Out-String).TrimEnd() -split "\r?\n"; $rc = $LASTEXITCODE
    $out | Where-Object { $_ -match '\[FAIL\]|^FAIL' }; $out | Select-Object -Last 3
    if ($rc -ne 0 -or -not ($out -match $m)) { $bad += "$n (exit $rc)" }
}
if ($bad) { Write-Host "::error::failed: $($bad -join ', ')"; exit 1 }
"run-tests: $($Exe.Count) passed"
