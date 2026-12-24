$ov = 'HKCU:\Software\DAUM\PotPlayerMini64\Override'
$logs = "$env:LOCALAPPDATA\PushMPC\logs"
function Reset-Override { Remove-Item $ov -Recurse -Force -ErrorAction SilentlyContinue; if ((Get-Content "$env:RUNNER_TEMP\override-before.reg" -Raw).Trim() -ne 'absent') { reg import "$env:RUNNER_TEMP\override-before.reg" 2>&1 | Out-Null } }
function Play([string]$tag) {
  Remove-Item "$logs\filter-*.log" -ErrorAction SilentlyContinue
  $p = Start-Process $env:POT_EXE -ArgumentList "`"$env:CLIP`"" -PassThru; Start-Sleep 20
  $mods = try { (Get-Process -Id $p.Id).Modules | Where-Object { $_.ModuleName -like 'PushMpc*' -or $_.ModuleName -like 'LAV*' } | ForEach-Object ModuleName } catch { @("modules: $_") }
  $flog = Get-ChildItem $logs -Filter 'filter-*.log' -ErrorAction SilentlyContinue
  $first = if ($flog) { (Get-Content $flog[0].FullName -TotalCount 6) -join ' / ' } else { '' }
  if (-not $p.HasExited) { [void]$p.CloseMainWindow(); if (-not $p.WaitForExit(15000)) { $p.Kill() } }
  $ok = [bool]($mods -match 'PushMpcFilter') -or [bool]$flog
  $line = "$tag : $(if ($ok) { 'LOADED' } else { 'not loaded' }) (modules: $($mods -join ','); filter logs: $(@($flog).Count))"
  Write-Host "::notice title=PotPlayer $($tag.Substring(0, [Math]::Min(40, $tag.Length)))::$line"
  Add-Content "$env:RUNNER_TEMP\pot.txt" $line; Write-Host $line
  if ($flog) { $fl = Get-Content $flog[0].FullName | Select-String -Pattern 'created|connect|input|output|pass|renderer|upstream|downstream|D3D11' | Select-Object -First 12 | ForEach-Object { "    $($_.Line)" }; Add-Content "$env:RUNNER_TEMP\pot.txt" $fl; $fl | Write-Host }
  return [bool]$ok
}
# A: the product (pushmpc-install.ps1 step-install -Part potplayer)
Reset-Override
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/pushmpc-install.ps1 step-install -Part potplayer 2>&1 | Tee-Object -Append "$env:RUNNER_TEMP\pot.txt"
reg export 'HKCU\Software\DAUM\PotPlayerMini64\Override' "$env:RUNNER_TEMP\override-product.reg" /y | Out-Null
[bool]$okA = (Play 'A product entry (PushMPC + LAV Video, Prefer)' | Select-Object -Last 1)
reg export 'HKCU\Software\DAUM\PotPlayerMini64\Override' "$env:RUNNER_TEMP\override-after-potplayer-closed.reg" /y | Out-Null
"OK_A=$okA" >> $env:GITHUB_ENV
# research variants (only to learn the layout; the product uses A)
$entry = (Get-ChildItem $ov | Where-Object { (Get-ItemProperty $_.PSPath).CLSID -eq '{798D4EC3-E59C-4A4E-A2EE-C804AEAE04CC}' } | Select-Object -First 1)
if ($entry) {
  $n = $entry.PSChildName
  New-Item "HKCU:\Software\DAUM\PotPlayerMini64\Override_Settings" -Force | Out-Null
  Copy-Item $ov "HKCU:\Software\DAUM\PotPlayerMini64\Override_Settings_tmp" -Recurse -Force -ErrorAction SilentlyContinue
  reg copy 'HKCU\Software\DAUM\PotPlayerMini64\Override' 'HKCU\Software\DAUM\PotPlayerMini64\Override_Settings' /s /f | Out-Null
  Remove-Item "HKCU:\Software\DAUM\PotPlayerMini64\Override_Settings_tmp" -Recurse -Force -ErrorAction SilentlyContinue
  Play 'B entry in Override and Override_Settings' | Out-Null
  Remove-Item 'HKCU:\Software\DAUM\PotPlayerMini64\Override_Settings' -Recurse -Force -ErrorAction SilentlyContinue
  Set-ItemProperty "$ov\$n" -Name FilterType -Value 2; Play 'C FilterType 2' | Out-Null
  Set-ItemProperty "$ov\$n" -Name FilterType -Value 1; Play 'D FilterType 1 (expected: blocked)' | Out-Null
  Set-ItemProperty "$ov\$n" -Name FilterType -Value 0
}
# what PotPlayer itself writes for filters: names in its binaries
$dir = Split-Path $env:POT_EXE
$names = foreach ($bin in @(Get-ChildItem $dir -Filter 'PotPlayer*.dll') + @(Get-Item $env:POT_EXE)) {
  $t = [Text.Encoding]::Unicode.GetString([IO.File]::ReadAllBytes($bin.FullName))
  [regex]::Matches($t, '[A-Za-z0-9_\\]{4,40}') | ForEach-Object Value | Where-Object { $_ -match '^(Override|FilterType|MeritHi|VideoRen|VideoDec|DXVA|CopyBack|UseD3D11|HWDec|H264Dec|HEVCDec)' } }
($names | Sort-Object -Unique) -join ', ' | Tee-Object -Append "$env:RUNNER_TEMP\pot.txt"
