<#
  engine-watch.ps1: what engine-watch.yml does about a new release of one of the engine's two sources
  (scripts/engine-pin.json). Prints key=value lines (also to GITHUB_OUTPUT when it is set):
    decision=none       the tag is the pinned one, or not newer
    decision=move-tag   PushFPS: none of the layer's files (pushfpsLayer.closure, A and M lines) changed between the
                        pinned commit and the new one; -Write moves pushfpsLayer.tag/commit (no engine build needed)
    decision=port       Veyra: a newer tag (the engine patch goes onto it with git apply --3way); PushFPS: closure files
                        changed (listed as changed=<path>); both need a port, which the workflow reports as an issue
    engine-watch.ps1 -Source veyra|pushfps -NewTag <tag> [-Repo <git URL or local repository>] [-Pin <file>]
                     [-Closure <file>] [-OldRef <ref>] [-NewRef <ref>] [-ChangedFiles <file>] [-Work <folder>] [-Write]
  -Repo      default https://github.com/<repository>.git of that source
  -OldRef/-NewRef  refs to fetch instead of refs/tags/<pinned tag> / refs/tags/<NewTag> (dry runs on local refs)
  -ChangedFiles    a list of changed paths (one per line, or "<status> <+> <-> <path>") instead of a git diff: a list
                   check, not a dry run
  A missing or empty closure list is an error, never "0 files". Exit code 0 = decided, 1 = failed.
#>
param(
    [Parameter(Mandatory)][ValidateSet('veyra', 'pushfps')][string]$Source,
    [Parameter(Mandatory)][string]$NewTag,
    [string]$Repo = '', [string]$Pin = '', [string]$Closure = '',
    [string]$OldRef = '', [string]$NewRef = '', [string]$ChangedFiles = '', [string]$Work = '',
    [switch]$Write
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (-not $Pin) { $Pin = Join-Path $root 'scripts/engine-pin.json' }
$p = Get-Content -LiteralPath $Pin -Raw | ConvertFrom-Json
function Fail([string]$m) { Write-Host "engine-watch: $m"; exit 1 }
$lines = [Collections.Generic.List[string]]::new()
function Say([string]$k, [string]$v) { $lines.Add("$k=$v"); Write-Host "engine-watch: $k=$v" }
function Done {
    if ($env:GITHUB_OUTPUT) { $lines | Out-File -Append -Encoding utf8 $env:GITHUB_OUTPUT }
    exit 0
}
function Newer([string]$a, [string]$b) {   # is tag $b newer than tag $a (numeric parts, a leading v ignored)
    $na = @($a.TrimStart('v') -split '[^0-9]+' | Where-Object { $_ } | ForEach-Object { [int64]$_ })
    $nb = @($b.TrimStart('v') -split '[^0-9]+' | Where-Object { $_ } | ForEach-Object { [int64]$_ })
    for ($i = 0; $i -lt [Math]::Max($na.Count, $nb.Count); $i++) {
        $x = if ($i -lt $na.Count) { $na[$i] } else { 0 }; $y = if ($i -lt $nb.Count) { $nb[$i] } else { 0 }
        if ($y -ne $x) { return $y -gt $x }
    }
    return $false
}

$sec = if ($Source -eq 'veyra') { $p.engine } else { $p.pushfpsLayer }
$pinned = $sec.tag
Say 'source' $Source; Say 'pinned' $pinned; Say 'tag' $NewTag
if (-not $OldRef -and -not $NewRef -and -not $ChangedFiles) {
    if ($NewTag -eq $pinned) { Say 'decision' 'none'; Say 'why' "$NewTag is the pinned tag"; Done }
    if (-not (Newer $pinned $NewTag)) { Say 'decision' 'none'; Say 'why' "$NewTag is not newer than $pinned"; Done }
}

if ($Source -eq 'veyra') {
    # the port itself (git apply --3way of the engine patch on the new tag, the patch regenerated, a new tree) runs
    # in the workflow's port job; here only the decision
    Say 'decision' 'port'; Say 'why' "Veyra $NewTag is newer than ${pinned}: the engine patch (patches/engine) must be carried over"
    Done
}

# PushFPS: which of the layer's files changed between the pinned commit and the new tag
$cl = if ($Closure) { $Closure } elseif ($p.pushfpsLayer.closure) { Join-Path $root $p.pushfpsLayer.closure } else { '' }
if (-not $cl -or -not (Test-Path -LiteralPath $cl)) { Fail "closure list $cl not found: cannot decide" }
$take = @(Get-Content -LiteralPath $cl | Where-Object { $_ -match '^\s*[AM]\s+\S' } | ForEach-Object { ($_.Trim() -replace '^[AM]\s+', '' -replace '\s+\(.*\)$', '').Trim() })
if (-not $take.Count) { Fail "closure list $cl has no A or M lines: cannot decide" }
Say 'closure' "$($take.Count) paths"

if ($ChangedFiles) {
    $changed = @(Get-Content -LiteralPath $ChangedFiles | Where-Object { $_.Trim() } | ForEach-Object { ($_.Trim() -split '\s+')[-1] })
    Say 'mode' "list check ($ChangedFiles), not a git diff"
} else {
    if (-not $Repo) { $Repo = "https://github.com/$($p.pushfpsLayer.repository).git" }
    if (-not $OldRef) { $OldRef = "refs/tags/$pinned" }
    if (-not $NewRef) { $NewRef = "refs/tags/$NewTag" }
    if (-not $Work) { $Work = Join-Path ([IO.Path]::GetTempPath()) "engine-watch-$PID" }
    if ((Test-Path -LiteralPath $Work) -and (Get-ChildItem -LiteralPath $Work -Force | Select-Object -First 1)) { Fail "$Work exists and is not empty" }
    & git init -q --bare $Work; if ($LASTEXITCODE -ne 0) { Fail "git init $Work failed" }
    # trees only: the file list needs no file contents
    & git -C $Work fetch -q --filter=blob:none --no-tags $Repo "+$($OldRef):refs/old" "+$($NewRef):refs/new"
    if ($LASTEXITCODE -ne 0) { Fail "fetching $OldRef and $NewRef from $Repo failed" }
    $oc = (& git -C $Work rev-parse 'refs/old^{commit}').Trim(); $nc = (& git -C $Work rev-parse 'refs/new^{commit}').Trim()
    if (-not $ChangedFiles -and $OldRef -eq "refs/tags/$pinned" -and $oc -ne $sec.commit) { Fail "$pinned is $oc, pinned $($sec.commit) (tag moved?)" }
    Say 'old' $oc; Say 'new' $nc
    $changed = @(& git -C $Work diff --name-only --no-renames $oc $nc)
    if ($LASTEXITCODE -ne 0) { Fail 'git diff failed' }
}
Say 'changed-all' "$($changed.Count) files"
$set = [Collections.Generic.HashSet[string]]::new([string[]]$take, [StringComparer]::Ordinal)
$hit = @($changed | Where-Object { $set.Contains($_) } | Sort-Object -Unique)
Say 'closure-changed' "$($hit.Count)"
foreach ($h in $hit) { Say 'changed' $h }
if ($hit.Count) { Say 'decision' 'port'; Say 'why' "$($hit.Count) of the layer's files changed: the engine patch must be regenerated"; Done }

Say 'decision' 'move-tag'; Say 'why' "0 closure files changed: move pushfpsLayer to $NewTag"
if ($Write) {
    if ($ChangedFiles -or $OldRef -ne "refs/tags/$pinned") { Fail '-Write needs the real tags (no -ChangedFiles / -OldRef)' }
    $t = Get-Content -LiteralPath $Pin -Raw
    $m = [regex]::Match($t, '"pushfpsLayer"\s*:\s*\{[^}]*\}')
    if (-not $m.Success) { Fail "no pushfpsLayer block in $Pin" }
    $b = $m.Value -replace '("tag"\s*:\s*")[^"]*"', "`${1}$NewTag`"" -replace '("commit"\s*:\s*")[^"]*"', "`${1}$nc`""
    $t = $t.Substring(0, $m.Index) + $b + $t.Substring($m.Index + $m.Length)
    $t = $t -replace '("pushfpsVersion"\s*:\s*")[^"]*"', "`${1}$($NewTag.TrimStart('v'))`""
    [IO.File]::WriteAllText((Resolve-Path -LiteralPath $Pin).Path, $t)
    Say 'written' $Pin
}
Done
