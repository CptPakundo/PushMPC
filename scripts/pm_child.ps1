# PushMPC: what the scripts that also run on their own share (pushmpc-capture.ps1, pushmpc-libmpv.ps1, pushmpc-plex.ps1;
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
function Get-Sha256([string]$p) { if (Test-Path -LiteralPath $p) { (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash.ToUpperInvariant() } else { '' } }
# A player's library that one of ours stands in for: is the file at $at ours, and where is the player's own. Ours = it has bytes we know ($ours: the build we
# have now, and the one the state's row says we put there: each build has others), or it carries the word that only ours has ($mark). The player's own is then
# one of the copies we kept ($kept, the first good one): the row's bytes ($sha; '' = no row says), and not one of ours itself. Own = '': it is lost
function Get-PlayerLibrary([string]$at, [string[]]$ours, [string[]]$kept, [string]$sha, [string]$mark) {
    $isOurs = { param($p) $s = Get-Sha256 $p; $s -and ($ours -contains $s -or ($mark -and [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($p)).Contains($mark))) }
    if (-not (& $isOurs $at)) { return [pscustomobject]@{ Ours = $false; Own = $at } }
    $own = $kept | Where-Object { $_ -and (Test-Path -LiteralPath $_) -and (-not $sha -or (Get-Sha256 $_) -eq $sha) -and -not (& $isOurs $_) } | Select-Object -First 1
    return [pscustomobject]@{ Ours = $true; Own = "$own" }
}
# A file over another one, "" = done, else why not (the player runs, or no right to write there)
function Copy-Over([string]$from, [string]$to) { try { Copy-Item -LiteralPath $from $to -Force -ErrorAction Stop; '' } catch { $_.Exception.Message } }
