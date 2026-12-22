#include <noggit/formats/adt/RetailTerrainPatch.hpp>
#include <iostream>

using namespace Noggit::Formats::ADT;
using namespace RetailTerrainPatch;

void check(bool condition, char const* message)
{
  if (!condition) throw std::runtime_error(message);
}

static_assert(supportsPredominantRemap(70575));
static_assert(supportsPredominantRemap(71423));
static_assert(!supportsPredominantRemap(71424));

int main()
try
{
  Bytes placements(3 * 36);
  put(placements, 0, 2500297);
  put(placements, 34, 0x200, 2);
  put(placements, 36, 1835134);
  put(placements, 70, 0x40, 2);
  put(placements, 72, 1982840);
  auto const originalPlacements = placements;
  bool invalidId = false;
  try
  {
    normalizeDoodadFileIds(placements, [](unsigned id) { return id == 2500297; });
  }
  catch (std::runtime_error const&) { invalidId = true; }
  check(invalidId && placements == originalPlacements, "invalid model ID left a partial repair");
  auto models = [](unsigned id) { return id == 2500297 || id == 1982840; };
  check(normalizeDoodadFileIds(placements, models) == 2, "wrong M2 repair count");
  auto expectedPlacements = originalPlacements;
  expectedPlacements[34] |= 0x40;
  expectedPlacements[106] |= 0x40;
  check(placements == expectedPlacements, "M2 repair changed bytes outside the flags");
  check(!normalizeDoodadFileIds(placements, models), "M2 repair changed a normalized tile");

  Bytes root(128), layers(9 * 16), alpha(8 * 4096), extended(16);
  for (unsigned i = 0; i < 9; ++i)
  {
    put(layers, 16 * i, i + 100);
    put(layers, 16 * i + 12, i + 200);
    if (i)
    {
      put(layers, 16 * i + 4, 0x100 | (i & 1 ? 0x80 : 0));
      put(layers, 16 * i + 8, (i - 1) * 4096);
      alpha[(i - 1) * 4096 + 233] = static_cast<std::uint8_t>(i);
    }
  }
  auto const originalLayers = layers;
  auto const originalAlpha = alpha;
  swapOverlays(layers, alpha, 4, 8, root, extended);
  check(word(layers, 4 * 16) == 108 && word(layers, 4 * 16 + 12) == 208, "layer metadata did not move");
  check(alpha[3 * 4096 + 233] == 8 && alpha[7 * 4096 + 233] == 4, "alpha did not move");
  swapOverlays(layers, alpha, 4, 8, root, extended);
  check(layers == originalLayers && alpha == originalAlpha, "reverse swap did not recover the original bytes");
  extended[0] = 1;
  bool rejected = false;
  try { swapOverlays(layers, alpha, 4, 8, root, extended); }
  catch (std::runtime_error const&) { rejected = true; }
  check(rejected && layers == originalLayers && alpha == originalAlpha, "unknown MPTX was not rejected safely");

  put(root, 0, 0x10000);
  root[20 + 3] = 0xFF;
  check(setHole(root, 4, 3, false) && root[23] == 0xEF, "hole edit erased more than one cell");
  check(!setHole(root, 4, 3, false) && setHole(root, 4, 3, true), "hole edits are not idempotent");
  put(root, 0, 0x8000);
  put(root, 60, 0x20, 2);
  check(!setHole(root, 7, 7, false) && word(root, 0) == 0x8000, "no-op converted a coarse mask");
  check(setHole(root, 3, 3, false) && word(root, 0) == 0x18000, "coarse mask was not promoted");
  check(word(root, 20) == 0x040C0000 && word(root, 24) == 0, "promotion lost an adjacent fine cell");

  constexpr unsigned layer = 256 * 12;
  constexpr unsigned bitmap = layer + 24;
  Bytes water(bitmap + 2);
  put(water, 0, layer);
  put(water, 4, 1);
  put(water, layer, 5, 2);
  RetailLiquid::putf(water, layer + 4, 57);
  RetailLiquid::putf(water, layer + 8, 57);
  water[layer + 14] = water[layer + 15] = 3;
  put(water, layer + 16, bitmap);
  water[bitmap] = 255;
  water[bitmap + 1] = 1;
  auto before = water;
  auto const clipped = clipLiquid(water, 2., 2., 3., 16., 57., 5);
  check(clipped.kept == 3 && clipped.removed == 6 && clipped.edge == 3, "wrong boundary rasterization");
  before[bitmap] = 0xB;
  before[bitmap + 1] = 0;
  check(water == before, "liquid clip changed unrelated bytes");
  check(!clipLiquid(water, 2., 2., 3., 16., 57., 5).removed, "water clip is not idempotent");

  std::array<std::uint8_t, 16> base{};
  std::array<std::uint8_t, 16> factors{};
  factors[0] = 0x02; // cell 0: factor 2 (slot 8) -> fallback
  factors[1] = 0x01; // cell 4: factor 1 (slot 4) -> direct remap to 5
  std::array<int, 8> destinations{0, 1, 2, 3, 5, 4, 6, 7};
  unsigned collapsed = 0;
  auto const remapped = remapPredominant70575(base, factors, destinations,
    [](unsigned cell, unsigned, unsigned factor) { return cell == 0 && factor == 2 ? 3 : -1; },
    &collapsed);
  check(collapsed == 1, "expected exactly one collapsed MPTX cell");
  check((base[0] & 3u) == 3u && (remapped[0] & 3u) == 0u, "fallback target was not written to slot 3");
  check((base[1] & 3u) == 1u && (remapped[1] & 3u) == 1u, "direct remap to slot 5 was not preserved");
}
catch (std::exception const& error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
