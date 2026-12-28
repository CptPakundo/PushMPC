# The packed release as a PC gets it, and whether its parts belong together: a release mixes new parts with unchanged ones of the release before.
# Setup's own script installs the set into a folder of its own (no player, no registration, no task; the parts this PC's card needs, each from its maker), then the
# installed updater is asked: --selftest-set (does every pair of parts fit, by the rule an update asks) and the filter's and the core's load tests,
# each in a process of its own. A PC without a graphics card ends the core's test with 27 (loaded, its interface is there, nothing to draw with).
#   release-install.ps1 -Release <folder with PushMPC-<version>.zip> -Work <scratch folder> [-PackageCache <folder>]
param([Parameter(Mandatory)][string]$Release, [Parameter(Mandatory)][string]$Work, [string]$PackageCache = '')
$ErrorActionPreference = 'Stop'
$stage = Join-Path $Work 'stage'; $inst = Join-Path $Work 'pushmpc'; if (-not $PackageCache) { $PackageCache = Join-Path $Work 'cache' }
Remove-Item $stage, $inst -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $stage, $PackageCache | Out-Null
$zip = @(Get-ChildItem $Release -File -Filter 'PushMPC-*.zip' | Where-Object Name -match '^PushMPC-\d+(\.\d+)+\.zip$')
if ($zip.Count -ne 1) { Write-Host "::error title=Parts together::$Release holds $($zip.Count) packages of the whole set, not one"; exit 1 }
Expand-Archive -LiteralPath $zip[0].FullName -DestinationPath $stage
$root = @(Get-ChildItem $stage -Directory)[0].FullName
& (Join-Path $PSScriptRoot '..\..\pushmpc-install.ps1') install -StageDir $root -InstallDir $inst -PackageCache $PackageCache -NoExisting -NoMpcHc -NoRegister -NoTask -UpdaterExe "$root\app\PushMpcUpdater.exe"
if ($LASTEXITCODE -ne 0) { Write-Host "::error title=Parts together::Setup's script ended with $LASTEXITCODE"; exit 1 }
$bad = 0
foreach ($t in @(
    @{ What = 'the parts fit each other'; Args = '--selftest-set', '--install-dir', "`"$inst`""; Good = @(0) }
    @{ What = 'the filter loads'; Args = '--selftest-filter', "`"$inst\filter\PushMpcFilter.ax`""; Good = @(0) }
    @{ What = 'the core loads with its runtime and parts'; Args = '--selftest-core', "`"$inst\core\pushcore.dll`"", "`"$inst\runtime`""; Good = @(0, 27) })) {
    $p = Start-Process "$inst\PushMpcUpdater.exe" -ArgumentList $t.Args -PassThru -Wait -NoNewWindow
    if ($p.ExitCode -in $t.Good) { Write-Host "ok   $($t.What) ($($p.ExitCode))" } else { Write-Host "::error title=Parts together::not true: $($t.What) ($($p.ExitCode))"; $bad++ }
}
exit $(if ($bad) { 1 } else { 0 })
