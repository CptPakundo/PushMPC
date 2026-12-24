$logs = "$env:LOCALAPPDATA\PushMPC\logs"
Get-ChildItem 'HKCU:\Software\MPC-HC\MPC-HC\Filters\x64' -ErrorAction SilentlyContinue | ForEach-Object { $q = Get-ItemProperty $_.PSPath; "MPC-HC filter entry $($_.PSChildName): $($q.Name) enabled $($q.Enabled)" } | Tee-Object -Append "$env:RUNNER_TEMP\arm.txt"
# MPC Video Renderer (DSVidRen 14), which PushMPC needs downstream
Set-ItemProperty 'HKCU:\Software\MPC-HC\MPC-HC\Settings' -Name DSVidRen -Value 14 -Type DWord
# hosted runners have no audio device: the null audio renderer, else MPC-HC cannot render the file
Set-ItemProperty 'HKCU:\Software\MPC-HC\MPC-HC\Settings' -Name AudioRendererType -Value 'Null Audio Renderer (Any)' -Type String
"MPC Video Renderer registered: $((Get-ItemProperty 'Registry::HKEY_CLASSES_ROOT\CLSID\{71F080AA-8661-4093-B15E-4F6903E77D0A}\InprocServer32' -ErrorAction SilentlyContinue).'(default)')" | Tee-Object -Append "$env:RUNNER_TEMP\arm.txt"
Add-Type -Namespace W -Name U -MemberDefinition '[DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc f, System.IntPtr l); public delegate bool EnumProc(System.IntPtr h, System.IntPtr l); [DllImport("user32.dll")] public static extern int GetWindowThreadProcessId(System.IntPtr h, out int pid); [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(System.IntPtr h, System.Text.StringBuilder s, int n); [DllImport("user32.dll")] public static extern bool IsWindowVisible(System.IntPtr h); [DllImport("user32.dll")] public static extern bool EnumChildWindows(System.IntPtr p, EnumProc f, System.IntPtr l);'
# madVR (x64 runner only): with EVR and madVR downstream the filter cannot hand over D3D11 textures; what it does
# there decides KMPlayer 64X / GOM (they have no MPC Video Renderer)
if ($env:RUNNER_ARCH -eq 'X64') { . scripts/ci-players.ps1; Install-MadVr | Tee-Object -Append "$env:RUNNER_TEMP\arm.txt" }
$variants = [ordered]@{ 'MPC Video Renderer' = 14 }
if ($env:RUNNER_ARCH -eq 'X64') { $variants['EVR'] = 10; $variants['EVR-CP'] = 11; $variants['madVR'] = 12 }
$mpcvrOk = $false
foreach ($v in $variants.GetEnumerator()) {
  Remove-Item "$logs\filter-*.log" -ErrorAction SilentlyContinue
  Set-ItemProperty 'HKCU:\Software\MPC-HC\MPC-HC\Settings' -Name DSVidRen -Value $v.Value -Type DWord
  $m = Start-Process "$env:ProgramFiles\MPC-HC\mpc-hc64.exe" -ArgumentList "`"$env:RUNNER_TEMP\clip.mp4`"", '/play' -PassThru; Start-Sleep 20
  $titles = [Collections.Generic.List[string]]::new()
  [W.U]::EnumWindows({ param($h, $l) $id = 0; [void][W.U]::GetWindowThreadProcessId($h, [ref]$id); if ($id -eq $m.Id -and [W.U]::IsWindowVisible($h)) { $sb = [Text.StringBuilder]::new(512); [void][W.U]::GetWindowText($h, $sb, 512); if ($sb.Length) { $titles.Add($sb.ToString()) }
      if ($sb.ToString() -eq 'MPC-HC') { [W.U]::EnumChildWindows($h, { param($c, $x) $cb = [Text.StringBuilder]::new(1024); [void][W.U]::GetWindowText($c, $cb, 1024); if ($cb.Length) { $titles.Add("  dialog: $($cb.ToString())") }; $true }, [IntPtr]::Zero) | Out-Null } }; $true }, [IntPtr]::Zero) | Out-Null
  if (-not $m.HasExited) { [void]$m.CloseMainWindow(); if (-not $m.WaitForExit(15000)) { $m.Kill() } }
  Start-Sleep 2
  $f = @(Get-ChildItem $logs -Filter 'filter-*.log' -ErrorAction SilentlyContinue)
  $key = if ($f.Count) { (Get-Content $f[0].FullName | Select-String -Pattern 'input type|output type|status:|pass-through|D3D11|downstream|renderer' | Select-Object -First 6 | ForEach-Object { ($_.Line -replace '^\S+ \[\d+\] qpc [\d.]+ ', '') }) -join ' / ' } else { 'no filter log' }
  $line = "$($v.Key) (DSVidRen $($v.Value)): windows [$($titles -join ' | ')]; filter: $key"
  $line | Tee-Object -Append "$env:RUNNER_TEMP\arm.txt"
  Write-Host "::notice title=MPC-HC + $($v.Key)::$($line.Substring(0, [Math]::Min(900, $line.Length)))"
  if ($v.Value -eq 14 -and $f.Count) { $mpcvrOk = $true }
}
"ARM_FILTER=$mpcvrOk" >> $env:GITHUB_ENV
