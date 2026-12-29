# An installed core as a build has it, for the tests that load it from a folder of their own: pushcore.dll and, beside it in modules\<id>\, every
# part of the engine the install has (the parts table's rows "with-release": scripts/pm_names.ps1 $PmParts). Its shaders lie where the caller
# wants them: not copied here.   core-beside.ps1 -Install <an install folder> -To <folder>
param([Parameter(Mandatory)][string]$Install, [Parameter(Mandatory)][string]$To)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\..\pm_names.ps1')
New-Item -ItemType Directory -Force (Join-Path $To 'modules') | Out-Null
Copy-Item -LiteralPath (Join-Path $Install 'core\pushcore.dll') $To -Force
foreach ($id in $PmParts.Keys) {
    $row = ConvertFrom-Json $PmParts[$id]; $at = Join-Path $Install $row.folder
    if ($row.install -eq 'with-release' -and (Test-Path -LiteralPath $at)) { Copy-Item -LiteralPath $at (Join-Path $To "modules\$id") -Recurse -Force; "$id taken along" }
}
