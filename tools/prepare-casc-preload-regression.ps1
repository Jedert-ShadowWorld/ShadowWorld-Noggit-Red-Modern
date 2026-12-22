param([Parameter(Mandatory=$true)][string]$OutputPath)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$source = [IO.File]::ReadAllText((Join-Path $root 'src\external\blizzard-archive-library\src\CASCArchive.cpp'))
$start = $source.IndexOf('  std::string describe_find_data(', [StringComparison]::Ordinal)
$end = $source.IndexOf('CASCArchive::CASCArchive(', $start, [StringComparison]::Ordinal)
if ($start -lt 0 -or $end -lt 0) { throw 'CASC preload extraction markers missing' }
$code = $source.Substring($start, $end - $start).TrimEnd()
# Exclude the enclosing source namespace's closing brace.
$code = $code.Substring(0, $code.LastIndexOf('}'))
$fixture = [IO.File]::ReadAllText((Join-Path $root 'tests\casc-preload-regression.inc'))
[IO.File]::WriteAllText($OutputPath, $fixture.Replace('// ACTUAL_CASC_PRELOAD', $code))
