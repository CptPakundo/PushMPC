$m = "$env:RUNNER_TEMP\winget"; Copy-Item (Get-ChildItem packaging/winget -Directory).FullName $m -Recurse
$sha = (Get-FileHash "$env:RUNNER_TEMP\release\PushMPC-Setup.exe").Hash
(Get-Content "$m\PushMPC.PushMPC.installer.yaml" -Raw) -replace '(?m)^(    InstallerSha256: )\S+', "`${1}$sha" | Set-Content "$m\PushMPC.PushMPC.installer.yaml" -NoNewline
. scripts/ci-players.ps1; Install-WinGet
winget --version
winget validate --manifest $m --disable-interactivity; $rc = $LASTEXITCODE
"winget validate exit $rc (Setup sha256 $sha)" | Tee-Object "$env:RUNNER_TEMP\pack.txt"
if ($rc -ne 0 -and $rc -ne -1978335192) { exit 1 }   # 0x8A150068: validation succeeded with warnings
