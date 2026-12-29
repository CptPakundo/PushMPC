if (-not (Get-Command winget -ErrorAction SilentlyContinue)) {
  Install-PackageProvider -Name NuGet -Force -Scope CurrentUser | Out-Null
  Install-Module Microsoft.WinGet.Client -Force -Scope CurrentUser -Repository PSGallery
  Repair-WinGetPackageManager -AllUsers -Latest
}
foreach ($id in 'Plex.PlexHTPC', 'Plex.Plex') {
  winget install --id $id -e --silent --accept-package-agreements --accept-source-agreements --disable-interactivity 2>&1 | Select-Object -Last 2
  "winget $id`: exit $LASTEXITCODE"
}
Start-Sleep -Seconds 5
Get-Process -Name 'Plex', 'Plex HTPC' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class FF {
  [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)] public static extern bool SetDllDirectory(string p);
  [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)] public static extern IntPtr LoadLibrary(string p);
  [DllImport("kernel32", CharSet = CharSet.Ansi)] public static extern IntPtr GetProcAddress(IntPtr m, string n);
  [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate uint U();
  [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate IntPtr S();
}
'@
foreach ($d in "$env:ProgramFiles\Plex\Plex HTPC", "$env:ProgramFiles\Plex\Plex") {
  if (-not (Test-Path "$d\avfilter-8.dll")) { "$d`: no avfilter-8.dll"; continue }
  $exe = Get-ChildItem $d -Filter 'Plex*.exe' | Select-Object -First 1
  [FF]::SetDllDirectory($d) | Out-Null
  $m = [FF]::LoadLibrary("$d\avfilter-8.dll")
  $v = [Runtime.InteropServices.Marshal]::GetDelegateForFunctionPointer([FF]::GetProcAddress($m, 'avfilter_version'), [FF+U]).Invoke()
  $cfg = [Runtime.InteropServices.Marshal]::PtrToStringAnsi([Runtime.InteropServices.Marshal]::GetDelegateForFunctionPointer([FF]::GetProcAddress($m, 'avfilter_configuration'), [FF+S]).Invoke())
  "== $d ($($exe.Name) $($exe.VersionInfo.ProductVersion)): libavfilter $($v -shr 16).$(($v -shr 8) -band 255).$($v -band 255); configure: $($cfg.Substring(0, [Math]::Min(300, $cfg.Length)))"
}
exit 0
