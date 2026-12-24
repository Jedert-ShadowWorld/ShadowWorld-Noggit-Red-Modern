// Exercises the production alpha blend and paint/replace methods. The doubles
// below isolate texture identity, cleanup and dirty notification from Qt/GL.
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <noggit/GroundEffectBrush.hpp>
#include <noggit/formats/adt/PredominantMap.hpp>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <vector>

constexpr int MAX_TEXTURE_LAYERS = 16;
constexpr int RETAIL_CLIENT_TEXTURE_LAYERS = 8;
constexpr float CHUNKSIZE = 32.f, TEXDETAILSIZE = CHUNKSIZE / 64.f;
struct tmp_edit_alpha_values
{
  std::array<std::array<float, 4096>, MAX_TEXTURE_LAYERS> map{};
  auto& operator[](std::size_t i) { return map.at(i); }
};
namespace misc
{
  bool float_equals(double a, double b) { return std::abs(a - b) < 0.000001; }
  float dist(float x, float z, float a, float b) { return std::hypot(x - a, z - b); }
  float getShortestDist(float x, float z, float a, float b, float size)
  { return dist(x, z, std::clamp(x, a, a + size), std::clamp(z, b, b + size)); }
  bool square_is_in_circle(float x, float z, float r, float a, float b, float size)
  { return std::max({dist(x,z,a,b),dist(x,z,a+size,b),dist(x,z,a,b+size),dist(x,z,a+size,b+size)}) <= r; }
}
// ACTUAL_PAINT_HELPER

using scoped_blp_texture_reference = int;
namespace Grass = Noggit::GroundEffectBrush;
struct texture_heightmapping_data {};
struct Brush { float getRadius() const { return 4.f; } float getValue(float) const { return 1.f; } };
namespace ChunkUpdateFlags { constexpr int ALPHAMAP = 1, DETAILDOODADS_EXCLUSION = 2, GROUND_EFFECT = 4; }
struct Chunk
{
  int edits = 0;
  int updates = 0;
  bool dirty = false;
  void registerChunkUpdate(int flags)
  {
    ++edits;
    updates |= flags;
    dirty |= (flags & ChunkUpdateFlags::ALPHAMAP) != 0;
  }
  bool doodadMappingNeedsUpdate() const { return dirty; }
  void clearDoodadMappingNeedsUpdate() { dirty = false; }
};
struct TextureSet
{
  using LayerWeights = std::array<float, MAX_TEXTURE_LAYERS>;
  struct Alpha
  {
    std::array<unsigned char,4096> bytes{};
    unsigned char getAlpha(std::size_t i) const { return bytes.at(i); }
    void setAlpha(std::uint8_t const* data) { std::copy_n(data, bytes.size(), bytes.begin()); }
  };
  std::array<std::unique_ptr<Alpha>, MAX_TEXTURE_LAYERS-1> alphamaps;
  using DoodadMapping = Noggit::Formats::ADT::PredominantMap;
  DoodadMapping _doodadMapping;
  std::optional<DoodadMapping> _previewDoodadMapping;
  DoodadMapping const& doodadMappingState();
  void restoreDoodadMapping(DoodadMapping const&);
  std::array<std::uint8_t, 8> _doodadStencil{};
  Grass::State groundEffectState();
  void restoreGroundEffectState(Grass::State const&);
  // Stand in for texture identity and GroundEffectTexture DB lookup only.
  std::vector<Grass::Source> groundLayers;
  Grass::Source groundEffectSource(std::size_t layer) const { return groundLayers.at(layer); }
  auto groundEffectLayers() const -> std::optional<std::array<Grass::Source, MAX_TEXTURE_LAYERS>>;
  std::vector<Grass::Source> groundEffectSources(unsigned, unsigned) const;
  Grass::Result previewGroundEffectCells(std::uint64_t, Grass::Mode, Grass::Source const&, Grass::State&,
                                         std::uint64_t* = nullptr) const;
  bool const getDoodadDisabledAt(int, int);
  std::uint8_t getDoodadActiveLayerIdAt(unsigned, unsigned);
  LayerWeights layerWeightsAt(std::size_t texel) const;
  LayerWeights get_textures_weight_for_unit(unsigned x, unsigned y) const;
  void updateDoodadMapping();
  std::vector<int> textures;
  std::size_t nTextures = 0;
  std::unique_ptr<tmp_edit_alpha_values> tmp_edit_values = std::make_unique<tmp_edit_alpha_values>();
  Chunk chunk;
  Chunk* _chunk = &chunk;
  int texture_id(int texture) const
  { auto i = std::find(textures.begin(), textures.end(), texture); return i == textures.end() ? -1 : int(i - textures.begin()); }
  int limit = MAX_TEXTURE_LAYERS;
  int paintLayerLimit() const { return limit; }
  int addTexture(int texture, std::optional<texture_heightmapping_data> = {})
  { if(nTextures == MAX_TEXTURE_LAYERS) return -1; textures.push_back(texture); ++chunk.edits; return int(nTextures++); }
  int get_texture_index_or_add(int texture, float target, std::optional<texture_heightmapping_data> = {});
  bool eraseUnusedTextures()
  {
    bool erased = false;
    for (int i = int(nTextures) - 1; i >= 0; --i)
      if (std::all_of((*tmp_edit_values)[i].begin(), (*tmp_edit_values)[i].end(), [](float a) { return a == 0.f; }))
      {
        for (int j = i; j < int(nTextures) - 1; ++j) (*tmp_edit_values)[j].swap((*tmp_edit_values)[j + 1]);
        (*tmp_edit_values)[nTextures - 1].fill(0.f);
        textures.erase(textures.begin() + i); --nTextures; erased = true;
      }
    return erased;
  }
  unsigned sum_alpha(std::size_t) const;
  int trimLayersAbove(std::size_t, bool);
  int compactLayersBelow(std::size_t);
  bool apply_alpha_changes();
  void swap_layers(int base, int layer)
  {
    if (base != 0) throw std::logic_error("Expected base promotion");
    std::swap(textures[base], textures[layer]);
    for (int i = 0; i < 4096; ++i) alphamaps[layer-1]->bytes[i] = 255 - sum_alpha(i);
  }
  void eraseTexture(std::size_t layer)
  {
    textures.erase(textures.begin() + layer);
    for (auto i = layer; i + 1 < nTextures; ++i) alphamaps[i-1] = std::move(alphamaps[i]);
    alphamaps[nTextures-2].reset();
    --nTextures;
  }
  void create_temporary_alphamaps_if_needed() {}
  bool replace_texture(int, int) { throw std::logic_error("Unexpected whole-chunk path"); }
  bool paintTexture(float, float, float, float, Brush*, float, float, int, std::optional<texture_heightmapping_data> = {});
  bool replace_texture(float, float, float, float, float, int const&, int, bool);
};
constexpr int MAX_ALPHAMAPS = MAX_TEXTURE_LAYERS - 1;
using Alphamap = TextureSet::Alpha;
// ACTUAL_PAINT_METHODS

void require(bool condition, char const* message) { if(!condition) throw std::runtime_error(message); }

bool sameGroundState(Grass::State const& a, Grass::State const& b)
{
  return a.stencil == b.stencil && a.mapping.base == b.mapping.base &&
         a.mapping.factors == b.mapping.factors && a.mapping.layout == b.mapping.layout &&
         a.mapping.refreshCells == b.mapping.refreshCells;
}

void groundBrushFootprint()
{
  using namespace Grass;
  constexpr float unit = CHUNKSIZE / 8;
  constexpr float left = -64, top = 128;
  constexpr float right = left + CHUNKSIZE, bottom = top + CHUNKSIZE;
  for (unsigned z = 0; z < 8; ++z)
    for (unsigned x = 0; x < 8; ++x)
    {
      auto const bit = std::uint64_t{1} << (8 * z + x);
      float const u = left + x * unit, v = top + z * unit;
      require(brushMask(left, top, u, v, 0, unit) == bit &&
              brushMask(left, top, u + 2, v + 2, 1, unit) == bit,
              "Ground brush selected the wrong cell or included a neighbor");
      State state{};
      require(paintCell(state, x, z, Mode::Exclude, {}, {}, {}).changed == 1 &&
              state.stencil[z] == (1u << x), "Exclusion bit does not match the MCNK row and column");
      require(paintCell(state, x, z, Mode::Restore, {}, {}, {}).changed == 1 &&
              sameGroundState(state, State{}), "Restoring one cell left a stray stencil bit");
    }

  require(brushMask(left, top, right, bottom, 0, unit) == 0 &&
          brushMask(right, top, right, bottom, 0, unit) == 0 &&
          brushMask(left, bottom, right, bottom, 0, unit) == 0 &&
          brushMask(right, bottom, right, bottom, 0, unit) == 1,
          "Point brush on a four-chunk corner must have exactly one owner");
  require(brushMask(left, top, right, bottom, 1, unit) == (1ull << 63) &&
          brushMask(right, top, right, bottom, 1, unit) == (1ull << 56) &&
          brushMask(left, bottom, right, bottom, 1, unit) == (1ull << 7) &&
          brushMask(right, bottom, right, bottom, 1, unit) == 1,
          "Circle crossing a four-chunk corner missed or flipped a cell");
  require(brushMask(left, top, left - 2, top, 1, unit) == 0 &&
          brushMask(left, top, left, top, 64, unit) == ~std::uint64_t{0},
          "Exterior or whole-chunk ground brush footprint was clipped incorrectly");
  auto const nan = std::numeric_limits<float>::quiet_NaN();
  require(!brushMask(left, top, nan, top, 1, unit) && !brushMask(left, top, left, top, -1, unit) &&
          !brushMask(left, top, left, top, 1, 0), "Invalid ground brush footprint mutated terrain");
  State invalid{};
  require(paintCell(invalid, 8, 0, Mode::Exclude, {}, {}, {}).unsupported == 1 &&
          paintCell(invalid, 0, 8, Mode::Exclude, {}, {}, {}).unsupported == 1 &&
          sameGroundState(invalid, State{}), "Ground brush accepted invalid coordinates");
}

void groundBrushSource()
{
  using namespace Grass;
  using Layout = TextureSet::DoodadMapping::Layout;
  Source const grass{"grass.blp", 123, 42};
  std::array<Source, 9> layers{};
  std::array<float, 9> weights{};
  layers[1] = {"grass.blp", 456, 42}; // Same texture, different effect.
  layers[2] = {"grass.blp", 123, 99}; // Matching name, conflicting file IDs.
  weights[1] = weights[2] = 45;
  State state{};
  state.mapping.layout = Layout::Retail;
  state.mapping.set(1, 6, 5);
  state.stencil[6] = 0x80;
  auto select = [&](Source const& source, unsigned Result::* expected)
  {
    auto const before = state;
    auto const r = paintCell(state, 1, 6, Mode::Source, source, layers, weights);
    require(r.*expected == 1 && r.changed + r.unchanged + r.blocked + r.missing +
            r.ambiguous + r.unsupported + r.uncovered == 1, "Unexpected ground source result");
    require(r.changed || sameGroundState(state, before), "Rejected selection modified a cell");
  };
  select(grass, &Result::missing);
  for (std::uint32_t id : {0u, ~0u})
  {
    layers[3] = {"grass.blp", id, 42};
    weights[3] = 1;
    select(layers[3], &Result::missing);
  }
  layers[4] = layers[7] = grass;
  select(grass, &Result::uncovered);
  weights[4] = -1;
  weights[7] = std::numeric_limits<float>::quiet_NaN();
  select(grass, &Result::uncovered);
  weights[7] = std::numeric_limits<float>::infinity();
  select(grass, &Result::uncovered);
  weights[7] = 1;
  weights[4] = 8;
  select(grass, &Result::ambiguous);
  weights[4] = 0;
  auto const before = state;
  require(paintCell(state, 1, 6, Mode::Source, grass, layers, std::span(weights).first(7)).unsupported == 1 &&
          sameGroundState(state, before), "Incomplete coverage array changed the selected layer");
  select({"alias.blp", 123, 42}, &Result::changed);
  require(state.mapping.at(1, 6) == 7 && state.stencil[6] == 0x80, "Covered duplicate did not win");
  // With only a filename the two covered IDs (slots 2 and 7) cannot be distinguished.
  select({"grass.blp", 123, 0}, &Result::ambiguous);
  weights[2] = 0;
  select({"grass.blp", 123, 0}, &Result::unchanged);
  layers[8] = {"extra.blp", 123, 321};
  weights[8] = 1;
  select(layers[8], &Result::unsupported);
  select(layers[1], &Result::changed);
  require(state.mapping.at(1, 6) == 1 && state.mapping.factors[12] == 0,
          "Choosing a low slot left a stale high bit");
  state.mapping = {}; // Enter a legacy chunk with only the base plane.
  select(grass, &Result::unsupported);
  std::swap(layers[1], layers[7]);
  select(grass, &Result::changed);
  require(state.mapping.at(1, 6) == 1, "The same source used its old slot across a chunk boundary");
  state.mapping.layout = Layout::Opaque;
  select(layers[1], &Result::unsupported);
  auto const opaque = state;
  require(paintCell(state, 1, 6, Mode::Exclude, {}, {}, {}).changed == 1, "Opaque plane blocked exclusion");
  select(grass, &Result::blocked);
  require(paintCell(state, 1, 6, Mode::Restore, {}, {}, {}).changed == 1 && sameGroundState(state, opaque),
          "Exclusion changed the opaque plane");
}

void groundBrushTextureSet()
{
  using namespace Grass;
  TextureSet terrain;
  terrain.tmp_edit_values.reset();
  terrain.nTextures = 8;
  terrain.groundLayers.resize(terrain.nTextures);
  terrain.groundLayers[0] = {"rock.blp", 55, 10};
  terrain.groundLayers[7] = {"meadow.blp", 99, 80};
  auto const grass = terrain.groundLayers[7];
  for (auto& map : terrain.alphamaps) map = std::make_unique<Alphamap>();
  // Only the last texel of cell (6,2) has a grass contribution, well below
  // the base layer's coverage. Selection must use coverage, not dominance.
  constexpr auto cell = 1ull << (2 * 8 + 6);
  constexpr auto texel = (2 * 8 + 7) * 64 + 6 * 8 + 7;
  terrain.alphamaps[6]->bytes[texel] = 1;
  State original{};
  original.mapping.layout = TextureSet::DoodadMapping::Layout::Retail;
  original.mapping.set(2, 6, 5);
  original.stencil[2] = 0x80;
  terrain.restoreGroundEffectState(original);
  terrain.chunk.updates = 0;
  require(terrain.getDoodadDisabledAt(-1, 0) && terrain.getDoodadDisabledAt(0, -1) &&
          terrain.getDoodadDisabledAt(8, 0) && terrain.getDoodadDisabledAt(0, 8),
          "Out-of-bounds terrain cells accepted detail doodads");
  auto const edits = terrain.chunk.edits;
  auto preview = terrain.groundEffectState();
  std::uint64_t skipped = ~std::uint64_t{0};
  auto const r = terrain.previewGroundEffectCells(cell | (cell >> 1) | (cell << 1), Mode::Source, grass, preview, &skipped);
  require(skipped == ((cell >> 1) | (cell << 1)), "Highlight only uncovered and protected cells");
  require(r.changed == 1 && r.uncovered == 1 && r.blocked == 1, "Mixed brush lost its per-cell outcomes");
  auto selected = original;
  selected.mapping.set(6, 2, 7);
  require(sameGroundState(preview, selected) && sameGroundState(terrain.groundEffectState(), original) &&
          terrain.chunk.edits == edits, "Ground preview changed live terrain or an unrelated cell");
  terrain.restoreGroundEffectState(preview);
  require(terrain.chunk.updates == ChunkUpdateFlags::GROUND_EFFECT,
          "Choosing a source dirtied terrain alpha or the exclusion mask");
  terrain.chunk.updates = 0;
  require(terrain.getDoodadActiveLayerIdAt(6, 2) == 7 && terrain.getDoodadActiveLayerIdAt(2, 6) == 5,
          "Committed source lost its MPTX bit or overwrote the transposed cell");
  require(terrain.previewGroundEffectCells(cell, Mode::Exclude, {}, preview).changed == 1,
          "Exclusion was not applied");
  terrain.restoreGroundEffectState(preview);
  require(terrain.chunk.updates == ChunkUpdateFlags::DETAILDOODADS_EXCLUSION,
          "Exclusion changed more than the mask");
  auto const excluded = terrain.groundEffectState();
  require(terrain.getDoodadDisabledAt(6, 2) && !terrain.getDoodadDisabledAt(2, 6) &&
          excluded.stencil[2] == 0xc0, "Committed stencil lost an adjacent cell");
  auto const candidates = terrain.groundEffectSources(6, 2);
  require(candidates.size() == 2 && std::find(candidates.begin(), candidates.end(), grass) != candidates.end() &&
          terrain.groundEffectSources(5, 2) == std::vector<Source>{terrain.groundLayers[0]} &&
          terrain.groundEffectSources(8, 2).empty(), "Picker ignored coverage, stencil or cell bounds");
  require(terrain.previewGroundEffectCells(cell, Mode::Exclude, {}, preview).unchanged == 1 &&
          terrain.previewGroundEffectCells(cell, Mode::Source, terrain.groundLayers[0], preview).blocked == 1 &&
          sameGroundState(preview, excluded), "A repeated or blocked stroke replaced the hidden source");
  auto const priorEdits = terrain.chunk.edits;
  terrain.restoreGroundEffectState(preview);
  require(terrain.chunk.edits == priorEdits, "Applying an unchanged snapshot dirtied the chunk");
  require(terrain.previewGroundEffectCells(cell, Mode::Restore, {}, preview).changed == 1 &&
          terrain.previewGroundEffectCells(cell, Mode::Restore, {}, preview).unchanged == 1 &&
          sameGroundState(preview, selected), "Restoring grass failed to reveal the previous source");
  terrain.restoreGroundEffectState(preview);
  // Exercise the state snapshots used by history with a no-op between undo and redo.
  terrain.restoreGroundEffectState(excluded);
  preview = terrain.groundEffectState();
  require(terrain.previewGroundEffectCells(0, Mode::Restore, {}, preview).changed == 0 &&
          sameGroundState(preview, excluded), "Empty stroke changed the restored snapshot");
  terrain.restoreGroundEffectState(selected);
  require(sameGroundState(terrain.groundEffectState(), selected) && !terrain.getDoodadDisabledAt(6, 2) &&
          terrain.alphamaps[6]->bytes[texel] == 1 && !terrain.chunk.dirty,
          "Redo changed terrain alpha, invalidated the mapping or lost the selected source");
  terrain.groundLayers[1] = grass;
  terrain.alphamaps[0]->bytes[texel] = 128;
  preview = terrain.groundEffectState();
  require(terrain.groundEffectSources(6, 2) == std::vector<Source>{terrain.groundLayers[0]} &&
          terrain.previewGroundEffectCells(cell, Mode::Source, grass, preview).ambiguous == 1 &&
          sameGroundState(preview, selected), "Picker or brush accepted overlapping duplicate sources");
  terrain.tmp_edit_values = std::make_unique<tmp_edit_alpha_values>();
  require(terrain.groundEffectSources(6, 2).empty() &&
          terrain.previewGroundEffectCells(cell, Mode::Source, terrain.groundLayers[0], preview).unsupported == 1 &&
          sameGroundState(preview, selected) && terrain.tmp_edit_values,
          "A transient alpha stroke was consumed by the ground effect brush");
  terrain.tmp_edit_values.reset();
  terrain.alphamaps[3].reset(); // Missing coverage for a different overlay also makes the base weight unknown.
  require(terrain.groundEffectSources(6, 2).empty() &&
          terrain.previewGroundEffectCells(cell, Mode::Source, terrain.groundLayers[0], preview).unsupported == 1 &&
          sameGroundState(preview, selected), "Picker or brush guessed coverage from incomplete MCAL");
  require(terrain.previewGroundEffectCells(cell, Mode::Exclude, {}, preview).changed == 1 &&
          terrain.previewGroundEffectCells(cell, Mode::Source, grass, preview).blocked == 1 &&
          sameGroundState(preview, excluded) &&
          terrain.previewGroundEffectCells(cell, Mode::Restore, {}, preview).changed == 1 &&
          sameGroundState(preview, selected), "Missing MCAL affected exclusion, its priority or restoration");
}

int main()
{
  try
  {
    groundBrushFootprint();
    groundBrushSource();
    groundBrushTextureSet();
    std::cout << "PASS: ground brush footprint, source coverage, exclusion and state snapshots\n";
    auto values = std::make_unique<tmp_edit_alpha_values>();
    (*values)[0][0] = 255.f;
    require(paint_alpha(*values, 2, 1, 0, 255.f, 0.5), "Paint did not change alpha");
    require((*values)[0][0] == 127.5f && (*values)[1][0] == 127.5f, "Two-layer pressure changed");
    require(!paint_alpha(*values, 2, 1, 0, 255.f, 0.0), "Zero pressure changed alpha");
    require(!paint_alpha(*values, 2, 1, 0, 127.5f, 1.0), "Identical target changed alpha");
    for (int n : {4, 16})
    {
      for (int i = 0; i < n; ++i) (*values)[i][0] = 255.f / n;
      require(paint_alpha(*values, n, n - 1, 0, 128.f, 0.4), "Multi-layer paint failed");
      float total = 0.f;
      for (int i = 0; i < n; ++i)
      {
        float v = (*values)[i][0];
        require(std::isfinite(v) && v >= 0.f && v <= 255.f, "Invalid layer weight"); total += v;
        require((*values)[i][1] == 0.f, "Paint changed a texel outside its footprint");
      }
      require(std::abs(total - 255.f) < 0.0001f, "Layer weight was not conserved");
    }

    using Mapping = TextureSet::DoodadMapping;
    if (auto* corpus = std::getenv("NOGGIT_PREDOMINANT_CORPUS"))
    {
      // Optional independent ROOT oracle. Five tiles, all MCNK cells including masked ones.
      std::ifstream input(corpus, std::ios::binary);
      TextureSet loaded;
      for (unsigned chunk = 0; chunk < 5 * 256; ++chunk)
      {
        Mapping native;
        input.read(reinterpret_cast<char*>(native.base.data()), 16);
        int const count = input.get();
        std::array<std::uint8_t,16> high{};
        input.read(reinterpret_cast<char*>(high.data()), 16);
        require(input && native.load(true, count, high), "Invalid MPTX corpus record");
        loaded.restoreDoodadMapping(native);
        for (unsigned cell = 0; cell < 64; ++cell)
          require(loaded.getDoodadActiveLayerIdAt(cell % 8, cell / 8) == input.get(), "CASC layer mismatch");
      }
      require(input.get() == EOF, "Unexpected extra MPTX records");
      std::cout << "PASS: 81920 CASC cell layer selections\n";
    }

    Mapping native;
    std::array<std::uint8_t, 16> high{};
    high[1] = 0x10;
    native.base[0] = 1u << 12;
    require(native.load(true, 1, high) && native.at(6,0) == 5 && native.at(0,6) == 0,
            "G02 MCNK (3,5) selection transposed or lost MPTX");
    auto swapped = native;
    swapped.remapSlots([](unsigned slot) { return slot == 5 ? 2u : slot == 2 ? 5u : slot; });
    require(swapped.at(6,0) == 2 && swapped.refreshCells == 0, "Visible slot reorder lost the authored choice");
    swapped.remapSlots([](unsigned slot) { return slot == 2 ? 9u : slot; });
    require(swapped.refreshCells == (1ull << 6), "Hidden slot promotion invalidated unrelated cells");
    auto opaque = native;
    require(!opaque.load(false, 1, high) && !opaque.load(true, 2, high) &&
            !opaque.load(true, 1, std::span(high).first(15)), "Unverified plane accepted");
    high[1] = 0x20;
    require(!opaque.load(true, 1, high), "Imported slot above seven was reinterpreted");
    opaque.set(6, 0, 0);
    require(opaque.base == native.base, "Opaque data changed");
    Mapping legacy;
    legacy.set(1, 7, 3);
    legacy.set(1, 7, 5);
    require(legacy.at(1, 7) == 3, "Legacy slot was truncated");

    TextureSet live;
    live.nTextures = 8;
    for (auto& map : live.alphamaps) map = std::make_unique<Alphamap>();
    live.restoreDoodadMapping(native);
    auto const before = live.doodadMappingState();
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 8; ++x)
        (*live.tmp_edit_values)[7][y * 64 + x] = 127.51f;
    live.chunk.registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP);
    require(live.getDoodadActiveLayerIdAt(0,0) == 7 && live.getDoodadActiveLayerIdAt(6,0) == 5 &&
            live.doodadMappingState().at(0,0) == 0, "Brush preview clobbered the saved or untouched choice");
    (*live.tmp_edit_values)[7].fill(0);
    live.chunk.registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP);
    require(live.getDoodadActiveLayerIdAt(0,0) == 0, "Retracted stroke left a stale selection");
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 8; ++x)
        (*live.tmp_edit_values)[7][y * 64 + x] = 127.51f;
    live.chunk.registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP);
    require(live.apply_alpha_changes() && live.getDoodadActiveLayerIdAt(0,0) == 7 &&
            live.getDoodadActiveLayerIdAt(6,0) == 5, "Commit jumped or reset the untouched authored cell");
    auto const after = live.doodadMappingState();
    live.chunk.registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP);
    live.restoreDoodadMapping(before);
    require(live.getDoodadActiveLayerIdAt(0,0)==0 && live.getDoodadActiveLayerIdAt(6,0)==5,
            "Undo regenerated the authored selection from weights");
    live.restoreDoodadMapping(after);
    require(live.getDoodadActiveLayerIdAt(0,0)==7 && live.getDoodadActiveLayerIdAt(6,0)==5, "Redo lost the plane");

    TextureSet coverage;
    coverage.nTextures=16;
    (*coverage.tmp_edit_values)[1].fill(100.f);
    (*coverage.tmp_edit_values)[14].fill(75.f);
    (*coverage.tmp_edit_values)[15].fill(80.f);
    auto weights=coverage.get_textures_weight_for_unit(7,7);
    require(weights[0]==0 && std::abs(std::accumulate(weights.begin(),weights.end(),0.f)-100.f)<0.001f,
            "Late layers were counted as base texture or excluded from the total.");
    coverage.updateDoodadMapping();
    require(coverage._previewDoodadMapping->base[7]==0x5555,"Upper texture weights hid the dominant legacy slot.");
    coverage._doodadMapping = *coverage._previewDoodadMapping;
    (*coverage.tmp_edit_values)[1].fill(0.f);
    (*coverage.tmp_edit_values)[15].fill(180.f);
    coverage.updateDoodadMapping();
    require(coverage._previewDoodadMapping->base[7]==0x5555,"Unrepresentable predominant slot was written as a two-bit index.");
    coverage.tmp_edit_values.reset();
    for (auto& alpha : coverage.alphamaps) alpha=std::make_unique<TextureSet::Alpha>();
    coverage.alphamaps[14]->bytes.fill(255);
    require(coverage.get_textures_weight_for_unit(8,8) == TextureSet::LayerWeights{}, "Invalid selection unit accessed terrain alpha.");
    auto savedWeights=coverage.get_textures_weight_for_unit(0,0);
    require(savedWeights[0]==0 && savedWeights[15]==100.f,"Stored slot 16 alpha did not survive inspection.");

    TextureSet single;
    single.addTexture(7); single.chunk.edits = 0;
    Brush brush;
    require(!single.paintTexture(0,0,8,8,&brush,255.f,1.f,7), "Same single layer marked changed");
    require(single.chunk.edits == 0, "No-op paint marked chunk dirty");
    TextureSet empty;
    require(empty.paintTexture(0,0,8,8,&brush,255.f,1.f,7), "First layer was not reported changed");
    require(empty.nTextures == 1, "First layer not added");

    TextureSet outside;
    require(!outside.paintTexture(0,0,40,8,&brush,255.f,1.f,7), "Outside brush added a base layer");
    require(outside.nTextures == 0 && outside.chunk.edits == 0, "Outside brush mutated empty terrain");
    for (float origin : {-64.f, 0.f, 512.f, 1024.f})
    {
      TextureSet tangent;
      tangent.addTexture(7);
      (*tangent.tmp_edit_values)[0].fill(255.f);
      tangent.chunk.edits = 0;
      require(!tangent.paintTexture(origin,origin,origin+36,origin+8,&brush,255.f,1.f,8), "Tangent brush painted beyond its radius");
      require(tangent.nTextures == 1 && tangent.chunk.edits == 0, "Tangent brush added an unused layer");
      require(tangent.paintTexture(origin,origin,origin+35.75f,origin+8,&brush,255.f,1.f,8), "Intersecting border brush was discarded");
      require(tangent.nTextures == 2 && tangent.chunk.edits != 0, "Intersecting border brush did not add its layer");
    }
    for (float originX : {0.f, 32.f})
      for (float originZ : {0.f, 32.f})
      {
        TextureSet corner;
        corner.addTexture(7);
        (*corner.tmp_edit_values)[0].fill(255.f);
        require(corner.paintTexture(originX,originZ,31.9f,31.9f,&brush,255.f,1.f,8), "Overlapping multi-chunk brush lost a corner");
      }

    TextureSet retail;
    retail.limit = RETAIL_CLIENT_TEXTURE_LAYERS;
    for (int i = 0; i < 8; ++i) require(retail.get_texture_index_or_add(i, 1.f) == i, "Visible slot rejected");
    require(retail.get_texture_index_or_add(8, 1.f) < 0 && retail.nTextures == 8, "Hidden brush layer added");
    retail.addTexture(8);
    require(retail.get_texture_index_or_add(8, 1.f) < 0 && retail.get_texture_index_or_add(8, 0.f) == 8,
            "Existing overflow must be addressable but not painted");
    (*retail.tmp_edit_values)[0].fill(200.f);
    (*retail.tmp_edit_values)[8].fill(55.f);
    require(retail.paintTexture(0,0,8,8,&brush,128.f,1.f,1) && retail.texture_id(8) == 8,
            "Painting automatically promoted a hidden layer");
    for (int i = 0; i < 8; ++i)
    {
      retail.alphamaps[i] = std::make_unique<Alphamap>();
      retail.alphamaps[i]->bytes.fill(i == 7 ? 31 : 32);
    }
    retail.tmp_edit_values.reset();
    retail.alphamaps[7]->bytes[4095] = 30;
    require(retail.compactLayersBelow(8) == -1 && retail.nTextures == 9, "Weighted base discarded");
    retail.alphamaps[7]->bytes[4095] = 31;
    require(retail.compactLayersBelow(8) == 1 && retail.nTextures == 8 &&
            retail.texture_id(0) == -1 && retail.texture_id(8) == 7, "Covered base was not reclaimed");
    TextureSet full;
    for (int i = 0; i < 16; ++i) { full.addTexture(100+i); (*full.tmp_edit_values)[i].fill(i == 1 ? 0.f : 17.f); }
    full.limit = RETAIL_CLIENT_TEXTURE_LAYERS;
    require(!full.replace_texture(0,0,8,8,4,108,999,false) && full.nTextures == 16,
            "Retail radius replacement allocated a hidden layer");
    full.limit = MAX_TEXTURE_LAYERS;
    require(full.replace_texture(0,0,8,8,4,108,999,false), "Radius replacement failed after cleanup");
    int source=full.texture_id(108), replacement=full.texture_id(999), untouched=full.texture_id(109);
    int offset=16*64+16;
    require(source == 7 && replacement == 15, "Cleanup fixture did not shift source");
    require((*full.tmp_edit_values)[source][offset] == 0.f, "Replacement used stale source index");
    require((*full.tmp_edit_values)[replacement][offset] == 17.f, "Replacement lost source alpha");
    require((*full.tmp_edit_values)[untouched][offset] == 17.f, "Replacement erased unrelated layer");
    require((*full.tmp_edit_values)[source][0] == 17.f, "Replacement changed texel outside brush");
    std::cout << "PASS: production brush alpha conservation/no-op and radius replacement after layer cleanup\n";
    return 0;
  }
  catch(std::exception const& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
