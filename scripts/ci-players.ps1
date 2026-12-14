# Shared steps of the player CI jobs (integrations.yml), dot-sourced on hosted Windows runners only: the players and renderers
# from their official sources, and the pinned VapourSynth runtime. "gh" needs GH_TOKEN. Each function returns a line for the job's log.

# the newest release's asset whose name matches: downloaded to RUNNER_TEMP
function Get-LatestAsset([string]$repo, [string]$match, [string]$not = '^$') {
  $rel = gh api repos/$repo/releases/latest | ConvertFrom-Json
  $a = $rel.assets | Where-Object { $_.name -match $match -and $_.name -notmatch $not } | Select-Object -First 1
  if (-not $a) { throw "${repo} $($rel.tag_name): no asset matches $match" }
  $f = "$env:RUNNER_TEMP\$($a.name)"; Invoke-WebRequest $a.browser_download_url -OutFile $f
  [pscustomobject]@{ Tag = $rel.tag_name; Name = $a.name; File = $f }
}
# an Inno Setup installer, silently: its exit code
function Install-Silent([string]$file) {
  $p = Start-Process $file -ArgumentList '/VERYSILENT', '/NORESTART', '/SUPPRESSMSGBOXES' -PassThru; $p.WaitForExit(300000) | Out-Null
  $p.ExitCode
}
function Register-Filter([string]$dir, [string]$name) {
  $ax = Get-ChildItem $dir -Recurse -Filter $name | Select-Object -First 1
  (Start-Process "$env:SystemRoot\System32\regsvr32.exe" -ArgumentList '/s', "`"$($ax.FullName)`"" -Wait -PassThru).ExitCode
}
# the first start writes a player's settings
function Start-Once([string]$exe) {
  $m = Start-Process $exe -PassThru; Start-Sleep 12; if (-not $m.HasExited) { [void]$m.CloseMainWindow(); if (-not $m.WaitForExit(15000)) { $m.Kill() } }
}
function Install-MpcHc {
  $a = Get-LatestAsset clsid2/mpc-hc '\.x64\.exe$'; $rc = Install-Silent $a.File
  $exe = "$env:ProgramFiles\MPC-HC\mpc-hc64.exe"; if (-not (Test-Path $exe)) { throw 'mpc-hc64.exe missing' }
  # no update question on the first start (it blocks the window)
  New-Item 'HKCU:\Software\MPC-HC\MPC-HC\Settings' -Force | Out-Null
  Set-ItemProperty 'HKCU:\Software\MPC-HC\MPC-HC\Settings' -Name UpdaterAutoCheck -Value 0 -Type DWord
  Start-Once $exe
  "MPC-HC $($a.Tag) ($($a.Name)): installer exit $rc"
}
# portable; MPCBE_EXE for the next steps
function Install-MpcBe {
  $a = Get-LatestAsset Aleksoid1978/MPC-BE 'x64\.(zip|7z)$' 'installer|pdb'
  $d = "$env:RUNNER_TEMP\mpcbe"; 7z x $a.File "-o$d" -y | Out-Null
  $exe = (Get-ChildItem $d -Recurse -Filter mpc-be64.exe | Select-Object -First 1).FullName
  if (-not $exe) { throw 'mpc-be64.exe not found' }
  "MPCBE_EXE=$exe" >> $env:GITHUB_ENV; $env:MPCBE_EXE = $exe
  Start-Once $exe
  "MPC-BE $($a.Tag) at $exe"
}
function Install-MpcVideoRenderer {
  $a = Get-LatestAsset Aleksoid1978/VideoRenderer '\.zip$'
  $vd = "$env:ProgramFiles\MpcVideoRenderer"; New-Item -ItemType Directory $vd -Force | Out-Null; Expand-Archive $a.File $vd -Force
  "MPC Video Renderer $($a.Tag): regsvr32 exit $(Register-Filter $vd 'MpcVideoRenderer64.ax')"
}
function Install-MadVr {
  try {
    $z = "$env:RUNNER_TEMP\madVR.zip"; Invoke-WebRequest 'https://www.madshi.net/madVR.zip' -OutFile $z
    Expand-Archive $z "$env:ProgramFiles\madVR" -Force
    "madVR: regsvr32 exit $(Register-Filter "$env:ProgramFiles\madVR" 'madVR64.ax') ($((Get-FileHash $z).Hash))"
  } catch { "madVR: not installed ($_)" }
}
function Install-WinGet {
  if (Get-Command winget -ErrorAction SilentlyContinue) { return }
  Install-PackageProvider -Name NuGet -Force -Scope CurrentUser | Out-Null
  Install-Module Microsoft.WinGet.Client -Force -Scope CurrentUser -Repository PSGallery
  Repair-WinGetPackageManager -AllUsers -Latest
}
function Get-Pinned([string]$url, [string]$sha, [string]$dir) {
  $f = Join-Path $dir (Split-Path $url -Leaf); if (-not (Test-Path $f)) { Invoke-WebRequest $url -OutFile $f }
  if ($sha -and (Get-FileHash $f).Hash -ne $sha.ToUpper()) { throw "SHA-256 mismatch $url" }
  $f
}
# the layout PushMPC installs: the pinned Python and VapourSynth, and the plugin (from $dll) with its scripts; VSSCRIPT_DIR for the next steps
function Install-VsRuntime([string]$dll, [string]$dl) {
  $pin = Get-Content scripts/vapoursynth-pin.json -Raw | ConvertFrom-Json
  $pm = "$env:LOCALAPPDATA\PushMPC"; $rt = "$pm\vapoursynth"; $vsp = "$pm\vsplugin"
  New-Item -ItemType Directory $rt, $vsp, $dl -Force | Out-Null
  foreach ($e in $pin.python, $pin.vapoursynth) { tar -xf (Get-Pinned $e.url $e.sha256 $dl) -C $rt }
  $sp = Join-Path $rt $pin.vapoursynth.wheelTo; New-Item -ItemType Directory $sp -Force | Out-Null
  foreach ($w in Get-ChildItem (Join-Path $rt $pin.vapoursynth.wheel)) { tar -xf $w.FullName -C $sp }
  foreach ($p in Get-ChildItem $rt -Filter 'python*._pth') { Add-Content $p.FullName $pin.vapoursynth.wheelTo.Replace('/', '\') }
  Copy-Item $dll, routes/vapoursynth/scripts/pushmpc.vpy, integrations/mpv/pushmpc.lua $vsp
  "VSSCRIPT_DIR=$((Get-ChildItem $rt -Recurse -Filter VSScript.dll | Select-Object -First 1).DirectoryName)" >> $env:GITHUB_ENV
}
