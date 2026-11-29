param([Parameter(Mandatory=$true)][string]$OutputPath)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$fixture = [IO.File]::ReadAllText((Join-Path $root 'tests/texture-identity-regression.inc'))
$pool = [IO.File]::ReadAllText((Join-Path $root 'src/noggit/AsyncObjectMultimap.hpp'))
$keysStart = $pool.IndexOf('struct pair_hash')
$keysEnd = $pool.IndexOf('namespace Noggit', $keysStart)
$source = [IO.File]::ReadAllText((Join-Path $root 'src/noggit/scoped_blp_texture_reference.cpp'))
$sourceStart = $source.IndexOf('namespace')
if ($keysStart -lt 0 -or $keysEnd -le $keysStart -or $sourceStart -lt 0) {
  throw 'Texture identity production fixture markers are missing'
}
$fixture = $fixture.Replace('// ACTUAL_KEY_IDENTITY', $pool.Substring($keysStart, $keysEnd - $keysStart))
$fixture = $fixture.Replace('// ACTUAL_SCOPED_REFERENCE', $source.Substring($sourceStart))
$tile = [IO.File]::ReadAllText((Join-Path $root 'src/noggit/MapTile.cpp'))
$tileStart = $tile.IndexOf('texture_heightmapping_data MapTile::GetTextureHeightMappingData(')
$tileEnd = $tile.IndexOf('std::map<std::uint32_t, texture_heightmapping_data> MapTile::textureMaterialSettings()', $tileStart)
if ($tileStart -lt 0 -or $tileEnd -le $tileStart) { throw 'Missing tile texture metadata getter' }
$fixture = $fixture.Replace('// ACTUAL_TILE_TEXTURE_PARAMETERS', $tile.Substring($tileStart, $tileEnd - $tileStart))
[IO.File]::WriteAllText($OutputPath, $fixture)
