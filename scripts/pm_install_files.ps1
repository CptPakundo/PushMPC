# PushMPC: a part's list of files and what goes by it, the Windows twin of pm_files.sh. Loaded by Setup with its other parts (pm_names.ps1
# $PmShip.app) and by the installer of the Kodi add-on, which stands in Kodi's folder. Needs pm_names.ps1, pm_fetch.ps1 (Get-Sha256), Info and Warn.
function Read-Manifest([string]$dir) {
    $p = Join-Path $dir 'manifest.txt'
    if (-not (Test-Path $p)) { return $null }
    $m = @{ kv = @{}; files = @() }
    foreach ($line in [IO.File]::ReadAllLines($p)) {
        if (-not $line -or $line.StartsWith('#')) { continue }
        if ($line.StartsWith('file ')) {
            $parts = $line.Substring(5).Split(' ', 3)
            $m.files += [pscustomobject]@{ Sha = $parts[0]; Size = [int64]$parts[1]; Rel = $parts[2] }
        } elseif ($line.Contains('=')) {
            $i = $line.IndexOf('='); $m.kv[$line.Substring(0, $i)] = $line.Substring($i + 1)
        }
    }
    return $m
}
# The one way a file that must never be cut is written (manifest.txt, state.json, pending.json; the updater's is WriteFileBytes): beside
# it, then renamed over the old one in one step (MoveFileEx; Move-Item -Force deletes first). A stop leaves the old one whole.
function Write-Whole([string]$to, [string]$text, $encoding = (New-Object System.Text.UTF8Encoding($false))) {
    [IO.File]::WriteAllText("$to.new", $text, $encoding)
    Add-Type -AssemblyName Microsoft.VisualBasic; [Microsoft.VisualBasic.FileIO.FileSystem]::MoveFile("$to.new", $to, $true)
}
# The files below a folder as their paths from it. Windows lists them by their long names also where the folder is given by a short one (TEMP of a user with a
# long name: C:\Users\RUNNER~1), so nothing here cuts a full name at the length of the folder's
function Get-FilesBelow([string]$dir, [string]$Filter = '*', [switch]$Force) { if (Test-Path -LiteralPath $dir) { Get-ChildItem -LiteralPath $dir -Recurse -File -Force:$Force -Name -Filter $Filter } }   # -Force: hidden ones too
function Write-Manifest([string]$dir, [hashtable]$kv) {
    $lines = @('# PushMPC component manifest: key=value, then "file <sha256> <size> <relative path>"')
    if ($PmParts.Contains("$($kv['component'])")) { $kv['contract'] = $PmParts["$($kv['component'])"] }   # what the part says about itself (schema/components.json)
    foreach ($k in ($kv.Keys | Sort-Object)) { $lines += "$k=$($kv[$k])" }
    $root = (Resolve-Path $dir).Path.TrimEnd('\'); $to = "$root\manifest.txt"
    if (Test-Path -LiteralPath "$to.new") { Remove-Item -LiteralPath "$to.new" -Force }   # of a run that was stopped: never a file of the component
    foreach ($rel in (Get-FilesBelow $root | Where-Object { (Split-Path -Leaf $_) -ne 'manifest.txt' } | Sort-Object)) {
        $lines += "file $(Get-Sha256 "$root\$rel") $((Get-Item -LiteralPath "$root\$rel").Length) $rel"
    }
    Write-Whole $to (($lines -join "`r`n") + "`r`n")
}
# What leaves with a part: the files its own list names (its manifest and its records), never the folder. Anything else there is the user's and stays, and the folder with it; so
# does a listed text a person changed. One rule with the updater (logic/update/mover.h, Leaves). Read the list before a part's own uninstaller runs: it may take the list with it
function Get-PartFiles([string]$dir) {
    $at = $dir.TrimEnd('\') + '\'
    $l = @(foreach ($mf in @(Get-FilesBelow $dir 'manifest.txt' -Force)) {   # its own, and those of the parts below it
        $in = $mf.Substring(0, $mf.Length - 'manifest.txt'.Length); $m = try { Read-Manifest ($at + $in) } catch { $null }
        if ($m -and $m.kv['component']) { @($m.files) + [pscustomobject]@{ Rel = 'manifest.txt'; Sha = '' } | ForEach-Object { [pscustomobject]@{ Rel = $in + $_.Rel; Sha = $_.Sha } } }
    })
    if (-not $InstallDir) { return $l }   # a part that stands in a player's folder: no record there
    $rec = Join-Path $InstallDir $PmInstallRoot.kComponentsStateJson; $below = $at.Substring([Math]::Min($at.Length, "$InstallDir\".Length)).Replace('\', '/')
    if (-not $below -or -not (Test-Path -LiteralPath $rec)) { return $l }
    return $l + @((Read-Json $rec).records.PSObject.Properties.Value | ForEach-Object files | Where-Object { $_ -and $_.path.StartsWith($below, [StringComparison]::OrdinalIgnoreCase) } |
                  ForEach-Object { [pscustomobject]@{ Rel = $_.path.Substring($below.Length).Replace('/', '\'); Sha = $_.sha256 } })
}
function Test-Edited([string]$p, [string]$sha) { $sha -and [IO.Path]::GetExtension($p) -in $PmByHand -and (Get-Sha256 $p) -ine $sha }   # a listed text that a person changed
$PmLaterFiles = 'vcruntime*.dll', 'msvcp*.dll', 'concrt*.dll', 'vccorlib*.dll', '*.pyc', 'pmml.txt', 'ep.json'   # what Setup and Python put beside a part's files later, in no list
# -Also: names of files PushMPC itself put there later, which no list has
function Remove-PartFiles([string]$dir, [object[]]$files = @(Get-PartFiles $dir), [string[]]$Also = @()) {
    if (-not (Test-Path -LiteralPath $dir)) { return }
    $goes = @(foreach ($f in $files) {
        $p = Join-Path $dir $f.Rel
        if ((Test-Path -LiteralPath $p -PathType Leaf) -and -not (Test-Edited $p $f.Sha)) { $p }
    }) + @(if ($Also) { Get-ChildItem -LiteralPath $dir -Recurse -File -Force | Where-Object { $n = $_.Name; @($Also | Where-Object { $n -like $_ }).Count } | ForEach-Object FullName })
    foreach ($p in $goes) {
        Remove-Item -LiteralPath $p -Force -ErrorAction SilentlyContinue
        for ($d = Split-Path $p; $d.Length -ge $dir.Length -and (Test-Path -LiteralPath $d) -and -not (Get-ChildItem -LiteralPath $d -Force | Select-Object -First 1); $d = Split-Path $d) { Remove-Item -LiteralPath $d -Force -ErrorAction SilentlyContinue }
    }
    if (-not (Test-Path -LiteralPath $dir)) { Info "removed $dir"; return }
    $left = @(Get-ChildItem -LiteralPath $dir -Recurse -File -Force | ForEach-Object FullName); $ours = @($left | Where-Object { $_ -in $goes })
    if ($ours.Count) { $script:PmStayed = @($script:PmStayed) + $ours; Warn "in use, not removed: $($ours -join ', ')" }   # PmStayed: the uninstall's last word
    if (-not $left.Count) { if (-not (Get-ChildItem -LiteralPath $dir -Force)) { Remove-Item -LiteralPath $dir -Force } } elseif ($left.Count -gt $ours.Count) { Info "$dir stays: $($left.Count - $ours.Count) files there are not PushMPC's" }
}
# An exchange that was cut off: the folder is put back
function Restore-PartFolder([string]$at) { if (-not (Test-Path -LiteralPath $at) -and (Test-Path -LiteralPath "$at.old")) { Rename-Item -LiteralPath "$at.old" (Split-Path -Leaf $at) } }
# The new set, a folder beside it, takes the folder's place. Files that are not ours are copied into it first; one in the way of a new file, and a
# listed text that was changed, gets the name <name>.yours
function Set-PartFolder([string]$new, [string]$at, [hashtable]$kv) {
    Restore-PartFolder $at; Write-Manifest $new $kv
    if (Test-Path -LiteralPath $at) {
        $had = @{}; foreach ($f in @(Get-PartFiles $at)) { $had[$f.Rel] = $f.Sha }
        foreach ($rel in @(Get-FilesBelow $at -Force)) {
            $is = "$at\$rel"; $to = $rel; $ours = $had.ContainsKey($rel)
            if ($ours -and -not (Test-Edited $is $had[$rel])) { continue }
            if (-not $ours -and (Test-Path -LiteralPath "$new\$rel") -and (Get-Sha256 "$new\$rel") -eq (Get-Sha256 $is)) { continue }
            for ($n = ''; ($ours -and $to -eq $rel) -or (Test-Path -LiteralPath "$new\$to") -or ($to -ne $rel -and (Test-Path -LiteralPath "$at\$to")); $n = [Math]::Max([int]$n, 1) + 1) { $to = "$rel.yours$(if ($n) { $n })" }
            New-Item -ItemType Directory -Force (Split-Path "$new\$to") | Out-Null; Copy-Item -LiteralPath $is "$new\$to"
        }
        if (Test-Path -LiteralPath "$at.old") { Remove-Item -LiteralPath "$at.old" -Recurse -Force }
        Rename-Item -LiteralPath $at "$(Split-Path -Leaf $at).old"
    }
    try { Rename-Item -LiteralPath $new (Split-Path -Leaf $at) } catch { Restore-PartFolder $at; throw }
    if (Test-Path -LiteralPath "$at.old") { Remove-Item -LiteralPath "$at.old" -Recurse -Force }
}
