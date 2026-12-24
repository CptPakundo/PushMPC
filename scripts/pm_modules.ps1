# Windows' own modules first, in this process and in every script started from it: below PowerShell 7 that one's come first, and Windows PowerShell
# can load some of them only in part or not at all (Get-FileHash, Get-CimInstance). The first line of Setup and of every script that is also started
# by itself: dot-sourced from beside them (in the repository from scripts/).
if ($PSVersionTable.PSEdition -ne 'Core' -and -not "$env:PSModulePath".StartsWith("$PSHOME\Modules;", [StringComparison]::OrdinalIgnoreCase)) { $env:PSModulePath = "$PSHOME\Modules;$env:PSModulePath" }
