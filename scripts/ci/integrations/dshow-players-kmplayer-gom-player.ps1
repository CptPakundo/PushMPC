# the critic's route (claim 4): their filter-list formats are not documented, so learn them here: snapshot
# HKCU\Software and the players' files, add PushMPC Filter through each player's own dialog (pywinauto),
# close it, snapshot again, keep the differences (artifact dshow-players-logs, folder dump\<player>)
python -m pip install --quiet pywinauto pillow 2>&1 | Select-Object -Last 2
$players = @(
  @{ id = 'kmplayer64x'; choco = @('kmplayer64x', 'kmplayer-64x'); exe = @('KMPlayer 64X\KMPlayer64.exe') },
  @{ id = 'kmplayer'; choco = @('kmplayer'); exe = @('KMPlayer\KMPlayer.exe', 'The KMPlayer\KMPlayer.exe') },
  @{ id = 'gom'; choco = @('gom-player', 'gomplayer'); exe = @('GRETECH\GomPlayer\GOM.exe', 'GRETECH\GOMPlayer\GOM.exe', 'GOM\GOMPlayer\GOM.exe') },
  @{ id = 'zoom'; choco = @('zoomplayer', 'zoom-player'); exe = @('Zoom Player\zplayer.exe', 'Zoom Player MAX\zplayer.exe') })
foreach ($pkg in $players) {
  $find = { @(foreach ($rel in $pkg.exe) { foreach ($root in @($env:ProgramFiles, ${env:ProgramFiles(x86)})) { $c = Join-Path $root $rel; if (Test-Path $c) { $c } } })[0] }
  $exe = & $find
  foreach ($id in $pkg.choco) { if ($exe) { break }; choco install $id -y --no-progress 2>&1 | Select-Object -Last 2 | Tee-Object -Append "$env:OUT\run.txt"; $exe = & $find }
  if (-not $exe) { "$($pkg.id): not installed (choco $($pkg.choco -join ' / '))" | Tee-Object -Append "$env:OUT\run.txt"; continue }
  # a first start writes the defaults, so the dump shows only what adding the filter changed
  $m = Start-Process $exe -PassThru; Start-Sleep 12
  if (-not $m.HasExited) { [void]$m.CloseMainWindow(); if (-not $m.WaitForExit(15000)) { $m.Kill() } }
  python tests\dshow-players-dump.py "$env:OUT\dump" $pkg.id $exe 2>&1 | Tee-Object -Append "$env:OUT\run.txt"
  Get-Content "$env:OUT\dump\$($pkg.id)\found.txt" -ErrorAction SilentlyContinue | Select-Object -First 10 | ForEach-Object { "  $($pkg.id): $_" } | Tee-Object -Append "$env:OUT\run.txt"
  # what Setup's check (Test-DshowPlayerEntry) concludes from the same settings
  $t = [System.Management.Automation.Language.Parser]::ParseFile("$PWD\scripts\pushmpc-install.ps1", [ref]$null, [ref]$null)
  $fn = $t.FindAll({ $args[0] -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $args[0].Name -eq 'Test-DshowPlayerEntry' }, $true) | Select-Object -First 1
  . ([scriptblock]::Create($fn.Extent.Text))
  $name = @{ kmplayer64x = 'KMPlayer 64X'; kmplayer = 'KMPlayer'; gom = 'GOM Player'; zoom = 'Zoom Player' }[$pkg.id]
  "  $($pkg.id): Setup's check sees the entry: $(Test-DshowPlayerEntry $name $exe)" | Tee-Object -Append "$env:OUT\run.txt"
}
