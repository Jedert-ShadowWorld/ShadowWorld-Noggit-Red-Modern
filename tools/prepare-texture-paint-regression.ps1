param([Parameter(Mandatory=$true)][string]$OutputPath)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$source = [IO.File]::ReadAllText((Join-Path $root 'src\noggit\texture_set.cpp'))
function Read-Section([string]$begin, [string]$end) {
  $start = $source.IndexOf($begin)
  $stop = $source.IndexOf($end, $start)
  if ($start -lt 0 -or $stop -le $start) { throw "Texture paint extraction marker missing: $begin" }
  return $source.Substring($start, $stop - $start)
}
$helper = Read-Section 'namespace' 'TextureSet::TextureSet ('
$methods = Read-Section 'bool TextureSet::paintTexture(' ' size_t const& TextureSet::num()'
$methods += Read-Section 'TextureSet::LayerWeights TextureSet::layerWeightsAt' 'unsigned TextureSet::sum_alpha'
$methods += Read-Section 'int TextureSet::get_texture_index_or_add(' 'auto TextureSet::getDoodadMappingBase('
$methods += "namespace {`n" + (Read-Section '  bool layer_has_visible_weight(' 'int TextureSet::texture_id(')
$methods += Read-Section 'std::uint8_t TextureSet::getDoodadActiveLayerIdAt(' '// this is actually uint1_t'
$methods += Read-Section 'bool const TextureSet::getDoodadDisabledAt(' 'Noggit::GroundEffectBrush::Source TextureSet::groundEffectSource('
$methods += Read-Section 'auto TextureSet::groundEffectLayers(' 'auto TextureSet::getEffectForLayer('
$methods += Read-Section 'unsigned TextureSet::sum_alpha(' 'void TextureSet::create_temporary_alphamaps_if_needed('
$fixture = [IO.File]::ReadAllText((Join-Path $root 'tests\texture-paint-regression.inc'))
if (!$fixture.Contains('// ACTUAL_PAINT_HELPER') -or !$fixture.Contains('// ACTUAL_PAINT_METHODS')) {
  throw 'Texture paint fixture markers missing'
}
[IO.File]::WriteAllText($OutputPath, $fixture.Replace('// ACTUAL_PAINT_HELPER', $helper).Replace('// ACTUAL_PAINT_METHODS', $methods))
