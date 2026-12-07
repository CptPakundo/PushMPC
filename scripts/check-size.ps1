<#
  check-size.ps1: keeps the big files from growing and new modules small. The big files only shrink: each may grow at
  most -Allow lines (default 40: room for call sites) over its line count at the merge-base of HEAD with -Base (default
  rel/1.0). A source file under logic/, platform/ or tests/contract/ may have at most -Cap lines (default 1500;
  generated data such as .inc tables is not capped).
  The working tree is measured (staged and unstaged edits count).
  Exit code 0 = within limits, 1 = over a limit (listed), 3 = not a git work tree or no merge-base.
    check-size.ps1 [-Root <repo>] [-Base <ref>] [-Allow <lines>] [-Cap <lines>]
#>
param([string]$Root = (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)), [string]$Base = 'rel/1.0',
      [int]$Allow = 40, [int]$Cap = 1500)
$ErrorActionPreference = 'Stop'
$big = @('filter/src/PushMpcAuto.h', 'filter/src/PushMpcFilter.cpp', 'filter/src/PushMpcSettings.h',
         'filter/tools/auto_test.cpp', 'pushmpc/src/PushCoreGpu.cpp')
$ErrorActionPreference = 'Continue'   # a git error is an exit code here, not a thrown error
$mb = & git -C $Root merge-base HEAD $Base 2>$null
$ErrorActionPreference = 'Stop'
if ($LASTEXITCODE -ne 0 -or -not $mb) { Write-Host "check-size: no merge-base of HEAD with $Base in $Root"; exit 3 }
$over = 0
# growth = lines added minus lines removed since the merge-base, by git's own count (working tree against $mb)
foreach ($l in (& git -C $Root diff --numstat $mb -- $big)) {
    $f = $l -split "`t"
    if ($f[0] -eq '-') { continue }   # binary: not a source file
    $grow = [int]$f[0] - [int]$f[1]
    if ($grow -gt $Allow) { Write-Host "$($f[2]) : grew $grow lines over the merge-base (allowed $Allow)"; $over++ }
}
$listed = & git -C $Root -c core.quotepath=off ls-files -z --cached --others --exclude-standard -- logic platform tests/contract
foreach ($g in ($listed -join '') -split "`0") {
    if (-not $g -or $g -notmatch '\.(h|hpp|c|cc|cpp|mm|m)$') { continue }
    $p = Join-Path $Root ($g.Replace('/', '\'))
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { continue }
    $bytes = [IO.File]::ReadAllBytes($p); $n = 0
    foreach ($b in $bytes) { if ($b -eq 10) { $n++ } }
    if ($bytes.Length -and $bytes[-1] -ne 10) { $n++ }   # a last line without a newline counts too
    if ($n -gt $Cap) { Write-Host "$g : $n lines (cap $Cap)"; $over++ }
}
if ($over) { Write-Host "check-size: $over over the limit"; exit 1 }
Write-Host "check-size: ok (big files within +$Allow of $($mb.Substring(0, 7)), new module files within $Cap lines)"
exit 0
