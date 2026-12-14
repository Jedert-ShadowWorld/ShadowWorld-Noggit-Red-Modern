// Exercises the production alpha blend and paint/replace methods. The doubles
// below isolate texture identity, cleanup and dirty notification from Qt/GL.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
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
struct texture_heightmapping_data {};
struct Brush { float getRadius() const { return 4.f; } float getValue(float) const { return 1.f; } };
namespace ChunkUpdateFlags { constexpr int ALPHAMAP = 1; }
struct Chunk { int edits = 0; void registerChunkUpdate(int) { ++edits; } };
struct TextureSet
{
  using LayerWeights = std::array<float, MAX_TEXTURE_LAYERS>;
  struct Alpha
  {
    std::array<unsigned char,4096> bytes{};
    unsigned char getAlpha(std::size_t i) const { return bytes.at(i); }
  };
  std::array<std::unique_ptr<Alpha>, MAX_TEXTURE_LAYERS-1> alphamaps;
  std::array<std::uint16_t,8> _doodadMapping{};
  LayerWeights layerWeightsAt(std::size_t texel) const;
  LayerWeights get_textures_weight_for_unit(unsigned x, unsigned y) const;
  void updateDoodadMapping();
  std::vector<int> textures;
  std::size_t nTextures = 0;
  std::unique_ptr<tmp_edit_alpha_values> tmp_edit_values = std::make_unique<tmp_edit_alpha_values>();
  Chunk chunk;
  Chunk* _chunk = &chunk;
  bool _need_lod_texture_map_update = false;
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
  void apply_alpha_changes() {}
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
int main()
{
  try
  {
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

    TextureSet coverage;
    coverage.nTextures=16;
    (*coverage.tmp_edit_values)[1].fill(100.f);
    (*coverage.tmp_edit_values)[14].fill(75.f);
    (*coverage.tmp_edit_values)[15].fill(80.f);
    auto weights=coverage.get_textures_weight_for_unit(7,7);
    require(weights[0]==0 && std::abs(std::accumulate(weights.begin(),weights.end(),0.f)-100.f)<0.001f,
            "Late layers were counted as base texture or excluded from the total.");
    coverage.updateDoodadMapping();
    require(coverage._doodadMapping[7]==0x5555,"Upper texture weights hid the dominant legacy slot.");
    (*coverage.tmp_edit_values)[1].fill(0.f);
    (*coverage.tmp_edit_values)[15].fill(180.f);
    coverage.updateDoodadMapping();
    require(coverage._doodadMapping[7]==0x5555,"Unrepresentable predominant slot was written as a two-bit index.");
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
