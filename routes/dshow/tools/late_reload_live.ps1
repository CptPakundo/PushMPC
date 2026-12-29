# Live check of the late reload take-over (PushMPC test tool; the tester runs it, never an agent without the GPU lock).
# Plays a clip through the BUILD's PushMpcFilter.ax (late_reload_host.exe: loaded directly, no registration, the
# installed MPC Video Renderer read-only) with the debug value ReloadTimeoutMs = 200, so every Auto rebuild passes its
# bound and is taken over late. No install file and no settings key is touched: the run has its own registry root.
# Steps, in this order:
#   1. the core is checked: its pushcore.dll's path and time are printed next to the filter's; a core older than the
#      filter is refused (a stale core from an older build)
#   2. the GPU lock file (-Lock) is taken (refused when someone else holds it; -LockHeld when the caller already holds it)
#   3. the run's root HKCU\Software\PushMPC-run\late_reload-<pid>@<unix time> (env PUSHMPC_REG_ROOT, which the host and
#      the filter follow; the time lets the stale run-key sweep judge its age) is copied from -Seed (default: the settings
#      key in this process's view); there Filter\CoreFolder = -CoreFolder, Filter\ReloadTimeoutMs = 200
#   4. late_reload_host.exe <ax> <clip> <seconds>
#   5. always (finally): reg delete of the run's root ("RUN KEY LEFT", exit 4, when it stays); the lock released (only if
#      this script took it)
# reg.exe writes "The operation completed successfully." to stderr; under Windows PowerShell 5.1 with
# ErrorActionPreference Stop that is a NativeCommandError, so every native call runs through Invoke-Native (Continue,
# then $LASTEXITCODE checked).
# Example:
#   powershell -ExecutionPolicy Bypass -File routes\dshow\tools\late_reload_live.ps1 -Clip <clip> -CoreFolder <core folder
#       built from the same tree as the filter> -Out <results folder> -Lock <GPU lock file>
param(
    [Parameter(Mandatory = $true)][string]$Clip,
    [string]$Ax = '',        # default: ..\bin\PushMpcFilter.ax next to this script
    [string]$HostExe = '',   # default: the filter part's, <repo>\build\filter\late_reload_host.exe
    [Parameter(Mandatory = $true)][string]$CoreFolder,   # pushcore.dll, manifest.txt and shaders\, laid out as an installed core folder
    [int]$Seconds = 75,
    [Parameter(Mandatory = $true)][string]$Out,
    [Parameter(Mandatory = $true)][string]$Lock,
    [switch]$LockHeld,
    [string]$Seed = ''       # default: HKCU\<the settings key>; copied into the run's own root
)
$ErrorActionPreference = 'Stop'
# a native command with ErrorActionPreference Continue (its stderr is output, not an error); returns its exit code
function Invoke-Native([string]$exe, [string[]]$argv, [string]$what) {
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { $o = & $exe @argv 2>&1 | ForEach-Object { "$_" }; $rc = $LASTEXITCODE } finally { $ErrorActionPreference = $old }
    "  $what -> exit $rc$(if ($rc -ne 0 -and $o) { ': ' + ($o -join ' ') })"
    $script:lastRc = $rc
}
New-Item -ItemType Directory -Force $Out | Out-Null
if (-not $Ax) { $Ax = Join-Path $PSScriptRoot '..\bin\PushMpcFilter.ax' }
if (-not $HostExe) { $HostExe = Join-Path $PSScriptRoot '..\..\..\build\filter\late_reload_host.exe' }
. (Join-Path $PSScriptRoot '..\..\..\scripts\pm_names.ps1')   # the names table: $PmNames.kRegRoot
if (-not $PmNames -or -not $PmNames.kRegRoot) { throw "scripts\pm_names.ps1 did not load: nothing was changed" }
if (-not $Seed) { $Seed = "HKCU\$($PmNames.kRegRoot)" }
$env:PUSHMPC_REG_ROOT = "$($PmNames.kRegRoot)-run\late_reload-$PID@$([DateTimeOffset]::UtcNow.ToUnixTimeSeconds())"; $Key = "HKCU\$env:PUSHMPC_REG_ROOT"
$core = Join-Path $CoreFolder 'pushcore.dll'
foreach ($p in @($Clip, $Ax, $HostExe, $core, (Join-Path $CoreFolder 'manifest.txt'), (Join-Path $CoreFolder 'shaders'))) { if (-not (Test-Path -LiteralPath $p)) { throw "missing: $p" } }
$coreItem = Get-Item -LiteralPath $core; $axItem = Get-Item -LiteralPath $Ax
"core   $($coreItem.FullName)  $($coreItem.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss'))  $($coreItem.Length) bytes"
"filter $($axItem.FullName)  $($axItem.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss'))  $($axItem.Length) bytes"
if ($coreItem.LastWriteTime -lt $axItem.LastWriteTime) { throw "the core is older than the filter: build the core from the filter's tree and stage it again" }
$took = $false
if (-not $LockHeld) {
    try { $fs = [System.IO.File]::Open($Lock, 'CreateNew', 'Write'); $w = New-Object System.IO.StreamWriter($fs); $w.WriteLine("late_reload_live.ps1 $(Get-Date -Format s) pid $PID"); $w.Close(); $took = $true }
    catch { throw "$Lock is held by someone else: $(Get-Content $Lock -ErrorAction SilentlyContinue)" }
} elseif (-not (Test-Path $Lock)) { throw "-LockHeld given but $Lock does not exist" }
$code = -1
try {
    Invoke-Native reg @('copy', $Seed, $Key, '/s', '/f') "reg copy $Seed -> $Key"
    if ($script:lastRc -ne 0) { throw "reg copy failed ($($script:lastRc)): nothing was run" }
    $filterKey = "$Key\$($PmNames.kRegSubFilter)"
    Invoke-Native reg @('add', $filterKey, '/v', 'CoreFolder', '/t', 'REG_SZ', '/d', $CoreFolder, '/f') "set CoreFolder=$CoreFolder"
    Invoke-Native reg @('add', $filterKey, '/v', 'ReloadTimeoutMs', '/t', 'REG_DWORD', '/d', '200', '/f') "set ReloadTimeoutMs=200"
    $log = Join-Path $Out ("host-{0}.txt" -f (Get-Date -Format 'yyyyMMdd-HHmmss'))
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { & $HostExe $Ax $Clip $Seconds 2>&1 | ForEach-Object { $l = "$_"; $l; Add-Content -LiteralPath $log -Value $l -Encoding UTF8 }; $code = $LASTEXITCODE }
    finally { $ErrorActionPreference = $old }
    "late_reload_host exit $code (0 = taken over, 2 = played but no take-over, 1 = did not play); output $log"
} finally {
    Invoke-Native reg @('delete', $Key, '/f') "reg delete $Key"
    if ($script:lastRc -ne 0) { $code = 4; "RUN KEY LEFT: $Key (exit 4)" }
    if ($took) { Remove-Item $Lock -Force; "released $Lock" }
}
exit $code
