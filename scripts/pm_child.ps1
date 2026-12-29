# PushMPC: the lines the scripts that also run on their own share (pushmpc-capture.ps1, pushmpc-libmpv.ps1, pushmpc-plex.ps1;
# Setup and the players start them). Dot-sourced from beside them: . (Join-Path $PSScriptRoot 'pm_child.ps1').
# They read the caller's $Machine, $ResultFile (the elevated child's report file), $DryRun, $NoTask, $Root, $TaskPath,
# $TaskName and $DeclineFile.
. (Join-Path $PSScriptRoot 'pm_modules.ps1')
function M([string]$t) { [Console]::Out.WriteLine("@@$t"); [Console]::Out.Flush() }
function Info([string]$t) { if ($Machine) { M "info|$t" } else { Write-Host "    $t" }; if ($ResultFile) { Add-Content -LiteralPath $ResultFile -Value "info|$t" } }
function Warn([string]$t) { if ($Machine) { M "warn|$t" } else { Write-Host "    $t" -ForegroundColor Yellow }; if ($ResultFile) { Add-Content -LiteralPath $ResultFile -Value "warn|$t" } }
function Test-Admin { ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator) }
# earlier builds registered a logon task with the highest rights for "check" (a script in a user-writable folder): no
# task is registered any more; this removes an old one where the rights allow (pushmpc-install.ps1 Remove-LegacyTasks
# asks for administrator permission when it cannot)
function Unregister-Check { if (-not $DryRun -and -not $Root -and -not $NoTask) { Unregister-ScheduledTask -TaskPath $TaskPath -TaskName $TaskName -Confirm:$false -ErrorAction SilentlyContinue } }
# a declined UAC prompt at player start is not asked again for a week (Setup's Repair clears it)
function Test-RecentDecline { (Test-Path -LiteralPath $DeclineFile) -and ((Get-Item -LiteralPath $DeclineFile).LastWriteTime -gt (Get-Date).AddDays(-7)) }
