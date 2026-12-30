<#
  test-library-swap.ps1: a player's own library behind ours (pushmpc-libmpv.ps1, pushmpc-plex.ps1; the rule: pm_child.ps1 Get-PlayerLibrary), on files of a
  temporary folder: swapped, swapped again by a build with other bytes, updated by the player, put back. The two scripts' own functions run; what loads a
  library (the self-test, the list of its functions) is a stand-in. Windows PowerShell 5.1 and PowerShell 7. Exit: number of failures.
#>
param([string]$Scripts = '')
$ErrorActionPreference = 'Stop'
if (-not $Scripts) { $Scripts = Join-Path $PSScriptRoot '..\..\..\scripts' }
$work = Join-Path ([IO.Path]::GetTempPath()) ('pushmpc-swap-test-' + [guid]::NewGuid().ToString('N')); $fails = 0; $rows = 0
$Machine = $false; $ResultFile = ''; $DryRun = $false; $Root = $work; $NoTask = $true; $DeclineFile = "$work\declined.txt"; $TaskPath = ''; $TaskName = ''; $Players = @()
. (Join-Path $Scripts 'pm_child.ps1')
function Get-Functions([string]$file) {   # and the two words they share
    $ast = [Management.Automation.Language.Parser]::ParseFile((Join-Path $Scripts $file), [ref]$null, [ref]$null)
    [scriptblock]::Create((@($ast.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] -or "$($_.Extent.Text)" -match '^\$(Mark|Lost) = ' } | ForEach-Object { $_.Extent.Text }) -join "`n"))
}
function Read-All([string]$p) { if (Test-Path -LiteralPath $p) { [IO.File]::ReadAllText($p) } else { '(none)' } }
function Check([string]$what, [bool]$ok, [string]$more = '') { $script:rows++; if ($ok) { "ok   $what" } else { $script:fails++; "FAIL $what $more" } }

foreach ($kind in 'libmpv', 'plex') {
    . (Get-Functions "pushmpc-$kind.ps1")
    $script:said = ''; $script:passes = $true
    function Info([string]$t) { $script:said += "$t`n" }
    function Warn([string]$t) { $script:said += "WARN $t`n" }
    function Invoke-SelfTest { @{ ok = $script:passes; text = 'selftest: stand-in' } }
    function Get-PeExports { 'mpv_create' }
    $mark = if ($kind -eq 'libmpv') { ' pushmpc_libmpv_status' } else { ' vapoursynth VSScript' }   # what a build of ours carries
    function Start-Case([string]$name) {
        $script:dir = "$work\$kind-$name\player"; $script:dll = "$dir\libmpv-2.dll"; $script:mine = "$work\$kind-$name\pm"; $script:said = ''; $script:passes = $true
        $script:SwapDir = $script:PlexDir = "$mine\swap"; $script:MpvDir = "$mine\mpv-native"; $script:InstallDir = $mine
        $script:StateFile = "$mine\swap\$(if ($kind -eq 'libmpv') { 'libmpv' } else { 'plex' }).json"; $script:OurLib = "$MpvDir\libmpv-2.dll"; $script:Forwarder = "$MpvDir\ours.dll"
        New-Item -ItemType Directory -Force $dir, $MpvDir | Out-Null; [IO.File]::WriteAllText($dll, 'their own')
    }
    function Swap([string]$build) {
        [IO.File]::WriteAllText($Forwarder, "ours, build $build$mark")
        $p = [pscustomobject]@{ Name = 'A player'; Proc = 'none'; Dir = $dir; DllName = 'libmpv-2.dll'; Dll = $dll; Version = '1.0'; Tested = $true; Sha = (Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash }
        if ($kind -eq 'libmpv') { Invoke-Swap @($p) } else { Invoke-Swap @($p) $Forwarder }
    }
    function Files { @(Get-ChildItem -LiteralPath $dir -File | ForEach-Object Name) -join ',' }
    function Back([string]$what, [string]$want) { Invoke-Restore; Check "${kind}: $what" ((Read-All $dll) -ceq $want -and (Files) -eq 'libmpv-2.dll' -and -not (Test-Path -LiteralPath $SwapDir)) "[$(Read-All $dll)] $(Files) $said" }

    Start-Case 'once'; Swap 'A'
    Check "${kind}: ours is in place" ((Read-All $dll) -eq "ours, build A$mark"); Back 'put back' 'their own'
    Start-Case 'again'; Swap 'A'; Swap 'B'; $now = Read-All $dll
    Check "${kind}: a build with other bytes takes the older one's place" ($now -eq "ours, build B$mark"); Back 'and the player''s own is put back' 'their own'
    Start-Case 'three'; Swap 'A'; Swap 'B'; Swap 'B'; Swap 'C'; Back 'after four runs' 'their own'
    Start-Case 'updated'; Swap 'A'; [IO.File]::WriteAllText($dll, 'their newer one'); Swap 'B'; Back 'the player updated its library in between: the newer one is put back' 'their newer one'
    Start-Case 'replaced'; Swap 'A'; Swap 'B'; [IO.File]::WriteAllText($dll, 'their newer one'); Back 'the player updated it after us: left alone' 'their newer one'
    Start-Case 'norow'; Swap 'A'; Remove-Item -LiteralPath $StateFile; Swap 'A'; Back 'the state file was lost: put back all the same' 'their own'
    if ($kind -eq 'libmpv') { Start-Case 'norowb'; Swap 'A'; Remove-Item -LiteralPath $StateFile; Swap 'B'; Back 'the state file was lost before another build: our own mark tells' 'their own' }
    Start-Case 'held'; Swap 'A'
    $f = [IO.File]::Open($dll, 'Open', 'Read', 'Read'); try { Swap 'B' } finally { $f.Dispose() }
    Check "${kind}: in use at the second run: the older build stays, and that is said" ((Read-All $dll) -eq "ours, build A$mark" -and $said -match 'WARN') $said; Back 'and the player''s own is put back later' 'their own'
    # what an install before this rule left: our older build kept as "the player's own", in every copy
    Start-Case 'lost'; Swap 'B'; $r = Get-Content -LiteralPath $StateFile -Raw | ConvertFrom-Json | ForEach-Object { $_ }; $a = "ours, build A$mark"
    [IO.File]::WriteAllText($r.Backup, $a); $sha = (Get-FileHash -LiteralPath $r.Backup -Algorithm SHA256).Hash
    if ($kind -eq 'libmpv') { $beside = "$dir\libmpv-2.pushmpc-original.dll"; [IO.File]::WriteAllText($beside, $a); $r.OrigSha = $sha } else { $r.PlexSha = $sha }
    ConvertTo-Json @($r) | Set-Content -LiteralPath $StateFile -Encoding UTF8; $said = ''; $script:said = ''
    if ($kind -eq 'libmpv') {
        Swap 'C'; Check 'libmpv: the player''s own is lost already: said at the next install' ($script:said -match 'WARN .*reinstall the player') $script:said
        $script:said = ''; Invoke-Restore
        Check 'libmpv: and at the removal, where nothing more is taken away' ($script:said -match 'WARN .*reinstall the player' -and (Read-All $dll) -eq "ours, build C$mark" -and (Files) -eq 'libmpv-2.dll,libmpv-2.pushmpc-original.dll,pushmpc-libmpv.txt' -and (Test-Path -LiteralPath $StateFile)) "$(Files) $script:said"
        Start-Case 'fails'; Swap 'A'; $script:passes = $false; Swap 'B'; Check 'libmpv: a newer build that fails its self-test: the player''s own is back' ((Read-All $dll) -eq 'their own' -and (Files) -eq 'libmpv-2.dll') "$(Files) $script:said"
    } else {
        Invoke-Restore; Check 'plex: an older library of ours was kept as Plex''s own: it plays, and that is said' ((Read-All $dll) -eq $a -and $script:said -match 'WARN .*reinstall Plex') $script:said
        Start-Case 'theirsvs'; [IO.File]::WriteAllText($dll, "their own$mark"); Swap 'A'; Swap 'B'; Back 'a VapourSynth library the user had put there: theirs' "their own$mark"
    }
}
Remove-Item -LiteralPath $work -Recurse -Force
"library_swap_test: $($rows - $fails) of $rows rows pass"
exit $fails
