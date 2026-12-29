<#
  header-names.ps1 -Out <file> -Tree <checkout> [-Engine <engine tree>]: the header names for which a build could keep a stale object, with every path that has the
  name; its hash stands on every compile line (cmake/msvc-loop-guard.cmake), so ninja and the compiler cache compile anew where it changes.
  Both compare the headers a compile read. They cannot see that it would read another one now: a new header in front of the old one of the same name, or one that
  __has_include did not find before. So a name is listed when it lies in more than one place or when a source asks for it; any other new header leaves the list as it is.
  Not covered: a new header with the name of one of the dependencies' or the system's, and one the build itself makes (neither is searched here).
  Exit code 0 = the list is whole (written when it differs), 1 = it could not be made: none is left behind, and that is said.
#>
param([Parameter(Mandatory)][string]$Out, [Parameter(Mandatory)][string]$Tree, [string]$Engine = '')
$ErrorActionPreference = 'Stop'
try {
    $at = @{}; $asked = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($t in @{ n = 'src'; d = $Tree }, @{ n = 'engine'; d = $Engine }) {
        if (-not $t.d) { continue }
        if (-not (Test-Path -LiteralPath "$($t.d)\.git")) { throw "$($t.d) is no git tree" }
        $files = @(git -C $t.d ls-files -co --exclude-standard -- '*.h' '*.hh' '*.hpp' '*.hxx' '*.inc' '*.inl'); if ($LASTEXITCODE) { throw "git ls-files failed in $($t.d)" }
        foreach ($f in $files) { $k = ($f -split '/')[-1].ToLowerInvariant(); if (-not $at[$k]) { $at[$k] = [Collections.Generic.List[string]]::new() }; $at[$k].Add("$($t.n)/$f") }
        $asks = @(git -C $t.d grep -h --untracked -I -E '__has_include' -- '*.h' '*.hh' '*.hpp' '*.hxx' '*.inc' '*.inl' '*.c' '*.cc' '*.cpp'); if ($LASTEXITCODE -gt 1) { throw "git grep failed in $($t.d)" }   # 1: no source asks
        foreach ($m in [regex]::Matches(($asks -join "`n"), '__has_include\s*\(\s*["<](?:[^">]*/)?([^">/]+)[">]')) { [void]$asked.Add($m.Groups[1].Value) }
    }
    $names = [string[]]@($at.Keys | Where-Object { $at[$_].Count -gt 1 -or $asked.Contains($_) }); [Array]::Sort($names, [StringComparer]::Ordinal)
    $text = -join ($names | ForEach-Object { $p = [string[]]$at[$_]; [Array]::Sort($p, [StringComparer]::Ordinal); "$_ $($p -join ' ')`n" })
    if (-not ((Test-Path -LiteralPath $Out) -and [IO.File]::ReadAllText($Out) -ceq $text)) { [IO.File]::WriteAllText($Out, $text) }
    exit 0
} catch {
    Remove-Item -LiteralPath $Out -ErrorAction SilentlyContinue
    Write-Host "header-names: no list ($($_.Exception.Message)): a new header in front of an old one goes unseen in this build tree, and the compiler cache asks the preprocessor"; exit 1
}
