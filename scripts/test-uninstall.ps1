<#
  test-uninstall.ps1: pushmpc-install.ps1's uninstall for real, on a small install in a temporary folder with PushMPC's own app open: what is closed, what
  goes, what stays and is said. No player, no build, no task; registry and app data: the test's own. Windows PowerShell 5.1 (it compiles the stand-in).
  Exit: number of failures.
#>
$ErrorActionPreference = 'Stop'
$script = Join-Path $PSScriptRoot 'pushmpc-install.ps1'
. (Join-Path $PSScriptRoot 'pm_names.ps1'); . (Join-Path $PSScriptRoot 'pm_install.ps1')   # New-RegKey
$tmp = Join-Path $env:TEMP ("PushMPC-UninstallTest-" + [guid]::NewGuid().ToString('N').Substring(0, 8)); $fails = 0; $rows = 0
$env:PUSHMPC_REG_ROOT = "Software\PushMPC-UninstallTest-$PID"
function Check([string]$what, [bool]$ok) { $script:rows++; if ($ok) { Write-Host "  PASS  $what" } else { Write-Host "  FAIL  $what" -ForegroundColor Red; $script:fails++ } }
function Hash([string]$p) { (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash }
try {
    Write-Host 'a real uninstall with the app open (a stand-in: a window nobody sees, which writes a setting when it ends)'
    $gone = Join-Path $tmp 'gone'; New-Item -ItemType Directory -Force "$gone\filter" | Out-Null; $exe = Join-Path $gone $PmNames.kAppExeWin; $key = "HKCU:\$env:PUSHMPC_REG_ROOT"
    Add-Type -ReferencedAssemblies System.Windows.Forms -OutputAssembly $exe -OutputType WindowsApplication -TypeDefinition 'using System; using System.Windows.Forms; class W : NativeWindow {
        static string[] a; protected override void WndProc(ref Message m) { if (m.Msg == 0x10) { if (a.Length > 1) return; Microsoft.Win32.Registry.CurrentUser.CreateSubKey(a[0]).SetValue("Late", 1); Application.Exit(); return; } base.WndProc(ref m); }
        [STAThread] static void Main(string[] x) { a = x; var p = new CreateParams(); p.Caption = "stand-in"; p.Style = unchecked((int)0x80000000); new W().CreateHandle(p); Application.Run(); } }'
    [IO.File]::WriteAllText("$gone\filter\held.dll", 'ours'); [IO.File]::WriteAllText("$gone\filter\free.dll", 'ours'); [IO.File]::WriteAllText("$gone\filter\mine.txt", 'theirs')
    [IO.File]::WriteAllText("$gone\filter\manifest.txt", "component=filter`r`n" + (@('held.dll', 'free.dll' | ForEach-Object { "file $(Hash "$gone\filter\$_") 4 $_`r`n" }) -join ''))
    $real = @('-InstallDir', $gone, '-PlayerRegRoot', "$key\players", '-NoMpcHc', '-NoMpcBe', '-NoPotPlayer', '-NoMpv', '-NoVlc', '-NoKodi', '-Capture', 'Off', '-NoRegister', '-NoTask', '-StartMenu', "$tmp\menu", '-Machine')
    $lad = $env:LOCALAPPDATA; $env:LOCALAPPDATA = "$tmp\lad"; New-Item -ItemType Directory -Force "$tmp\lad\PushMP\app" | Out-Null
    function Gone { $o = & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $script uninstall @real 2>&1 | Out-String; [pscustomobject]@{ rc = $LASTEXITCODE; out = $o } }
    $held = [IO.File]::Open("$gone\filter\held.dll", 'Open', 'Read', 'Read'); $app = $null
    try {
        New-RegKey $key; Set-ItemProperty $key -Name Smoother -Value 2
        $app = Start-Process $exe -ArgumentList "$env:PUSHMPC_REG_ROOT stays" -PassThru; $r = Gone
        Check 'the app does not close: said, and nothing is changed' ($r.rc -eq 1 -and $r.out -match '@@fail\|The PushMPC app is still open' -and (Test-Path "$gone\filter\free.dll") -and (Get-ItemProperty $key).Smoother -eq 2)
        $app.Kill(); $app.WaitForExit(); $app = Start-Process $exe -ArgumentList $env:PUSHMPC_REG_ROOT -PassThru; Start-Sleep 1; $r = Gone
        Check 'the app is asked to close, and what it writes then goes too' ($r.rc -eq 0 -and $app.HasExited -and -not (Test-Path $exe) -and -not (Test-Path $key) -and -not (Test-Path "$tmp\lad\PushMP"))
        Check 'a file in use stays, and Setup is told which; the user''s own is not named' ($r.out -match '@@plan\|stays=A program still uses [^\r\n]*filter\\held\.dll:' -and $r.out -notmatch 'stays=[^\r\n]*mine\.txt' -and -not (Test-Path "$gone\filter\free.dll"))
        if ($fails) { Write-Host $r.out }
    } finally { $held.Dispose(); $env:LOCALAPPDATA = $lad; if ($app -and -not $app.HasExited) { $app.Kill(); $app.WaitForExit() } }
} finally {
    if (Test-Path $tmp) { Remove-Item $tmp -Recurse -Force }
    Remove-Item "HKCU:\$env:PUSHMPC_REG_ROOT" -Recurse -Force -ErrorAction SilentlyContinue; Remove-Item Env:PUSHMPC_REG_ROOT
}
Write-Host "uninstall_test: $($rows - $fails) of $rows rows pass"
exit $fails
