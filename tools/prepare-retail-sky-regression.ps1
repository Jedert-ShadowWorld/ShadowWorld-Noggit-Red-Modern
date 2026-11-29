param([Parameter(Mandatory=$true)][string]$OutputPath)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$fixture = [IO.File]::ReadAllText((Join-Path $root 'tests/retail-sky-regression.inc'))
$source = [IO.File]::ReadAllText((Join-Path $root 'src/noggit/client_data/ShadowlandsSkyDB2Bridge.cpp'))
$start = $source.IndexOf('namespace' + [Environment]::NewLine)
if ($start -lt 0) { $start = $source.IndexOf("namespace`n") }
if ($start -lt 0) { throw 'Missing sky bridge namespace' }
$fixture = $fixture.Replace('// ACTUAL_BRIDGE', $source.Substring($start))
[IO.File]::WriteAllText($OutputPath, $fixture)
