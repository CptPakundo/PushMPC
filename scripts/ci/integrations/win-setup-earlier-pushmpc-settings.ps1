$k = 'HKCU:\Software\PushMPC'
if (-not (Test-Path $k)) { New-Item $k | Out-Null }
Set-ItemProperty $k Smoother '3x'; Set-ItemProperty $k Osd 'Always'; Set-ItemProperty $k SubtitleHold 'Off'
New-ItemProperty $k -Name FrameLog -PropertyType DWord -Value 1 | Out-Null
foreach ($sub in 'Learned', 'Update', 'MpcVrBackup', 'Unlocks') { New-Item "$k\$sub" | Out-Null }
Set-ItemProperty "$k\Learned" Gpu 'Test GPU (CI)'; Set-ItemProperty "$k\Learned" FgScale1 '1.234'
Set-ItemProperty "$k\Update" CiMarker 'kept'
foreach ($n in 'HdrLocalToneMapping', 'HdrLocalToneMappingType', 'HdrDisplayNits') { Set-ItemProperty "$k\MpcVrBackup" $n 'absent' }
New-ItemProperty "$k\Unlocks" -Name NvofWarp -PropertyType DWord -Value 1 | Out-Null
reg export 'HKCU\Software\PushMPC' "$env:RUNNER_TEMP\snap\pushmpc-seeded.reg" /y | Out-Null
$sm = "$env:APPDATA\Microsoft\Windows\Start Menu\Programs\PushMPC"; New-Item -ItemType Directory $sm -Force | Out-Null
Set-Content "$sm\PushMPC Capture (fallback).lnk" 'an older build''s shortcut'
$bk = "$env:LOCALAPPDATA\PushMPC\backup"; New-Item -ItemType Directory $bk -Force | Out-Null
Set-Content "$bk\MpcVideoRenderer64.0.11.2.2638.ax" 'an older build''s MPC-VR backup'
