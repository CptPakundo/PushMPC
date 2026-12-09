<#
  engine-tree.ps1: makes the engine source tree that pushcore is built in, from scripts/engine-pin.json:
    1. Veyra at engine.tag into a new folder (fetched from -Source; the commit must equal engine.commit),
    2. git apply engine.patch (one combined patch: the PushFPS engine layer and PushMPC's changes; pins without it:
       pushfpsLayer.patch, then pushmpc.patch): no --3way, no rejects, in that order,
    3. the tree check: `git write-tree` of the result must equal engine.tree.
  A patch file that is not there yet is skipped with a note, and the tree is then printed but not checked; -Strict
  (CI) fails on a missing patch or an unset engine.tree instead.
    engine-tree.ps1 -Out <new folder> [-Source <git URL or local repository>] [-Pin <file>] [-Patch <files>]
                    [-ExpectTree <sha>] [-Strict]
  -Source  default https://github.com/<engine.repository>.git; a local repository that has the tag works the same
  -Patch   replaces the pin's patch list (tests); -ExpectTree replaces engine.tree and is checked even when a patch
           is missing (tests)
  Exit code 0 = tree made (and checked when it could be), 1 = failed.
#>
param(
    [Parameter(Mandatory)][string]$Out,
    [string]$Source = '',
    [string]$Pin = '',
    [string[]]$Patch = @(),
    [string]$ExpectTree = '',
    [switch]$Strict
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (-not $Pin) { $Pin = Join-Path $repo 'scripts/engine-pin.json' }
$p = Get-Content -LiteralPath $Pin -Raw | ConvertFrom-Json
function Fail([string]$m) { Write-Host "engine-tree: $m"; exit 1 }
function Invoke-Git { & git.exe -C $Out @args; if ($LASTEXITCODE -ne 0) { Fail "git $($args -join ' ') failed ($LASTEXITCODE)" } }

$tag = $p.engine.tag; $commit = $p.engine.commit
if (-not $tag -or -not $commit) { Fail "$Pin has no engine.tag / engine.commit" }
if (-not $Source) { $Source = "https://github.com/$($p.engine.repository).git" }
if ((Test-Path -LiteralPath $Out) -and (Get-ChildItem -LiteralPath $Out -Force | Select-Object -First 1)) {
    # made before (one engine tree per branch tip): kept while its index still holds the pinned tree
    $have = if (Test-Path -LiteralPath (Join-Path $Out '.git')) { "$(& git -C $Out write-tree)".Trim() } else { '' }
    if ($have -and $have -eq $p.engine.tree -and -not $Patch.Count -and -not $ExpectTree) { Write-Host "engine-tree: $Out = pinned tree $have (made before)"; exit 0 }
    Fail "$Out exists and is not empty$(if ($have) { " (tree $have, pinned $($p.engine.tree))" })"
}
New-Item -ItemType Directory -Force $Out | Out-Null

# 1. the tag, byte for byte (no line-ending conversion: the patches and their blob ids depend on it)
& git init -q $Out; if ($LASTEXITCODE -ne 0) { Fail "git init $Out failed" }
Invoke-Git config core.autocrlf false
Invoke-Git config core.eol lf
Invoke-Git fetch -q --depth 1 --no-tags $Source "+refs/tags/$($tag):refs/tags/$tag"
$head = (& git -C $Out rev-parse "refs/tags/$tag^{commit}").Trim()
if ($head -ne $commit) { Fail "$tag is $head, pinned $commit (tag moved?)" }
Invoke-Git -c advice.detachedHead=false checkout -q --detach $commit
Write-Host "engine-tree: $($p.engine.repository) $tag = $commit"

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
