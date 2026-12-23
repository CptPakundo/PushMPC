$d = "$env:RUNNER_TEMP\ap"; New-Item -ItemType Directory $d -Force | Out-Null
pwsh -NoProfile -File scripts/pushmpc-install.ps1 autoplan -InstallDir $d -UpdaterExe $env:UPD | Tee-Object "$env:RUNNER_TEMP\ap.txt"
@('## autoplan (runner adapter)', '', '```') + (Get-Content "$env:RUNNER_TEMP\ap.txt") + @('```') -join "`n" >> $env:GITHUB_STEP_SUMMARY
