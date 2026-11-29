param([Parameter(Mandatory=$true)][string]$OutputPath)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$fixture = [IO.File]::ReadAllText((Join-Path $root 'tests/sky-render-regression.inc'))
foreach ($part in @(
  @('src/noggit/rendering/ModelRender.cpp', 'void ModelRender::draw(glm::mat4x4 const& model_view', 'void ModelRender::draw(glm::mat4x4 const& model_view', '// ACTUAL_DRAW'),
  @('src/noggit/Sky.cpp', 'std::optional<ZoneLightVertex> Skies::zoneVertexAt(', 'Sky* Skies::findClosestSkyByWeight()', '// ACTUAL_WEIGHTS')
)) {
  $source = [IO.File]::ReadAllText((Join-Path $root $part[0]))
  $start = $source.IndexOf($part[1])
  $end = $source.IndexOf($part[2], $start + $part[1].Length)
  if ($start -lt 0 -or $end -lt 0) { throw "Missing extraction markers in $($part[0])" }
  $fixture = $fixture.Replace($part[3], $source.Substring($start, $end - $start))
}
[IO.File]::WriteAllText($OutputPath, $fixture)
