<#
  build-stamp.ps1: the ONE build stamp (writer and check) for every PushMPC build tree (v2, 12-09 STAMP-2).
    -Id    -Build <dir> [-Targets <ninja targets>] [-Tree <repo>] -Carrier <file under dir>... [-Out <file>]
           prints the id, writes it to <dir>\build_stamp.h (only when it differs: the carriers' resources include it) and
           the stamp to <dir>\build-stamp.pending.json (-Out: the json there, nothing in the tree). The build entry runs it
           before ninja (predict) and after (seal), builds again only when the id moved, then renames the json.
    -Check -Build <dir or stamp file> [-Tree <repo>] [-Output <files under dir>]  exit 0 + prints the id when the inputs the
           tree's OWN build record names still digest to the sealed id, every carrier carries that id and every -Output
           is an output of the sealed targets; 1 = mismatch (printed; an old-format stamp: "rebuild once"), 2 = no stamp.
    -Read <file>    prints the file's own BuildStamp ('' when empty or absent).
  Inputs of a tree = (a) ninja -t inputs <targets> + (b) the compiler/RC-recorded headers of those objects (ninja -t deps)
  + (c) the RERUN_CMAKE inputs of build.ninja (CMake files, templates, CONFIGURE_DEPENDS files), each hashed by content,
  plus every non-INTERNAL/STATIC cache entry, the toolchain files and a live re-run of each CONFIGURE_DEPENDS glob.
  Paths are keyed {root, relative path}: <src> = the worktree the record names, <tip> = the build dir's parent (engine),
  <build> = the build dir (its files are derived, never hashed); so the id is a pure function of the inputs: the same inputs
  in two trees give the same id, a reverted edit returns the old one. -Tree reads <src> (files, glob folders) from another
  worktree.
#>
param([switch]$Id, [switch]$Check, [string]$Build = '', [string]$Read = '', [string]$Tree = '', [string[]]$Targets = @('all'),
      [string[]]$Carrier = @(), [string[]]$Output = @(), [string]$Out = '')
$ErrorActionPreference = 'Stop'; $Targets, $Output = @($Targets -split '[, ]+' -ne ''), @($Output -split ',' -ne '')   # -File passes 'a,b' as one string (a path may hold spaces)

function Get-Inputs([string]$Bld, [string[]]$Tgt, [string]$From) {
    $Bld = [IO.Path]::GetFullPath($Bld).TrimEnd('\')
    $full = { param($p) [IO.Path]::GetFullPath([IO.Path]::Combine($Bld, $p)) }
    $cache = [IO.File]::ReadAllLines("$Bld\CMakeCache.txt")
    $ninja = @($cache -match '^CMAKE_MAKE_PROGRAM:')[0] -replace '^[^=]*='   # the ninja that tree is built with (any Visual Studio edition)
    $srcDir = (@($cache -match '^PUSHMPC_SOURCE_DIR:') + @($cache -match '^CMAKE_HOME_DIRECTORY:'))[0] -replace '^[^=]*='
    $src = "$(git -C $srcDir rev-parse --show-toplevel)".Trim()
    # roots, longest first: the build dir (derived, excluded), its parent <tip> (engine sibling), <src> read from -Tree if given
    $fp = { param($p) [IO.Path]::GetFullPath($p).TrimEnd('\') -replace '\\', '/' }
    $sr = @{ t = '<src>'; p = (& $fp $src); r = (& $fp $(if ($From) { $From } else { $src })) }
    $roots = @(@{ t = '<build>'; p = (& $fp $Bld) }, @{ t = '<tip>'; p = (& $fp (Split-Path $Bld)) }, $sr) | Sort-Object { -$_.p.Length }
    $tok = { param($f) $k = $f -replace '\\', '/'; foreach ($r in $roots) { if ($k.StartsWith($r.p + '/', 'OrdinalIgnoreCase')) { return @($r.t, $k.Substring($r.p.Length + 1)) } }; @('', $k) }
    $norm = { param($s) foreach ($r in $roots) { $s = [regex]::Replace($s, ([regex]::Escape($r.p) -replace '/', '[\\/]'), $r.t, 'IgnoreCase') }; $s }
    # (a) every input of the sealed targets (intermediates included: they filter (b) and are the outputs -Output may name)
    $inA = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($l in & $ninja -C $Bld -t inputs @Tgt) { if ($l -and $l -ne '.') { [void]$inA.Add((& $full $l)) } }
    foreach ($t in $Tgt) { [void]$inA.Add((& $full $t)) }
    $files = [Collections.Generic.HashSet[string]]::new($inA, [StringComparer]::OrdinalIgnoreCase)
    # (b) compiler/RC-recorded headers of objects in (a) (the whole dep log is kept: -Check's freshness rule reads it)
    $deps = @{}; $o = $null; $was = @{}   # $was: a header's full path, looked up once; an object's list repeats most of the last one's
    foreach ($l in & $ninja -C $Bld -t deps) {
        if ($l -match '^(\S.*): #deps') { $o = [Collections.Generic.List[string]]::new(); $deps[(& $full $Matches[1])] = $o }
        elseif ($null -ne $o -and ($h = $l.Trim())) { if ($null -eq ($p = $was[$h])) { $p = $was[$h] = & $full $h }; $o.Add($p) }
    }
    foreach ($k in $deps.Keys) { if ($inA.Contains($k)) { foreach ($h in $deps[$k]) { [void]$files.Add($h) } } }
    # (c) the RERUN_CMAKE edge's implicit inputs (ninja escapes: '$ ' space, '$:' colon, '$'+newline continuation)
    $edge = @(([IO.File]::ReadAllText("$Bld\build.ninja") -replace '\$\r?\n\s*', '') -split "`n" -match '^build build\.ninja.*: RERUN_CMAKE')[0]
    foreach ($t in (($edge -split ' \| ', 2)[1] -replace '\$ ', "`0" -split ' ')) { $t = $t.Trim() -replace '\$:', ':' -replace "`0", ' '; if ($t) { [void]$files.Add((& $full $t)) } }
    # file lines keyed {root, rel}; build-dir paths are derived and dropped; contents hashed in ONE batch with the toolchain files
    $keyed = [Collections.Generic.SortedDictionary[string, string]]::new([StringComparer]::Ordinal)
    foreach ($f in $files) {
        $rt = & $tok $f; if ($rt[0] -eq '<build>' -or [IO.Directory]::Exists($f)) { continue }
        $read = if ($rt[0] -eq '<src>') { "$($sr.r)/$($rt[1])" } else { $f }
        $keyed["$($rt[0])/$($rt[1])".TrimStart('/').ToLowerInvariant()] = $read
    }
    $tools = @(Get-ChildItem "$Bld\CMakeFiles\*\CMake*Compiler.cmake" | Sort-Object Name)
    $paths = [Collections.Generic.List[string]]::new(); $lines = [Collections.Generic.List[string]]::new()
    foreach ($kv in $keyed.GetEnumerator()) { if ([IO.File]::Exists($kv.Value)) { $paths.Add($kv.Value) } }
    foreach ($t in $tools) { $paths.Add($t.FullName) }
    # a UTF-8 console (the cloud runners') would put a BOM before the first path git reads
    if ([Console]::InputEncoding.GetPreamble().Length) { [Console]::InputEncoding = [Text.UTF8Encoding]::new($false) }
    $blobs = @($paths | git -C $PSScriptRoot hash-object --no-filters --stdin-paths); $i = 0
    if ($blobs.Count -ne $paths.Count) { throw "build-stamp: git hash-object gave $($blobs.Count) hashes for $($paths.Count) files" }
    foreach ($kv in $keyed.GetEnumerator()) { if ([IO.File]::Exists($kv.Value)) { $lines.Add("$($kv.Key) $($blobs[$i])"); $i++ } else { $lines.Add("$($kv.Key) missing") } }
    foreach ($t in $tools) { $lines.Add("tool $($t.Name) $($blobs[$i])"); $i++ }
    # configure arguments: every user-visible cache entry (all -D args + detected tools) except the stamp, roots as tokens
    foreach ($l in $cache) { if ($l -match '^[^#/][^:]*:(?!INTERNAL|STATIC)\w+=' -and $l -notlike 'PUSHMPC_BUILD_STAMP:*') { $lines.Add('arg ' + (& $norm $l)) } }
    # CONFIGURE_DEPENDS globs re-run here (read-only), so a new file stales the stamp before anyone builds
    $vg = "$Bld\CMakeFiles\VerifyGlobs.cmake"
    if ([IO.File]::Exists($vg)) {
        foreach ($m in [regex]::Matches([IO.File]::ReadAllText($vg), 'file\(GLOB(_RECURSE)? NEW_GLOB (LIST_DIRECTORIES (true|false) )?"([^"]+)"\)')) {
            $pat = $m.Groups[4].Value; $rt = & $tok $pat; $dir = Split-Path $(if ($rt[0] -eq '<src>') { "$($sr.r)/$($rt[1])" } else { $pat })
            $now = [string[]]@(if ([IO.Directory]::Exists($dir)) { Get-ChildItem $dir -Filter (Split-Path $pat -Leaf) -Recurse:($m.Groups[1].Success) -File:($m.Groups[3].Value -eq 'false') | ForEach-Object { $_.FullName.Substring((& $fp $dir).Length + 1) -replace '\\', '/' } })   # a folder that is not there yet: an empty list
            [Array]::Sort($now, [StringComparer]::Ordinal)
            $lines.Add('glob ' + (& $norm "$pat $($now -join ';')"))
        }
    }
    $sha = -join ([Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes(($lines -join "`n"))) | ForEach-Object { $_.ToString('x2') })
    [pscustomobject]@{ id = 's-' + $sha.Substring(0, 10); digest = $sha; lines = $lines; outputs = $inA; src = $src; deps = $deps; ninja = $ninja }
}

# a carrier's stamp = the String "BuildStamp" of the file's OWN version resource (Windows version API; payloads such as
# Setup's embedded components or appended bytes are never read); '' when the value is empty or absent
function Get-CarrierStamp([string]$Path) {
    Add-Type -Namespace PmStamp -Name Ver -MemberDefinition @'
[DllImport("version.dll", CharSet = CharSet.Unicode)] public static extern int GetFileVersionInfoSizeW(string f, IntPtr h);
[DllImport("version.dll", CharSet = CharSet.Unicode)] public static extern bool GetFileVersionInfoW(string f, int h, int n, IntPtr b);
[DllImport("version.dll", CharSet = CharSet.Unicode)] public static extern bool VerQueryValueW(IntPtr b, string k, out IntPtr p, out int n);
'@ -ErrorAction SilentlyContinue
    $n = [PmStamp.Ver]::GetFileVersionInfoSizeW($Path, [IntPtr]::Zero); if ($n -le 0) { return '' }
    # the block lives in unmanaged memory: VerQueryValueW's pointers point into it, so the GC can never move it under them
    $M = [Runtime.InteropServices.Marshal]; $b = $M::AllocHGlobal($n); $p = [IntPtr]::Zero; $len = 0
    try {
        if (-not [PmStamp.Ver]::GetFileVersionInfoW($Path, 0, $n, $b)) { return '' }
        # the block named by the Translation table, else 040904b0 (a resource without VarFileInfo, as the contract check's)
        $t = 0x04b00409; if ([PmStamp.Ver]::VerQueryValueW($b, '\VarFileInfo\Translation', [ref]$p, [ref]$len) -and $len -ge 4) { $t = $M::ReadInt32($p) }
        if (-not [PmStamp.Ver]::VerQueryValueW($b, ('\StringFileInfo\{0:x4}{1:x4}\BuildStamp' -f ($t -band 0xffff), (($t -shr 16) -band 0xffff)), [ref]$p, [ref]$len) -or $len -le 0) { return '' }
        $M::PtrToStringUni($p, $len).TrimEnd([char]0)
    } finally { $M::FreeHGlobal($b) }
}
if ($Read) { Get-CarrierStamp $Read; exit 0 }

if ($Id) {
    $now = Get-Inputs $Build $Targets $Tree
    $src = if ($Tree) { $Tree } else { $now.src }
    $s = [ordered]@{ v = 2; id = $now.id; digest = $now.digest; targets = $Targets; carriers = @($Carrier -split ','); built = (Get-Date).ToString('yyyy-MM-ddTHH:mm:sszzz')
                     source = [ordered]@{ path = (Resolve-Path -LiteralPath $src).Path; branch = "$(git -C $src branch --show-current)".Trim()
                                          commit = "$(git -C $src rev-parse HEAD)".Trim(); dirty = [bool](git -C $src --no-optional-locks status --porcelain) }
                     inputs = $now.lines }
    $s | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $(if ($Out) { $Out } else { Join-Path $Build 'build-stamp.pending.json' }) -Encoding utf8
    $h = Join-Path $Build 'build_stamp.h'; $c = "#define PUSHMPC_BUILD_STAMP `"$($now.id)`"`n"
    if (-not $Out -and -not ((Test-Path -LiteralPath $h) -and [IO.File]::ReadAllText($h) -ceq $c)) { [IO.File]::WriteAllText($h, $c) }
    $now.id; exit 0
}

$f = if (Test-Path -LiteralPath $Build -PathType Leaf) { $Build } else { Join-Path $Build 'build-stamp.json' }
if (-not (Test-Path -LiteralPath $f)) { "build-stamp: no stamp in $Build"; exit 2 }
$s = Get-Content -LiteralPath $f -Raw | ConvertFrom-Json
if ($s.v -ne 2) { "build-stamp: old stamp format in ${f}: rebuild once"; exit 1 }
$dir = Split-Path -Parent $f
$now = Get-Inputs $dir @($s.targets) $Tree; $ninja = $now.ninja
$bad = @()
if ($now.digest -ne $s.digest -or $s.id -ne "s-$($s.digest.Substring(0, 10))") {
    $bad += "inputs changed ($($now.id)): " + ((Compare-Object @($s.inputs) @($now.lines) | Select-Object -First 5 | ForEach-Object { "$($_.SideIndicator) $($_.InputObject)" }) -join ', ')
}
# every .exe/.dll the tree's build record names and holds, sealed target or not, must be no older than its own inputs (ninja's
# rule: the explicit and implicit inputs of its edges down to the sources, and their recorded headers), so a test exe the sealed
# targets left behind never passes as built; an order-only input ('|| ' in ninja -t query, e.g. add_dependencies) is none
$mt = @{}; $age = { param($p) if (-not $mt.ContainsKey($p)) { $mt[$p] = if ([IO.File]::Exists($p)) { [IO.File]::GetLastWriteTimeUtc($p) } else { [datetime]::MinValue } }; $mt[$p] }
$top = @{}; $last = { param($f)   # the newest of a file and its recorded headers, found once: many programs share an object
    $x = $f; $m = & $age $f; foreach ($h in $now.deps[$f]) { $a = $mt[$h]; if ($null -eq $a) { $a = & $age $h }; if ($a -gt $m) { $m = $a; $x = $h } }; $top[$f] = $x }
$g = @{}; foreach ($l in & $ninja -C $dir -t targets all) { if ($l -match '^(.+): \S+$') { $g[$Matches[1]] = $null } }   # output -> its real inputs
for ($todo = @($g.Keys -match '\.(exe|dll)$'); $todo.Count; $todo = @($todo | ForEach-Object { $g[$_] } | Where-Object { $g.ContainsKey($_) -and $null -eq $g[$_] } | Sort-Object -Unique)) {
    foreach ($x in $todo) { $g[$x] = [Collections.Generic.List[string]]::new() }   # a node query names otherwise fails loudly below
    for ($i = 0; $i -lt $todo.Count; $i += 100) {
        foreach ($l in & $ninja -C $dir -t query @($todo[$i..($i + 99)])) {
            if ($l -match '^(\S.*):$') { $k = $Matches[1]; $in = $false }
            elseif ($l -match '^  (\S+)') { $in = $Matches[1] -eq 'input:' }
            elseif ($in -and $l -match '^    (\|\|? )?(.+)$' -and $Matches[1] -ne '|| ') { $g[$k].Add($Matches[2]) }
        }
    }
}
foreach ($n in @($g.Keys -match '\.(exe|dll)$')) {
    if (-not [IO.File]::Exists(($b = [IO.Path]::GetFullPath([IO.Path]::Combine($dir, $n))))) { continue }
    $t = & $age $b; $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase); $st = [Collections.Generic.Stack[string]]::new(); $st.Push($n); $new = $null
    while ($st.Count -and -not $new) {
        foreach ($x in @($g[$st.Pop()] | Where-Object { $_ -and $seen.Add($_) })) {
            $st.Push($x); $f = [IO.Path]::GetFullPath([IO.Path]::Combine($dir, $x))
            if (-not $top.ContainsKey($f)) { & $last $f }; if ((& $age $top[$f]) -gt $t) { $new = $top[$f]; break }
        }
    }
    if ($new) { $bad += "$n is older than its input ${new}: stale, rebuild it" }
}
foreach ($o in $Output) { if (-not $now.outputs.Contains([IO.Path]::GetFullPath([IO.Path]::Combine($dir, $o)))) { $bad += "$o is not an output of the sealed targets ($($s.targets -join ' ')): rebuild with that target" } }
if (-not $s.carriers) { $bad += 'no carrier named' }
foreach ($c in @($s.carriers)) {   # a name with * is every file it finds (the core's parts), at least one
    $p = @(Get-Item (Join-Path $dir $c) -ErrorAction SilentlyContinue | ForEach-Object FullName)
    if (-not $p) { $bad += "$c carries 'nothing (missing)', not $($s.id)" }
    foreach ($x in $p) { $v = Get-CarrierStamp $x; if ($v -ne $s.id) { $bad += "$x carries '$v', not $($s.id)" } }
}
if ($bad) { "build-stamp: $($s.id) does NOT match ${dir}: " + ($bad -join '; '); exit 1 }
$s.id; exit 0
