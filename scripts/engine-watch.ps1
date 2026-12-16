<#
  engine-watch.ps1: what a new tag of one of the engine's two sources (scripts/engine-pin.json) means, read against the
  source table (engine.sources). Prints key=value lines (also to GITHUB_OUTPUT when set): stale=<row> <files> (that
  source changed the row's files: its pick is looked at again), hub=<path> (marks no feature row stale), patched=<path>
  (a Veyra file the engine patch changes, in no row), unclassified=<path> (an added file in the watched folders that no
  row and no exclude names), decision=none|port|move-tag (Veyra: port on any change; PushFPS: port when a row's pushfps
  file changed, else move-tag, which -Write applies to pushfpsLayer.tag/commit).
    engine-watch.ps1 -Source veyra|pushfps -NewTag <tag> [-Repo <git URL or local repository>] [-Pin <file>] [-Table <file>]
                     [-OldRef <ref>] [-NewRef <ref>] [-ChangedFiles <git diff --name-status lines or paths>] [-Work <folder>] [-Write]
  Table files that are not there (pushfps/pushmpc: in the engine patch; veyra: in the pinned tree) fail, never "0 files".
  Exit code 0 = decided, 1 = failed.
#>
param(
    [Parameter(Mandatory)][ValidateSet('veyra', 'pushfps')][string]$Source,
    [Parameter(Mandatory)][string]$NewTag,
    [string]$Repo = '', [string]$Pin = '', [string]$Table = '',
    [string]$OldRef = '', [string]$NewRef = '', [string]$ChangedFiles = '', [string]$Work = '',
    [switch]$Write
)
$ErrorActionPreference = 'Stop'; $root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (-not $Pin) { $Pin = Join-Path $root 'scripts/engine-pin.json' }
$p = Get-Content -LiteralPath $Pin -Raw | ConvertFrom-Json
function Fail([string]$m) { Write-Host "engine-watch: $m"; exit 1 }
$lines = [Collections.Generic.List[string]]::new()
function Say([string]$k, [string]$v) { $lines.Add("$k=$v"); Write-Host "engine-watch: $k=$v" }
function Done { if ($env:GITHUB_OUTPUT) { $lines | Out-File -Append -Encoding utf8 $env:GITHUB_OUTPUT }; exit 0 }
function Newer([string]$a, [string]$b) {   # is tag $b newer than tag $a (numeric parts)
    $n = foreach ($x in $a, $b) { , @($x -split '[^0-9]+' | Where-Object { $_ } | ForEach-Object { [int64]$_ }) }
    for ($i = 0; $i -lt [Math]::Max($n[0].Count, $n[1].Count); $i++) { if ([int64]$n[1][$i] -ne [int64]$n[0][$i]) { return [int64]$n[1][$i] -gt [int64]$n[0][$i] } }
    return $false
}
function Hit([string]$f, $pats) { foreach ($q in $pats) { if ($f -clike $q) { return $true } }; return $false }
$sec = if ($Source -eq 'veyra') { $p.engine } else { $p.pushfpsLayer }; $pinned = $sec.tag
Say 'source' $Source; Say 'pinned' $pinned; Say 'tag' $NewTag
if (-not $OldRef -and -not $NewRef -and -not $ChangedFiles) {
    if ($NewTag -eq $pinned) { Say 'decision' 'none'; Say 'why' "$NewTag is the pinned tag"; Done }
    if (-not (Newer $pinned $NewTag)) { Say 'decision' 'none'; Say 'why' "$NewTag is not newer than $pinned"; Done }
}
# the table, checked against the engine patch it describes
if (-not $Table) { $Table = Join-Path $root $p.engine.sources }
if (-not (Test-Path -LiteralPath $Table)) { Fail "source table $Table not found: cannot decide" }
$t = Get-Content -LiteralPath $Table -Raw | ConvertFrom-Json
$patched = @(Select-String -LiteralPath (Join-Path $root $p.engine.patch) -Pattern '^diff --git a/(\S+) ' -CaseSensitive | ForEach-Object { $_.Matches[0].Groups[1].Value })
$rows = foreach ($r in $t.rows) { [pscustomobject]@{ id = $r.id; pats = @($r.candidates.$Source.files | Where-Object { $_ }) } }
$bad = @(foreach ($r in $t.rows) { foreach ($s in 'pushfps', 'pushmpc') { $r.candidates.$s.files | Where-Object { $_ -and -not @($patched -clike $_).Count } | ForEach-Object { "$($r.id):$_" } } })
if ($bad.Count) { Fail "table files not in the engine patch: $($bad -join ', ')" }
if (-not ($rows | Where-Object { $_.pats.Count })) { Fail "the table names no $Source files: cannot decide" }
# rule 1: a file that any source's row names (files or notBuilt) is classified, not only $Source's rows
$any = @(foreach ($r in $t.rows) { foreach ($c in $r.candidates.PSObject.Properties) { @($c.Value.files) + @($c.Value.notBuilt | ForEach-Object { ($_ -split ': ', 2)[0] }) | Where-Object { $_ } } })
$veyraOwned = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
$hub = @($t.hub); $watch = @($t.watch | ForEach-Object { "$_*" }); $excl = @($t.exclude | ForEach-Object { ($_ -split ': ', 2)[0] })
Say 'rows' "$(@($rows | Where-Object { $_.pats.Count }).Count) with $Source files"

if ($ChangedFiles) {
    $changed = @(Get-Content -LiteralPath $ChangedFiles | Where-Object { $_.Trim() } | ForEach-Object { $_.Trim() })
    Say 'mode' "list check ($ChangedFiles), not a git diff"
} else {
    if (-not $Repo) { $Repo = "https://github.com/$($sec.repository).git" }
    if (-not $OldRef) { $OldRef = "refs/tags/$pinned" }
    if (-not $NewRef) { $NewRef = "refs/tags/$NewTag" }
    if (-not $Work) { $Work = Join-Path ([IO.Path]::GetTempPath()) "engine-watch-$PID" }
    if ((Test-Path -LiteralPath $Work) -and (Get-ChildItem -LiteralPath $Work -Force | Select-Object -First 1)) { Fail "$Work exists and is not empty" }
    & git init -q --bare $Work; if ($LASTEXITCODE -ne 0) { Fail "git init $Work failed" }
    # trees only: the file list needs no file contents
    & git -C $Work fetch -q --filter=blob:none --no-tags $Repo "+$($OldRef):refs/old" "+$($NewRef):refs/new"
    if ($LASTEXITCODE -ne 0) { Fail "fetching $OldRef and $NewRef from $Repo failed" }
    $oc = (& git -C $Work rev-parse 'refs/old^{commit}').Trim(); $nc = (& git -C $Work rev-parse 'refs/new^{commit}').Trim()
    if ($OldRef -eq "refs/tags/$pinned" -and $oc -ne $sec.commit) { Fail "$pinned is $oc, pinned $($sec.commit) (tag moved?)" }
    Say 'old' $oc; Say 'new' $nc
    if ($Source -eq 'veyra') {
        $tree = @(& git -C $Work ls-tree -r --name-only $oc)
        $bad = @(foreach ($r in $rows) { $r.pats | Where-Object { -not @($tree -clike $_).Count } | ForEach-Object { "$($r.id):$_" } })
        if ($bad.Count) { Fail "table files not in Veyra at ${oc}: $($bad -join ', ')" }
    }
    $changed = @(& git -C $Work diff --name-status --no-renames $oc $nc)
    if ($LASTEXITCODE -ne 0) { Fail 'git diff failed' }
    if ($Source -eq 'pushfps') {   # rule 2: an added file whose blob is the pinned Veyra tree's is Veyra's (merged upstream)
        & git -C $Work cat-file -e "$($p.engine.commit)^{tree}" 2>$null   # not merged into this PushFPS: fetch Veyra's tree
        if ($LASTEXITCODE -ne 0) { & git -C $Work fetch -q --depth=1 --filter=blob:none --no-tags "https://github.com/$($p.engine.repository).git" $p.engine.commit }
        $vb = @{}; & git -C $Work ls-tree -r $p.engine.commit | ForEach-Object { if ($_ -match '^\S+ blob (\S+)\t(.+)$') { $vb[$Matches[2]] = $Matches[1] } }
        if (-not $vb.Count) { Fail "Veyra $($p.engine.commit) is not in the fetched history: cannot tell its files" }
        & git -C $Work diff --raw --no-abbrev --no-renames --diff-filter=A $oc $nc | ForEach-Object { if ($_ -match '^:\S+ \S+ \S+ (\S+) A\t(.+)$' -and $vb[$Matches[2]] -ceq $Matches[1]) { $veyraOwned.Add($Matches[2]) | Out-Null } }
        & git -C $Work merge-base --is-ancestor $p.engine.commit $nc; if ($LASTEXITCODE -eq 0) { Say 'merged-veyra' $p.engine.commit }
    }
}
Say 'changed-all' "$($changed.Count) files"
$stale = [ordered]@{}; $other = 0; $own = 0; $merged = 0
foreach ($c in $changed) {
    $st, $f = if ($c -match '^([ACDMRTU])\d*\s+(\S+)$') { $Matches[1], $Matches[2] } else { 'M', $c }
    $in = @($rows | Where-Object { Hit $f $_.pats })
    foreach ($r in $in) { if (-not $stale.Contains($r.id)) { $stale[$r.id] = [Collections.Generic.List[string]]::new() }; $stale[$r.id].Add($f) }
    if ($in.Count) { $own++ }
    if ($hub -ccontains $f) { Say 'hub' $f }
    elseif ($in.Count -or (Hit $f $excl)) { }
    elseif ($Source -eq 'veyra' -and $patched -ccontains $f) { Say 'patched' $f }   # before rule 1: a patched file stays patched= in a Veyra diff
    elseif (Hit $f $any) { }
    elseif ($veyraOwned.Contains($f)) { $merged++ }
    elseif ($st -eq 'A' -and (Hit $f $watch)) { Say 'unclassified' $f }
    else { $other++ }
}
foreach ($k in $stale.Keys) { Say 'stale' "$k $($stale[$k] -join ' ')" }
Say 'stale-rows' "$($stale.Count)"; if ($merged) { Say 'veyra-merged' "$merged added files equal to Veyra $($p.engine.tag)" }; Say 'other' "$other files outside the table"
if ($Source -eq 'veyra') {
    if (-not $changed.Count) { Say 'decision' 'none'; Say 'why' 'no file changed'; Done }
    Say 'decision' 'port'; Say 'why' "Veyra $NewTag differs from ${pinned}: the engine patch must be carried over; stale rows get a decision round"; Done
}
if ($own) { Say 'decision' 'port'; Say 'why' "$own of the table's PushFPS files changed: the engine patch must be regenerated"; Done }
Say 'decision' 'move-tag'; Say 'why' "0 table files changed: move pushfpsLayer to $NewTag"
if ($Write) {
    if ($ChangedFiles -or $OldRef -ne "refs/tags/$pinned") { Fail '-Write needs the real tags (no -ChangedFiles / -OldRef)' }
    $j = Get-Content -LiteralPath $Pin -Raw
    $m = [regex]::Match($j, '"pushfpsLayer"\s*:\s*\{[^}]*\}'); if (-not $m.Success) { Fail "no pushfpsLayer block in $Pin" }
    $b = $m.Value -replace '("tag"\s*:\s*")[^"]*"', "`${1}$NewTag`"" -replace '("commit"\s*:\s*")[^"]*"', "`${1}$nc`""
    [IO.File]::WriteAllText((Resolve-Path -LiteralPath $Pin).Path, $j.Substring(0, $m.Index) + $b + $j.Substring($m.Index + $m.Length))
    Say 'written' $Pin
}
Done
