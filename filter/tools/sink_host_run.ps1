# One sink_host run with the user's settings backed up and put back (PushMPC test tool). The filter writes
# HKCU\Software\PushMPC during a run (Learned costs, Shows, Session), so every sink_host run goes through this script:
#   1. reg export HKCU\Software\PushMPC -> <Out>\reg-before.reg; with -Baseline the run is refused (exit 3, nothing
#      changed) when that export is not byte-identical to the baseline export
#   2. -Set Name=Value (string values in HKCU\Software\PushMPC, e.g. Smoother=Off), applied after the export
#   3. %LOCALAPPDATA%\PushMPC listed (path, size, time)
#   4. sink_host.exe <ax> <clip> <seconds> <trace>  (its output -> <Out>\host.out)
#   5. always (finally): reg delete + reg import reg-before.reg + reg export + byte compare; %LOCALAPPDATA%\PushMPC listed
#      again and the added / changed / removed files printed (nothing is deleted there); the run's filter log copied to <Out>
# Exit: sink_host's exit code when the restore is byte-identical; 4 when the restore differs ("RESTORE MISMATCH"); 3 when
# -Baseline refused the run. reg.exe writes to stderr, so native calls run with ErrorActionPreference Continue.
# -SelfTestKey <HKCU\Software\scratch key>: tests only the export / change / restore / byte-compare path on that key.
# Example:
#   powershell -NoProfile -ExecutionPolicy Bypass -File filter\tools\sink_host_run.ps1 -Clip <clip> -Out <results folder>
#       -Trace <results folder>\trace.csv -Set Smoother=Off [-Baseline <an earlier reg export>]
param(
    [string]$Clip = '',
    [string]$ClipList = '',    # alternative to -Clip: a text file, line -ClipIndex (1-based) is the clip
    [int]$ClipIndex = 0,
    [string]$Ax = '',          # default: ..\bin\PushMpcFilter.ax next to this script's build
    [string]$HostExe = '',     # default: ..\build\sink_host.exe
    [int]$Seconds = 15,
    [string]$Trace = '',
    [Parameter(Mandatory = $true)][string]$Out,
    [string[]]$Set = @(),
    [string]$Baseline = '',
    [string]$SelfTestKey = ''
)
$ErrorActionPreference = 'Stop'
$Key = 'HKCU\Software\PushMPC'
function Invoke-Native([string]$exe, [string[]]$argv, [string]$what) {
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { $o = & $exe @argv 2>&1 | ForEach-Object { "$_" }; $rc = $LASTEXITCODE } finally { $ErrorActionPreference = $old }
    "  $what -> exit $rc$(if ($rc -ne 0 -and $o) { ': ' + ($o -join ' ') })"
    $script:lastRc = $rc
}
function Same-File([string]$a, [string]$b) { (Test-Path -LiteralPath $a) -and (Test-Path -LiteralPath $b) -and (Get-FileHash -LiteralPath $a).Hash -eq (Get-FileHash -LiteralPath $b).Hash }
function Restore-Key([string]$key, [string]$before, [string]$after) {
    Invoke-Native reg @('delete', $key, '/f') "reg delete $key"
    Invoke-Native reg @('import', $before) "reg import $before"
    $imp = $script:lastRc
    Invoke-Native reg @('export', $key, $after, '/y') "reg export $key -> $after"
    $script:restored = $imp -eq 0 -and $script:lastRc -eq 0 -and (Same-File $before $after)
    if ($script:restored) { "RESTORED byte-identical ($after = $before)" } else { "RESTORE MISMATCH ($after vs $before)" }
}
function List-Folder([string]$dir) {
    $m = @{}
    if (Test-Path -LiteralPath $dir) { Get-ChildItem -LiteralPath $dir -Recurse -File -Force | ForEach-Object { $m[$_.FullName] = "$($_.Length) $($_.LastWriteTimeUtc.Ticks)" } }
    $m
}
New-Item -ItemType Directory -Force $Out | Out-Null
if ($SelfTestKey) {
    if (-not $SelfTestKey.StartsWith('HKCU\Software\', [System.StringComparison]::OrdinalIgnoreCase) -or $SelfTestKey -match 'PushMPC$|PushMPC\\') { throw "-SelfTestKey must be a scratch key under HKCU\Software, not PushMPC's" }
    $ps = 'HKCU:' + $SelfTestKey.Substring(4)
    New-Item -Path "$ps\Sub" -Force | Out-Null
    Set-ItemProperty -Path $ps -Name A -Value 'one' -Type String; Set-ItemProperty -Path "$ps\Sub" -Name B -Value 7 -Type DWord
    $b = Join-Path $Out 'selftest-before.reg'; $a = Join-Path $Out 'selftest-after.reg'; $c = Join-Path $Out 'selftest-changed.reg'
    Invoke-Native reg @('export', $SelfTestKey, $b, '/y') "reg export $SelfTestKey -> $b"
    Set-ItemProperty -Path $ps -Name A -Value 'changed' -Type String; Set-ItemProperty -Path $ps -Name Extra -Value 1 -Type DWord; Remove-Item "$ps\Sub" -Recurse
    Invoke-Native reg @('export', $SelfTestKey, $c, '/y') "reg export $SelfTestKey (changed) -> $c"
    $detects = -not (Same-File $b $c)   # the compare must see a change
    Restore-Key $SelfTestKey $b $a
    $ok = $detects -and $script:restored -and (Get-ItemProperty $ps).A -eq 'one' -and -not (Get-ItemProperty $ps).PSObject.Properties['Extra'] -and (Get-ItemProperty "$ps\Sub").B -eq 7
    Invoke-Native reg @('delete', $SelfTestKey, '/f') "reg delete $SelfTestKey (scratch key removed)"
    "self-test: change detected $detects, restored $($script:restored) -> $(if ($ok) { 'PASS' } else { 'FAIL' })"
    exit $(if ($ok) { 0 } else { 1 })
}
if ($ClipList) { $Clip = @(Get-Content -LiteralPath $ClipList -Encoding UTF8 | Where-Object { $_.Trim() })[$ClipIndex - 1] }
if (-not $Ax) { $Ax = Join-Path $PSScriptRoot '..\bin\PushMpcFilter.ax' }
if (-not $HostExe) { $HostExe = Join-Path $PSScriptRoot '..\build\sink_host.exe' }
foreach ($p in @($Clip, $Ax, $HostExe)) { if (-not $p -or -not (Test-Path -LiteralPath $p)) { throw "missing: $p" } }
$sets = @(foreach ($s in $Set) { $i = $s.IndexOf('='); if ($i -lt 1) { throw "-Set needs Name=Value: $s" }; [pscustomobject]@{ N = $s.Substring(0, $i); V = $s.Substring($i + 1) } })
$before = Join-Path $Out 'reg-before.reg'; $after = Join-Path $Out 'reg-restored.reg'
Invoke-Native reg @('export', $Key, $before, '/y') "reg export $Key -> $before"
if ($script:lastRc -ne 0) { "cannot export ${Key}: nothing run"; exit 3 }
if ($Baseline -and -not (Same-File $before $Baseline)) { "BASELINE DIFFERS: $Key is not byte-identical to $Baseline; nothing changed, nothing run"; exit 3 }
if ($Baseline) { "baseline: $Key byte-identical to $Baseline" }
$la = Join-Path $env:LOCALAPPDATA 'PushMPC'
$filesBefore = List-Folder $la
$rc = 1
try {
    foreach ($s in $sets) { Invoke-Native reg @('add', $Key, '/v', $s.N, '/t', 'REG_SZ', '/d', $s.V, '/f') "set $($s.N) = $($s.V)" }
    $argv = @($Ax, $Clip, "$Seconds"); if ($Trace) { $argv += $Trace }
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { & $HostExe @argv 2>&1 | ForEach-Object { "$_" } | Set-Content -LiteralPath (Join-Path $Out 'host.out') -Encoding UTF8; $rc = $LASTEXITCODE } finally { $ErrorActionPreference = $old }
    "sink_host exit $rc"
    Get-Content -LiteralPath (Join-Path $Out 'host.out') | Where-Object { $_ -like 'result *' -or $_ -like 'stop took*' }
} finally {
    Restore-Key $Key $before $after
    $filesAfter = List-Folder $la
    foreach ($f in $filesAfter.Keys | Sort-Object) {
        if (-not $filesBefore.ContainsKey($f)) { "LOCALAPPDATA added: $f" } elseif ($filesBefore[$f] -ne $filesAfter[$f]) { "LOCALAPPDATA changed: $f" }
    }
    foreach ($f in $filesBefore.Keys | Sort-Object) { if (-not $filesAfter.ContainsKey($f)) { "LOCALAPPDATA removed: $f" } }
    $log = (Get-Content -LiteralPath (Join-Path $Out 'host.out') -ErrorAction SilentlyContinue | Select-String -Pattern ' log=(.+?\.log)' | Select-Object -First 1)
    if ($log) { Copy-Item -LiteralPath $log.Matches[0].Groups[1].Value -Destination $Out -ErrorAction SilentlyContinue }
}
if (-not $script:restored) { exit 4 }
exit $rc
