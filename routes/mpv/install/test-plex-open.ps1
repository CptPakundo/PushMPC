<#
  test-plex-open.ps1 [-Script <pushmpc-plex-native.ps1>]: pushmpc-plex-native.ps1 beside an open Plex, on stand-ins for both Plex apps and for a program in each that runs: nobody's
  player is closed, only the open app is left as it is, and it is said. The program folders are this run's own (ProgramFiles, ProgramData and LOCALAPPDATA of the child).
  Windows PowerShell 5.1 (it compiles the stand-in). Exit: number of failures.
#>
param([string]$Script = '')
$ErrorActionPreference = 'Stop'
if (-not $Script) { $Script = Join-Path $PSScriptRoot 'pushmpc-plex-native.ps1' }
if (@(Get-Process -Name 'Plex', 'Plex HTPC' -ErrorAction SilentlyContinue).Count) { 'NOT RUN: a real Plex is open here'; exit 1 }   # a script with the fault this looks for would end it
$tmp = Join-Path ([IO.Path]::GetTempPath()) ('pushmpc-plex-open-' + [guid]::NewGuid().ToString('N').Substring(0, 8)); $fails = 0; $rows = 0
$from = "$tmp\from"; $apps = [ordered]@{ desktop = "$tmp\pf\Plex\Plex"; htpc = "$tmp\pf\Plex\Plex HTPC" }
New-Item -ItemType Directory -Force $from, $apps.desktop, $apps.htpc, "$tmp\pd", "$tmp\lad" | Out-Null
foreach ($f in 'avfilter-8.dll', 'pushmpc_engine.dll', 'pushmpc-avfilter-8.44.dll') { [IO.File]::WriteAllText("$from\$f", "ours pushmpc_proxy_status $f") }
Add-Type -OutputAssembly "$tmp\wait.exe" -OutputType ConsoleApplication -TypeDefinition 'class P { static void Main() { System.Threading.Thread.Sleep(600000); } }'
foreach ($k in $apps.Keys) { foreach ($f in 'libmpv-2.dll', 'avfilter-8.dll') { [IO.File]::WriteAllText("$($apps[$k])\$f", "$k's own $f") }; Copy-Item "$tmp\wait.exe" "$($apps[$k])\$(Split-Path $apps[$k] -Leaf).exe" }
function Look { @(Get-ChildItem $apps.desktop, $apps.htpc, "$tmp\pd", "$tmp\lad" -Recurse -File | ForEach-Object { "$($_.FullName) $((Get-FileHash -LiteralPath $_.FullName).Hash)" }) }
function Run([string[]]$words) {   # (Windows gives every new process the real ProgramFiles: set inside)
    $in = "`$env:ProgramFiles = '$tmp\pf'; `$env:ProgramData = '$tmp\pd'; `$env:LOCALAPPDATA = '$tmp\lad'; & '$Script' $($words -join ' ') -From '$from' -Json; exit `$LASTEXITCODE"
    $o = & "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -Command $in 2>$null | Out-String
    [pscustomobject]@{ rc = $LASTEXITCODE; row = @($o -split '\r?\n' | Where-Object { $_.StartsWith('{') } | ForEach-Object { $_ | ConvertFrom-Json }) }
}
function Check([string]$what, [bool]$ok, $r) { $script:rows++; "$(if ($ok) { 'ok' } else { $script:fails++; 'FAIL' }): $what$(if (-not $ok) { " (exit $($r.rc): $(($r.row | ForEach-Object { "$($_.target) $($_.state) $($_.detail)" }) -join '; '))" })" }
function End($p) { if ($p -and -not $p.HasExited) { $p.Kill(); $p.WaitForExit() } }
$open = $null
try {
    $open = Start-Process "$($apps.desktop)\Plex.exe" -WindowStyle Hidden -PassThru
    $was = Look; $r = Run install, -App, desktop
    Check 'install beside an open Plex: said, nothing changed, Plex goes on' ($r.rc -eq 1 -and $r.row[0].state -eq 'refused' -and $r.row[0].detail -match 'Plex for Windows is open: close it' -and -not $open.HasExited -and -not (Compare-Object $was (Look))) $r
    $r = Run install, -App, htpc   # (the stand-in for its libmpv plays nothing: installed, not active)
    Check 'Plex HTPC is not Plex: PushMPC goes in' ($r.row[0].state -like 'installed*' -and (Test-Path "$($apps.htpc)\avfilter-8-plex.dll") -and -not $open.HasExited) $r
    End $open; $open = Start-Process "$($apps.htpc)\Plex HTPC.exe" -WindowStyle Hidden -PassThru
    $was = Look; $r = Run uninstall, -App, htpc
    Check 'uninstall beside an open Plex HTPC: said, nothing changed, it goes on' ($r.rc -eq 1 -and $r.row[0].state -eq 'refused' -and -not $open.HasExited -and -not (Compare-Object $was (Look))) $r
    $r = Run reapply, -App, htpc
    Check 'the re-check finds it in place: nothing to say' ($r.rc -eq 0 -and $r.row[0].state -eq 'installed' -and -not $open.HasExited) $r
    End $open; $r = Run uninstall, -App, htpc
    Check "closed: out again, its own file back" ($r.rc -eq 0 -and $r.row[0].state -eq 'uninstalled' -and [IO.File]::ReadAllText("$($apps.htpc)\avfilter-8.dll") -eq "htpc's own avfilter-8.dll") $r
} finally {
    End $open
    Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
}
"test-plex-open: $($rows - $fails) of $rows rows pass"
exit $fails
