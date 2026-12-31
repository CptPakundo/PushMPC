<#
  capture_delay_test: the part of a player's own mpv.conf that capture mode writes on Windows (scripts/pushmpc-capture.ps1), by the table both languages read
  (tests/data/capture_delay.txt), on files in a scratch folder: byte for byte back, a link stays one, and what a capture that could not end left goes at the next start and by disable.
  And which PushFPS it opens on the player's window: the pinned one always (runtime-pins.json), so that a moved pin never falls back to the window picker.
    powershell -File tests/unit/capture_delay_test.ps1      exit 0 = every row passed
#>
$ErrorActionPreference = 'Stop'
$repo = Split-Path (Split-Path $PSScriptRoot); $script = Join-Path $repo 'scripts\pushmpc-capture.ps1'; $bytes = [Text.Encoding]::GetEncoding(28591)
$rows = 0; $good = 0
function Row([bool]$ok, [string]$what, $got) { $script:rows++; if ($ok) { $script:good++ } else { Write-Host "FAIL capture_delay_test: ${what}: $(("$got").Replace("`r", '\r').Replace("`n", '\n'))" } }
# the script's own functions, without its switch
$tree = [Management.Automation.Language.Parser]::ParseFile($script, [ref]$null, [ref]$null)
foreach ($f in $tree.FindAll({ $args[0] -is [Management.Automation.Language.FunctionDefinitionAst] -and $args[0].Name -match 'Delay|Conf|ClearText|WindowStart' }, $false)) { . ([scriptblock]::Create($f.Extent.Text)) }
foreach ($n in 'DelayMark', 'DelayEnd', 'DelayLine', 'ConfBytes') { $a = $tree.Find({ $args[0] -is [Management.Automation.Language.AssignmentStatementAst] -and "$($args[0].Left)" -eq "`$$n" }, $false); . ([scriptblock]::Create($a.Extent.Text)) }
function Info([string]$t) { }
$flow = (Get-Content -LiteralPath (Join-Path $repo 'scripts\runtime-pins.json') -Raw | ConvertFrom-Json).PushFlow; $PushFps = @{ Version = $flow.zip.tag -replace '^v', ''; WindowStart = $flow.windowStart }
foreach ($v in @($PushFps.Version, $true), @($PushFps.WindowStart, $true), @('4.5.2', $false), @('99.0.0', $false), @('', $false)) { Row ((Test-WindowStart $v[0]) -eq $v[1]) "PushFPS '$($v[0])' opens on the player's window: $($v[1])" (Test-WindowStart $v[0]) }
$dir = Join-Path $(if ($env:PM_TEST_SCRATCH) { $env:PM_TEST_SCRATCH } else { [IO.Path]::GetTempPath() }) "capture-delay-$PID"; $plex = Join-Path $dir 'Plex'; $conf = Join-Path $plex 'mpv.conf'
New-Item -ItemType Directory -Force $plex | Out-Null
try {
    foreach ($line in [IO.File]::ReadAllLines((Join-Path $repo 'tests\data\capture_delay.txt'))) {
        if (-not $line -or $line[0] -eq '#') { continue }
        $c = @($line.Split('|') | ForEach-Object { $_.Trim(' ') }); if ($c.Count -ne 4) { Row $false $line 'not 4 cells'; continue }
        $nl = if ($line.Contains('\r')) { "`r`n" } else { "`n" }
        $text = { param($t) foreach ($e in @(@('@', "$DelayMark (removed when it stops)$nl$DelayLine$nl$DelayEnd"), @('~', "$DelayMark (removed when PushFPS closes)$nl$DelayLine$nl$DelayEnd"), @('{', "$DelayMark$nl$DelayLine"), @('}', $DelayEnd),
                @('\n', "`n"), @('\r', "`r"), @('\s', ' '), @('\B', $bytes.GetString([byte[]](0xEF, 0xBB, 0xBF))))) { $t = $t.Replace($e[0], $e[1]) }; $t }
        $before = & $text $c[1]; $runs = & $text $c[2]; $after = & $text $c[3]
        if ($c[1] -ne '-') { $got = Get-DelayText $before; Row ($got -ceq $runs) "$($c[0]): put in" $got; $got = Get-DelayText $got; Row ($got -ceq $runs) "$($c[0]): again" $got }
        $got = Get-ClearText $runs; Row ($got -ceq $after) "$($c[0]): taken out" $got
        # through the file
        [IO.File]::WriteAllText($conf, $runs, $bytes); Clear-PlayerAudioDelay $conf
        $got = Read-Conf $conf; Row ($got -ceq $after) "$($c[0]): taken out of the file" $got
    }
    # a file of the user's that is a link, or that only they may read
    $real = Join-Path $dir 'real.conf'; [IO.File]::WriteAllText($real, 'volume=40', $bytes); Remove-Item -LiteralPath $conf -ErrorAction SilentlyContinue
    try { New-Item -ItemType SymbolicLink -Path $conf -Target $real | Out-Null } catch { Write-Host 'a link: skipped (this PC lets nobody make one)' }
    if (Test-Path -LiteralPath $conf) {
        Write-Conf $conf (Get-DelayText 'volume=40'); $in = (Read-Conf $real); Clear-PlayerAudioDelay $conf
        Row ($in.Contains($DelayMark) -and (Get-Item -LiteralPath $conf -Force).LinkType -eq 'SymbolicLink' -and (Read-Conf $real) -ceq 'volume=40') 'the file behind a link' $in
        Remove-Item -LiteralPath $conf
    }
    $acl = Get-Acl -LiteralPath $real; $acl.SetAccessRuleProtection($true, $true); [IO.File]::SetAccessControl($real, $acl); $was = (Get-Acl -LiteralPath $real).Sddl
    Write-Conf $real 'volume=41'; Row ((Get-Acl -LiteralPath $real).Sddl -ceq $was -and (Read-Conf $real) -ceq 'volume=41') 'who may read it stays as it was' (Get-Acl -LiteralPath $real).Sddl

    # what a capture that could not end left: gone at the next start, by disable, not by a look
    $env:LOCALAPPDATA = $dir; $own = Join-Path $dir 'own'; $sm = Join-Path $dir 'menu'; $left = "volume=40`n[film]`nmute=yes`n"
    foreach ($r in @(@('launch', $true), @('disable', $true), @('status', $false))) {
        [IO.File]::WriteAllText($conf, (Get-DelayText $left), $bytes)
        & (Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe') -NoProfile -ExecutionPolicy Bypass -File $script $r[0] -InstallDir $own -StartMenu $sm -Machine | Out-Null
        $got = Read-Conf $conf; Row (($got -ceq $left) -eq $r[1]) "$($r[0]) after a crash" $got
    }
    Row (@(Get-ChildItem -LiteralPath $plex).Count -eq 1) 'nothing is left beside the file' (Get-ChildItem -LiteralPath $plex | ForEach-Object Name)
} finally { Remove-Item -LiteralPath $dir -Recurse -Force -ErrorAction SilentlyContinue }
Write-Host "capture_delay_test: $good of $rows rows pass"
if ($good -ne $rows) { exit 1 }
