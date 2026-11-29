param([Parameter(Mandatory=$true)][string]$OutputPath)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$source = [IO.File]::ReadAllText((Join-Path $root 'src/noggit/ui/windows/projectSelection/NoggitProjectSelectionWindow.cpp'))
$start = $source.IndexOf('  bool const force_project_selector =')
$end = $source.IndexOf('  _settings = new Noggit::Ui::settings(this);', $start)
if ($start -lt 0 -or $end -lt $start) { throw 'Missing launcher startup routing markers' }
$fixture = [IO.File]::ReadAllText((Join-Path $root 'tests/startup-project-regression.inc'))
[IO.File]::WriteAllText($OutputPath, $fixture.Replace('// PRODUCTION_STARTUP_ROUTING', $source.Substring($start, $end - $start)))
