param([Parameter(Mandatory=$true)][string]$OutputPath)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$fixture = [IO.File]::ReadAllText((Join-Path $root 'tests/lighting-ui-regression.inc'))
$sources = [IO.File]::ReadAllText((Join-Path $root 'src/noggit/ui/tools/LightEditor/LightingSources.cpp'))
$map = [IO.File]::ReadAllText((Join-Path $root 'src/noggit/ui/tools/LightEditor/MapLightEditor.cpp'))
$start = $sources.IndexOf('namespace' + [Environment]::NewLine)
if ($start -lt 0) { $start = $sources.IndexOf("namespace`n") }
$end = $sources.IndexOf('void LightEditor::exportRetailLighting()')
$mapStart = $map.IndexOf('void LightEditor::setupMapLightsTab(')
if ($start -lt 0 -or $end -lt $start -or $mapStart -lt 0) { throw 'Missing lighting UI fixture markers' }
$code = $sources.Substring($start, $end - $start) + $map.Substring($mapStart)
$mapping = [IO.File]::ReadAllText((Join-Path $root 'src/noggit/mapping/MappingLights.cpp'))
$mappingStart = $mapping.IndexOf('namespace Noggit::Mapping')
if ($mappingStart -lt 0) { throw 'Missing mapping light commands' }
$code += $mapping.Substring($mappingStart)
$editor = [IO.File]::ReadAllText((Join-Path $root 'src/noggit/ui/tools/LightEditor/LightEditor.cpp'))
foreach ($markers in @(
    ,@('std::optional<glm::vec3> LightEditor::movableLightPosition(', 'Sky* Noggit::Ui::Tools::LightEditor::get_selected_sky() const')
    ,@('void LightEditor::clearViewportSelection()', 'void LightEditor::load_light_param(')
)) {
    $start = $editor.IndexOf($markers[0])
    $end = $editor.IndexOf($markers[1])
    if ($start -lt 0 -or $end -le $start) { throw "Missing fixture method $($markers[0])" }
    $code += $editor.Substring($start, $end - $start)
}
$terrain = [IO.File]::ReadAllText((Join-Path $root 'src/noggit/ui/tools/LightEditor/TerrainLightInspector.cpp'))
$terrainStart = $terrain.IndexOf('int LightEditor::shadowSampleAt')
if ($terrainStart -lt 0) { throw 'Missing terrain inspector fixture marker' }
$code += $terrain.Substring($terrainStart)
$placement = [IO.File]::ReadAllText((Join-Path $root 'src/noggit/ui/tools/LightEditor/LightPlacement.cpp'))
$placementStart = $placement.IndexOf('QWidget* LightEditor::createLightPlacementControls(')
if ($placementStart -lt 0) { throw 'Missing object placement fixture marker' }
$code += $placement.Substring($placementStart)
$code = $code.Replace('QMessageBox::', 'FixtureMessageBox::')
[IO.File]::WriteAllText($OutputPath, $fixture.Replace('// PRODUCTION_CODE', $code))
