<#
  engine-watch.ps1: what a new tag of one of the engine's two sources (scripts/engine-pin.json) means, read against the
  source table (engine.sources). Prints key=value lines (also to GITHUB_OUTPUT when set): stale=<row> <files> (that
  source changed the row's files: its pick is looked at again), hub=<path> (marks no feature row stale), patched=<path>
  (a Veyra file the engine patch changes, in no row), unclassified=<path> (an added file in the watched folders that no
  row and no exclude names), decision=none|port|move-tag (Veyra: port on any change; PushFPS: port when a row's pushfps
  file changed, else move-tag, which -Write applies to pushfpsLayer.tag/commit).
  Per engine part (the table's "part"; hub, patched, unclassified and every other Veyra file in the watched folders count
  for core): part=<id>: <words>, whether our patch still applies to its files: one git merge-tree of the pinned engine tree
  (tag + patch) and the new tag over the old one. build=<JSON list>: the parts that changed without a conflict, so each can be
  built alone; core is never in it, a person carries it over. A file whose new content our tree already holds is no change.
    engine-watch.ps1 -Source veyra|pushfps -NewTag <tag> [-Repo <git URL or local repository>] [-Pin <file>] [-Table <file>]
                     [-OldRef <ref>] [-NewRef <ref>] [-ChangedFiles <git diff --name-status lines or paths>] [-Work <folder>]
                     [-Write] [-Json <file>] [-Carry <part>,...]
  -Json   the same answer for the next job: source, pinned, tag, decision, why, parts (id, touched, files, header: a class header
          changed, so the base's side is compiled with it as well, conflicts, applies), build, unclassified
  -Carry  puts the new files of these parts (of build) into this checkout's engine.patch and engine.tree: what core.yml's trial
          build of a part is made from
  Table files that are not there (pushfps/pushmpc: in the engine patch; veyra: in the pinned tree) fail, never "0 files".
  Exit code 0 = decided, 1 = failed.
#>
param(
    [Parameter(Mandatory)][ValidateSet('veyra', 'pushfps')][string]$Source,
    [Parameter(Mandatory)][string]$NewTag,
    [string]$Repo = '', [string]$Pin = '', [string]$Table = '',
    [string]$OldRef = '', [string]$NewRef = '', [string]$ChangedFiles = '', [string]$Work = '', [string]$Json = '', [string]$Carry = '',
    [switch]$Write
)
$ErrorActionPreference = 'Stop'; $root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (-not $Pin) { $Pin = Join-Path $root 'scripts/engine-pin.json' }
$p = Get-Content -LiteralPath $Pin -Raw | ConvertFrom-Json
function Fail([string]$m) { Write-Host "engine-watch: $m"; exit 1 }
$lines = [Collections.Generic.List[string]]::new()
$answer = [ordered]@{ source = $Source; pinned = ''; tag = $NewTag; decision = ''; why = ''; parts = @(); build = @(); unclassified = @() }
function Say([string]$k, [string]$v) { $lines.Add("$k=$v"); Write-Host "engine-watch: $k=$v" }
function Done([string]$decision, [string]$why) {
    $answer.decision = $decision; $answer.why = $why
    Say 'build' (ConvertTo-Json -Compress -InputObject @($answer.build)); Say 'decision' $decision; Say 'why' $why
    if ($Json) { [IO.File]::WriteAllText($Json, (ConvertTo-Json -Depth 5 $answer)) }
    if ($env:GITHUB_OUTPUT) { $lines | Out-File -Append -Encoding utf8 $env:GITHUB_OUTPUT }
}
function Invoke-Git { $o = & git -C $Work @args; if ($LASTEXITCODE -ne 0) { Fail "git $($args -join ' ') failed ($LASTEXITCODE)" }; $o }
function Test-Object([string]$o) { $ErrorActionPreference = 'Continue'; & git -C $Work cat-file -e $o 2>$null; $LASTEXITCODE -eq 0 }   # Windows PowerShell 5.1 takes git's "no such object" for an error of the script
function Newer([string]$a, [string]$b) {   # is tag $b newer than tag $a (numeric parts)
    $n = foreach ($x in $a, $b) { , @($x -split '[^0-9]+' | Where-Object { $_ } | ForEach-Object { [int64]$_ }) }
    for ($i = 0; $i -lt [Math]::Max($n[0].Count, $n[1].Count); $i++) { if ([int64]$n[1][$i] -ne [int64]$n[0][$i]) { return [int64]$n[1][$i] -gt [int64]$n[0][$i] } }
    return $false
}
function Hit([string]$f, $pats) { foreach ($q in $pats) { if ($f -clike $q) { return $true } }; return $false }
function Get-Blobs([string]$tree) { $b = [Collections.Generic.Dictionary[string, string]]::new([StringComparer]::Ordinal); Invoke-Git ls-tree -r $tree | ForEach-Object { if ($_ -match '^(\S+) blob (\S+)\t(.+)$') { $b[$Matches[3]] = "$($Matches[1]),$($Matches[2])" } }; $b }   # path -> mode,blob
function Set-Pinned([string]$old, [string]$new) {   # one value of the pin file, the rest of its text as it is
    $j = [IO.File]::ReadAllText((Resolve-Path -LiteralPath $Pin).Path)
    if (-not $j.Contains($old)) { Fail "$Pin does not hold $old" }
    [IO.File]::WriteAllText((Resolve-Path -LiteralPath $Pin).Path, $j.Replace($old, $new))
}
$sec = if ($Source -eq 'veyra') { $p.engine } else { $p.pushfpsLayer }; $pinned = $sec.tag; $answer.pinned = $pinned
Say 'source' $Source; Say 'pinned' $pinned; Say 'tag' $NewTag
if (-not $OldRef -and -not $NewRef -and -not $ChangedFiles) {
    if ($NewTag -eq $pinned) { Done 'none' "$NewTag is the pinned tag"; exit 0 }
    if (-not (Newer $pinned $NewTag)) { Done 'none' "$NewTag is not newer than $pinned"; exit 0 }
}
# the table, checked against the engine patch it describes
if (-not $Table) { $Table = Join-Path $root $p.engine.sources }
if (-not (Test-Path -LiteralPath $Table)) { Fail "source table $Table not found: cannot decide" }
$t = Get-Content -LiteralPath $Table -Raw | ConvertFrom-Json
$patch = [IO.Path]::Combine($root, $p.engine.patch)
$patched = @(Select-String -LiteralPath $patch -Pattern '^diff --git a/(\S+) ' -CaseSensitive | ForEach-Object { $_.Matches[0].Groups[1].Value })
$rows = foreach ($r in $t.rows) { $c = $r.candidates.$Source; [pscustomobject]@{ id = $r.id; pats = @($c.files | Where-Object { $_ }); part = $(if ($c.part) { $c.part } else { 'core' }) } }
$bad = @(foreach ($r in $t.rows) { foreach ($s in 'pushfps', 'pushmpc') { $r.candidates.$s.files | Where-Object { $_ -and -not @($patched -clike $_).Count } | ForEach-Object { "$($r.id):$_" } } })
if ($bad.Count) { Fail "table files not in the engine patch: $($bad -join ', ')" }
if (-not ($rows | Where-Object { $_.pats.Count })) { Fail "the table names no $Source files: cannot decide" }
# rule 1: a file that any source's row names (files or notBuilt) is classified, not only $Source's rows
$any = @(foreach ($r in $t.rows) { foreach ($c in $r.candidates.PSObject.Properties) { @($c.Value.files) + @($c.Value.notBuilt | ForEach-Object { ($_ -split ': ', 2)[0] }) | Where-Object { $_ } } })
$hub = @($t.hub); $watch = @($t.watch | ForEach-Object { "$_*" }); $excl = @($t.exclude | ForEach-Object { ($_ -split ': ', 2)[0] })
Say 'rows' "$(@($rows | Where-Object { $_.pats.Count }).Count) with $Source files"

$held = 0; $conflicts = $null   # $null: not asked
if ($ChangedFiles) {
    $changed = @(Get-Content -LiteralPath $ChangedFiles | Where-Object { $_.Trim() } | ForEach-Object { $_.Trim() } | ForEach-Object { if ($_ -match '^([ACDMRTU])\d*\s+(\S+)$') { , @($Matches[1], $Matches[2]) } else { , @('M', $_) } })
    Say 'mode' "list check ($ChangedFiles), not a git diff"; Say 'changed-all' "$($changed.Count) files"
} else {
    if (-not $Repo) { $Repo = "https://github.com/$($sec.repository).git" }
    if (-not $OldRef) { $OldRef = "refs/tags/$pinned" }
    if (-not $NewRef) { $NewRef = "refs/tags/$NewTag" }
    if (-not $Work) { $Work = Join-Path ([IO.Path]::GetTempPath()) "engine-watch-$PID" }
    if ((Test-Path -LiteralPath $Work) -and (Get-ChildItem -LiteralPath $Work -Force | Select-Object -First 1)) { Fail "$Work exists and is not empty" }
    & git init -q --bare $Work; if ($LASTEXITCODE -ne 0) { Fail "git init $Work failed" }
    # trees first; the contents of the few files that are merged come when git asks for them
    & git -C $Work fetch -q --filter=blob:none --no-tags $Repo "+$($OldRef):refs/old" "+$($NewRef):refs/new"
    if ($LASTEXITCODE -ne 0) { Fail "fetching $OldRef and $NewRef from $Repo failed" }
    $oc = "$(Invoke-Git rev-parse 'refs/old^{commit}')".Trim(); $nc = "$(Invoke-Git rev-parse 'refs/new^{commit}')".Trim(); $veyra = $p.engine.commit
    if ($OldRef -eq "refs/tags/$pinned" -and $oc -ne $sec.commit) { Fail "$pinned is $oc, pinned $($sec.commit) (tag moved?)" }
    Say 'old' $oc; Say 'new' $nc
    $oldBlobs = Get-Blobs $oc
    if ($Source -eq 'veyra') {
        $bad = @(foreach ($r in $rows) { $r.pats | Where-Object { -not @($oldBlobs.Keys -clike $_).Count } | ForEach-Object { "$($r.id):$_" } })
        if ($bad.Count) { Fail "table files not in Veyra at ${oc}: $($bad -join ', ')" }
    }
    if (-not (Test-Object "$veyra^{tree}")) { Invoke-Git fetch -q --depth=1 --filter=blob:none --no-tags "https://github.com/$($p.engine.repository).git" $veyra }
    $veyraBlobs = Get-Blobs $veyra
    # the pinned engine tree, made here as scripts/engine-tree.ps1 makes it; a replay from another -OldRef has no tree of ours to ask
    $asked = $oc -eq $sec.commit; $mine = @{}
    if ($asked) {
        Invoke-Git diff --numstat 4b825dc642cb6eb9a060e54bf8d69288fbee4904 $veyra '--' @($patched | Where-Object { $veyraBlobs.ContainsKey($_) }) | Out-Null   # their contents in one fetch, not one each
        $env:GIT_INDEX_FILE = "$Work/ours.index"
        Invoke-Git read-tree $veyra; Invoke-Git apply --cached --whitespace=nowarn $patch
        $ours = "$(Invoke-Git write-tree)".Trim(); if ($p.engine.tree -and $ours -ne $p.engine.tree) { Fail "$patch makes tree $ours, pinned $($p.engine.tree)" }
        $mine = Get-Blobs $ours
    }
    if ($Source -eq 'pushfps') { & git -C $Work merge-base --is-ancestor $veyra $nc; if ($LASTEXITCODE -eq 0) { Say 'merged-veyra' $veyra } }
    $all = @(Invoke-Git diff --raw --no-abbrev --no-renames $oc $nc); Say 'changed-all' "$($all.Count) files"
    # rule 2: no change for us: what our tree holds already, and a file PushFPS adds as Veyra has it at the pin
    $changed = @(foreach ($l in $all) {
        if ($l -notmatch '^:\S+ (\S+) \S+ (\S+) (\S)\S*\t(.+)$') { Fail "git diff line not understood: $l" }
        $new = "$($Matches[1]),$($Matches[2])"; $st = $Matches[3]; $f = $Matches[4]
        if ($(if ($st -eq 'D') { $asked -and -not $mine.ContainsKey($f) } else { $mine[$f] -ceq $new -or ($st -eq 'A' -and $Source -eq 'pushfps' -and $veyraBlobs[$f] -ceq $new) })) { $held++ } else { , @($st, $f) }
    })
    if ($asked -and $changed.Count) {
        $m = @(& git -C $Work -c merge.renames=false merge-tree --write-tree --name-only --no-messages "--merge-base=$oc" $ours $nc); if ($LASTEXITCODE -gt 1) { Fail "git merge-tree failed ($LASTEXITCODE)" }
        $merged = $m[0]; $conflicts = @($m | Select-Object -Skip 1 | Where-Object { $mine.ContainsKey($_) })
    }
}
$stale = [ordered]@{}; $other = 0; $own = 0; $touched = [ordered]@{}
foreach ($id in @($rows | Where-Object { $_.pats.Count } | ForEach-Object part) + 'core' | Sort-Object -Unique) { $touched[$id] = [Collections.Generic.List[string]]::new() }
foreach ($c in $changed) {
    $st, $f = $c
    $in = @($rows | Where-Object { Hit $f $_.pats }); $to = @($in | ForEach-Object part | Sort-Object -Unique)
    foreach ($r in $in) { if (-not $stale.Contains($r.id)) { $stale[$r.id] = [Collections.Generic.List[string]]::new() }; $stale[$r.id].Add($f) }
    if ($in.Count) { $own++ }
    if ($hub -ccontains $f) { Say 'hub' $f; $to = 'core' }
    elseif ($in.Count -or (Hit $f $excl)) { }
    elseif ($Source -eq 'veyra' -and $patched -ccontains $f) { Say 'patched' $f; $to = 'core' }   # before rule 1: a patched file stays patched= in a Veyra diff
    elseif (Hit $f $any) { }
    elseif ($st -eq 'A' -and (Hit $f $watch)) { Say 'unclassified' $f; $answer.unclassified += $f; $to = 'core' }
    else { $other++; if ($Source -eq 'veyra' -and (Hit $f $watch)) { $to = 'core' } }
    foreach ($id in $to) { $touched[$id].Add($f) }
}
foreach ($k in $stale.Keys) { Say 'stale' "$k $($stale[$k] -join ' ')" }
Say 'stale-rows' "$($stale.Count)"; if ($held) { Say 'held' "$held changed files our engine tree holds already, or Veyra's own at $($p.engine.tag)" }; Say 'other' "$other files outside the table"
foreach ($id in $touched.Keys) {
    $files = @($touched[$id]); $header = [bool]@($files -clike 'include/*').Count
    $bad = if ($null -ne $conflicts) { @($files | Where-Object { $conflicts -ccontains $_ }) } else { @() }
    $ok = if ($files.Count -and $null -ne $conflicts) { -not $bad.Count } else { $null }   # $null: untouched, or not asked
    $answer.parts += [ordered]@{ id = $id; touched = [bool]$files.Count; files = $files; header = $header; conflicts = @($bad); applies = $ok }
    if ($ok -and $id -ne 'core') { $answer.build += $id }
    Say 'part' $(if (-not $files.Count) { "${id}: not touched" } else {
        "${id}: $($files.Count) files changed$(if ($header) { ', a class header too' }); " + $(if ($null -eq $ok) { 'whether our patch applies was not asked' }
            elseif (-not $ok) { "our patch conflicts in $($bad -join ', '): a person carries it over" } elseif ($id -eq 'core') { 'our patch applies; a person still carries the core over' } else { 'our patch applies: it can be built alone' }) })
}
if (-not $changed.Count -and $Source -eq 'veyra') { Done 'none' 'no file changed'; exit 0 }
if ($Source -eq 'veyra') { Done 'port' "Veyra $NewTag differs from $(($OldRef -split '/')[-1]): the engine patch must be carried over; stale rows get a decision round" }
elseif ($own) { Done 'port' "$own of the table's PushFPS files changed: the engine patch must be regenerated" }
else { Done 'move-tag' "0 table files changed: move pushfpsLayer to $NewTag" }
if ($Carry) {
    foreach ($id in $Carry -split ',') {
        if ($answer.build -cnotcontains $id) { Fail "-Carry ${id}: not among the parts that can be built alone ($($answer.build -join ', '))" }
        $new = Get-Blobs $merged
        foreach ($f in $touched[$id]) { if ($new.ContainsKey($f)) { Invoke-Git update-index --add --cacheinfo "$($new[$f]),$f" } else { Invoke-Git update-index --force-remove $f } }
    }
    $tree = "$(Invoke-Git write-tree)".Trim(); Invoke-Git -c core.abbrev=8 diff --binary "--output=$patch" $veyra $tree
    Set-Pinned $p.engine.tree $tree; Write-Host "engine-watch: $Carry at $NewTag carried into $($p.engine.patch), tree $tree"
}
if ($Write -and $answer.decision -eq 'move-tag') {
    if ($ChangedFiles -or $OldRef -ne "refs/tags/$pinned") { Fail '-Write needs the real tags (no -ChangedFiles / -OldRef)' }
    $m = [regex]::Match([IO.File]::ReadAllText((Resolve-Path -LiteralPath $Pin).Path), '"pushfpsLayer"\s*:\s*\{[^}]*\}'); if (-not $m.Success) { Fail "no pushfpsLayer block in $Pin" }
    Set-Pinned $m.Value ($m.Value -replace '("tag"\s*:\s*")[^"]*"', "`${1}$NewTag`"" -replace '("commit"\s*:\s*")[^"]*"', "`${1}$nc`""); Write-Host "engine-watch: written $Pin"
}
exit 0
