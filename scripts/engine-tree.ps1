<#
  engine-tree.ps1: makes the engine source tree that pushcore is built in, from scripts/engine-pin.json:
    1. Veyra at engine.tag into a new folder (fetched from -Source; the commit must equal engine.commit),
    2. git apply engine.patch (one combined patch: the PushFPS engine layer and PushMPC's changes; pins without it:
       pushfpsLayer.patch, then pushmpc.patch): no --3way, no rejects, in that order,
    3. the tree check: `git write-tree` of the result must equal engine.tree.
  The copies (engine.sources "copies": upstream blocks PushMPC repeats because upstream has no unit to call) are checked
  after step 1 and on a folder made before: Veyra's file at engine.commit must hold each block (its hash), else it fails.
  A folder made before (one engine tree per branch tip) is brought to the pin in place: kept when it holds the pinned tree,
  else reset and made again from step 1, when it is the script's own: a git tree whose work tree equals its index, with
  nothing untracked, and whose index is a tree scripts/engine-pin.json has named (git history); anything else is refused.
  A patch file that is not there yet is skipped with a note, and the tree is then printed but not checked; -Strict
  (CI) fails on a missing patch or an unset engine.tree instead.
    engine-tree.ps1 -Out <new folder> [-Source <git URL or local repository>] [-Pin <file>] [-Patch <files>]
                    [-ExpectTree <sha>] [-Strict]
  -Source  default https://github.com/<engine.repository>.git; a local repository that has the tag works the same
  -Patch   replaces the pin's patch list (tests); -ExpectTree replaces engine.tree and is checked even when a patch
           is missing (tests); -Table replaces engine.sources (tests)
  Exit code 0 = tree made (and checked when it could be), 1 = failed.
#>
param(
    [Parameter(Mandatory)][string]$Out,
    [string]$Source = '',
    [string]$Pin = '',
    [string[]]$Patch = @(),
    [string]$ExpectTree = '',
    [string]$Table = '',
    [switch]$Strict
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (-not $Pin) { $Pin = Join-Path $repo 'scripts/engine-pin.json' }
$p = Get-Content -LiteralPath $Pin -Raw | ConvertFrom-Json
function Fail([string]$m) { Write-Host "engine-tree: $m"; exit 1 }
function Invoke-Git { & git.exe -C $Out @args; if ($LASTEXITCODE -ne 0) { Fail "git $($args -join ' ') failed ($LASTEXITCODE)" } }
function Test-Copies {   # each copy row: a block of Veyra's file at the pinned commit, from its first line, with its hash
    if (-not $Table) { $Table = Join-Path $repo $p.engine.sources }
    $rows = @((Get-Content -LiteralPath $Table -Raw | ConvertFrom-Json).copies | Where-Object { $_ })
    foreach ($c in $rows) {
        $l = @(Invoke-Git show "$($commit):$($c.upstream)" | ForEach-Object { $_.Trim() })
        $hit = @(for ($i = 0; $i -lt $l.Count; $i++) { if ($l[$i] -ceq $c.from) { $b = [Text.Encoding]::UTF8.GetBytes($l[$i..($i + $c.lines - 1)] -join "`n")
            if (-join ([Security.Cryptography.SHA256]::Create().ComputeHash($b) | ForEach-Object { $_.ToString('x2') }) -eq $c.sha256) { $i } } })
        if (-not $hit.Count) { Fail "copy drift: $($c.ours) repeats $($c.upstream) from '$($c.from)' ($($c.lines) lines), which $tag no longer holds: carry the change into the copy, then the row" }
    }
    Write-Host "engine-tree: $($rows.Count) copies equal to $tag"
}

$tag = $p.engine.tag; $commit = $p.engine.commit
if (-not $tag -or -not $commit) { Fail "$Pin has no engine.tag / engine.commit" }
if (-not $Source) { $Source = "https://github.com/$($p.engine.repository).git" }
$old = (Test-Path -LiteralPath $Out) -and (Get-ChildItem -LiteralPath $Out -Force | Select-Object -First 1)
if ($old) {
    $have = if (Test-Path -LiteralPath (Join-Path $Out '.git')) { "$(& git -C $Out write-tree)".Trim() } else { '' }
    $odd = if (-not $have) { 'is not a git tree' } elseif (& git -C $Out diff --name-only) { 'has changes outside its index' } `
           elseif (& git -C $Out ls-files -o --exclude-standard) { 'has untracked files' } `
           elseif ($have -ne $p.engine.tree -and -not (& git -C $repo log --all --format=%h -S $have -- scripts/engine-pin.json)) { "holds tree $have, which no engine pin named" }
    if ($odd) { Fail "$Out ${odd}: refused, not as this script made it (move it away to make a new one)" }
    if ($have -eq $p.engine.tree -and -not $Patch.Count -and -not $ExpectTree) { Test-Copies; Write-Host "engine-tree: $Out = pinned tree $have (made before)"; exit 0 }
    Write-Host "engine-tree: $Out holds tree $have (made before): brought to the pin"
    Invoke-Git reset -q --hard
} else {
    New-Item -ItemType Directory -Force $Out | Out-Null
    & git init -q $Out; if ($LASTEXITCODE -ne 0) { Fail "git init $Out failed" }
    Invoke-Git config core.autocrlf false
    Invoke-Git config core.eol lf
}

# 1. the tag, byte for byte (no line-ending conversion: the patches and their blob ids depend on it)
Invoke-Git fetch -q --depth 1 --no-tags $Source "+refs/tags/$($tag):refs/tags/$tag"
$head = (& git -C $Out rev-parse "refs/tags/$tag^{commit}").Trim()
if ($head -ne $commit) { Fail "$tag is $head, pinned $commit (tag moved?)" }
Invoke-Git -c advice.detachedHead=false checkout -q --detach $commit
Write-Host "engine-tree: $($p.engine.repository) $tag = $commit"
Test-Copies

# 2. the patches, in order
# engine.patch (one combined patch) when the pin has it, else the older pair pushfpsLayer.patch + pushmpc.patch
if (-not $Patch.Count) { $Patch = if ($p.engine.patch) { @($p.engine.patch) } else { @($p.pushfpsLayer.patch, $p.pushmpc.patch) } }
$applied = 0; $missing = @()
foreach ($f in $Patch) {
    if (-not $f) { $missing += '(unset)'; continue }
    $path = if ([IO.Path]::IsPathRooted($f)) { $f } else { Join-Path $repo $f }
    if (-not (Test-Path -LiteralPath $path)) { $missing += $f; Write-Host "engine-tree: $f is not there yet: skipped"; continue }
    & git -C $Out apply --index --whitespace=nowarn $path
    if ($LASTEXITCODE -ne 0) { Fail "$f does not apply" }
    $applied++
    Write-Host "engine-tree: applied $f"
}

# 3. the tree check
$tree = (& git -C $Out write-tree).Trim()
if ($LASTEXITCODE -ne 0) { Fail 'git write-tree failed' }
$want = if ($ExpectTree) { $ExpectTree } else { $p.engine.tree }
if ($missing.Count -and $Strict) { Fail "missing patch: $($missing -join ', ')" }
if ($missing.Count -and -not $ExpectTree) {
    Write-Host "engine-tree: tree $tree (partial: $applied patch(es) applied, not checked)"
    exit 0
}
if (-not $want) {
    if ($Strict) { Fail "engine.tree is not set in $Pin (tree $tree)" }
    Write-Host "engine-tree: tree $tree (engine.tree not set: not checked)"
    exit 0
}
if ($tree -ne $want) { Fail "tree $tree, pinned $want" }
Write-Host "engine-tree: tree $tree = pinned"
exit 0
