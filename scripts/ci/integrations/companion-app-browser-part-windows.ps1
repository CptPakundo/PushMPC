$v = 'HKLM:\SOFTWARE\WOW6432Node', 'HKLM:\SOFTWARE', 'HKCU:\Software' | ForEach-Object { (Get-ItemProperty "$_\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}" -ErrorAction Ignore).pv } | Where-Object { $_ -and $_ -ne '0.0.0.0' } | Select-Object -First 1
if (-not $v) { Write-Host '::error::no WebView2 runtime on this image: the host test cannot run'; exit 1 }
$n = node --version; "WebView2 runtime $v, Node $n"
if ([int]($n -replace '^v(\d+).*', '$1') -lt 22) { Write-Host "::error::Node $n has no WebSocket of its own: the host test needs 22 or newer"; exit 1 }
