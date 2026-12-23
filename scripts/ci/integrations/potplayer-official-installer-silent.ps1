$dl = "$env:RUNNER_TEMP\dl"; New-Item -ItemType Directory $dl -Force | Out-Null
$f = "$dl\PotPlayerSetup64.exe"; Invoke-WebRequest 'https://t1.daumcdn.net/potplayer/PotPlayer/Version/Latest/PotPlayerSetup64.exe' -OutFile $f
$sig = Get-AuthenticodeSignature $f
if ($sig.Status -ne 'Valid') { throw "PotPlayer installer signature: $($sig.Status)" }
"PotPlayer installer sha256 $((Get-FileHash $f).Hash), signed by $($sig.SignerCertificate.Subject)" | Tee-Object -Append "$env:RUNNER_TEMP\pot.txt"
$p = Start-Process $f -ArgumentList '/S' -PassThru; if (-not $p.WaitForExit(300000)) { $p.Kill(); throw 'installer timed out' }
$exe = "$env:ProgramFiles\DAUM\PotPlayer\PotPlayerMini64.exe"; if (-not (Test-Path $exe)) { throw 'PotPlayerMini64.exe not found' }
"POT_EXE=$exe" >> $env:GITHUB_ENV
# LAV Filters (official installer, silent): pushmpc-install makes LAV Video PotPlayer's decoder when it is there
$lr = gh api repos/Nevcairiel/LAVFilters/releases/latest | ConvertFrom-Json
$la = $lr.assets | Where-Object { $_.name -match 'Installer\.exe$' } | Select-Object -First 1
$lf = "$dl\$($la.name)"; if (-not (Test-Path $lf)) { Invoke-WebRequest $la.browser_download_url -OutFile $lf }
$p = Start-Process $lf -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART' -PassThru; $p.WaitForExit(300000) | Out-Null
"LAV Filters $($lr.tag_name): installer exit $($p.ExitCode), LAV Video at $((Get-ItemProperty 'Registry::HKEY_CLASSES_ROOT\CLSID\{EE30215D-164F-4A92-A4EB-9D4C13390F9F}\InprocServer32' -ErrorAction SilentlyContinue).'(default)')" | Tee-Object -Append "$env:RUNNER_TEMP\pot.txt"
# the filter where PushMPC installs it, registered per user like Setup does
$fd = "$env:LOCALAPPDATA\PushMPC\filter"; New-Item -ItemType Directory $fd -Force | Out-Null
Copy-Item "$env:RUNNER_TEMP\bits\PushMpcFilter.ax", "$env:RUNNER_TEMP\bits\PushMpcExit.dll" $fd
$fz = Get-Item "$fd\PushMpcFilter.ax"
$r = Start-Process "$env:SystemRoot\System32\regsvr32.exe" -ArgumentList '/s', "`"$fd\PushMpcFilter.ax`"" -Wait -PassThru
"filter $($fz.Name) registered: exit $($r.ExitCode)" | Tee-Object -Append "$env:RUNNER_TEMP\pot.txt"
$c = "$dl\clip.mp4"; if (-not (Test-Path $c)) { Invoke-WebRequest $env:CLIP_URL -OutFile $c }; "CLIP=$c" >> $env:GITHUB_ENV
