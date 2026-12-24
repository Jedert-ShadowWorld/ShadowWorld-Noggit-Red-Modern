param([Parameter(Mandatory=$true)][string]$OutputPath)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$source = [IO.File]::ReadAllText((Join-Path $root 'src\noggit\ModelInstance.cpp'))
$start = $source.IndexOf('ModelInstance::ModelInstance(ModelInstance&&')
$end = $source.IndexOf('void ModelInstance::updateEmitters(')
if ($start -lt 0 -or $end -le $start) { throw 'ModelInstance move methods not found' }
$fixture = [IO.File]::ReadAllText((Join-Path $root 'tests\m2-placement-regression.inc'))
[IO.File]::WriteAllText($OutputPath, $fixture.Replace('// MOVE_METHODS', $source.Substring($start, $end - $start)))
