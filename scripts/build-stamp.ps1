<#
  build-stamp.ps1: the ONE build stamp (writer and check) for every PushMPC build tree.
    -Id    -Build <dir> -Tree <repo> [-Engine <engine tree>] -Carrier <file under dir>...   writes
           <dir>\build-stamp.pending.json, prints the id; the build entry passes the id into the carriers' version resource
           (BuildStamp) and moves the file to <dir>\build-stamp.json only after a green build. Options line =
           $env:PUSHMPC_CFG; SDK pins = the *_COMMIT lines of <dir>\sdk.env (core builds).
    -Check -Build <dir or stamp file> [-Tree <repo>]        exit 0 + prints the id when the stamp matches the tree's current
           state (branch, content of the worktree, and of the engine tree + the SDK pins it names when the build has one)
           and every carrier carries the same id; 1 = mismatch (printed), 2 = no stamp.
  Identity of a tree = git write-tree of its whole working state (tracked + untracked, .gitignore honoured) through a
  temporary index, so the real index is never touched; dirty = that tree differs from HEAD's.
#>
param([switch]$Id, [switch]$Check, [Parameter(Mandatory)][string]$Build, [string]$Tree = '', [string]$Engine = '', [string[]]$Carrier = @())
$ErrorActionPreference = 'Stop'

function Get-TreeState([string]$Repo) {
    $idx = git -C $Repo rev-parse --path-format=absolute --git-path index
    $tmp = [IO.Path]::GetTempFileName()
    try {
        if (Test-Path -LiteralPath $idx) { Copy-Item -LiteralPath $idx $tmp -Force } else { Remove-Item $tmp }
        $env:GIT_INDEX_FILE = $tmp
        git -C $Repo add -A 2>$null | Out-Null
        $t = (git -C $Repo write-tree).Trim()
    } finally { Remove-Item Env:GIT_INDEX_FILE -ErrorAction SilentlyContinue; Remove-Item $tmp -ErrorAction SilentlyContinue }
    $c = (git -C $Repo rev-parse HEAD).Trim()
    [ordered]@{ path = (Resolve-Path -LiteralPath $Repo).Path; branch = "$(git -C $Repo branch --show-current)".Trim()
                commit = $c; tree = $t; dirty = ($t -ne (git -C $Repo rev-parse "HEAD^{tree}").Trim()) }
}
function Get-StampId($s) {
    $key = ($s.source.branch, $s.source.tree, $s.engine.tree, (($s.sdk.PSObject.Properties | ForEach-Object { "$($_.Name)=$($_.Value)" }) -join ';'), $s.options) -join '|'
    $h = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($key))).Replace('-', '').Substring(0, 8).ToLower()
    $s.source.commit.Substring(0, 7) + $(if ($s.source.dirty) { '+d' } else { '' }) + '-' + $h
}

if ($Id) {
    $sdk = [ordered]@{}
    foreach ($l in @(if ($Engine) { Get-Content -LiteralPath (Join-Path $Build 'sdk.env') })) { if ($l -match '^\W*(\w+_COMMIT)=(.+)$') { $sdk[$Matches[1]] = $Matches[2] } }
    $s = [pscustomobject][ordered]@{ id = ''; built = (Get-Date).ToString('yyyy-MM-ddTHH:mm:sszzz'); source = [pscustomobject](Get-TreeState $Tree)
                                     engine = $(if ($Engine) { [pscustomobject](Get-TreeState $Engine) }); sdk = [pscustomobject]$sdk
                                     options = "$env:PUSHMPC_CFG".Trim(); carriers = $Carrier }
    $s.id = Get-StampId $s
    $s | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $Build 'build-stamp.pending.json') -Encoding utf8
    $s.id; exit 0
}

$f = if (Test-Path -LiteralPath $Build -PathType Leaf) { $Build } else { Join-Path $Build 'build-stamp.json' }
if (-not (Test-Path -LiteralPath $f)) { "build-stamp: no stamp in $Build"; exit 2 }
$s = Get-Content -LiteralPath $f -Raw | ConvertFrom-Json
if (-not $Tree) { $Tree = $s.source.path }
$bad = @()
if ((Get-StampId $s) -ne $s.id) { $bad += 'stamp file altered' }
$now = Get-TreeState $Tree
foreach ($k in 'branch', 'commit', 'tree') { if ($now[$k] -ne $s.source.$k) { $bad += "source $k $($s.source.$k) -> $($now[$k])" } }
if ($s.engine.path) {
    $eng = Get-TreeState $s.engine.path
    foreach ($k in 'commit', 'tree') { if ($eng[$k] -ne $s.engine.$k) { $bad += "engine $k $($s.engine.$k) -> $($eng[$k])" } }
    $pins = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Tree 'scripts\engine-sdks.ps1') -EngineRoot $s.engine.path -Pin (Join-Path $Tree 'scripts\engine-pin.json') | Where-Object { $_ -match '^\w+_COMMIT=' }
    $was = $s.sdk.PSObject.Properties | ForEach-Object { "$($_.Name)=$($_.Value)" }
    if ((@($pins) -join ';') -ne (@($was) -join ';')) { $bad += 'SDK pins changed' }
}
if (-not $s.carriers) { $bad += 'no carrier named' }
foreach ($c in @($s.carriers)) {
    $p = Join-Path (Split-Path -Parent $f) $c
    # the version resource's String "BuildStamp": header wLength, wValueLength (characters), wType, the key, padding to 4
    # bytes, the value; the value is read by its own length, so an empty one reads as '' (not as the bytes after it)
    $v = 'nothing (missing)'
    if (Test-Path -LiteralPath $p) {
        $b = [IO.File]::ReadAllBytes($p); $k = [Text.Encoding]::Unicode.GetString($b).IndexOf("BuildStamp`0", [StringComparison]::Ordinal) * 2
        $v = if ($k -lt 6) { 'no BuildStamp' } else {
            $n = [Math]::Min([int][BitConverter]::ToUInt16($b, $k - 4), [Math]::Floor(([BitConverter]::ToUInt16($b, $k - 6) - 28) / 2))
            [Text.Encoding]::Unicode.GetString($b, $k + 22, [Math]::Max(0, 2 * $n)).TrimEnd([char]0) }
    }
    if ($v -ne $s.id) { $bad += "$c carries '$v', not $($s.id)" }
}
if ($bad) { "build-stamp: $($s.id) does NOT match ${Tree}: " + ($bad -join '; '); exit 1 }
$s.id; exit 0
