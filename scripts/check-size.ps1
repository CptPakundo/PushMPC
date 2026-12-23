<#
  check-size.ps1: keeps the big files from growing and new modules small. The big files and their line counts are data in
  size-baseline.json (next to this script): each may be at most "allow" lines over its entry, one fixed baseline for every
  branch, so growth adds up across merges instead of resetting at each merge-base. The entries only go down (a ratchet):
  -Update lowers each entry to the file's current count when it shrank, drops the entry of a file that is gone and never
  raises one (it refuses while a file is over); with -Theirs <ref> (a merge: the other side) each entry first becomes the lower
  of the two sides and an entry only they have is taken, except where one side alone counts the file as a unit: that side's
  entry and units row (two different rows for one file: exit 3); -Base <ref> also fails when an entry is higher than in that ref's size-baseline.json (CI: origin/rel/1.0),
  and when new entries (not in that ref's baseline) hold more lines than their files had in that ref and the entries dropped
  with their files since then can cover: a rename or a move keeps its old entry's room, nothing more.
  A UNIT (size-baseline.json "units": entry -> regex) counts its file plus every file it includes textually (#include "x", beside it
  or from the root) whose path matches, so moving text into an included file counts nothing; a row new against -Base is judged
  against the base tree's unit.
  Every source file (the types of structure.json "extensions", the one list check-numbers and check-structure read too) without
  an entry may have at most -Cap lines (default 1500), wherever it stands, so a big file is always an entry (not capped: spv/, third_party/; .inc data tables are capped like code).
  The working tree is measured (staged and unstaged edits count).
  A CMakeLists.txt that includes cmake/build-stamp.cmake may not use a bare file(READ) (pm_read instead).
  It also runs the tools of its $Tools table: check-numbers.py (bare numbers), check-structure.py (structure guards), check-locks.py (the lock scan) and, when the
  tree changes .github/ or scripts/ci/, ci/ci-proof.py (needs PyYAML; on a runner the tree is clean, checks.yml's linux job runs it).
  -Head <ref> (with -Base): the base rule alone on that commit's committed data, no measuring of the tree (the watchdog asks
  it per commit); a baseline that commit lacks has nothing to judge. Last line "check-size: verdict <n> over", else exit 3.
  Exit code 0 = within limits (or updated), 1 = over a limit or a raised entry (listed), 3 = baseline missing or unreadable.
    check-size.ps1 [-Root <repo>] [-Baseline <json>] [-Base <ref>] [-Cap <lines>] [-Update [-Theirs <ref>]]
    check-size.ps1 [-Root <repo>] -Base <ref> -Head <ref>
#>
[CmdletBinding()]   # an unknown parameter is an error, never silently ignored
param([string]$Root = (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)), [string]$Baseline = '',
      [string]$Base = '', [int]$Cap = 1500, [switch]$Update, [string]$Theirs = '', [string]$Head = '')
$ErrorActionPreference = 'Stop'
# the tools it runs after its checks: the flags each gets (Update only while nothing is over), the tree paths that start it (none: always; never with -Head)
$Tools = @(@{ Tool = 'check-numbers.py'; Pass = 'Base', 'Head', 'Update' }, @{ Tool = 'check-structure.py'; Pass = 'Base', 'Head', 'Update' },
           @{ Tool = 'check-locks.py'; Pass = 'Base', 'Head', 'Update' }, @{ Tool = 'ci/ci-proof.py'; Pass = @(); Paths = '.github', 'scripts/ci' })
if ($Head -and -not $Base) { Write-Host 'check-size: -Head needs -Base'; exit 3 }
if (-not $Baseline) { $Baseline = Join-Path $Root 'scripts\size-baseline.json' }
function Get-Lines([string]$p) {   # newlines, plus a last line without one
    $bytes = [IO.File]::ReadAllBytes($p); $n = 0
    foreach ($b in $bytes) { if ($b -eq 10) { $n++ } }
    if ($bytes.Length -and $bytes[-1] -ne 10) { $n++ }
    $n
}
function Test-Has([string]$p) {   # the file is there: in the tree, or with -Head in that commit
    if (-not $Head) { return Test-Path -LiteralPath (Join-Path $Root $p) -PathType Leaf }
    $ErrorActionPreference = 'Continue'; & git -C $Root cat-file -e "${Head}:$p" 2>$null; $LASTEXITCODE -eq 0 }
function Get-At([string]$ref, [string]$p) {   # a file of a commit as one text; nothing when that commit lacks it
    $ErrorActionPreference = 'Continue'; $o = & git -C $Root show "${ref}:$p" 2>$null; if ($LASTEXITCODE -eq 0) { $o -join "`n" } }
try { $text = if ($Head) { Get-At $Head 'scripts/size-baseline.json' } else { [IO.File]::ReadAllText($Baseline) }
      $bl = if ($text -or -not $Head) { $text | ConvertFrom-Json }   # none in that commit: nothing to judge
      if (-not $Head) { $src = [IO.File]::ReadAllText((Join-Path $Root 'scripts\structure.json')) | ConvertFrom-Json
      if (-not $src.extensions) { throw 'structure.json lacks extensions' }; $ext = '(' + (($src.extensions | ForEach-Object { [regex]::Escape($_) }) -join '|') + ')$' } }
catch { Write-Host "check-size: cannot read the data ($_)"; exit 3 }
$over = 0; $lower = @{}; $files = @{}; $moved = 0; $broken = ''; $units = @{}; $member = @{}
foreach ($e in $bl.files.PSObject.Properties) { $files[$e.Name] = [int]$e.Value }
foreach ($e in $bl.units.PSObject.Properties) { $units[$e.Name] = $e.Value }
function Get-Unit([string]$k, [string]$ref = '') {   # an entry's lines (in the tree, or in commit $ref); a unit adds each file it includes textually that its row matches
    $t = if ($ref) { Get-At $ref $k } else { [IO.File]::ReadAllText((Join-Path $Root $k)) }
    $n = if ($ref) { @($t -split "`n").Count } else { Get-Lines (Join-Path $Root $k) }; $seen = @{}
    if (-not $units.ContainsKey($k)) { return $n }
    foreach ($m in [regex]::Matches($t, '(?m)^[ \t]*#[ \t]*include[ \t]*"([^"]+)"')) {
        $i = $m.Groups[1].Value.Replace('\', '/'); if ($i -notmatch $units[$k]) { continue }
        foreach ($f in ($k.Substring(0, $k.LastIndexOf('/') + 1) + $i), $i) {   # beside the file first, then from the root
            if ($seen.ContainsKey($f)) { break }
            $c = if ($ref) { $mt = Get-At $ref $f; if ($null -ne $mt) { @($mt -split "`n").Count } } elseif (Test-Path -LiteralPath (Join-Path $Root $f) -PathType Leaf) { Get-Lines (Join-Path $Root $f) }
            if ($null -ne $c) { $seen[$f] = 1; $member[$f] = 1; $n += $c; break } } }
    $n
}
$taken = 0
if ($Update -and $Theirs) {   # two baselines become one: per file the lower entry; a file one side alone counts as a unit: that side's entry and row
    $side = Get-At $Theirs 'scripts/size-baseline.json'
    if (-not $side) { Write-Host "check-size: no size-baseline.json in $Theirs"; exit 3 }
    $sb = $side | ConvertFrom-Json
    foreach ($e in $sb.files.PSObject.Properties) {
        $k = $e.Name; $mine = $units[$k]; $their = $sb.units.$k
        if ($mine -and $their -and $mine -ne $their) { Write-Host "check-size: $k is a unit of '$mine' here, of '$their' in $Theirs"; exit 3 }
        if ($mine -and -not $their) { continue }   # a unit here, a plain file there: the counts differ in kind
        $unit = $their -and -not $mine; if ($unit) { $units[$k] = $their; $taken++ }   # a unit there alone: its row comes along
        if ($unit -or -not $files.ContainsKey($k) -or [int]$e.Value -lt $files[$k]) { $files[$k] = [int]$e.Value; $moved++; Write-Host "check-size: $k taken from $Theirs ($($e.Value))" }
    }
}
foreach ($k in @(if (-not $Head) { $files.Keys })) {   # the tree's files
    $p = Join-Path $Root ($k.Replace('/', '\'))
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) {
        if ($Update) { $files.Remove($k); $moved++; Write-Host "check-size: $k is gone, entry dropped" } else { Write-Host "$k : missing (-Update drops its entry)"; $over++ }
        continue
    }
    $n = Get-Unit $k
    if ($n -gt $files[$k] + [int]$bl.allow) { Write-Host "$k : $n lines, baseline $($files[$k]) + allow $($bl.allow)"; $over++ }
    elseif ($n -lt $files[$k]) { $lower[$k] = $n }
}
if ($Base -and $bl) {   # the ratchet: no entry higher than on the release line, none dropped while its file exists, no new room
    $ErrorActionPreference = 'Continue'   # a git error is an exit code here, not a thrown error
    $old = Get-At $Base 'scripts/size-baseline.json'
    if ($old) {
        $ob = $old | ConvertFrom-Json; $room = 0; $new = 0
        foreach ($e in $ob.files.PSObject.Properties) {
            $now = $files[$e.Name]
            if ($null -eq $now) { if (-not (Test-Has $e.Name)) { $room += [int]$e.Value; continue }; Write-Host "$($e.Name) : entry dropped from the baseline (in $Base)"; $over++ }
            elseif ($now -gt ($was = if ($units.ContainsKey($e.Name) -and $ob.units.($e.Name) -ne $units[$e.Name]) { Get-Unit $e.Name $Base } else { [int]$e.Value })) {   # a unit row new or changed: the base tree's unit
                Write-Host "$($e.Name) : baseline raised $was -> $now (vs $Base)"; $over++ }
        }
        foreach ($k in $files.Keys) { if ($null -eq $ob.files.$k) { $new += [Math]::Max(0, $files[$k] - @(& git -C $Root show "${Base}:$k" 2>$null).Count) } }
        if ($new -gt $room) { Write-Host "new entries hold $new lines more than their files had in $Base; dropped entries cover $room"; $over++ }
        $oa = $ob.allow
        if ([int]$bl.allow -gt [int]$oa) { Write-Host "allow raised $oa -> $($bl.allow) (vs $Base)"; $over++ }
    }
    $ErrorActionPreference = 'Stop'
}
$listed = if (-not $Head) { & git -C $Root -c core.quotepath=off ls-files -z --cached --others --exclude-standard -- ':!*third_party/*' ':!*/spv/*' }
foreach ($g in ($listed -join '') -split "`0") {
    if (-not $g -or $g -cnotmatch $ext -or $files.ContainsKey($g) -or $member.ContainsKey($g)) { continue }
    $p = Join-Path $Root ($g.Replace('/', '\'))
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { continue }
    $n = Get-Lines $p
    if ($n -gt $Cap) { Write-Host "$g : $n lines (cap $Cap)"; $over++ }
}
$st = @(if (-not $Head) { git -C $Root grep -l 'build-stamp\.cmake' -- '*CMakeLists.txt' })
if ($st) { foreach ($l in git -C $Root grep -n -i -E '^[[:space:]]*file\(READ' -- $st) { Write-Host "$l : use pm_read (cmake/build-stamp.cmake)"; $over++ } }
$py = @(if (Get-Command py -ErrorAction SilentlyContinue) { 'py', '-3' } else { 'python' })
foreach ($t in $Tools) {   # the rows of $Tools, in order
    if ($t.Paths -and ($Head -or -not (git -C $Root status --porcelain -- $t.Paths))) { continue }
    $flag = @{ Base = @(if ($Base) { '--base', $Base }); Head = @(if ($Head) { '--head', $Head }); Update = @(if ($Update -and -not $over) { '--update' }) }
    & $py[0] ($py[1..9] + @('-I', '-B', (Join-Path $PSScriptRoot $t.Tool), '--root', $Root) + @(foreach ($f in $t.Pass) { $flag[$f] })) | ForEach-Object { Write-Host $_ }
    if ($LASTEXITCODE -ne 0) { $over++ }; if ($LASTEXITCODE -gt 1) { $broken = $t.Tool }
}
if ($Head) { if ($broken) { Write-Host "check-size: no verdict ($broken could not judge $Head)"; exit 3 }; Write-Host "check-size: verdict $over over"; exit [int][bool]$over }
if ($over) { Write-Host "check-size: $over over the limit"; exit 1 }
if ($Update) {
    foreach ($k in $lower.Keys) { $files[$k] = $lower[$k]; Write-Host "check-size: $k lowered to $($lower[$k])" }
    [string[]]$keys = @($files.Keys); [Array]::Sort($keys, [StringComparer]::Ordinal)   # only the files block is written again; LF, no BOM
    $rows = ($keys | ForEach-Object { "    `"$_`": $($files[$_])" }) -join ",`n"
    $text = [regex]::Replace($text.Replace("`r`n", "`n"), '(?s)("files"\s*:\s*\{\n).*?(\n\s*\})', { param($m) $m.Groups[1].Value + $rows + $m.Groups[2].Value })
    if ($taken) {   # and the units row, when one came from -Theirs
        [string[]]$uk = @($units.Keys); [Array]::Sort($uk, [StringComparer]::Ordinal)
        $ur = '"units": {' + (($uk | ForEach-Object { "`"$_`": " + ($units[$_] | ConvertTo-Json) }) -join ', ') + '}'
        $text = if ($text -match '"units"\s*:\s*\{[^}]*\}') { [regex]::Replace($text, '"units"\s*:\s*\{[^}]*\}', { $ur }) } else { [regex]::new('(?m)^([ \t]*)"files"').Replace($text, { param($m) $m.Groups[1].Value + $ur + ",`n" + $m.Value }, 1) } }
    [IO.File]::WriteAllText($Baseline, $text, [Text.UTF8Encoding]::new($false))
    Write-Host "check-size: baseline updated ($($lower.Count) lowered, $moved merged or dropped)"; exit 0
}
$hint = if ($lower.Count) { "; $($lower.Count) shrank: run -Update to lower the baseline" } else { '' }
Write-Host "check-size: ok (big files within +$($bl.allow) of the baseline, module files within $Cap lines$hint)"
exit 0
