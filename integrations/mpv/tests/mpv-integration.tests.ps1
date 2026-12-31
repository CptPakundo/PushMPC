<#
  Tests of mpv-integration.ps1 against fake roots only (never the real profile): install / uninstall round trips that
  must restore every file byte for byte, idempotent installs, edits made after the install, conflict warnings, SMPlayer's
  ini, MPC-QT and SVP detection, the user PATH entry and -WhatIf.
    pwsh -File mpv-integration.tests.ps1      (exit code 0 = all passed)
#>
$ErrorActionPreference = 'Stop'
$module = Join-Path (Split-Path -Parent $PSScriptRoot) 'mpv-integration.ps1'
. $module
$script:pass = 0; $script:fail = 0
function Check([bool]$c, [string]$what) { if ($c) { $script:pass++ } else { $script:fail++; Write-Host "FAIL: $what" } }
function New-Root { $r = Join-Path ([IO.Path]::GetTempPath()) ('pushmpc-mpvtest-' + [guid]::NewGuid().ToString('N')); New-Item -ItemType Directory $r | Out-Null; $r }
function Hash([string]$p) { (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash }
function Snapshot([string]$root) { Get-ChildItem -LiteralPath $root -Recurse -File -Force | Where-Object { $_.Name -ne 'mpv-integration.json' } | Sort-Object FullName | ForEach-Object { "$($_.FullName.Substring($root.Length))=$(Hash $_.FullName)" } }
function Run([string]$action, [string]$root, [hashtable]$extra = @{}) { Invoke-PmMpvIntegration -Action $action -Root $root -ScriptPath "$root\AppData\Local\PushMPC\vsplugin\pushmpc.vpy" @extra }
function Fake-Mpv([string]$dir, [switch]$Portable, [switch]$Shinchiro) {
    New-Item -ItemType Directory -Path $dir -Force | Out-Null
    [IO.File]::WriteAllText("$dir\mpv.exe", 'fake')
    if ($Shinchiro) { [IO.File]::WriteAllText("$dir\updater.bat", 'rem') }
    if ($Portable) { New-Item -ItemType Directory -Path "$dir\portable_config" -Force | Out-Null }
}
$roots = @()

# 1. shinchiro portable mpv with an existing CRLF mpv.conf that has profiles and a BOM
$r = New-Root; $roots += $r
Fake-Mpv "$r\Program Files\mpv" -Portable -Shinchiro
$conf = "$r\Program Files\mpv\portable_config\mpv.conf"
$orig = "# my settings`r`nvo=gpu-next`r`nprofile=high-quality`r`n`r`n[film]`r`nhwdec=d3d11va`r`n"
[IO.File]::WriteAllBytes($conf, [byte[]](0xEF, 0xBB, 0xBF) + [Text.Encoding]::UTF8.GetBytes($orig))
$before = Snapshot $r
$rows = Run 'Status' $r
Check (($rows | Where-Object Player -eq 'mpv (shinchiro build)').Config -eq $conf) 'shinchiro portable mpv detected with its portable_config'
Run 'Install' $r | Out-Null
$t = Read-PmText $conf
Check $t.Bom 'BOM kept'
Check ($t.Text.StartsWith($script:PmBegin)) 'block at the very top (global section)'
$vpyP = "$($r.Replace('\','/'))/AppData/Local/PushMPC/vsplugin/pushmpc.vpy"; $luaP = $vpyP.Replace('pushmpc.vpy', 'pushmpc.lua')
Check ($t.Text.Contains("scripts-append=$(Get-PmQuoted $luaP)`r`n")) 'scripts-append names pushmpc.lua next to pushmpc.vpy (%n% quoted), CRLF'
Check ($t.Text.Contains("script-opts-append=pushmpc-vpy=$(Get-PmQuoted $vpyP)`r`n")) 'script-opts carry the pushmpc.vpy path'
Check ($t.Text.Contains("script-opts-append=pushmpc-buffered=8`r`n") -and $t.Text.Contains("script-opts-append=pushmpc-concurrent=2`r`n")) 'script-opts carry the frame counts'
Check (-not $t.Text.Contains('vf-append=')) 'no vf= line in mpv.conf (a filter that cannot start would stop all playback)'
foreach ($l in 'hwdec=auto-copy', 'hr-seek-framedrop=no', 'interpolation=no') { Check ($t.Text.Contains("$l`r`n")) "block has $l" }
Check ($t.Text.EndsWith($orig)) 'original content follows unchanged'
Check (Test-Path "$conf.pushmpc-backup") 'backup written'
$once = Hash $conf
Run 'Install' $r | Out-Null
Check ((Hash $conf) -eq $once) 'a second install changes nothing'
Check ((Run 'Status' $r | Where-Object Player -eq 'mpv (shinchiro build)').Installed) 'status: installed'
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'uninstall restores every file byte for byte'
Check (-not (Test-Path "$conf.pushmpc-backup")) 'backup removed after the exact restore'

# 2. no mpv.conf at all (mpv in Program Files without portable_config -> %APPDATA%\mpv)
$r = New-Root; $roots += $r
Fake-Mpv "$r\Program Files\mpv"
$before = Snapshot $r
Run 'Install' $r | Out-Null
$conf = "$r\AppData\Roaming\mpv\mpv.conf"
Check (Test-Path $conf) 'mpv.conf created in %APPDATA%\mpv'
Check (Test-Path "$conf.pushmpc-absent") 'absent marker written'
Run 'Uninstall' $r | Out-Null
Check (-not (Test-Path "$r\AppData\Roaming\mpv")) 'the created folder is gone again'
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'nothing left behind'

# 3. the user edits mpv.conf after the install: the block goes, the edit stays, the backup is kept
$r = New-Root; $roots += $r
Fake-Mpv "$r\Program Files\mpv" -Portable
$conf = "$r\Program Files\mpv\portable_config\mpv.conf"
[IO.File]::WriteAllText($conf, "volume=50`n")
Run 'Install' $r | Out-Null
Check ((Read-PmText $conf).Text.Contains("hwdec=auto-copy`n") -and -not (Read-PmText $conf).Text.Contains("`r`n")) 'LF file gets an LF block'
Add-Content -LiteralPath $conf -Value 'fullscreen=yes' -NoNewline
$res = Run 'Uninstall' $r
$txt = [IO.File]::ReadAllText($conf)
Check ($txt -eq "volume=50`nfullscreen=yes") 'block removed, the later edit kept'
Check (Test-Path "$conf.pushmpc-backup") 'backup kept when the file changed since'
Check (($res | Where-Object Config -eq $conf).Result -match 'changed since') 'uninstall says why the backup stays'

# 4. conflicts: SVP's filter and a later hwdec
$r = New-Root; $roots += $r
Fake-Mpv "$r\Program Files\mpv" -Portable
$conf = "$r\Program Files\mpv\portable_config\mpv.conf"
[IO.File]::WriteAllText($conf, "hwdec=d3d11va`r`nvf=vapoursynth=~~/svp.vpy`r`n[p]`r`nhwdec=nvdec`r`n")
$rows = Run 'Install' $r
$note = ($rows | Where-Object Config -eq $conf).Note
Check ($note -match 'another VapourSynth filter') 'warns about a second VapourSynth filter'
Check ($note -match "hwdec=d3d11va") 'warns about a later global hwdec without copy-back'
Check ($note -notmatch 'nvdec') 'a hwdec inside a profile is not a global conflict'
Run 'Uninstall' $r | Out-Null
Check ([IO.File]::ReadAllText($conf) -eq "hwdec=d3d11va`r`nvf=vapoursynth=~~/svp.vpy`r`n[p]`r`nhwdec=nvdec`r`n") 'conflict case restored exactly'

# 5. SMPlayer (ini with and without the key), SVP's mpv and MPC-QT detection, the PATH entry
$r = New-Root; $roots += $r
New-Item -ItemType Directory "$r\Program Files\SMPlayer\mpv" -Force | Out-Null
[IO.File]::WriteAllText("$r\Program Files\SMPlayer\smplayer.exe", 'fake'); [IO.File]::WriteAllText("$r\Program Files\SMPlayer\mpv\mpv.exe", 'fake')
New-Item -ItemType Directory "$r\AppData\Roaming\SMPlayer" -Force | Out-Null
$ini = "$r\AppData\Roaming\SMPlayer\smplayer.ini"
[IO.File]::WriteAllText($ini, "[%General]`r`nversion=1`r`n`r`n[advanced]`r`nmplayer_additional_options=--volume-max=150`r`nother=1`r`n")
Fake-Mpv "$r\Program Files (x86)\SVP 4\mpv64"
New-Item -ItemType Directory "$r\Program Files\mpc-qt" -Force | Out-Null; [IO.File]::WriteAllText("$r\Program Files\mpc-qt\mpc-qt.exe", 'fake')
[IO.File]::WriteAllText("$r\user-path.txt", 'C:\Tools')
$before = Snapshot $r
$rows = Run 'Status' $r
Check (($rows | Where-Object Player -eq 'SMPlayer').Config -eq $ini) 'SMPlayer found with its ini'
Check (($rows | Where-Object Player -eq 'MPC-QT').Managed -and ($rows | Where-Object Player -eq 'MPC-QT').Config -eq "$r\AppData\Roaming\mpc-qt\settings.json") 'MPC-QT managed through its settings.json'
Check (-not ($rows | Where-Object Player -eq "SVP's mpv").Managed) "SVP's mpv detected and left alone"
Check (-not ($rows | Where-Object { $_.Player -like 'mpv*' -and $_.Exe -like '*SMPlayer*' })) "SMPlayer's own mpv is not a separate mpv.conf target"
Run 'Install' $r @{ RuntimeOnPath = $true } | Out-Null
$line = (Get-Content $ini | Where-Object { $_ -like 'mplayer_additional_options=*' })
Check ($line -like 'mplayer_additional_options=--volume-max=150 --scripts-append=*pushmpc.lua --script-opts-append=pushmpc-vpy=*--hwdec=auto-copy --hr-seek-framedrop=no --interpolation=no') 'SMPlayer options appended after the user''s'
Check ([IO.File]::ReadAllText("$r\user-path.txt") -eq "C:\Tools;$r\AppData\Local\PushMPC\vapoursynth") 'runtime folder added to the user PATH'
Check (-not (Test-Path "$r\Program Files (x86)\SVP 4\mpv64\portable_config")) "SVP's mpv untouched"
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'SMPlayer ini and PATH restored byte for byte'
# an ini without the key
[IO.File]::WriteAllText($ini, "[advanced]`r`nother=1`r`n")
$before = Snapshot $r
Run 'Install' $r | Out-Null
Check ((Get-Content $ini) -contains 'other=1' -and ((Get-Content $ini) | Where-Object { $_ -like 'mplayer_additional_options=--scripts-append*' })) 'key added to an existing [advanced]'
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'key removed again exactly'

# 6. -WhatIf writes nothing
$r = New-Root; $roots += $r
Fake-Mpv "$r\Program Files\mpv" -Portable
[IO.File]::WriteAllText("$r\Program Files\mpv\portable_config\mpv.conf", "volume=50`r`n")
$before = Snapshot $r
Invoke-PmMpvIntegration -Action Install -Root $r -WhatIf | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) '-WhatIf changes nothing'
Check (-not (Test-Path "$r\AppData\Local\PushMPC\mpv-integration.json")) '-WhatIf writes no state file'

# 7. a script path with ']' uses mpv's %n% quoting; config values with spaces are %n% quoted too
Check ((Get-PmQuoted 'C:/My Videos/x.lua') -eq '%18%C:/My Videos/x.lua' -and (Get-PmQuoted 'C:/a/b.lua') -eq 'C:/a/b.lua') 'config values: plain when simple, %n% quoted otherwise'
Check ((Get-PmVfOption 'C:\a]b\pushmpc.vpy' 4 2) -eq "@pushmpc:vapoursynth=file=%$('C:/a]b/pushmpc.vpy'.Length)%C:/a]b/pushmpc.vpy:buffered-frames=4:concurrent-frames=2") "a ']' in the path is length-quoted"

# 8. mpv.net: installed (user config folder) and portable (portable_config next to mpvnet.exe)
$r = New-Root; $roots += $r
New-Item -ItemType Directory "$r\AppData\Local\Programs\mpv.net" -Force | Out-Null; [IO.File]::WriteAllText("$r\AppData\Local\Programs\mpv.net\mpvnet.exe", 'fake')
New-Item -ItemType Directory "$r\AppData\Roaming\mpv.net" -Force | Out-Null
$conf = "$r\AppData\Roaming\mpv.net\mpv.conf"; [IO.File]::WriteAllText($conf, "# mpv.net`r`nkeep-open=yes`r`n")
$portDir = "$r\Tools\mpvnet-portable"; New-Item -ItemType Directory "$portDir\portable_config" -Force | Out-Null; [IO.File]::WriteAllText("$portDir\mpvnet.exe", 'fake')
$before = Snapshot $r
$rows = Run 'Status' $r @{ MpvExe = @("$portDir\mpvnet.exe") }
Check (@($rows | Where-Object Player -eq 'mpv.net').Count -eq 2) 'both mpv.net installs found'
Check (($rows | Where-Object { $_.Player -eq 'mpv.net' -and $_.Exe -like '*Programs*' }).Config -eq $conf) 'installed mpv.net uses %APPDATA%\mpv.net\mpv.conf'
Check (($rows | Where-Object { $_.Player -eq 'mpv.net' -and $_.Exe -like '*portable*' }).Config -eq "$portDir\portable_config\mpv.conf") 'portable mpv.net uses its portable_config'
Run 'Install' $r @{ MpvExe = @("$portDir\mpvnet.exe") } | Out-Null
Check ((Read-PmText $conf).Text.StartsWith($script:PmBegin) -and (Read-PmText $conf).Text.EndsWith("keep-open=yes`r`n")) 'mpv.net mpv.conf gets the block on top'
Check (Test-Path "$portDir\portable_config\mpv.conf") 'portable mpv.net mpv.conf created'
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'mpv.net restored byte for byte'

# 9. MPC-QT with an existing settings.json (options file off), then with the user's own options file on
$r = New-Root; $roots += $r
New-Item -ItemType Directory "$r\Program Files\mpc-qt" -Force | Out-Null; [IO.File]::WriteAllText("$r\Program Files\mpc-qt\mpc-qt.exe", 'fake')
New-Item -ItemType Directory "$r\AppData\Roaming\mpc-qt" -Force | Out-Null
$sj = "$r\AppData\Roaming\mpc-qt\settings.json"
$origJson = "{`n    `"playerOpenMode`": 0,`n    `"tweaksMpvOptionsChkBox`": false,`n    `"tweaksMpvOptionsFileChkBox`": false,`n    `"tweaksMpvOptionsFilePath`": `"`"`n}`n"
[IO.File]::WriteAllText($sj, $origJson)
$before = Snapshot $r
Run 'Install' $r | Out-Null
$j = Get-Content $sj -Raw | ConvertFrom-Json
Check ($j.tweaksMpvOptionsFileChkBox -eq $true -and $j.tweaksMpvOptionsFilePath -eq "$r\AppData\Local\PushMPC\mpc-qt-mpv.conf".Replace('\', '/')) 'MPC-QT options file on and pointed at PushMPC''s own file'
Check ($j.playerOpenMode -eq 0) 'other MPC-QT settings kept'
Check ((Read-PmText "$r\AppData\Local\PushMPC\mpc-qt-mpv.conf").Text -match 'vf-append=@pushmpc:vapoursynth') 'own options file has the block'
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'MPC-QT settings.json restored byte for byte'
# changed by MPC-QT after the install: only our two values go back
Run 'Install' $r | Out-Null
$j = Get-Content $sj -Raw | ConvertFrom-Json; $j.playerOpenMode = 2; [IO.File]::WriteAllText($sj, ($j | ConvertTo-Json))
Run 'Uninstall' $r | Out-Null
$j = Get-Content $sj -Raw | ConvertFrom-Json
Check ($j.playerOpenMode -eq 2 -and $j.tweaksMpvOptionsFileChkBox -eq $false -and $j.tweaksMpvOptionsFilePath -eq '') 'MPC-QT: later changes kept, our values put back'
Check (-not (Test-Path "$r\AppData\Local\PushMPC\mpc-qt-mpv.conf")) 'own options file removed'
# the user's own options file
$userOpts = "$r\User\my-mpv-opts.conf"; New-Item -ItemType Directory "$r\User" -Force | Out-Null; [IO.File]::WriteAllText($userOpts, "volume=80`n")
[IO.File]::WriteAllText($sj, "{`n    `"tweaksMpvOptionsFileChkBox`": true,`n    `"tweaksMpvOptionsFilePath`": `"$($userOpts.Replace('\', '/'))`"`n}`n")
$before = Snapshot $r
Run 'Install' $r | Out-Null
Check ((Read-PmText $userOpts).Text.StartsWith($script:PmBegin)) 'block goes into the user''s own MPC-QT options file'
Check ((Get-Content $sj -Raw).Contains('my-mpv-opts.conf')) 'settings.json left pointing at the user''s file'
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'user''s MPC-QT options file restored byte for byte'

# 10. Jellyfin MPV Shim and Plex-MPV-Shim: external mpv + block; without an mpv: left alone
$r = New-Root; $roots += $r
New-Item -ItemType Directory "$r\AppData\Roaming\jellyfin-mpv-shim", "$r\AppData\Roaming\plex-mpv-shim" -Force | Out-Null
[IO.File]::WriteAllText("$r\AppData\Roaming\jellyfin-mpv-shim\conf.json", "{`n    `"mpv_ext`": false,`n    `"mpv_ext_path`": null,`n    `"player_name`": `"htpc`"`n}")
[IO.File]::WriteAllText("$r\AppData\Roaming\plex-mpv-shim\conf.json", "{`"mpv_ext`": false}")
$before = Snapshot $r
$rows = Run 'Install' $r
Check (($rows | Where-Object Player -eq 'Jellyfin MPV Shim').Result -eq 'skipped') 'shim left alone without a VapourSynth-capable mpv'
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'nothing written for the shims without mpv'
Run 'Uninstall' $r | Out-Null
Fake-Mpv "$r\Program Files\mpv" -Shinchiro
$before = Snapshot $r
Run 'Install' $r | Out-Null
$j = Get-Content "$r\AppData\Roaming\jellyfin-mpv-shim\conf.json" -Raw | ConvertFrom-Json
Check ($j.mpv_ext -eq $true -and $j.mpv_ext_path -eq "$r\Program Files\mpv\mpv.exe" -and $j.player_name -eq 'htpc') 'Jellyfin shim: external mpv set, other values kept'
Check ((Read-PmText "$r\AppData\Roaming\jellyfin-mpv-shim\mpv.conf").Text -match 'scripts-append=.*pushmpc\.lua') 'Jellyfin shim mpv.conf has the block'
Check ((Get-Content "$r\AppData\Roaming\plex-mpv-shim\conf.json" -Raw | ConvertFrom-Json).mpv_ext -eq $true) 'Plex shim: external mpv set'
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'shims restored byte for byte'

# 11. Kodi playercorefactory.xml: absent, existing with <players>, existing without, edited after the install
$r = New-Root; $roots += $r
Fake-Mpv "$r\Program Files\mpv" -Shinchiro
New-Item -ItemType Directory "$r\Program Files\Kodi" -Force | Out-Null; [IO.File]::WriteAllText("$r\Program Files\Kodi\kodi.exe", 'fake')
New-Item -ItemType Directory "$r\AppData\Roaming\Kodi\userdata" -Force | Out-Null
$xml = "$r\AppData\Roaming\Kodi\userdata\playercorefactory.xml"
$before = Snapshot $r
$rows = Run 'Install' $r
Check (($rows | Where-Object Player -eq 'Kodi').Result -eq 'installed') 'Kodi found and installed'
$x = [xml](Get-Content $xml -Raw)
Check ($x.playercorefactory.players.player.name -eq 'PushMPC mpv' -and $x.playercorefactory.players.player.filename -eq "$r\Program Files\mpv\mpv.exe") 'Kodi: external player = the mpv found'
Check ($x.playercorefactory.rules.action -eq 'prepend' -and $x.playercorefactory.rules.rule.player -eq 'PushMPC mpv') 'Kodi: prepend rule for video'
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'Kodi: created file removed again'
$userXml = "<playercorefactory>`r`n  <players>`r`n    <player name=`"VLC`" type=`"ExternalPlayer`" audio=`"false`" video=`"true`">`r`n      <filename>C:\vlc.exe</filename>`r`n    </player>`r`n  </players>`r`n  <rules action=`"append`">`r`n    <rule protocols=`"rtmp`" player=`"VLC`"/>`r`n  </rules>`r`n</playercorefactory>`r`n"
[IO.File]::WriteAllText($xml, $userXml)
$before = Snapshot $r
Run 'Install' $r | Out-Null
$x = [xml](Get-Content $xml -Raw)
Check (@($x.playercorefactory.players.player).Count -eq 2 -and @($x.playercorefactory.players.player)[0].name -eq 'PushMPC mpv') 'Kodi: our player first in the user''s <players>, theirs kept'
Check (@($x.playercorefactory.rules).Count -eq 2) 'Kodi: our prepend rules element added next to theirs'
Run 'Install' $r | Out-Null
Check (@(([xml](Get-Content $xml -Raw)).playercorefactory.players.player).Count -eq 2) 'Kodi: a second install adds nothing'
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'Kodi: user file restored byte for byte'
[IO.File]::WriteAllText($xml, "<?xml version=`"1.0`"?>`n<playercorefactory>`n</playercorefactory>`n")
$before = Snapshot $r
Run 'Install' $r | Out-Null
Check (([xml](Get-Content $xml -Raw)).playercorefactory.players.player.name -eq 'PushMPC mpv') 'Kodi: <players> created when missing'
(Get-Content $xml -Raw).Replace('</playercorefactory>', "<!-- mine -->`n</playercorefactory>") | Set-Content $xml -NoNewline
Run 'Uninstall' $r | Out-Null
$t = Get-Content $xml -Raw
Check ($t -notmatch 'PushMPC' -and $t -match '<!-- mine -->') 'Kodi: later edits kept, our parts removed'

# 13. the user PATH comes back exactly (a trailing ';' included)
$r = New-Root; $roots += $r
Fake-Mpv "$r\Program Files\mpv"
[IO.File]::WriteAllText("$r\user-path.txt", 'C:\Tools;C:\Other;')
Run 'Install' $r @{ RuntimeOnPath = $true } | Out-Null
Check ([IO.File]::ReadAllText("$r\user-path.txt") -eq "C:\Tools;C:\Other;$r\AppData\Local\PushMPC\vapoursynth") 'runtime appended after a trailing separator'
Run 'Uninstall' $r | Out-Null
Check ([IO.File]::ReadAllText("$r\user-path.txt") -eq 'C:\Tools;C:\Other;') 'user PATH restored exactly, trailing separator kept'
Run 'Install' $r @{ RuntimeOnPath = $true } | Out-Null
Run 'Install' $r @{ RuntimeOnPath = $true; PartsDir = "$r\Own" } | Out-Null
Check ([IO.File]::ReadAllText("$r\user-path.txt") -eq "C:\Tools;C:\Other;$r\Own\vapoursynth") 'another install folder: its runtime takes the place of the old entry'
Run 'Uninstall' $r | Out-Null
Check ([IO.File]::ReadAllText("$r\user-path.txt") -eq 'C:\Tools;C:\Other;') 'and the user PATH comes back exactly'
# 14. Jellyfin Desktop: one mpv.conf per profile
$r = New-Root; $roots += $r
$jp = "$r\AppData\Local\Jellyfin Desktop\profiles"; New-Item -ItemType Directory "$jp\abc123", "$jp\def456" -Force | Out-Null
[IO.File]::WriteAllText("$jp\def456\mpv.conf", "sub-auto=fuzzy`r`n")
$before = Snapshot $r
$rows = Run 'Install' $r
Check (@($rows | Where-Object { $_.Player -like 'Jellyfin Desktop*' -and $_.Result -eq 'installed' }).Count -eq 2) 'Jellyfin Desktop: both profiles installed'
Check ((Read-PmText "$jp\abc123\mpv.conf").Text.StartsWith($script:PmBegin) -and (Read-PmText "$jp\def456\mpv.conf").Text.EndsWith("sub-auto=fuzzy`r`n")) 'Jellyfin Desktop: block on top of each profile mpv.conf'
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'Jellyfin Desktop restored byte for byte'
# 15. mpv cannot start VapourSynth (self-test fails): nothing is written for it, nor for Kodi which would start it
$r = New-Root; $roots += $r
Fake-Mpv "$r\Program Files\mpv" -Shinchiro
New-Item -ItemType Directory "$r\Program Files\Kodi" -Force | Out-Null; [IO.File]::WriteAllText("$r\Program Files\Kodi\kodi.exe", 'fake')
[IO.File]::WriteAllText("$r\user-path.txt", 'C:\Tools')
$env:PUSHMPC_VSTEST_RESULT = '1'
$before = Snapshot $r
$rows = Run 'Install' $r
$env:PUSHMPC_VSTEST_RESULT = ''
Check (($rows | Where-Object Player -eq 'mpv (shinchiro build)').Result -eq 'skipped' -and ($rows | Where-Object Player -eq 'mpv (shinchiro build)').Note -match 'refuse to play') 'failing VapourSynth: mpv skipped with the reason'
Check (($rows | Where-Object Player -eq 'Kodi').Result -eq 'skipped') 'failing VapourSynth: Kodi (which starts that mpv) skipped'
Check (-not (Test-Path "$r\AppData\Roaming\mpv\mpv.conf")) 'failing VapourSynth: no mpv.conf written'
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'failing VapourSynth: nothing left behind'
# 16. Plex for Windows / Plex HTPC tier A: gate on the libmpv's strings and the GPU; block = pushmpc.lua in vsr mode
$r = New-Root; $roots += $r
New-Item -ItemType Directory "$r\Program Files\Plex\Plex", "$r\Program Files\Plex\Plex HTPC", "$r\AppData\Local\Plex" -Force | Out-Null
[IO.File]::WriteAllText("$r\Program Files\Plex\Plex\libmpv-2.dll", 'MZ ... d3d11vpp ... scaling-mode ... mp.options ...')
[IO.File]::WriteAllText("$r\Program Files\Plex\Plex HTPC\libmpv-2.dll", 'MZ ... old libmpv ...')
[IO.File]::WriteAllText("$r\AppData\Local\Plex\mpv.conf", "glsl-shaders-append=C:/x.glsl`r`n")
$env:PUSHMPC_GPU_VENDOR = 'NVIDIA GeForce RTX 5090'
$before = Snapshot $r
$rows = Run 'Install' $r
$pc = "$r\AppData\Local\Plex\mpv.conf"; $pt = (Read-PmText $pc).Text
Check (($rows | Where-Object Player -eq 'Plex for Windows').Result -eq 'installed') 'Plex for Windows (new libmpv, NVIDIA): installed'
Check ($pt -match 'script-opts-append=pushmpc-mode=vsr' -and $pt -match 'pushmpc-scaling=nvidia' -and $pt -match 'scripts-append=.*pushmpc\.lua' -and $pt -notmatch 'vf-append' -and $pt.EndsWith("glsl-shaders-append=C:/x.glsl`r`n")) 'Plex: VSR through pushmpc.lua, the user''s lines kept'
Check (($rows | Where-Object Player -eq 'Plex HTPC').Result -eq 'skipped' -and ($rows | Where-Object Player -eq 'Plex HTPC').Note -match 'Lua') 'Plex HTPC with a libmpv without Lua: not changed, says why'
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'Plex: restored byte for byte'
$env:PUSHMPC_GPU_VENDOR = 'AMD Radeon RX 9070'
$rows = Run 'Status' $r
Check (-not ($rows | Where-Object Player -eq 'Plex for Windows').Managed) 'Plex with an AMD GPU: not changed (no d3d11vpp super resolution)'
$env:PUSHMPC_GPU_VENDOR = ''
# 16b. Plex with PushMPC's proxy avfilter-8.dll (avfilter-8-plex.dll next to it): left to that installer, no block here
$env:PUSHMPC_GPU_VENDOR = 'NVIDIA GeForce RTX 5090'
[IO.File]::WriteAllText("$r\Program Files\Plex\Plex\avfilter-8-plex.dll", 'MZ')
$before = Snapshot $r
$rows = Run 'Install' $r
Check (($rows | Where-Object Player -eq 'Plex for Windows').Result -eq 'skipped' -and -not ((Read-PmText $pc).Text -match 'PushMPC managed')) 'Plex with the proxy: mpv.conf left to the proxy installer'
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'Plex with the proxy: nothing changed'
$env:PUSHMPC_GPU_VENDOR = ''
# 17. ArtCNN shader fallback by GPU tier (vsplugin\shaders next to pushmpc.vpy)
$r = New-Root; $roots += $r
Fake-Mpv "$r\Program Files\mpv"
$sd = "$r\AppData\Local\PushMPC\vsplugin\shaders"; New-Item -ItemType Directory $sd -Force | Out-Null
foreach ($m in 'C4F16', 'C4F32') { [IO.File]::WriteAllText("$sd\ArtCNN_${m}_fragment.glsl", "//!HOOK LUMA") }
$conf = "$r\AppData\Roaming\mpv\mpv.conf"
foreach ($c in @(@{ G = 'AMD Radeon RX 7800 XT'; V = 'C4F32'; W = 'always' }, @{ G = 'Intel(R) UHD Graphics 770'; V = 'C4F16'; W = 'always' }, @{ G = 'NVIDIA GeForce RTX 4070'; V = 'C4F32'; W = 'fallback' })) {
    $env:PUSHMPC_GPU_VENDOR = $c.G
    Run 'Install' $r | Out-Null
    $tx = (Read-PmText $conf).Text
    Check ($tx -match "pushmpc-shaders=.*ArtCNN_$($c.V)_fragment\.glsl" -and $tx -match "pushmpc-shaders-when=$($c.W)") "shaders: $($c.G) -> $($c.V), $($c.W)"
    Run 'Uninstall' $r | Out-Null
}
Check (-not (Test-Path $conf)) 'shaders: uninstall leaves no mpv.conf'
# Plex with Lua but no scaling-mode: ArtCNN shaders instead of d3d11vpp
New-Item -ItemType Directory "$r\Program Files\Plex\Plex" -Force | Out-Null
[IO.File]::WriteAllText("$r\Program Files\Plex\Plex\libmpv-2.dll", 'MZ ... d3d11vpp ... mp.options ... mpv 0.38.0')
$env:PUSHMPC_GPU_VENDOR = 'AMD Radeon RX 7800 XT'
$before = Snapshot $r
$rows = Run 'Install' $r
$pt = (Read-PmText "$r\AppData\Local\Plex\mpv.conf").Text
Check (($rows | Where-Object Player -eq 'Plex for Windows').Result -eq 'installed' -and $pt -match 'pushmpc-scaling=\r?\n' -and $pt -match 'ArtCNN_C4F32') 'Plex 0.38 without scaling-mode: ArtCNN shaders'
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'Plex shaders: restored byte for byte'
$env:PUSHMPC_GPU_VENDOR = ''
# 12. Stremio detected, not changed
$r = New-Root; $roots += $r
New-Item -ItemType Directory "$r\AppData\Local\Programs\Stremio" -Force | Out-Null; [IO.File]::WriteAllText("$r\AppData\Local\Programs\Stremio\stremio-shell-ng.exe", 'fake')
$sx = "$r\AppData\Local\Programs\Stremio\stremio-shell-ng.exe"
[IO.File]::WriteAllText("$sx.version.txt", '5.0.27')
$rows = Run 'Status' $r
Check ((($rows | Where-Object Player -eq 'Stremio').Managed -eq $false) -and (($rows | Where-Object Player -eq 'Stremio').Note -match '5\.0\.28')) 'Stremio before 5.0.28: explained, not changed'
# 5.0.28: no config file chosen -> PushMPC's own file, set in mpv-config.txt (no line end), restored exactly
[IO.File]::WriteAllText("$sx.version.txt", '5.0.28')
New-Item -ItemType Directory "$r\AppData\Roaming\Stremio" -Force | Out-Null
$before = Snapshot $r
$rows = Run 'Install' $r
$txt = "$r\AppData\Roaming\Stremio\mpv-config.txt"; $own = "$r\AppData\Local\PushMPC\stremio\mpv.conf"
Check (($rows | Where-Object Player -eq 'Stremio').Result -eq 'installed') 'Stremio 5.0.28 installed'
Check ((Test-Path $txt) -and [IO.File]::ReadAllText($txt) -eq $own) 'mpv-config.txt names PushMPC''s own file, no line end'
Check ((Read-PmText $own).Text -match 'scripts-append=.*pushmpc\.lua' -and (Read-PmText $own).Text -notmatch 'vf-append') 'Stremio config: the script, no vf line'
Check ((Read-PmText $own).Text -match '(?m)^script-opts-append=pushmpc-host-vf=yes\r?$') 'Stremio config: it writes the filter list itself'
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'Stremio: mpv-config.txt and the own file gone again'
# the user's own config file: the block goes there, the setting stays
$uconf = "$r\User\stremio-mine.conf"; New-Item -ItemType Directory "$r\User" -Force | Out-Null; [IO.File]::WriteAllText($uconf, "volume=90`n")
[IO.File]::WriteAllText($txt, $uconf)
$before = Snapshot $r
Run 'Install' $r | Out-Null
Check ([IO.File]::ReadAllText($txt) -eq $uconf -and (Read-PmText $uconf).Text.StartsWith($script:PmBegin)) 'Stremio: block in the user''s config file, setting unchanged'
Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'Stremio: user''s config file restored byte for byte'
# 18. what the user changes between two installs is theirs at the uninstall, and nothing of ours is left; without a change every byte comes back
$r = New-Root; $roots += $r
$sj = "$r\AppData\Roaming\mpc-qt\settings.json"; $cj = "$r\AppData\Roaming\jellyfin-mpv-shim\conf.json"; $ini = "$r\AppData\Roaming\SMPlayer\smplayer.ini"; $txt = "$r\AppData\Roaming\Stremio\mpv-config.txt"
$own = "$r\User\mine.conf"; $ownJson = $own.Replace('\', '/')
Fake-Mpv "$r\Program Files\mpv" -Shinchiro
foreach ($d in "$r\Program Files\mpc-qt", "$r\Program Files\SMPlayer\mpv", "$r\AppData\Local\Programs\Stremio", "$r\User", (Split-Path $sj), (Split-Path $cj), (Split-Path $ini), (Split-Path $txt)) { New-Item -ItemType Directory $d -Force | Out-Null }
foreach ($x in "$r\Program Files\mpc-qt\mpc-qt.exe", "$r\Program Files\SMPlayer\smplayer.exe", "$r\Program Files\SMPlayer\mpv\mpv.exe", "$r\AppData\Local\Programs\Stremio\stremio-shell-ng.exe") { [IO.File]::WriteAllText($x, 'fake') }
[IO.File]::WriteAllText("$r\AppData\Local\Programs\Stremio\stremio-shell-ng.exe.version.txt", '5.0.28')
function Edit-Json([string]$p, [hashtable]$v) { $j = Get-Content $p -Raw | ConvertFrom-Json; foreach ($k in $v.Keys) { $j.$k = $v[$k] }; [IO.File]::WriteAllText($p, ($j | ConvertTo-Json)) }
function Start-Theirs {
    [IO.File]::WriteAllText($sj, "{`n    `"playerOpenMode`": 0,`n    `"tweaksMpvOptionsFileChkBox`": false,`n    `"tweaksMpvOptionsFilePath`": `"`"`n}`n"); [IO.File]::WriteAllText($cj, "{`"mpv_ext`": false,  `"mpv_ext_path`": null, `"player_name`": `"htpc`"}")
    [IO.File]::WriteAllText($ini, "[advanced]`r`nmplayer_additional_options=--volume-max=150`r`n"); Remove-Item $txt -ErrorAction SilentlyContinue; [IO.File]::WriteAllText($own, "volume=80`n")
}
Start-Theirs; $before = Snapshot $r
Run 'Install' $r | Out-Null; Run 'Install' $r | Out-Null; Run 'Uninstall' $r | Out-Null
Check ((Compare-Object $before (Snapshot $r)) -eq $null) 'two installs, no change: every byte back'
$cases = @(
    @{ n = 'other settings of the same files'; edit = { Edit-Json $sj @{ playerOpenMode = 2 }; Edit-Json $cj @{ player_name = 'den' }; [IO.File]::WriteAllText($ini, [IO.File]::ReadAllText($ini).Replace('options=', 'options=--fs ')) }
       ok = { $q = Get-Content $sj -Raw | ConvertFrom-Json; $c = Get-Content $cj -Raw | ConvertFrom-Json; "$($q.playerOpenMode) $($q.tweaksMpvOptionsFileChkBox) [$($q.tweaksMpvOptionsFilePath)] $($c.player_name) $($c.mpv_ext) [$($c.mpv_ext_path)] $((Get-Content $ini)[1])" }
       want = '2 False [] den False [] mplayer_additional_options=--fs --volume-max=150' },
    @{ n = 'the very settings we set'; edit = { Edit-Json $sj @{ tweaksMpvOptionsFilePath = $ownJson }; Edit-Json $cj @{ mpv_ext_path = 'C:\mine\mpv.exe' }; [IO.File]::WriteAllText($txt, $own) }
       ok = { $q = Get-Content $sj -Raw | ConvertFrom-Json; $c = Get-Content $cj -Raw | ConvertFrom-Json; "$($q.tweaksMpvOptionsFileChkBox) $($q.tweaksMpvOptionsFilePath -eq $ownJson) $($c.mpv_ext) $($c.mpv_ext_path) $([IO.File]::ReadAllText($txt) -eq $own) $([IO.File]::ReadAllText($own).Trim())" }
       want = 'True True True C:\mine\mpv.exe True volume=80' })
foreach ($c in $cases) {
    foreach ($times in 1, 2) {
        Start-Theirs; Run 'Install' $r | Out-Null; & $c.edit
        if ($times -eq 2) { Run 'Install' $r | Out-Null; Run 'Install' $r | Out-Null }
        Run 'Uninstall' $r | Out-Null; $got = & $c.ok
        Check ($got -ceq $c.want) "changed after $(if ($times -eq 2) { 'the first of three installs' } else { 'the install' }), $($c.n): $got"
        $left = @(Get-ChildItem -LiteralPath $r -Recurse -File -Force | Where-Object { $_.Name -notlike '*.pushmpc-backup' -and [IO.File]::ReadAllText($_.FullName) -match 'PushMPC managed|pushmpc\.lua|mpc-qt-mpv|stremio\\mpv\.conf' } | ForEach-Object Name)
        Check (-not $left.Count) "and nothing of ours is left ($($c.n)) $left"
        Get-ChildItem -LiteralPath $r -Recurse -File -Force -Filter '*.pushmpc-*' | Remove-Item
    }
}
# a record from before, whose second install had taken the changed file for ours
Start-Theirs; Run 'Install' $r | Out-Null; Edit-Json $sj @{ playerOpenMode = 2 }
$s = Get-Content "$sj.pushmpc-backup.json" -Raw | ConvertFrom-Json; [IO.File]::WriteAllText("$sj.pushmpc-backup.json", (@{ old = $s.old; written = (Hash $sj) } | ConvertTo-Json -Depth 8))
Run 'Uninstall' $r | Out-Null; $q = Get-Content $sj -Raw | ConvertFrom-Json
Check ($q.playerOpenMode -eq 2 -and $q.tweaksMpvOptionsFileChkBox -eq $false -and $q.tweaksMpvOptionsFilePath -eq '') 'an older record that took the change for ours: the change is kept'
# MPC-QT with an options file of the user's own, installed twice
[IO.File]::WriteAllText($sj, "{`n    `"tweaksMpvOptionsFileChkBox`": true,`n    `"tweaksMpvOptionsFilePath`": `"$ownJson`"`n}`n"); Get-ChildItem -LiteralPath $r -Recurse -File -Force -Filter '*.pushmpc-*' | Remove-Item
$before = Snapshot $r; $got = try { Run 'Install' $r | Out-Null; Run 'Install' $r | Out-Null; Run 'Uninstall' $r | Out-Null; '' } catch { "$_" }
Check (-not $got -and (Compare-Object $before (Snapshot $r)) -eq $null) "MPC-QT with the user's own options file, installed twice: every byte back $got"
# ... which they then switch off: PushMPC's own file is set at the next install, and one uninstall takes both ways back
Run 'Install' $r | Out-Null; Edit-Json $sj @{ tweaksMpvOptionsFileChkBox = $false }; $want = Get-Content $sj -Raw | ConvertFrom-Json | ConvertTo-Json; Run 'Install' $r | Out-Null
Check ((Get-Content $sj -Raw).Contains('mpc-qt-mpv.conf')) 'MPC-QT, the user''s own options file switched off: PushMPC''s own one is set'
Run 'Uninstall' $r | Out-Null
Check ((Get-Content $sj -Raw | ConvertFrom-Json | ConvertTo-Json) -ceq $want -and [IO.File]::ReadAllText($own) -ceq "volume=80`n") 'and one uninstall gives the switch, the path and their file back'
Check (-not (Get-ChildItem -LiteralPath $r -Recurse -File -Force -Filter '*mpc-qt-mpv.conf*') -and -not (Test-Path "$sj.pushmpc-backup.json")) 'and nothing of ours is left'
# a write that comes to nothing (a folder stands where the new file would be written, as a full disk would) leaves the player's file, its backup and our record whole, and the next uninstall finishes
$r = New-Root; $roots += $r; $f = "$r\mpv.conf"; [IO.File]::WriteAllText($f, "volume=80`n"); $was = Hash $f
Install-PmMpvConf $f "$($script:PmBegin)`nx=1`n$($script:PmEnd)`n" | Out-Null; $ours = Hash $f; New-Item -ItemType Directory "$f.pushmpc-new" | Out-Null
$got = try { Uninstall-PmMpvConf $f | Out-Null; '' } catch { "$_" }
Check ($got -and (Hash $f) -eq $ours -and (Hash "$f.pushmpc-backup") -eq $was) 'an uninstall that cannot write says so: mpv.conf and its backup are as they were'
Remove-Item -LiteralPath "$f.pushmpc-new"; Uninstall-PmMpvConf $f | Out-Null
Check ((Hash $f) -eq $was -and -not (Get-ChildItem -LiteralPath $r -Filter '*.pushmpc-*')) 'and the next one gives the file back, byte for byte'
$real = "$r\real.conf"; [IO.File]::WriteAllText($real, 'a'); $made = try { New-Item -ItemType SymbolicLink -Path "$r\link.conf" -Target $real -ErrorAction Stop } catch { $null }   # Windows lets not everybody make one
if ($made) { Write-PmText "$r\link.conf" 'b' $false; Check ([IO.File]::ReadAllText($real) -eq 'b' -and (Get-Item -LiteralPath "$r\link.conf").LinkType -eq 'SymbolicLink') 'a linked file is written where it lies, and the link stays one' }
foreach ($x in $roots) { Remove-Item -LiteralPath $x -Recurse -Force -ErrorAction SilentlyContinue }
Write-Host "mpv-integration tests: $script:pass passed, $script:fail failed"
exit $(if ($script:fail) { 1 } else { 0 })
