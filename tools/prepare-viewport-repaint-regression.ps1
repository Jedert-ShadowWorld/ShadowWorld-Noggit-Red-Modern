param([Parameter(Mandatory=$true)][string]$OutputPath)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$source = [IO.File]::ReadAllText((Join-Path $root 'src\noggit\MapView.cpp'))
$start = $source.IndexOf('void MapView::paintGL()', [StringComparison]::Ordinal)
$end = $source.IndexOf('  if (!_gl_initialized)', $start, [StringComparison]::Ordinal)
if ($start -lt 0 -or $end -lt 0) { throw 'Viewport paint extraction marker missing' }
$fixture = [IO.File]::ReadAllText((Join-Path $root 'tests\viewport-repaint-regression.inc'))
$fixture = $fixture.Replace('// ACTUAL_PAINT_ENTRY', $source.Substring($start, $end - $start))
[IO.File]::WriteAllText($OutputPath, $fixture)
