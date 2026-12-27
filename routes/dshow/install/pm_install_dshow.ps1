# PushMPC Setup's DirectShow part: MPC-HC, MPC-BE and PotPlayer (their settings, the filter's registration).
# Loaded by pushmpc-install.ps1 (pm_names.ps1 $PmShip.app); runs in its scope, reads its parameters.

# a player's settings key: its setup row's regRoot (or another key column) under -PlayerRegRoot (HKCU:, or a test key)
function Get-PlayerRegRoot([string]$id, [string]$col = 'regRoot') { Join-Path $PlayerRegRoot ($PmSetupSteps | Where-Object { $_.id -eq $id }).$col }# ------------------------------------------------------------------------------------------------ MPC-HC
$MpcFiltersKey = Join-Path (Get-PlayerRegRoot 'mpc-hc') 'Filters\x64'
function Get-MpcEntries {
    if (-not (Test-Path $MpcFiltersKey)) { return @() }
    @(Get-ChildItem $MpcFiltersKey | Where-Object { $_.PSChildName -match '^\d{4}$' } | ForEach-Object { [pscustomobject]@{ Key = $_.PSPath; Name = $_.PSChildName; Props = (Get-ItemProperty $_.PSPath) } })
}
function Set-MpcHcEntry($state) {
    if ($NoMpcHc) { Info 'MPC-HC: left out, as chosen'; return }
    foreach ($ini in @((Join-Path $env:APPDATA 'MPC-HC\mpc-hc64.ini'), (Join-Path ${env:ProgramFiles} 'MPC-HC\mpc-hc64.ini'))) {
        if (Test-Path $ini) { Warn "MPC-HC keeps its settings in $ini (INI mode): add PushMPC Filter in Options > External Filters by hand (Prefer)." ; return }
    }
    $entries = Get-MpcEntries
    $ours = $entries | Where-Object { $_.Props.CLSID -eq $FilterClsid } | Select-Object -First 1
    if ($ours) { $key = $ours.Key; $name = $ours.Name; Info "MPC-HC External Filters: updating entry $name" }
    else {
        $n = 0; while ($entries | Where-Object { $_.Name -eq ('{0:D4}' -f $n) }) { $n++ }
        $name = '{0:D4}' -f $n; $key = Join-Path $MpcFiltersKey $name
        Info "MPC-HC External Filters: adding entry $name"
    }
    $types = @('{73646976-0000-0010-8000-00AA00389B71}', '{3231564E-0000-0010-8000-00AA00389B71}', '{73646976-0000-0010-8000-00AA00389B71}', '{30313050-0000-0010-8000-00AA00389B71}')
    if ($DryRun) { Dry "would write $key (PushMPC Filter, Prefer, NV12/P010)" }
    else {
        # MPC-HC's Filters keys this entry creates: uninstall removes them again while they are empty
        $made = @(@((Split-Path $MpcFiltersKey), $MpcFiltersKey) | Where-Object { -not (Test-Path $_) })
        if ($made.Count -and -not (Get-StateValue $state 'mpcCreatedKeys')) { Set-StateValue $state 'mpcCreatedKeys' ($made -join '|'); Write-State $state }   # on disk before the keys are made
        if (Test-Path -LiteralPath $key) { Remove-Item -LiteralPath $key -Recurse -Force }   # our own entry: rewritten whole
        New-RegKey $key
        New-ItemProperty $key -Name SourceType -PropertyType DWord -Value 0 -Force | Out-Null
        New-ItemProperty $key -Name Enabled -PropertyType DWord -Value 1 -Force | Out-Null
        New-ItemProperty $key -Name Name -PropertyType String -Value 'PushMPC Filter' -Force | Out-Null
        New-ItemProperty $key -Name CLSID -PropertyType String -Value $FilterClsid -Force | Out-Null
        New-ItemProperty $key -Name DisplayName -PropertyType String -Value "@device:sw:{083863F1-70DE-11D0-BD40-00A0C911CE86}\$FilterClsid" -Force | Out-Null
        for ($i = 0; $i -lt $types.Count; $i++) {
            New-ItemProperty $key -Name ('org{0:D4}' -f $i) -PropertyType String -Value $types[$i] -Force | Out-Null
            New-ItemProperty $key -Name ('mod{0:D4}' -f $i) -PropertyType String -Value $types[$i] -Force | Out-Null
        }
        New-ItemProperty $key -Name LoadType -PropertyType DWord -Value 0 -Force | Out-Null      # Prefer
        New-ItemProperty $key -Name Merit -PropertyType DWord -Value 0x00200001 -Force | Out-Null
    }
    # SVP's VapourSynth filter interpolates too: frame generation twice would stack. Disabled here (and noted), and
    # enabled again by uninstall only if this installer disabled it.
    $vs = $entries | Where-Object { $_.Props.CLSID -eq $VapourSynthClsid -and $_.Props.Enabled -eq 1 }
    foreach ($e in $vs) {
        Warn "SVP's VapourSynth Filter (entry $($e.Name)) is disabled: SVP's interpolation and PushMPC's frame generation would stack. Tick it again in MPC-HC Options > External Filters to use SVP."
        # the restore record first, on disk: a failed install must not lose that SVP's filter was disabled (S3)
        Set-StateValue $state 'disabledVapourSynth' $e.Name; Write-State $state
        if ($DryRun) { Dry "would set $($e.Key) Enabled=0" } else { Set-ItemProperty $e.Key -Name Enabled -Value 0 }
    }
}
function Show-MpcHcStatus($state) {
    $e = Get-MpcEntries | Where-Object { $_.Props.CLSID -eq $FilterClsid }
    if ($e) { Info "MPC-HC entry: $($e.Name) (enabled $($e.Props.Enabled), load type $($e.Props.LoadType): 0 = Prefer)" } else { Info 'MPC-HC entry: none' }
    if ($state.disabledVapourSynth) { Info "SVP's VapourSynth entry $($state.disabledVapourSynth) was disabled by this installer (enabled again on uninstall)." }
}
function Remove-MpcHcEntry($state) {
    if ($NoMpcHc) { Info 'MPC-HC and MPC Video Renderer settings: left as they are, as chosen'; return }
    $entries = Get-MpcEntries
    foreach ($e in ($entries | Where-Object { $_.Props.CLSID -eq $FilterClsid })) {
        if ($DryRun) { Dry "would remove $($e.Key)" } else { Remove-Item $e.Key -Recurse -Force }
        Info "MPC-HC External Filters: entry $($e.Name) removed"
    }
    # the Filters keys the install created, when nothing else is in them now (deepest first)
    $made = "$(Get-StateValue $state 'mpcCreatedKeys')"
    if ($made) {
        foreach ($k in @($made.Split('|') | Sort-Object Length -Descending)) {
            if (-not (Test-Path $k)) { continue }
            if (@(Get-ChildItem $k).Count -or (Get-Item $k).ValueCount) { continue }
            if ($DryRun) { Dry "would remove the empty key $k" } else { Remove-Item $k -Force; Info "MPC-HC: the empty key $k (made by the install) removed" }
        }
    }
    if ($state.disabledVapourSynth) {
        $e = $entries | Where-Object { $_.Name -eq $state.disabledVapourSynth -and $_.Props.CLSID -eq $VapourSynthClsid }
        if ($e -and $e.Props.Enabled -eq 0) {
            if ($DryRun) { Dry "would set $($e.Key) Enabled=1" } else { Set-ItemProperty $e.Key -Name Enabled -Value 1 }
            Info "SVP's VapourSynth Filter enabled again (this installer had disabled it)"
        }
    }
}
# MPC Video Renderer's HDR settings (user-approved): local tone mapping on, type Spline (7). The filter sets HdrDisplayNits
# to the peak of the display it plays on, at each HDR playback (it follows the active Windows HDR profile). The values
# found first are kept in PushMPC's own key (the run's root, the filter's too), MpcVrBackup ("absent" = the value did not
# exist); uninstall restores the tone mapping on/off and type from it, but never HdrDisplayNits: that one belongs to whichever
# display and HDR profile is active at the time, and the value saved at first use can be another display's (user decision
# 2026-11-29). Both keys sit under -PlayerRegRoot (the renderer's from the mpc-hc row's rendererRoot).
$MpcVrKey = Get-PlayerRegRoot 'mpc-hc' 'rendererRoot'
$MpcVrBackupKey = Join-Path $PlayerRegRoot "$PmRegRoot\$($PmNames.kRegSubMpcVrBackup)"
$MpcVrValues = @('HdrLocalToneMapping', 'HdrLocalToneMappingType', 'HdrDisplayNits')
function Set-MpcVrHdr {
    if ($NoMpcHc) { Info 'MPC Video Renderer settings: left as they are, as chosen'; return }
    if ($DryRun) { Dry "would set $MpcVrKey HdrLocalToneMapping=1, HdrLocalToneMappingType=7 (Spline), keeping the old values in $MpcVrBackupKey"; return }
    if (-not (Test-Path $MpcVrKey)) { New-RegKey $MpcVrKey }
    if (-not (Test-Path $MpcVrBackupKey)) {
        New-RegKey $MpcVrBackupKey
        foreach ($n in $MpcVrValues) {
            $v = (Get-ItemProperty -Path $MpcVrKey -Name $n -ErrorAction SilentlyContinue).$n
            if ($null -ne $v) { New-ItemProperty -Path $MpcVrBackupKey -Name $n -Value ([int]$v) -PropertyType DWord -Force | Out-Null }
            else { New-ItemProperty -Path $MpcVrBackupKey -Name $n -Value 'absent' -PropertyType String -Force | Out-Null }
        }
    }
    New-ItemProperty -Path $MpcVrKey -Name 'HdrLocalToneMapping' -Value 1 -PropertyType DWord -Force | Out-Null
    New-ItemProperty -Path $MpcVrKey -Name 'HdrLocalToneMappingType' -Value 7 -PropertyType DWord -Force | Out-Null
    Info 'MPC Video Renderer: HDR local tone mapping on, type Spline (previous values kept for uninstall)'
}
function Restore-MpcVrHdr {
    if ($NoMpcHc -or -not (Test-Path $MpcVrBackupKey)) { return }
    if ($DryRun) { Dry "would restore $MpcVrKey from $MpcVrBackupKey"; return }
    foreach ($n in $MpcVrValues) {
        if ($n -eq 'HdrDisplayNits') { continue }   # display-dependent: left as the active display's profile set it
        $v = (Get-ItemProperty -Path $MpcVrBackupKey -Name $n -ErrorAction SilentlyContinue).$n
        if ($null -eq $v) { continue }
        if ($v -is [string] -and $v -eq 'absent') { Remove-ItemProperty -Path $MpcVrKey -Name $n -ErrorAction SilentlyContinue }
        elseif (Test-Path $MpcVrKey) { New-ItemProperty -Path $MpcVrKey -Name $n -Value ([int]$v) -PropertyType DWord -Force | Out-Null }
    }
    Remove-Item -Path $MpcVrBackupKey -Recurse -Force
    Info 'MPC Video Renderer: HDR settings restored to what they were before PushMPC'
}
# ------------------------------------------------------------------------------------------------ MPC-BE
# MPC-BE (x64) keeps its settings in HKCU\Software\MPC-BE unless mpc-be64.ini exists next to mpc-be64.exe or in
# %APPDATA%\MPC-BE (INI mode: the user adds the filter by hand, as for MPC-HC). External filters are
# ExternalFilters\NNN (3 digits, read in order until the first missing number) with Name, SourceType (0 registered),
# Enabled, CLSID, DisplayName, LoadType (0 Prefer), Merit and MT_000... (major type GUID followed by the subtype GUID).
# Its own MPC Video Decoder defaults to D3D11 native decoding, which cannot feed a filter between it and the renderer
# (it then decodes in software): HwDecoder is set to 2 (D3D11 copy-back), the value found first kept in
# PushMPC's own key, MpcBeBackup ("absent" = none; under -PlayerRegRoot) and restored on uninstall unless the user changed it
# since. Nothing is written when MPC-BE is not installed. Tests: -PlayerRegRoot, -MpcBeExe (a fake mpc-be64.exe that counts
# as installed); step-install / step-uninstall -Part mpc-be run only these steps.
$MpcBeFilters = Join-Path (Get-PlayerRegRoot 'mpc-be') 'ExternalFilters'
$MpcBeBackupKey = Join-Path $PlayerRegRoot "$PmRegRoot\MpcBeBackup"
$MpcBeDecoderKey = Join-Path (Get-PlayerRegRoot 'mpc-be') 'Filters\MPC Video Decoder'
# the installed mpc-be64.exe (same rules as the filter's MpcBeInstalled()), or '' when MPC-BE is not here
function Find-MpcBeExe {
    if ($MpcBeExe) { if (Test-Path -LiteralPath $MpcBeExe -PathType Leaf) { return $MpcBeExe }; return '' }
    return "$(Find-PlayerFile 'mpc-be')"
}
function Get-MpcBeIni([string]$exe) {
    foreach ($ini in @((Join-Path (Split-Path -Parent $exe) 'mpc-be64.ini'), $(if (-not $MpcBeExe) { Join-Path $env:APPDATA 'MPC-BE\mpc-be64.ini' }))) {
        if ($ini -and (Test-Path -LiteralPath $ini)) { return $ini }
    }
    return ''
}
function Get-MpcBeEntries {
    if (-not (Test-Path $MpcBeFilters)) { return @() }
    @(Get-ChildItem $MpcBeFilters | Where-Object { $_.PSChildName -match '^\d{3}$' } | Sort-Object PSChildName | ForEach-Object { [pscustomobject]@{ Key = $_.PSPath; Name = $_.PSChildName; Props = (Get-ItemProperty $_.PSPath) } })
}
function Set-MpcBeEntry($state) {
    if ($NoMpcBe) { Info 'MPC-BE: left out, as chosen'; return }
    $exe = Find-MpcBeExe
    if (-not $exe) { Info 'MPC-BE is not installed: nothing changed for it'; return }
    $ini = Get-MpcBeIni $exe
    if ($ini) {
        Warn "MPC-BE keeps its settings in $ini (INI mode): add PushMPC Filter in Options > External Filters by hand (Prefer), and set MPC Video Decoder's hardware decoding to D3D11 copy-back."
        return
    }
    $entries = Get-MpcBeEntries
    $ours = $entries | Where-Object { $_.Props.CLSID -eq $FilterClsid } | Select-Object -First 1
    if ($ours) { $key = $ours.Key; $name = $ours.Name; Info "MPC-BE External Filters: updating entry $name" }
    else {
        $n = 0; while ($entries | Where-Object { $_.Name -eq ('{0:D3}' -f $n) }) { $n++ }
        $name = '{0:D3}' -f $n; $key = Join-Path $MpcBeFilters $name
        Info "MPC-BE External Filters: adding entry $name"
    }
    $vids = '{73646976-0000-0010-8000-00AA00389B71}'
    $types = @("$vids{3231564E-0000-0010-8000-00AA00389B71}", "$vids{30313050-0000-0010-8000-00AA00389B71}")   # NV12, P010
    if ($DryRun) { Dry "would write $key (PushMPC Filter, Prefer, NV12/P010)" }
    else {
        if (Test-Path -LiteralPath $key) { Remove-Item -LiteralPath $key -Recurse -Force }   # our own entry: rewritten whole
        New-RegKey $key
        New-ItemProperty $key -Name Name -PropertyType String -Value 'PushMPC Filter' -Force | Out-Null
        New-ItemProperty $key -Name SourceType -PropertyType DWord -Value 0 -Force | Out-Null
        New-ItemProperty $key -Name Enabled -PropertyType DWord -Value 1 -Force | Out-Null
        New-ItemProperty $key -Name CLSID -PropertyType String -Value $FilterClsid -Force | Out-Null
        New-ItemProperty $key -Name DisplayName -PropertyType String -Value "@device:sw:{083863F1-70DE-11D0-BD40-00A0C911CE86}\$FilterClsid" -Force | Out-Null
        New-ItemProperty $key -Name LoadType -PropertyType DWord -Value 0 -Force | Out-Null      # Prefer
        New-ItemProperty $key -Name Merit -PropertyType DWord -Value 0x00200001 -Force | Out-Null
        for ($i = 0; $i -lt $types.Count; $i++) { New-ItemProperty $key -Name ('MT_{0:D3}' -f $i) -PropertyType String -Value $types[$i] -Force | Out-Null }
    }
    $vs = $entries | Where-Object { $_.Props.CLSID -eq $VapourSynthClsid -and $_.Props.Enabled -eq 1 }
    foreach ($e in $vs) {
        Warn "SVP's VapourSynth Filter in MPC-BE (entry $($e.Name)) is disabled: SVP's interpolation and PushMPC's frame generation would stack."
        # the restore record first, on disk (a failed install keeps it)
        Set-StateValue $state 'mpcBeDisabledVapourSynth' $e.Name; Write-State $state
        if ($DryRun) { Dry "would set $($e.Key) Enabled=0" } else { Set-ItemProperty $e.Key -Name Enabled -Value 0 }
    }
    Set-MpcBeDecoder
}
function Set-MpcBeDecoder {
    $cur = (Get-ItemProperty -Path $MpcBeDecoderKey -Name HwDecoder -ErrorAction SilentlyContinue).HwDecoder
    if ($DryRun) { Dry "would set $MpcBeDecoderKey HwDecoder=2 (D3D11 copy-back; now $(if ($null -ne $cur) { $cur } else { 'absent' })), keeping the old value in $MpcBeBackupKey"; return }
    if (-not (Test-Path $MpcBeBackupKey)) {
        New-RegKey $MpcBeBackupKey
        if ($null -ne $cur) { New-ItemProperty -Path $MpcBeBackupKey -Name HwDecoder -Value ([int]$cur) -PropertyType DWord -Force | Out-Null }
        else { New-ItemProperty -Path $MpcBeBackupKey -Name HwDecoder -Value 'absent' -PropertyType String -Force | Out-Null }
    }
    if (-not (Test-Path $MpcBeDecoderKey)) { New-RegKey $MpcBeDecoderKey }
    New-ItemProperty -Path $MpcBeDecoderKey -Name HwDecoder -Value 2 -PropertyType DWord -Force | Out-Null
    Info 'MPC-BE: MPC Video Decoder set to D3D11 copy-back (HwDecoder 2; the previous value is kept for uninstall)'
}
function Show-MpcBeStatus {
    if (-not (Find-MpcBeExe)) { Info 'MPC-BE: not installed'; return }
    $e = Get-MpcBeEntries | Where-Object { $_.Props.CLSID -eq $FilterClsid }
    if ($e) { Info "MPC-BE entry: $($e.Name) (enabled $($e.Props.Enabled), load type $($e.Props.LoadType): 0 = Prefer)" } else { Info 'MPC-BE entry: none' }
    Info "MPC-BE decoder HwDecoder: $((Get-ItemProperty -Path $MpcBeDecoderKey -Name HwDecoder -ErrorAction SilentlyContinue).HwDecoder) (2 = D3D11 copy-back)"
}
function Remove-MpcBeEntry($state) {
    if ($NoMpcBe) { Info 'MPC-BE settings: left as they are, as chosen'; return }
    $entries = Get-MpcBeEntries
    $gone = @()
    foreach ($e in ($entries | Where-Object { $_.Props.CLSID -eq $FilterClsid })) {
        if ($DryRun) { Dry "would remove $($e.Key)" } else { Remove-Item $e.Key -Recurse -Force }
        $gone += [int]$e.Name
        Info "MPC-BE External Filters: entry $($e.Name) removed"
    }
    $vsName = Get-StateValue $state 'mpcBeDisabledVapourSynth'
    if ($gone.Count) {
        # MPC-BE reads the entries until the first missing number: the later ones move down to close the gap
        $next = 0
        foreach ($e in $entries) {
            if ($gone -contains [int]$e.Name) { continue }
            $want = '{0:D3}' -f $next; $next++
            if ($e.Name -ne $want) {
                if ($DryRun) { Dry "would renumber $($e.Name) -> $want" } else { Rename-Item -Path $e.Key -NewName $want }
                if ($vsName -eq $e.Name) { $vsName = $want }
                Info "MPC-BE External Filters: entry $($e.Name) renumbered to $want"
            }
        }
    }
    if ($vsName) {
        $k = Join-Path $MpcBeFilters $vsName
        $p = Get-ItemProperty $k -ErrorAction SilentlyContinue
        if ($p -and $p.CLSID -eq $VapourSynthClsid -and $p.Enabled -eq 0) {
            if ($DryRun) { Dry "would set $k Enabled=1" } else { Set-ItemProperty $k -Name Enabled -Value 1 }
            Info "SVP's VapourSynth Filter in MPC-BE enabled again (this installer had disabled it)"
        }
    }
    Restore-MpcBeDecoder
    $state.PSObject.Properties.Remove('mpcBeDisabledVapourSynth')
}
function Restore-MpcBeDecoder {
    if (-not (Test-Path $MpcBeBackupKey)) { return }
    $old = (Get-ItemProperty -Path $MpcBeBackupKey -Name HwDecoder -ErrorAction SilentlyContinue).HwDecoder
    $cur = (Get-ItemProperty -Path $MpcBeDecoderKey -Name HwDecoder -ErrorAction SilentlyContinue).HwDecoder
    if ($DryRun) { Dry "would restore $MpcBeDecoderKey HwDecoder to $old (now $cur)"; return }
    if ($null -ne $cur -and [int]$cur -ne 2) { Info "MPC-BE: HwDecoder left at $cur (changed after PushMPC set it)" }
    elseif ($old -is [string] -and $old -eq 'absent') { Remove-ItemProperty -Path $MpcBeDecoderKey -Name HwDecoder -ErrorAction SilentlyContinue; Info 'MPC-BE: MPC Video Decoder hardware mode back to its default' }
    elseif ($null -ne $old) { New-ItemProperty -Path $MpcBeDecoderKey -Name HwDecoder -Value ([int]$old) -PropertyType DWord -Force | Out-Null; Info "MPC-BE: MPC Video Decoder hardware mode restored ($old)" }
    Remove-Item -Path $MpcBeBackupKey -Recurse -Force
}
# ------------------------------------------------------------------------------------------------ PotPlayer
# PotPlayer (x64, PotPlayerMini64.exe) keeps its settings in HKCU\Software\DAUM\PotPlayerMini64 unless
# PotPlayerMini64.ini exists next to the exe (INI mode: the user adds the filter by hand, see docs\user-guide.md).
# Its filter priority list ("Filter control > Filter priority (overall)") is Override\NNNN (4 digits, read in order;
# the last subkey holds only Type = -2, the end marker) with Type (1 = filter file, Path), Name, CLSID, Disabled,
# FilterType (0 = Prefer), Merit, MeritHi and mod0000... (media types: major type and subtype GUIDs in turn). The layout
# is checked on a hosted runner against a real PotPlayer (integrations.yml, job potplayer): with this entry PotPlayer
# loads PushMpcFilter.ax into its graph. Install adds the entry in front of the end marker; uninstall removes it, moves
# the later entries down and puts the end marker back where it was, so the key is as before. SVP's VapourSynth entry
# (when present and enabled) is disabled and enabled again on uninstall. PotPlayer must be closed (it rewrites its
# settings when it closes). The renderer (MPC Video Renderer) and the decoder (copy-back) stay the user's choice:
# Setup tells them (docs\user-guide.md, PotPlayer).
# Tests: -PlayerRegRoot, -PotPlayerExe (a fake PotPlayerMini64.exe that counts as installed);
# step-install / step-uninstall -Part potplayer run only these steps.
$PotOverride = Join-Path (Get-PlayerRegRoot 'potplayer') 'Override'
$PotEndType = -2
function Find-PotPlayerExe {
    if ($PotPlayerExe) { if (Test-Path -LiteralPath $PotPlayerExe -PathType Leaf) { return $PotPlayerExe }; return '' }
    return "$(Find-PlayerFile 'potplayer')"
}
function Get-PotEntries {
    if (-not (Test-Path $PotOverride)) { return @() }
    @(Get-ChildItem $PotOverride | Where-Object { $_.PSChildName -match '^\d{4}$' } | Sort-Object PSChildName | ForEach-Object {
        $p = Get-ItemProperty $_.PSPath
        $t = if ($p.PSObject.Properties['Type']) { [int64]$p.Type } else { $null }
        if ($null -ne $t -and $t -gt 2147483647) { $t -= 4294967296 }   # a DWORD read back unsigned (Windows PowerShell)
        [pscustomobject]@{ Key = $_.PSPath; Name = $_.PSChildName; Props = $p; End = ($t -eq $PotEndType); Clsid = $(if ($p.PSObject.Properties['CLSID']) { [string]$p.CLSID } else { '' }) } })
}
function Set-PotPlayerEntry($state) {
    if ($NoPotPlayer) { Info 'PotPlayer: left out, as chosen'; return }
    $exe = Find-PotPlayerExe
    if (-not $exe) { Info 'PotPlayer is not installed: nothing changed for it'; return }
    $ini = Join-Path (Split-Path -Parent $exe) 'PotPlayerMini64.ini'
    if (Test-Path -LiteralPath $ini) {
        Warn "PotPlayer keeps its settings in $ini (INI mode): add PushMPC Filter by hand (Preferences > Filter control > Filter priority (overall) > Add external filter, Prefer); see docs\user-guide.md."
        return
    }
    $ax = Join-Path $InstallDir 'filter\PushMpcFilter.ax'
    $entries = Get-PotEntries
    $ours = $entries | Where-Object { $_.Clsid -eq $FilterClsid } | Select-Object -First 1
    $created = -not (Test-Path $PotOverride)
    if ($ours) { $key = $ours.Key; $name = $ours.Name; Info "PotPlayer filter priority: updating entry $name" }
    else {
        $end = $entries | Where-Object End | Select-Object -First 1
        if ($end) {
            $name = $end.Name; $key = $end.Key
            $endName = '{0:D4}' -f ([int]$end.Name + 1)
            if ($DryRun) { Dry "would move the end marker $($end.Name) -> $endName" }
            else {
                if (Test-Path (Join-Path $PotOverride $endName)) { Remove-Item (Join-Path $PotOverride $endName) -Recurse -Force }
                Rename-Item -Path $end.Key -NewName $endName
            }
        } else {
            $n = 0; while ($entries | Where-Object { $_.Name -eq ('{0:D4}' -f $n) }) { $n++ }
            $name = '{0:D4}' -f $n; $key = Join-Path $PotOverride $name; $endName = '{0:D4}' -f ($n + 1)
            if ($DryRun) { Dry "would write the end marker $endName" }
            else { $ek = Join-Path $PotOverride $endName; New-RegKey $ek; New-ItemProperty $ek -Name Type -PropertyType DWord -Value $PotEndType -Force | Out-Null }
        }
        Info "PotPlayer filter priority: adding entry $name"
    }
    $vids = '{73646976-0000-0010-8000-00AA00389B71}'
    $types = @($vids, '{3231564E-0000-0010-8000-00AA00389B71}', $vids, '{30313050-0000-0010-8000-00AA00389B71}')   # NV12, P010
    if ($DryRun) { Dry "would write $key (PushMPC Filter, file $ax, Prefer, NV12/P010)" }
    else {
        if (Test-Path $key) { Remove-Item $key -Recurse -Force }
        New-RegKey $key
        New-ItemProperty $key -Name Type -PropertyType DWord -Value 1 -Force | Out-Null           # a filter file
        New-ItemProperty $key -Name Disabled -PropertyType DWord -Value 0 -Force | Out-Null
        New-ItemProperty $key -Name Name -PropertyType String -Value 'PushMPC Filter' -Force | Out-Null
        New-ItemProperty $key -Name CLSID -PropertyType String -Value $FilterClsid -Force | Out-Null
        New-ItemProperty $key -Name Path -PropertyType String -Value $ax -Force | Out-Null
        for ($i = 0; $i -lt $types.Count; $i++) { New-ItemProperty $key -Name ('mod{0:D4}' -f $i) -PropertyType String -Value $types[$i] -Force | Out-Null }
        New-ItemProperty $key -Name FilterType -PropertyType DWord -Value 0 -Force | Out-Null     # Prefer
        New-ItemProperty $key -Name Merit -PropertyType DWord -Value 0x00200001 -Force | Out-Null
        New-ItemProperty $key -Name MeritHi -PropertyType DWord -Value 0 -Force | Out-Null
    }
    if ($created -and -not (Get-StateValue $state 'potOverrideCreated')) { Set-StateValue $state 'potOverrideCreated' $true }
    $vs = $entries | Where-Object { $_.Clsid -eq $VapourSynthClsid -and $_.Props.PSObject.Properties['Disabled'] -and [int64]$_.Props.Disabled -eq 0 }
    foreach ($e in $vs) {
        Warn "SVP's VapourSynth Filter in PotPlayer (entry $($e.Name)) is disabled: SVP's interpolation and PushMPC's frame generation would stack."
        # the restore record first, on disk (a failed install keeps it)
        Set-StateValue $state 'potDisabledVapourSynth' $e.Name; Write-State $state
        if ($DryRun) { Dry "would set $($e.Key) Disabled=1" } else { Set-ItemProperty $e.Key -Name Disabled -Value 1 }
    }
    Set-PotPlayerLav $state
    Info 'PotPlayer: choose MPC Video Renderer (Preferences > Video > Video renderer) for PushMPC to process video.'
}
# LAV Video as PotPlayer's decoder (a Prefer entry in the same list, after PushMPC's): LAV hands HDR mastering data and
# MaxCLL to the filter as side data, which PotPlayer's built-in decoder does not. Only when LAV Filters is installed
# (registered) and the list has no LAV Video entry of the user's; removed again on uninstall. -PotLavPath overrides the
# registered path (tests).
$PotLavClsid = '{EE30215D-164F-4A92-A4EB-9D4C13390F9F}'
$PotLavValues = [ordered]@{ Type = 1; Disabled = 0; Name = 'LAV Video Decoder'; CLSID = $PotLavClsid; FilterType = 0; Merit = 0x00800003; MeritHi = 0 }   # and Path
foreach ($sub in '34363248', '31435641', '43564548', '31435648', '31305641', '30395056', 'E06D8026-DB46-11CF-B4D1-00805F6CBBEA', '31435657') {   # H264 AVC1 HEVC HVC1 AV01 VP90 MPEG2 WVC1
    foreach ($guid in '{73646976-0000-0010-8000-00AA00389B71}', $(if ($sub.Length -gt 8) { "{$sub}" } else { "{$sub-0000-0010-8000-00AA00389B71}" })) { $PotLavValues['mod{0:D4}' -f ($PotLavValues.Count - 7)] = $guid }
}
# an entry exactly as Setup writes it (a LAV entry PotPlayer's user adds lists every type LAV has)
function Test-PotLavOurs($e) {
    $has = @($e.Props.PSObject.Properties | Where-Object { $_.Name -notlike 'PS*' -and $_.Name -ne 'Path' })
    return $has.Count -eq $PotLavValues.Count -and -not @($has | Where-Object { "$($_.Value)" -ne "$($PotLavValues[$_.Name])" }).Count
}
function Find-LavVideo {
    if ($PotLavPath -eq 'none') { return '' }
    if ($PotLavPath) { return $PotLavPath }
    foreach ($root in @('HKCU:\Software\Classes', 'HKLM:\Software\Classes')) {
        $v = (Get-ItemProperty -Path "$root\CLSID\$PotLavClsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
        if ($v -and (Test-Path -LiteralPath $v)) { return $v }
    }
    return ''
}
function Set-PotPlayerLav($state) {
    $entries = Get-PotEntries
    if ($entries | Where-Object { $_.Clsid -eq $PotLavClsid }) { if (-not (Get-StateValue $state 'potLavEntry')) { Info 'PotPlayer: your LAV Video entry is kept as it is' }; return }
    $lav = Find-LavVideo
    if (-not $lav) { Info 'PotPlayer: LAV Filters is not installed. With LAV Video as its decoder PotPlayer passes HDR mastering data to PushMPC: install LAV Filters (github.com/Nevcairiel/LAVFilters), then run setup again.'; return }
    $end = $entries | Where-Object End | Select-Object -First 1
    if (-not $end) { return }
    $name = $end.Name; $key = $end.Key; $endName = '{0:D4}' -f ([int]$end.Name + 1)
    if ($DryRun) { Dry "would add LAV Video ($lav) as PotPlayer's decoder (entry $name, Prefer)"; return }
    if (Test-Path (Join-Path $PotOverride $endName)) { Remove-Item (Join-Path $PotOverride $endName) -Recurse -Force }
    Rename-Item -Path $key -NewName $endName
    $key = Join-Path $PotOverride $name
    New-RegKey $key
    foreach ($n in $PotLavValues.Keys) { New-ItemProperty $key -Name $n -PropertyType $(if ($PotLavValues[$n] -is [int]) { 'DWord' } else { 'String' }) -Value $PotLavValues[$n] -Force | Out-Null }
    New-ItemProperty $key -Name Path -PropertyType String -Value $lav -Force | Out-Null
    Set-StateValue $state 'potLavEntry' $name
    Info "PotPlayer: LAV Video ($lav) set as its decoder (entry $name, Prefer): HDR mastering data reaches PushMPC"
}
function Show-PotPlayerStatus {
    if (-not (Find-PotPlayerExe)) { Info 'PotPlayer: not installed'; return }
    $e = Get-PotEntries | Where-Object { $_.Clsid -eq $FilterClsid }
    if ($e) { Info "PotPlayer entry: $($e.Name) (disabled $($e.Props.Disabled), filter type $($e.Props.FilterType): 0 = Prefer)" } else { Info 'PotPlayer entry: none' }
}
function Remove-PotPlayerEntry($state) {
    if ($NoPotPlayer) { Info 'PotPlayer settings: left as they are, as chosen'; return }
    $entries = Get-PotEntries
    $gone = @()
    $lavName = Get-StateValue $state 'potLavEntry'
    foreach ($e in ($entries | Where-Object { $_.Clsid -eq $FilterClsid -or ($lavName -and $_.Name -eq $lavName -and $_.Clsid -eq $PotLavClsid) })) {
        if ($DryRun) { Dry "would remove $($e.Key)" } else { Remove-Item $e.Key -Recurse -Force }
        $gone += $e.Name
        Info "PotPlayer filter priority: entry $($e.Name) ($($e.Props.Name)) removed"
    }
    $vsName = Get-StateValue $state 'potDisabledVapourSynth'
    if ($gone.Count) {
        if ((Get-StateValue $state 'potOverrideCreated') -and -not ($entries | Where-Object { -not $_.End -and $gone -notcontains $_.Name })) {
            if ($DryRun) { Dry "would remove $PotOverride (PushMPC created it)" } else { Remove-Item $PotOverride -Recurse -Force }
            Info 'PotPlayer filter priority: the list PushMPC created is removed'
        } else {
            # PotPlayer reads the entries until the end marker: the later ones (and the marker) move down to close the gap
            $next = 0
            foreach ($e in $entries) {
                if ($gone -contains $e.Name) { continue }
                $want = '{0:D4}' -f $next; $next++
                if ($e.Name -ne $want) {
                    if ($DryRun) { Dry "would renumber $($e.Name) -> $want" } else { Rename-Item -Path $e.Key -NewName $want }
                    if ($vsName -eq $e.Name) { $vsName = $want }
                }
            }
        }
    }
    if ($vsName) {
        $k = Join-Path $PotOverride $vsName
        $p = Get-ItemProperty $k -ErrorAction SilentlyContinue
        if ($p -and $p.PSObject.Properties['CLSID'] -and $p.CLSID -eq $VapourSynthClsid -and [int64]$p.Disabled -eq 1) {
            if ($DryRun) { Dry "would set $k Disabled=0" } else { Set-ItemProperty $k -Name Disabled -Value 0 }
            Info "SVP's VapourSynth Filter in PotPlayer enabled again (this installer had disabled it)"
        }
    }
    foreach ($n in 'potOverrideCreated', 'potDisabledVapourSynth', 'potLavEntry') { $state.PSObject.Properties.Remove($n) }
}
# The players table's setup step "filter": registers (its undo: unregisters, when the file is there) the installed filter
function Register-Filter($state, $done, [switch]$Unregister) {
    $ax = Join-Path $InstallDir "filter\$($PmNames.kFilterAx)"
    if ($NoRegister) { Info "The filter is not registered in Windows, as chosen: $ax"; return }
    $rargs = @("/s"); if ($Unregister) { $rargs += "/u" }
    $rargs += "`"$ax`""
    if ($DryRun) { Dry "would run regsvr32 $($rargs -join ' ') (per user: the filter writes HKCU\Software\Classes)"; return }
    $p = Start-Process -FilePath (Join-Path $env:SystemRoot 'System32\regsvr32.exe') -ArgumentList $rargs -Wait -PassThru
    if ($p.ExitCode -ne 0) { Fail "regsvr32 failed with exit code $($p.ExitCode) for $ax" }
}
function Unregister-Filter($state) { if (Test-Path (Join-Path $InstallDir "filter\$($PmNames.kFilterAx)")) { Register-Filter $state $null -Unregister } }
