param([Parameter(Mandatory=$true)][string]$OutputPath)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$source = [IO.File]::ReadAllText((Join-Path $root 'src\noggit\rendering\Primitives.cpp'))
$start = $source.IndexOf('  void Line::initSpline()')
if ($start -lt 0) { throw 'Line renderer extraction marker missing' }
$fixture = [IO.File]::ReadAllText((Join-Path $root 'tests\line-render-regression.inc'))
$fixture = $fixture.Replace('// ACTUAL_LINE_RENDERER', $source.Substring($start))
[IO.File]::WriteAllText($OutputPath, $fixture)
