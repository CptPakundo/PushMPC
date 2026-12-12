<#
  check-size.ps1: keeps the big files from growing and new modules small. The big files and their line counts are data in
  size-baseline.json (next to this script): each may be at most "allow" lines over its entry, one fixed baseline for every
  branch, so growth adds up across merges instead of resetting at each merge-base. The entries only go down (a ratchet):
  -Update lowers each entry to the file's current count when it shrank, drops the entry of a file that is gone and never
  raises one (it refuses while a file is over); with -Theirs <ref> (a merge: the other side) each entry first becomes the lower
  of the two sides and an entry only they have is taken; -Base <ref> also fails when an entry is higher than in that ref's size-baseline.json (CI: origin/rel/1.0).
  A source file under logic/, platform/, tests/contract/ or a final folder of the rebuild (routes/, engine/, engines/, app/) may have at most -Cap lines (default 1500; generated data such as
  .inc tables and spv/ is not capped, nor is third_party/); the same cap holds for an .inl file anywhere that has no entry above. The working tree is measured (staged and unstaged edits count).
  A CMakeLists.txt that includes cmake/build-stamp.cmake may not use a bare file(READ) (pm_read instead).
  It also runs check-numbers.py (the bare-number ratchet, numbers-baseline.json) and check-structure.py (who may include whom,
  one owner per job, copied code; structure.json and structure-baseline.json); -Base and -Update pass through.
  Exit code 0 = within limits (or updated), 1 = over a limit or a raised entry (listed), 3 = baseline missing or unreadable.
    check-size.ps1 [-Root <repo>] [-Baseline <json>] [-Base <ref>] [-Cap <lines>] [-Update [-Theirs <ref>]]
#>
param([string]$Root = (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)), [string]$Baseline = '',
      [string]$Base = '', [int]$Cap = 1500, [switch]$Update, [string]$Theirs = '')
$ErrorActionPreference = 'Stop'
if (-not $Baseline) { $Baseline = Join-Path $Root 'scripts\size-baseline.json' }
function Get-Lines([string]$p) {   # newlines, plus a last line without one
    $bytes = [IO.File]::ReadAllBytes($p); $n = 0
    foreach ($b in $bytes) { if ($b -eq 10) { $n++ } }
    if ($bytes.Length -and $bytes[-1] -ne 10) { $n++ }
    $n
}
try { $text = [IO.File]::ReadAllText($Baseline); $bl = $text | ConvertFrom-Json } catch { Write-Host "check-size: cannot read $Baseline ($_)"; exit 3 }
$over = 0; $lower = @{}; $files = @{}; $moved = 0
foreach ($e in $bl.files.PSObject.Properties) { $files[$e.Name] = [int]$e.Value }
if ($Update -and $Theirs) {   # two baselines become one: per file the lower entry
    $ErrorActionPreference = 'Continue'; $side = & git -C $Root show "${Theirs}:scripts/size-baseline.json" 2>$null; $ErrorActionPreference = 'Stop'
    if ($LASTEXITCODE -ne 0 -or -not $side) { Write-Host "check-size: no size-baseline.json in $Theirs"; exit 3 }
    foreach ($e in (($side -join "`n") | ConvertFrom-Json).files.PSObject.Properties) {
        if (-not $files.ContainsKey($e.Name) -or [int]$e.Value -lt $files[$e.Name]) { $files[$e.Name] = [int]$e.Value; $moved++; Write-Host "check-size: $($e.Name) taken from $Theirs ($($e.Value))" }
    }
}
foreach ($k in @($files.Keys)) {
    $p = Join-Path $Root ($k.Replace('/', '\'))
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) {
        if ($Update) { $files.Remove($k); $moved++; Write-Host "check-size: $k is gone, entry dropped" } else { Write-Host "$k : missing (-Update drops its entry)"; $over++ }
        continue
    }
    $n = Get-Lines $p
    if ($n -gt $files[$k] + [int]$bl.allow) { Write-Host "$k : $n lines, baseline $($files[$k]) + allow $($bl.allow)"; $over++ }
    elseif ($n -lt $files[$k]) { $lower[$k] = $n }
}
if ($Base) {   # the ratchet: no entry may be higher than on the release line, and none may be dropped while its file exists
    $ErrorActionPreference = 'Continue'   # a git error is an exit code here, not a thrown error
    $old = & git -C $Root show "${Base}:scripts/size-baseline.json" 2>$null
    $ErrorActionPreference = 'Stop'
    if ($LASTEXITCODE -eq 0 -and $old) {
        foreach ($e in (($old -join "`n") | ConvertFrom-Json).files.PSObject.Properties) {
            $now = $files[$e.Name]
            if ($null -eq $now) { if (-not (Test-Path -LiteralPath (Join-Path $Root $e.Name) -PathType Leaf)) { continue }; Write-Host "$($e.Name) : entry dropped from the baseline (in $Base)"; $over++ }
            elseif ($now -gt [int]$e.Value) { Write-Host "$($e.Name) : baseline raised $($e.Value) -> $now (vs $Base)"; $over++ }
        }
        $oa = (($old -join "`n") | ConvertFrom-Json).allow
        if ([int]$bl.allow -gt [int]$oa) { Write-Host "allow raised $oa -> $($bl.allow) (vs $Base)"; $over++ }
    }
}
$listed = & git -C $Root -c core.quotepath=off ls-files -z --cached --others --exclude-standard -- logic platform tests/contract routes engine engines app '*.inl' ':!*third_party/*' ':!*/spv/*'
foreach ($g in ($listed -join '') -split "`0") {
    if (-not $g -or $g -notmatch '\.(h|hpp|inl|c|cc|cpp|mm|m)$' -or $files.ContainsKey($g)) { continue }
    $p = Join-Path $Root ($g.Replace('/', '\'))
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { continue }
    $n = Get-Lines $p
    if ($n -gt $Cap) { Write-Host "$g : $n lines (cap $Cap)"; $over++ }
}
$st = @(git -C $Root grep -l 'build-stamp\.cmake' -- '*CMakeLists.txt')
if ($st) { foreach ($l in git -C $Root grep -n -i -E '^[[:space:]]*file\(READ' -- $st) { Write-Host "$l : use pm_read (cmake/build-stamp.cmake)"; $over++ } }
$py = @(if (Get-Command py -ErrorAction SilentlyContinue) { 'py', '-3' } else { 'python' })
foreach ($tool in 'check-numbers.py', 'check-structure.py') {   # the bare-number ratchet, the structure guards
    $na = @('-I', '-B', (Join-Path $PSScriptRoot $tool), '--root', $Root) + @(if ($Base) { '--base', $Base }) + @(if ($Update -and -not $over) { '--update' })
    & $py[0] ($py[1..9] + $na) | ForEach-Object { Write-Host $_ }
    if ($LASTEXITCODE -ne 0) { $over++ }
}
if ($over) { Write-Host "check-size: $over over the limit"; exit 1 }
if ($Update) {
    foreach ($k in $lower.Keys) { $files[$k] = $lower[$k]; Write-Host "check-size: $k lowered to $($lower[$k])" }
    [string[]]$keys = @($files.Keys); [Array]::Sort($keys, [StringComparer]::Ordinal)   # only the files block is written again; LF, no BOM
    $rows = ($keys | ForEach-Object { "    `"$_`": $($files[$_])" }) -join ",`n"
    $text = [regex]::Replace($text.Replace("`r`n", "`n"), '(?s)("files"\s*:\s*\{\n).*?(\n\s*\})', { param($m) $m.Groups[1].Value + $rows + $m.Groups[2].Value })
    [IO.File]::WriteAllText($Baseline, $text, [Text.UTF8Encoding]::new($false))
    Write-Host "check-size: baseline updated ($($lower.Count) lowered, $moved merged or dropped)"; exit 0
}
$hint = if ($lower.Count) { "; $($lower.Count) shrank: run -Update to lower the baseline" } else { '' }
Write-Host "check-size: ok (big files within +$($bl.allow) of the baseline, module files within $Cap lines$hint)"
exit 0
