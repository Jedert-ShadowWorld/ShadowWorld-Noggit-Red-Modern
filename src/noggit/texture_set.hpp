// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#pragma once

#include <noggit/Alphamap.hpp>
#include <noggit/ContextObject.hpp>
#include <noggit/GroundEffectBrush.hpp>
#include <noggit/TextureManager.h>

#include <cstdint>
#include <array>
#include <memory>
#include <optional>
#include <vector>

class Brush;
class MapTile;
class MapChunk;
struct MapChunkHeader;

namespace BlizzardArchive
{
  class ClientFile;
}

struct tmp_edit_alpha_values
{
  using alpha_layer = std::array<float, 64 * 64>;
  // use one editable layer for each texture, including the implicit base layer
  std::array<alpha_layer, MAX_TEXTURE_LAYERS> map;

  alpha_layer& operator[](std::size_t i)
  {
    return map.at(i);
  }
};

struct layer_info
{
    // uint32_t  textureID = 0;
    uint32_t  flags = 0;
    // uint32_t  ofsAlpha = 0;
    uint32_t  effectID = 0xFFFFFFFF; // default value, see https://wowdev.wiki/ADT/v18#MCLY_sub-chunk
};

struct TextureHeightMappingState
{
  std::array<std::optional<BlizzardArchive::Listfile::FileKey>, MAX_TEXTURE_LAYERS> textures;
  std::array<bool, MAX_TEXTURE_LAYERS> texture_overrides{};
  std::array<texture_heightmapping_data, MAX_TEXTURE_LAYERS> parameters;
  std::array<bool, MAX_TEXTURE_LAYERS> parameter_overrides{};
};

class TextureSet
{
public:
  TextureSet() = delete;
  TextureSet(MapChunk* chunk, BlizzardArchive::ClientFile* f, size_t base
             , bool use_big_alphamaps, bool do_not_fix_alpha_map, bool do_not_convert_alphamaps
             , Noggit::NoggitRenderContext context, MapChunkHeader const& header);

  using MaterialSettings = std::map<std::uint32_t, texture_heightmapping_data>;
  int addTexture(scoped_blp_texture_reference texture, std::optional<texture_heightmapping_data> inherited = {},
                 MaterialSettings const* tileSettings = nullptr);
  void replaceLayer(std::size_t layer, scoped_blp_texture_reference replacement);
  void eraseTexture(size_t id);
  void eraseTextures();
  // return true if at least 1 texture has been erased
  bool eraseUnusedTextures();
  // Remove texture layers at or above `limit`, keeping at most `limit` layers.
  // With only_unused, only layers without any alpha weight are removed. Slot 0
  // (the implicit base layer) is never touched. Returns the removed count.
  int trimLayersAbove(std::size_t limit, bool only_unused);
  // Drop zero-weight layers so every weighted layer fits in slots below
  // `limit`. Returns the removed count, or -1 when too many layers carry
  // weight to fit.
  int compactLayersBelow(std::size_t limit);

  void swap_layers(int layer_1, int layer_2);
  bool replace_texture(scoped_blp_texture_reference const& texture_to_replace, scoped_blp_texture_reference replacement_texture);
  bool paintTexture(float xbase, float zbase, float x, float z, Brush* brush, float strength, float pressure,
                    scoped_blp_texture_reference texture, std::optional<texture_heightmapping_data> inherited = {});
  bool stampTexture(float xbase, float zbase, float x, float z, Brush* brush, float strength, float pressure,
                    scoped_blp_texture_reference texture, QImage* image, bool paint,
                    std::optional<texture_heightmapping_data> inherited = {});
  bool replace_texture( float xbase
                      , float zbase
                      , float x
                      , float z
                      , float radius
                      , scoped_blp_texture_reference const& texture_to_replace
                      , scoped_blp_texture_reference replacement_texture
                      , bool entire_chunk = false
                      );
  std::size_t paintLayerLimit() const;
  bool canPaintTexture(scoped_blp_texture_reference const& texture);

  const std::string& filename(size_t id);

  size_t const& num() const;
  unsigned int flag(size_t id);
  unsigned int effect(size_t id);
  bool is_animated(std::size_t id) const;
  void change_texture_flags(scoped_blp_texture_reference const& tex, std::size_t flags);

  std::vector<std::vector<uint8_t>> save_alpha(bool big_alphamap);

  void convertToBigAlpha();
  void convertToOldAlpha();

  void merge_layers(size_t id1, size_t id2);
  bool removeDuplicate();

  scoped_blp_texture_reference texture(size_t id);

  int texture_id(scoped_blp_texture_reference const& texture);

  void uploadAlphamapData(bool upload_ext_layers);

  // Only terrain drawing reads the draft. Save, history and ground effects
  // always use this chunk's real layers.
  std::unique_ptr<TextureSet> makePaintPreview() const;
  void setPaintPreview(std::unique_ptr<TextureSet> preview);
  TextureSet* renderLayers() { return _paintPreview ? _paintPreview.get() : this; }

  bool apply_alpha_changes();

  void create_temporary_alphamaps_if_needed();

  void markDirty();

  void setEffect(size_t id, int value);

  std::array<std::uint16_t, 8> lod_texture_map();

  std::array<std::unique_ptr<Alphamap>, MAX_ALPHAMAPS>* getAlphamaps();;
  std::unique_ptr<tmp_edit_alpha_values>& getTempAlphamaps();;

  void setAlphamaps(const std::array<std::unique_ptr<Alphamap>, MAX_ALPHAMAPS>& newAlphamaps);

  int get_texture_index_or_add(scoped_blp_texture_reference texture, float target,
                              std::optional<texture_heightmapping_data> inherited = {});

  auto getDoodadMappingBase(void) -> std::uint16_t*;
  std::array<std::uint16_t, 8> const& getDoodadMapping();
  std::array<std::array<std::uint8_t, 8>, 8> const getDoodadMappingReadable(); // get array of readable values
  using DoodadMapping = Noggit::Formats::ADT::PredominantMap;
  std::uint8_t getDoodadActiveLayerIdAt(unsigned int unit_x, unsigned int unit_y);
  DoodadMapping const& doodadMappingState();
  void restoreDoodadMapping(DoodadMapping const& state);

  std::array<std::uint8_t, 8> _doodadStencil{}; // doodads disabled if 1; WoD: may be an explicit MCDD chunk
                                                // this is actually uint1_t[8][8] (8*8 -> 1 bit each)
  auto getDoodadStencilBase(void) -> std::uint8_t*;
  bool const getDoodadDisabledAt(int x, int y); // max is 8
  Noggit::GroundEffectBrush::State groundEffectState();
  void restoreGroundEffectState(Noggit::GroundEffectBrush::State const& state);
  Noggit::GroundEffectBrush::Source groundEffectSource(std::size_t layer) const;
  std::vector<Noggit::GroundEffectBrush::Source> groundEffectSources(unsigned x, unsigned z) const;
  Noggit::GroundEffectBrush::Result previewGroundEffectCells(std::uint64_t mask,
      Noggit::GroundEffectBrush::Mode mode, Noggit::GroundEffectBrush::Source const& source,
      Noggit::GroundEffectBrush::State& state, std::uint64_t* skipped = nullptr) const;

  auto getEffectForLayer(std::size_t idx) const -> unsigned;
  layer_info* getMCLYEntries();;
  void setNTextures(size_t n);;
  std::vector<scoped_blp_texture_reference>* getTextures();;

  // get the weight of each texture in a chunk unit
  using LayerWeights = std::array<float, MAX_TEXTURE_LAYERS>;
  LayerWeights layerWeightsAt(std::size_t texel) const;
  LayerWeights get_textures_weight_for_unit(unsigned unit_x, unsigned unit_y) const;

  void updateDoodadMapping();

  void setHeightTextureOverride(std::size_t layer, std::unique_ptr<scoped_blp_texture_reference> texture);
  blp_texture* heightTexture(std::size_t layer);
  void setHeightMappingData(std::size_t layer, texture_heightmapping_data data);
  bool hasHeightMappingData(std::size_t layer) const;
  texture_heightmapping_data getHeightMappingData(std::size_t layer) const;
  texture_heightmapping_data effectiveHeightMappingData(std::size_t layer) const;
  TextureHeightMappingState heightMappingState() const;
  void restoreHeightMappingState(TextureHeightMappingState const& state);

private:

  auto groundEffectLayers() const -> std::optional<std::array<Noggit::GroundEffectBrush::Source, MAX_TEXTURE_LAYERS>>;
  void resetHeightMapping(std::size_t layer);
  void copyHeightMapping(std::size_t target, std::size_t source);

  unsigned sum_alpha(size_t offset) const;

  void alphas_to_big_alpha(uint8_t* dest);
  void alphas_to_old_alpha(uint8_t* dest);


  MapChunk* _chunk;
  std::unique_ptr<TextureSet> _paintPreview;
  bool _renderOnly = false;

  std::vector<scoped_blp_texture_reference> textures;
  std::array<std::unique_ptr<Alphamap>, MAX_ALPHAMAPS> alphamaps;

  // Mists Heightmapping
  std::array<std::unique_ptr<scoped_blp_texture_reference>, MAX_TEXTURE_LAYERS> heightTextures;
  std::array<bool, MAX_TEXTURE_LAYERS> heightTextureOverrides{};
  std::array<texture_heightmapping_data, MAX_TEXTURE_LAYERS> heightMappingData;
  std::array<bool, MAX_TEXTURE_LAYERS> heightMappingDataOverrides{};

  size_t nTextures;

  // Authoritative ROOT selection survives preview, undo and redraws.
  DoodadMapping _doodadMapping;
  std::optional<DoodadMapping> _previewDoodadMapping;


  layer_info _layers_info[MAX_TEXTURE_LAYERS];

  std::unique_ptr<tmp_edit_alpha_values> tmp_edit_values;

  bool _do_not_convert_alphamaps;

  static constexpr std::array<std::uint8_t, 256 * 256> make_alpha_lookup_array();

  static std::array<std::uint8_t, 256 * 256> alpha_convertion_lookup;

  Noggit::NoggitRenderContext _context;
};
