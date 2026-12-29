$bad = @()
foreach ($f in Get-ChildItem "$env:RUNNER_TEMP\PushMPC-mpv-windows-arm64" -File | Where-Object Extension -in '.exe', '.dll', '.com') {
  $b = [IO.File]::ReadAllBytes($f.FullName); $pe = [BitConverter]::ToInt32($b, 0x3C); $m = [BitConverter]::ToUInt16($b, $pe + 4)
  if ($m -ne 0xAA64) { $bad += "$($f.Name) (machine 0x$('{0:X4}' -f $m))" }
}
if ($bad) { throw "not ARM64: $($bad -join ', ')" }
Write-Host "all binaries of the portable folder are ARM64"
