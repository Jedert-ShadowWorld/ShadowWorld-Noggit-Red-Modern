// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <noggit/Brush.h>
#include <noggit/DBC.h>
#include <noggit/Log.h>
#include <noggit/MapChunk.h>
#include <noggit/MapHeaders.h>
#include <noggit/MapTile.h>
#include <noggit/Misc.h>
#include <noggit/texture_set.hpp>
#include <noggit/TextureManager.h> // TextureManager, Texture
#include <noggit/application/NoggitApplication.hpp>

#include <ClientFile.hpp>
#include <ClientData.hpp>

#include <QSettings>

#include <algorithm>    // std::min
#include <cmath>
#include <numeric>
#include <set>
#include <sstream>

namespace
{
  std::uint8_t quantized_alpha(float alpha, unsigned used)
  {
    return static_cast<std::uint8_t>(std::clamp(static_cast<int>(alpha + 0.5f), 0, static_cast<int>(255 - used)));
  }

  // Both brush modes edit absolute layer weights, including the implicit base.
  bool paint_alpha(tmp_edit_alpha_values& amaps, std::size_t layer_count,
                   std::size_t target, std::size_t offset, float strength, double pressure)
  {
    if (!(pressure > 0.0))
      return false;

    std::array<double, MAX_TEXTURE_LAYERS> values{};
    double total = 0.0;
    for (std::size_t layer = 0; layer < layer_count; ++layer)
      total += values[layer] = amaps[layer][offset];

    double const current = values[target];
    if (misc::float_equals(current, strength))
      return false;

    double const other = total - current;
    double change = (strength - current) * pressure;
    if (change < 0.0 && current + change < 1.0)
      change = -current;

    if (other < 1.0)
    {
      if (change > 0.0)
      {
        for (std::size_t layer = 0; layer < layer_count; ++layer)
          values[layer] = layer == target ? 255.0 : 0.0;
      }
      else
      {
        bool change_applied = false;
        for (std::size_t layer = 0; layer < layer_count; ++layer)
        {
          if (layer == target)
            values[layer] += change;
          else
          {
            if (!change_applied)
              values[layer] -= change;
            else
            {
              values[target] += values[layer];
              values[layer] = 0.0;
            }
            change_applied = true;
          }
        }
      }
    }
    else
    {
      for (std::size_t layer = 0; layer < layer_count; ++layer)
      {
        if (layer == target)
          values[layer] += change;
        else
        {
          values[layer] -= change * values[layer] / other;
          if (values[layer] < 1.0)
          {
            values[target] += values[layer];
            values[layer] = 0.0;
          }
        }
      }
    }

    double const result_total = std::accumulate(values.begin(), values.begin() + layer_count, 0.0);
    if (!std::isfinite(result_total) || result_total <= 0.0)
      return false;
    if (std::abs(result_total - 255.0) > 0.001)
      for (std::size_t layer = 0; layer < layer_count; ++layer)
        values[layer] *= 255.0 / result_total;

    bool changed = false;
    for (std::size_t layer = 0; layer < layer_count; ++layer)
    {
      float const value = static_cast<float>(values[layer]);
      changed |= amaps[layer][offset] != value;
      amaps[layer][offset] = value;
    }
    return changed;
  }
}

TextureSet::TextureSet (MapChunk* chunk, BlizzardArchive::ClientFile* f, size_t base
                        , bool use_big_alphamaps, bool do_not_fix_alpha_map, bool do_not_convert_alphamaps
                        , Noggit::NoggitRenderContext context, MapChunkHeader const& header)
  : nTextures(std::min<std::size_t>(header.nLayers, MAX_TEXTURE_LAYERS))
  , _do_not_convert_alphamaps(do_not_convert_alphamaps)
  , _context(context)
  , _chunk(chunk)
{
  if (header.nLayers > MAX_TEXTURE_LAYERS)
  {
    LogError << "Chunk (" << chunk->px << ", " << chunk->py << ") in "
             << chunk->mt->file_key().stringRepr()
             << " has " << header.nLayers
             << " texture layers (max " << MAX_TEXTURE_LAYERS << "). Only the first " << MAX_TEXTURE_LAYERS << " will be loaded." << std::endl;
  }
  std::copy(header.doodadMapping, header.doodadMapping + 8, _doodadMapping.base.begin());
  std::copy(header.doodadStencil, header.doodadStencil + 8, _doodadStencil.begin());

  if (nTextures)
  {
    f->seek(base + header.ofsLayer + 8);

    ENTRY_MCLY tmp_entry_mcly[MAX_TEXTURE_LAYERS];

    for (size_t i = 0; i<nTextures; ++i)
    {
      f->read (&tmp_entry_mcly[i], sizeof(ENTRY_MCLY)); // f->read (&_layers_info[i], sizeof(ENTRY_MCLY));

      std::string const& texturefilename = chunk->mt->mTextureFilenames[tmp_entry_mcly[i].textureID];
      textures.emplace_back (texturefilename, _context);

      if (chunk->mt->_mtxf_entries.contains(texturefilename))
      {
          if (chunk->mt->_mtxf_entries[texturefilename].use_cubemap)
              textures.back().use_cubemap = true;
      }

      _layers_info[i].effectID = tmp_entry_mcly[i].effectID;
      _layers_info[i].flags = tmp_entry_mcly[i].flags;
    }

    size_t alpha_base = base + header.ofsAlpha + 8;

    for (unsigned int layer = 0; layer < nTextures; ++layer)
    {
      if (_layers_info[layer].flags & FLAG_USE_ALPHA)
      {
        f->seek (alpha_base + tmp_entry_mcly[layer].ofsAlpha);
        alphamaps[layer - 1] = std::make_unique<Alphamap>(f, _layers_info[layer].flags, use_big_alphamaps, do_not_fix_alpha_map);
      }
    }

    // always use big alpha for editing / rendering
    if (!use_big_alphamaps && !_do_not_convert_alphamaps)
    {
      convertToBigAlpha();
    }

    // loading is not an edit: requeue the upload only. registerChunkUpdate would
    // flag the doodadMapping for recompute and clobber the stored one we just
    // read, which is what the client actually renders from
    _chunk->requeueChunkUpdate(ChunkUpdateFlags::ALPHAMAP);
  }
}

void TextureSet::setHeightTextureOverride(std::size_t layer, std::unique_ptr<scoped_blp_texture_reference> texture)
{
  if (layer >= heightTextures.size())
    return;

  heightTextureOverrides[layer] = true;
  heightTextures[layer] = std::move(texture);
}

blp_texture* TextureSet::heightTexture(std::size_t layer)
{
  if (layer >= heightTextures.size() || layer >= textures.size())
    return nullptr;

  // Extended height layers are part of the Retail terrain path. Other clients
  // retain the existing four-layer Mists heightmapping behaviour.
  if (layer >= BASE_RENDER_TEXTURE_LAYERS
      && Noggit::Application::NoggitApplication::instance()->clientData()->version()
         != BlizzardArchive::ClientVersion::RETAIL)
    return nullptr;

  if (heightTextureOverrides[layer])
  {
    auto* texture = heightTextures[layer] ? heightTextures[layer]->get() : nullptr;
    return texture && !texture->loading_failed() ? texture : nullptr;
  }

  return textures[layer]->getHeightMap();
}

void TextureSet::setHeightMappingData(std::size_t layer, texture_heightmapping_data data)
{
  if (layer >= heightMappingData.size())
    return;

  heightMappingData[layer] = data;
  heightMappingDataOverrides[layer] = true;
}

bool TextureSet::hasHeightMappingData(std::size_t layer) const
{
  return layer < heightMappingDataOverrides.size() && heightMappingDataOverrides[layer];
}

texture_heightmapping_data TextureSet::getHeightMappingData(std::size_t layer) const
{
  return layer < heightMappingData.size() ? heightMappingData[layer] : texture_heightmapping_data{};
}

texture_heightmapping_data TextureSet::effectiveHeightMappingData(std::size_t layer) const
{
  if (hasHeightMappingData(layer))
    return getHeightMappingData(layer);
  if (layer < textures.size())
    return _chunk->mt->GetTextureHeightMappingData(textures[layer]->file_key().filepath());
  return {};
}

void TextureSet::resetHeightMapping(std::size_t layer)
{
  heightTextures[layer].reset();
  heightTextureOverrides[layer] = false;
  heightMappingData[layer] = texture_heightmapping_data{};
  heightMappingDataOverrides[layer] = false;
}

TextureHeightMappingState TextureSet::heightMappingState() const
{
  TextureHeightMappingState state;
  state.texture_overrides = heightTextureOverrides;
  state.parameters = heightMappingData;
  state.parameter_overrides = heightMappingDataOverrides;
  for (std::size_t i = 0; i < heightTextures.size(); ++i)
    if (heightTextures[i])
      state.textures[i] = heightTextures[i]->get()->file_key();
  return state;
}

void TextureSet::restoreHeightMappingState(TextureHeightMappingState const& state)
{
  heightTextureOverrides = state.texture_overrides;
  heightMappingData = state.parameters;
  heightMappingDataOverrides = state.parameter_overrides;
  for (std::size_t i = 0; i < heightTextures.size(); ++i)
    heightTextures[i] = state.textures[i]
      ? std::make_unique<scoped_blp_texture_reference>(*state.textures[i], _context) : nullptr;
}

void TextureSet::copyHeightMapping(std::size_t target, std::size_t source)
{
  heightTextures[target] = heightTextures[source]
    ? std::make_unique<scoped_blp_texture_reference>(*heightTextures[source]) : nullptr;
  heightTextureOverrides[target] = heightTextureOverrides[source];
  heightMappingData[target] = heightMappingData[source];
  heightMappingDataOverrides[target] = heightMappingDataOverrides[source];
}

std::unique_ptr<TextureSet> TextureSet::makePaintPreview() const
{
  auto copy = std::make_unique<TextureSet>(_chunk, nullptr, 0, true, true, _do_not_convert_alphamaps,
                                           _context, MapChunkHeader{});
  copy->_renderOnly = true;
  for (auto const& texture : textures) copy->textures.emplace_back(texture);
  copy->nTextures = nTextures;
  std::copy_n(_layers_info, nTextures, copy->_layers_info);
  copy->restoreHeightMappingState(heightMappingState());
  copy->setAlphamaps(alphamaps);
  if (tmp_edit_values)
    copy->tmp_edit_values = std::make_unique<tmp_edit_alpha_values>(*tmp_edit_values);
  return copy;
}

void TextureSet::setPaintPreview(std::unique_ptr<TextureSet> preview)
{
  if (!preview && !_paintPreview) return;
  _paintPreview = std::move(preview);
  _chunk->requeueChunkUpdate(ChunkUpdateFlags::ALPHAMAP);
}

int TextureSet::addTexture(scoped_blp_texture_reference texture, std::optional<texture_heightmapping_data> inherited,
                           MaterialSettings const* tileSettings)
{
  int texLevel = -1;
  auto* tile = _chunk->mt;

  if (nTextures < MAX_TEXTURE_LAYERS)
  {
    // a texture used for the first time is still loading on the async loader,
    // and a chunk with a not-yet-uploaded texture makes the whole tile skip
    // rendering until it is done
    texture->wait_until_loaded();

    auto const& key = texture->file_key();
    bool const retail_edit = tile->finishedLoading()
      && Noggit::Application::NoggitApplication::instance()->clientData()->version() == BlizzardArchive::ClientVersion::RETAIL;
    if (retail_edit && !_doodadMapping.refreshCells)
      _doodadMapping.refreshCells = 0; // A newly appended slot has zero weight.
    if (retail_edit && key.hasFileDataID())
    {
      MaterialSettings local;
      if (!tileSettings)
      {
        local = tile->textureMaterialSettings();
        tileSettings = &local;
      }
      if (auto const current = tileSettings->find(key.fileDataID()); current != tileSettings->end())
        inherited = current->second;
      else if (!inherited)
        inherited = tile->GetTextureHeightMappingData(key.filepath());
    }

    texLevel = static_cast<int>(nTextures);
    nTextures++;

    textures.emplace_back (std::move (texture));
    _layers_info[texLevel] = layer_info();
    resetHeightMapping(texLevel);
    if (retail_edit && inherited)
    {
      inherited->uvScale = std::min(inherited->uvScale, std::uint32_t{15});
      setHeightMappingData(texLevel, *inherited);
    }

    if (texLevel)
    {
        alphamaps[texLevel - 1] = std::make_unique<Alphamap>();
    }

    if (tmp_edit_values && nTextures == 1)
    {
      tmp_edit_values->map[0].fill(255.f);
    }
  }

  if (_renderOnly) return texLevel;
  if (tile->finishedLoading())
    _chunk->registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP);
  else
    _chunk->requeueChunkUpdate(ChunkUpdateFlags::ALPHAMAP);

  return texLevel;
}

// The picker targets a slot, including repeated diffuse IDs with distinct
// metadata. Preserve its alpha and flags without merging any other slot.
void TextureSet::replaceLayer(std::size_t layer, scoped_blp_texture_reference replacement)
{
  if (layer >= nTextures) return;
  replacement->wait_until_loaded();
  textures[layer] = std::move(replacement);
  resetHeightMapping(layer);
  markDirty();
}

bool TextureSet::replace_texture (scoped_blp_texture_reference const& texture_to_replace, scoped_blp_texture_reference replacement_texture)
{
  if (texture_to_replace == replacement_texture)
    return true;

  int texture_to_replace_level = -1, replacement_texture_level = -1;

  for (int i = 0; i < nTextures; ++i)
  {
    if (textures[i] == texture_to_replace)
    {
      texture_to_replace_level = i;
    }
    else if (textures[i] == replacement_texture)
    {
      replacement_texture_level = i;
    }
  }

  if (texture_to_replace_level != -1)
  {
    replacement_texture->wait_until_loaded();
    textures[texture_to_replace_level] = std::move (replacement_texture);
    if (replacement_texture_level >= 0)
      copyHeightMapping(texture_to_replace_level, replacement_texture_level);
    else
      resetHeightMapping(texture_to_replace_level);

    QSettings settings;
    bool do_merge_layers = settings.value("texture_merge_layers", true).toBool();

    // prevent texture duplication
    if (replacement_texture_level != -1 && replacement_texture_level != texture_to_replace_level)
    {
      if (!do_merge_layers)
      {
        auto sstream = std::stringstream();
        sstream << "error_" << replacement_texture_level << ".blp";

        std::string fallback_tex_name = sstream.str();
        auto fallback = scoped_blp_texture_reference(fallback_tex_name, _context);

        textures[replacement_texture_level] = std::move(fallback);
        resetHeightMapping(replacement_texture_level);
      }
      else
      {
        // temp alphamap changes are applied in here
        merge_layers(texture_to_replace_level, replacement_texture_level);
      }
    }
  }

  if (texture_to_replace_level != -1 || replacement_texture_level != -1)
      return true;
  else
      return false;
}

void TextureSet::swap_layers(int layer_1, int layer_2)
{
  int lower_texture_id = std::min(layer_1, layer_2);
  int upper_texture_id = std::max(layer_1, layer_2);

  if (lower_texture_id == upper_texture_id)
  {
    return;
  }

  if (lower_texture_id > upper_texture_id)
  {
    std::swap(lower_texture_id, upper_texture_id);
  }

  if (lower_texture_id >= 0 && upper_texture_id >= 0 && lower_texture_id < nTextures && upper_texture_id < nTextures)
  {
    apply_alpha_changes();

    _doodadMapping.remapSlots([&](unsigned slot) -> unsigned {
      return slot == lower_texture_id ? upper_texture_id : slot == upper_texture_id ? lower_texture_id : slot;
    });
    std::swap(textures[lower_texture_id], textures[upper_texture_id]);
    std::swap(_layers_info[lower_texture_id], _layers_info[upper_texture_id]);
    std::swap(heightTextures[lower_texture_id], heightTextures[upper_texture_id]);
    std::swap(heightTextureOverrides[lower_texture_id], heightTextureOverrides[upper_texture_id]);
    std::swap(heightMappingData[lower_texture_id], heightMappingData[upper_texture_id]);
    std::swap(heightMappingDataOverrides[lower_texture_id], heightMappingDataOverrides[upper_texture_id]);

    int a1 = lower_texture_id - 1, a2 = upper_texture_id - 1;

    if (lower_texture_id)
    {
      std::swap(alphamaps[a1], alphamaps[a2]);
    }
    else
    {
      uint8_t alpha[4096];

      for (int i = 0; i < 4096; ++i)
      {
        alpha[i] = static_cast<std::uint8_t>(255 - std::min(255u, sum_alpha(i)));
      }

      alphamaps[a2]->setAlpha(alpha);
    }

    _chunk->registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP); 
  }
}

void TextureSet::eraseTextures()
{
  if (nTextures == 0)
  {
    return;
  }

  textures.clear();

  for (int i = 0; i < MAX_TEXTURE_LAYERS; ++i)
  {
    if (i > 0)
    {
      alphamaps[i - 1].reset();
    }
    _layers_info[i] = layer_info();
    resetHeightMapping(i);
  }

  nTextures = 0;

  if (_doodadMapping.layout != DoodadMapping::Layout::Opaque)
  {
    _doodadMapping.base.fill(0);
    _doodadMapping.factors.fill(0);
  }
  _previewDoodadMapping.reset();

  _chunk->registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP); 

  tmp_edit_values.reset();
}

void TextureSet::eraseTexture(size_t id)
{
  if (id >= nTextures)
  {
    return;
  }

  _doodadMapping.remapSlots([id](unsigned slot) {
    return slot == id ? 8u : slot > id ? slot - 1 : slot;
  });

  // shift textures above
  for (size_t i = id; i < nTextures - 1; i++)
  {
    if (i)
    {
      alphamaps[i - 1].reset();
      std::swap (alphamaps[i - 1], alphamaps[i]);
    }

    if (tmp_edit_values)
    {
      tmp_edit_values->map[i].swap(tmp_edit_values->map[i+1]);
    }

    _layers_info[i] = _layers_info[i + 1];
    heightTextures[i] = std::move(heightTextures[i + 1]);
    heightTextureOverrides[i] = heightTextureOverrides[i + 1];
    heightMappingData[i] = heightMappingData[i + 1];
    heightMappingDataOverrides[i] = heightMappingDataOverrides[i + 1];
  }

  if (nTextures > 1)
  {
    alphamaps[nTextures - 2].reset();
  }

  nTextures--;
  textures.erase(textures.begin() + id);

  // erase the old info as a precaution but it's overriden when adding a new texture
  _layers_info[nTextures] = layer_info();
  resetHeightMapping(nTextures);

  // set the default values for the temporary alphamap too
  if (tmp_edit_values)
  {
    tmp_edit_values->map[nTextures].fill(0.f);
  }

  _chunk->registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP); 
}

std::size_t TextureSet::paintLayerLimit() const
{
  return Noggit::Application::NoggitApplication::instance()->clientData()->version() == BlizzardArchive::ClientVersion::RETAIL
      ? RETAIL_CLIENT_TEXTURE_LAYERS : MAX_TEXTURE_LAYERS;
}

bool TextureSet::canPaintTexture(scoped_blp_texture_reference const& texture)
{
  if (nTextures)
  {
    for (size_t k = 0; k < nTextures; ++k)
    {
      if (textures[k] == texture)
      {
        return k < paintLayerLimit();
      }
    }

    return nTextures < paintLayerLimit();
  }

  return true;
}

const std::string& TextureSet::filename(size_t id)
{
  return textures[id]->file_key().filepath();
}

bool TextureSet::eraseUnusedTextures()
{
  if (nTextures < 2)
  {
    return false;
  }

  QSettings settings;
  bool cleanup_unused_textures = settings.value("cleanup_unused_textures", true).toBool();
  if (!cleanup_unused_textures)
  {
	  return false;
  }

  std::set<int> visible_tex;

  if (tmp_edit_values)
  {
    auto& amaps = *tmp_edit_values;

    for (int layer = 0; layer < nTextures && visible_tex.size() < nTextures; ++layer)
    {
      for (int i = 0; i < 4096; ++i)
      {
        if (amaps[layer][i] > 0.f)
        {
          visible_tex.emplace(layer);
          break; // texture visible, go to the next layer
        }
      }
    }
  }
  else
  {
    for (int i = 0; i < 4096 && visible_tex.size() < nTextures; ++i)
    {
      unsigned sum = 0;
      for (int n = 0; n < nTextures - 1; ++n)
      {
        uint8_t a = alphamaps[n]->getAlpha(i);
        sum += a;
        if (a > 0)
        {
          visible_tex.emplace(n + 1);
        }
      }

      // base layer visible
      if (sum < 255)
      {
        visible_tex.emplace(0);
      }
    }
  }

  if (visible_tex.size() < nTextures)
  {
    for (int i = static_cast<int>(nTextures) - 1; i >= 0; --i)
    {
      if (visible_tex.find(i) == visible_tex.end())
      {
        eraseTexture(i);
      }
    }

    _chunk->registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP); 
    return true;
  }

  return false;
}

namespace
{
  bool layer_has_visible_weight(std::array<std::unique_ptr<Alphamap>, MAX_ALPHAMAPS> const& alphamaps,
                                std::size_t layer)
  {
    // Slot 0 is the implicit base layer and can never be treated as free.
    if (layer == 0 || layer - 1 >= alphamaps.size())
      return true;

    Alphamap const* alphamap = alphamaps[layer - 1].get();
    if (!alphamap)
      return false;

    for (std::size_t texel = 0; texel < 64 * 64; ++texel)
    {
      if (alphamap->getAlpha(texel) != 0)
        return true;
    }
    return false;
  }
}

int TextureSet::trimLayersAbove(std::size_t limit, bool only_unused)
{
  // Slot 0 is the implicit base layer, so at least one layer always remains.
  limit = std::max<std::size_t>(limit, 1);

  if (nTextures <= limit)
    return 0;

  // Pending brush edits live in the temporary alphamaps; commit them first so
  // the unused-layer test sees the weights the user actually painted.
  if (only_unused)
    apply_alpha_changes();

  int removed = 0;
  for (std::size_t layer = nTextures; layer > limit; --layer)
  {
    std::size_t const id = layer - 1;
    if (only_unused && layer_has_visible_weight(alphamaps, id))
      continue;

    eraseTexture(id);
    ++removed;
  }

  return removed;
}

int TextureSet::compactLayersBelow(std::size_t limit)
{
  limit = std::max<std::size_t>(limit, 1);

  if (nTextures < 2)
    return 0;

  // Pending brush edits must be part of the weight classification.
  apply_alpha_changes();

  // The implicit base layer always occupies slot 0.
  std::size_t needed_slots = 1;
  for (std::size_t layer = 1; layer < nTextures; ++layer)
  {
    if (layer_has_visible_weight(alphamaps, layer))
      ++needed_slots;
  }

  if (needed_slots > limit)
  {
    // A completely covered base can be reclaimed only if every texel
    // sums to exactly 255. Otherwise promotion would change its weights.
    if (needed_slots != limit + 1) return -1;
    for (std::size_t pixel = 0; pixel < 4096; ++pixel)
      if (sum_alpha(pixel) != 255) return -1;
    for (std::size_t layer = 1; layer < nTextures; ++layer)
      if (layer_has_visible_weight(alphamaps, layer))
      {
        swap_layers(0, static_cast<int>(layer));
        break;
      }
  }

  // Erasing zero-weight layers from the top shifts every weighted layer down,
  // so the remaining layers end up in slots 0..needed_slots-1.
  int removed = 0;
  for (std::size_t layer = nTextures; layer > 1; --layer)
  {
    std::size_t const id = layer - 1;
    if (layer_has_visible_weight(alphamaps, id))
      continue;

    eraseTexture(id);
    ++removed;
  }

  return removed;
}

int TextureSet::texture_id(scoped_blp_texture_reference const& texture)
{
  for (int i = 0; i < nTextures; ++i)
  {
    if (textures[i] == texture)
    {
      return i;
    }
  }

  return -1;
}

int TextureSet::get_texture_index_or_add(scoped_blp_texture_reference texture, float target,
                                       std::optional<texture_heightmapping_data> inherited)
{
  for (int i = 0; i < nTextures; ++i)
  {
    if (textures[i] == texture)
    {
      return target != 0 && i >= paintLayerLimit() ? -1 : i;
    }
  }

  // don't add a texture for nothing
  if (target == 0)
  {
    return -1;
  }

  auto const limit = paintLayerLimit();
  if (nTextures >= limit && (limit != MAX_TEXTURE_LAYERS || !eraseUnusedTextures()))
  {
    return -1;
  }

  return addTexture(std::move(texture), inherited);
}

auto TextureSet::getDoodadMappingBase(void) -> std::uint16_t*
{
  return _doodadMapping.base.data();
}

std::array<std::uint16_t, 8> const& TextureSet::getDoodadMapping()
{
  return _doodadMapping.base;
}

std::array<std::array<std::uint8_t, 8>, 8> const TextureSet::getDoodadMappingReadable()
{
    std::array<std::array<std::uint8_t, 8>, 8> doodad_mapping{};

    for (int x = 0; x < 8; x++)
    {
        for (int y = 0; y < 8; y++)
        {
            doodad_mapping[y][x] = getDoodadActiveLayerIdAt(x, y);
        }
    }
    return doodad_mapping;
}

std::uint8_t TextureSet::getDoodadActiveLayerIdAt(unsigned int x, unsigned int y)
{
  if (_chunk->doodadMappingNeedsUpdate())
    updateDoodadMapping();
  return (tmp_edit_values && _previewDoodadMapping ? *_previewDoodadMapping : _doodadMapping).at(x, y);
}

TextureSet::DoodadMapping const& TextureSet::doodadMappingState()
{
  // History stores the committed selection alongside the pending alpha maps.
  if (!tmp_edit_values && _chunk->doodadMappingNeedsUpdate())
    updateDoodadMapping();
  return _doodadMapping;
}

void TextureSet::restoreDoodadMapping(DoodadMapping const& state)
{
  _doodadMapping = state;
  _previewDoodadMapping.reset();
  _chunk->clearDoodadMappingNeedsUpdate();
}


// this is actually uint1_t[8][8] (8*8 -> 1 bit each)
auto TextureSet::getDoodadStencilBase(void) -> std::uint8_t*
{
  return _doodadStencil.data();
}

bool const TextureSet::getDoodadDisabledAt(int x, int y)
{
  return x < 0 || y < 0 || x >= 8 || y >= 8 || (_doodadStencil[y] & (1u << x)) != 0;
}

Noggit::GroundEffectBrush::State TextureSet::groundEffectState()
{
  return {doodadMappingState(), _doodadStencil};
}

void TextureSet::restoreGroundEffectState(Noggit::GroundEffectBrush::State const& state)
{
  unsigned flags = 0;
  if (state.mapping.base != _doodadMapping.base || state.mapping.factors != _doodadMapping.factors)
  {
    // ALPHAMAP would re-select the strongest layer and erase a manual choice.
    restoreDoodadMapping(state.mapping);
    flags |= ChunkUpdateFlags::GROUND_EFFECT;
  }
  if (state.stencil != _doodadStencil)
  {
    _doodadStencil = state.stencil;
    flags |= ChunkUpdateFlags::DETAILDOODADS_EXCLUSION;
  }
  if (flags) _chunk->registerChunkUpdate(flags);
}

Noggit::GroundEffectBrush::Source TextureSet::groundEffectSource(std::size_t layer) const
{
  if (layer >= nTextures || layer >= textures.size()) return {};
  auto const effect = getEffectForLayer(layer);
  if (!effect || effect == 0xFFFFFFFFu || !gGroundEffectTextureDB.CheckIfIdExists(effect)) return {};
  auto const& key = textures[layer]->file_key();
  return {key.hasFilepath() ? key.filepath() : std::string{}, effect, key.fileDataID()};
}

auto TextureSet::groundEffectLayers() const -> std::optional<std::array<Noggit::GroundEffectBrush::Source, MAX_TEXTURE_LAYERS>>
{
  // Never commit transient alphas or assume that a missing MCAL implies zero.
  if (tmp_edit_values || _doodadMapping.layout == DoodadMapping::Layout::Opaque || nTextures > MAX_TEXTURE_LAYERS)
    return std::nullopt;
  std::array<Noggit::GroundEffectBrush::Source, MAX_TEXTURE_LAYERS> layers{};
  for (std::size_t i = 0; i < nTextures; ++i)
  {
    if (i && !alphamaps[i - 1]) return std::nullopt;
    layers[i] = groundEffectSource(i);
  }
  return layers;
}

std::vector<Noggit::GroundEffectBrush::Source> TextureSet::groundEffectSources(unsigned x, unsigned z) const
{
  using namespace Noggit::GroundEffectBrush;
  if (x >= 8 || z >= 8) return {};
  auto const layers = groundEffectLayers();
  if (!layers) return {};
  auto const weights = get_textures_weight_for_unit(x, z);
  // The picker may sample a protected cell, but must reject every ambiguous
  // or unrepresentable source in exactly the same way as the brush.
  State probe{_doodadMapping, {}};
  std::vector<Source> sources;
  for (std::size_t i = 0; i < nTextures; ++i)
  {
    auto const& layer = (*layers)[i];
    if (!layer.valid() || !(weights[i] > 0.f)) continue;
    auto const result = paintCell(probe, x, z, Mode::Source, layer, *layers, weights);
    if (result.changed || result.unchanged) sources.push_back(layer);
  }
  return sources;
}

Noggit::GroundEffectBrush::Result TextureSet::previewGroundEffectCells(std::uint64_t mask,
    Noggit::GroundEffectBrush::Mode mode, Noggit::GroundEffectBrush::Source const& source,
    Noggit::GroundEffectBrush::State& state, std::uint64_t* skipped) const
{
  using namespace Noggit::GroundEffectBrush;
  Result result;
  if (skipped) *skipped = 0;
  if (!mask) return result;
  auto const layers = mode == Mode::Source ? groundEffectLayers() : std::nullopt;
  bool const hasSource = layers && source.valid() && std::find(layers->begin(), layers->end(), source) != layers->end();

  for (unsigned index = 0; index < 64; ++index)
  {
    if (!(mask & (std::uint64_t{1} << index))) continue;
    unsigned const x = index % 8, z = index / 8;
    auto const accepted = result.changed + result.unchanged;
    if (mode != Mode::Source || (state.stencil[z] & (1u << x)))
      result += paintCell(state, x, z, mode, source, {}, {});
    else if (!layers)
      ++result.unsupported;
    else if (!hasSource)
      ++result.missing;
    else
      result += paintCell(state, x, z, mode, source, *layers, get_textures_weight_for_unit(x, z));
    if (skipped && accepted == result.changed + result.unchanged)
      *skipped |= std::uint64_t{1} << index;
  }
  return result;
}

auto TextureSet::getEffectForLayer(std::size_t idx) const -> unsigned
{
  return _layers_info[idx].effectID;
}

layer_info* TextureSet::getMCLYEntries()
{
  return &_layers_info[0];
}

void TextureSet::setNTextures(size_t n)
{
  nTextures = n;
}

std::vector<scoped_blp_texture_reference>* TextureSet::getTextures()
{
  return &textures;
}

bool TextureSet::stampTexture(float xbase, float zbase, float x, float z, Brush* brush, float strength, float pressure,
    scoped_blp_texture_reference texture, QImage* image, bool paint, std::optional<texture_heightmapping_data> inherited)
{

  if (!(pressure > 0.f) || !(brush->getRadius() > 0.f))
    return false;

  bool changed = false;

  float zPos, xPos, dist, radius;

  auto const previous_layer_count = nTextures;
  int tex_layer = get_texture_index_or_add(std::move(texture), strength, inherited);

  if (tex_layer == -1 || nTextures == 1)
  {
    return nTextures != previous_layer_count;
  }

  radius = brush->getRadius();

  create_temporary_alphamaps_if_needed();
  auto& amaps = *tmp_edit_values;

  zPos = zbase;

  for (int j = 0; j < 64; j++)
  {
    xPos = xbase;
    for (int i = 0; i < 64; ++i)
    {
      if(std::abs(x - (xPos + TEXDETAILSIZE / 2.0)) > radius || std::abs(z - (zPos + TEXDETAILSIZE / 2.0f)) > radius)
      {
        xPos += TEXDETAILSIZE;
        continue;
      }

      dist = misc::dist(x, z, xPos + TEXDETAILSIZE / 2.0f, zPos + TEXDETAILSIZE / 2.0f);

      glm::vec3 const diff{glm::vec3{xPos + TEXDETAILSIZE / 2.0f, 0.f, zPos + TEXDETAILSIZE / 2.0f} - glm::vec3{x, 0.f, z}};

      int pixel_x = std::round(((diff.x + radius) / (2.f * radius)) * image->width());
      int pixel_y =  std::round(((diff.z + radius) / (2.f * radius)) * image->height());

      float image_factor;

      if (pixel_x >= 0 && pixel_x < image->width() && pixel_y >= 0 && pixel_y < image->height())
      {
        auto color = image->pixelColor(pixel_x, pixel_y);
        image_factor = (color.redF() + color.greenF() + color.blueF()) / 3.0f;
      }
      else
      {
        image_factor = 0;
      }

      changed |= paint_alpha(amaps, nTextures, tex_layer, i + 64 * j,
                             strength, image_factor * pressure);


      xPos += TEXDETAILSIZE;
    }
    zPos += TEXDETAILSIZE;
  }

  if (!changed)
  {
    return false;
  }

  // Automatic cleanup could promote a hidden layer across the Retail limit.
  if (nTextures <= paintLayerLimit())
    eraseUnusedTextures();

  _chunk->registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP); 

  return true;

}

bool TextureSet::paintTexture(float xbase, float zbase, float x, float z, Brush* brush, float strength, float pressure,
    scoped_blp_texture_reference texture, std::optional<texture_heightmapping_data> inherited)
{
  float const radius = brush->getRadius();
  if (!(pressure > 0.f) || !(radius > 0.f)
      || !(misc::getShortestDist(x, z, xbase, zbase, CHUNKSIZE) < radius))
    return false;

  bool changed = false;

  float zPos, xPos, dist;

  // todo: investigate the root cause
  // shift brush origin to avoid disconnects at the chunks' borders
  if (x < xbase)
  {
      float chunk_dist = std::abs(x - (std::fmod(x, CHUNKSIZE)) - xbase) / CHUNKSIZE;
      x += TEXDETAILSIZE * chunk_dist;
  }
  if (x > xbase + CHUNKSIZE)
  {
      float chunk_dist = std::abs(x - (std::fmod(x, CHUNKSIZE)) - xbase) / CHUNKSIZE;
      x -= TEXDETAILSIZE * chunk_dist;
  }
  if (z < zbase)
  {
      float chunk_dist = std::abs(z - (std::fmod(z, CHUNKSIZE)) - zbase) / CHUNKSIZE;
      z += TEXDETAILSIZE * chunk_dist;
  }
  if (z > zbase + CHUNKSIZE)
  {
      float chunk_dist = std::abs(z - (std::fmod(z, CHUNKSIZE)) - zbase) / CHUNKSIZE;
      z -= TEXDETAILSIZE * chunk_dist;
  }

  auto const previous_layer_count = nTextures;
  int tex_layer = get_texture_index_or_add(std::move(texture), strength, inherited);

  if (tex_layer == -1 || nTextures == 1)
  {
    return nTextures != previous_layer_count;
  }

  create_temporary_alphamaps_if_needed();
  auto& amaps = *tmp_edit_values;

  zPos = zbase;

  for (int j = 0; j < 64; j++)
  {
    xPos = xbase;
    for (int i = 0; i < 64; ++i)
    {
      dist = misc::getShortestDist(x, z, xPos, zPos, TEXDETAILSIZE);

      if (dist <= radius)
      {
        changed |= paint_alpha(amaps, nTextures, tex_layer, i + 64 * j,
                               strength, pressure * brush->getValue(dist));
      }

      xPos += TEXDETAILSIZE;
    }
    zPos += TEXDETAILSIZE;
  }

  if (!changed)
  {
    return false;
  }

  // Automatic cleanup could promote a hidden layer across the Retail limit.
  if (nTextures <= paintLayerLimit())
    eraseUnusedTextures();

  _chunk->registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP); 

  return true;
}

bool TextureSet::replace_texture( float xbase
                                , float zbase
                                , float x
                                , float z
                                , float radius
                                , scoped_blp_texture_reference const& texture_to_replace
                                , scoped_blp_texture_reference replacement_texture
                                , bool entire_chunk
                                )
{
  float dist = misc::getShortestDist(x, z, xbase, zbase, CHUNKSIZE);

  if (!entire_chunk && dist > radius)
  {
    return false;
  }

  if (entire_chunk)
  {
      replace_texture(texture_to_replace, std::move (replacement_texture));
      _chunk->registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP);
      return true;
  }

  // if the chunk is fully inside the brush, just swap the 2 textures
  if (misc::square_is_in_circle(x, z, radius, xbase, zbase, CHUNKSIZE))
  {
    replace_texture(texture_to_replace, std::move (replacement_texture));
    return true;
  }

  bool changed = false;
  int old_tex_level = -1, new_tex_level = -1;
  float x_pos, z_pos = zbase;

  for (int i=0; i<nTextures; ++i)
  {
    if (textures[i] == texture_to_replace)
    {
      old_tex_level = i;
    }
    if (textures[i] == replacement_texture)
    {
      new_tex_level = i;
    }
  }

  if (paintLayerLimit() == RETAIL_CLIENT_TEXTURE_LAYERS &&
      (new_tex_level >= RETAIL_CLIENT_TEXTURE_LAYERS || (new_tex_level < 0 && nTextures >= RETAIL_CLIENT_TEXTURE_LAYERS)))
    return false;

  if (old_tex_level == -1 || (new_tex_level == -1 && nTextures == MAX_TEXTURE_LAYERS && !eraseUnusedTextures()))
  {
    return false;
  }

  // Cleanup above can remove layers before the source and shift its index.
  old_tex_level = texture_id(texture_to_replace);
  if (old_tex_level == -1)
    return false;

  if (new_tex_level == -1)
  {
    new_tex_level = addTexture(std::move (replacement_texture));
  }

  if (old_tex_level == new_tex_level)
  {
    return false;
  }

  create_temporary_alphamaps_if_needed();
  auto& amap = *tmp_edit_values;

  for (int j = 0; j < 64; j++)
  {
    x_pos = xbase;
    for (int i = 0; i < 64; ++i)
    {
      dist = misc::dist(x, z, x_pos + TEXDETAILSIZE / 2.0f, z_pos + TEXDETAILSIZE / 2.0f);

      if (dist <= radius)
      {
        int offset = j * 64 + i;

        amap[new_tex_level][offset] += amap[old_tex_level][offset];
        amap[old_tex_level][offset] = 0.f;

        changed = true;
      }

      x_pos += TEXDETAILSIZE;
    }

    z_pos += TEXDETAILSIZE;
  }

  if (changed)
  {
    _chunk->registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP); 
  }

  return changed;
}

 size_t const& TextureSet::num() const
{
  return nTextures;
}

unsigned int TextureSet::flag(size_t id)
{
  return _layers_info[id].flags;
}

unsigned int TextureSet::effect(size_t id)
{
  return _layers_info[id].effectID;
}

bool TextureSet::is_animated(std::size_t id) const
{
  return (id < nTextures ? (_layers_info[id].flags & FLAG_ANIMATE) : false);
}

void TextureSet::change_texture_flags(scoped_blp_texture_reference const& tex, std::size_t flags)
{
  for (size_t i = 0; i < nTextures; ++i)
  {
    if (textures[i] == tex)
    {
      auto flag_view = reinterpret_cast<MCLYFlags*>(&_layers_info[i].flags);
      auto flag_view_new = reinterpret_cast<MCLYFlags*>(&flags);

      flag_view->animation_speed = flag_view_new->animation_speed;
      flag_view->animation_rotation = flag_view_new->animation_rotation;
      flag_view->animation_enabled = flag_view_new->animation_enabled;

      if (flags & FLAG_GLOW)
      {
        _layers_info[i].flags |= FLAG_GLOW;
      }
      else
      {
        _layers_info[i].flags &= ~FLAG_GLOW;
      }

      break;
    }
  }

  _chunk->registerChunkUpdate(ChunkUpdateFlags::FLAGS);
}

std::vector<std::vector<uint8_t>> TextureSet::save_alpha(bool big_alphamap)
{
  std::vector<std::vector<uint8_t>> amaps;

  apply_alpha_changes();

  if (nTextures > 1)
  {
    if (big_alphamap)
    {
      for (int i = 0; i < nTextures - 1; ++i)
      {
        const uint8_t* alphamap = alphamaps[i]->getAlpha();
        amaps.emplace_back(alphamap, alphamap + 4096);
      }
    }
    else
    {
      std::vector<uint8_t> tab(4096 * (nTextures - 1));

      if (_do_not_convert_alphamaps)
      {
        for (size_t k = 0; k < nTextures - 1; k++)
        {
          memcpy(tab.data() + (k*64*64), alphamaps[k]->getAlpha(), 64 * 64);
        }
      }
      else
      {
        alphas_to_old_alpha(tab.data());
      }
      

      auto const combine_nibble
      (
        [&] (int layer, int pos)
        {
          int index = layer * 4096 + pos * 2;
          return ((tab[index] & 0xF0) >> 4) | (tab[index + 1] & 0xF0);
        }
      );

      for (int layer = 0; layer < nTextures - 1; ++layer)
      {
        amaps.emplace_back(2048);
        auto& layer_data = amaps.back();

        for (int i = 0; i < 2048; ++i)
        {
          layer_data[i] = combine_nibble(layer, i);
        }
      }
    }
  }

  return amaps;
}

scoped_blp_texture_reference TextureSet::texture(size_t id)
{
  return textures[id];
}

// dest = tab [4096 * (nTextures - 1)]
// call only if nTextures > 1
void TextureSet::alphas_to_big_alpha(uint8_t* dest)
{
  auto alpha
  (
    [&] (int layer, int pos = 0)
    {
      return dest + layer * 4096 + pos;
    }
  );

  for (int k = 0; k < nTextures - 1; k++)
  {
    memcpy(alpha(k), alphamaps[k]->getAlpha(), 4096);
  }

  for (int i = 0; i < 64 * 64; ++i)
  {
    int a = 255;

    for (int k = static_cast<int>(nTextures - 2); k >= 0; --k)
    {
      // uint8_t val = misc::rounded_255_int_div(*alpha(k, i) * a);
      uint8_t* value_ptr = alpha(k, i);
      uint8_t val = alpha_convertion_lookup[*value_ptr * a];
      a -= val;
      // *alpha(k, i) = val;
      *value_ptr = val;
    }
  }
}

void TextureSet::convertToBigAlpha()
{
  // nothing to do
  if (nTextures < 2)
  {
    return;
  }

  std::vector<std::uint8_t> tab(4096 * (nTextures - 1));

  apply_alpha_changes();
  alphas_to_big_alpha(tab.data());

  for (size_t k = 0; k < nTextures - 1; k++)
  {
    alphamaps[k]->setAlpha(tab.data() + 4096 * k);
  }
}

// dest = tab [4096 * (nTextures - 1)]
// call only if nTextures > 1
void TextureSet::alphas_to_old_alpha(uint8_t* dest)
{
  auto alpha
  (
    [&] (int layer, int pos = 0)
    {
      return dest + layer * 4096 + pos;
    }
  );

  for (int k = 0; k < nTextures - 1; k++)
  {
    memcpy(alpha(k), alphamaps[k]->getAlpha(), 64 * 64);
  }

  for (int i = 0; i < 64 * 64; ++i)
  {
    // a = remaining visibility
    int a = 255;

    for (int k = static_cast<int>(nTextures - 2); k >= 0; --k)
    {
      if (a <= 0)
      {
        *alpha(k, i) = 0;
      }
      else
      {
        int current = *alpha(k, i);
        // convert big alpha value to old alpha
        *alpha(k, i) = misc::rounded_int_div(current * 255, a);
        // remove big alpha value from the remaining visibility
        a -= current;
      }
    }
  }
}

void TextureSet::convertToOldAlpha()
{
  // nothing to do
  if (nTextures < 2)
  {
    return;
  }

  uint8_t tab[3 * 4096];

  apply_alpha_changes();
  alphas_to_old_alpha(tab);

  for (size_t k = 0; k < nTextures - 1; k++)
  {
    alphamaps[k]->setAlpha(tab + k * 4096);
  }

  _chunk->registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP); 
}

void TextureSet::merge_layers(size_t id1, size_t id2)
{
  if (id1 >= nTextures || id2 >= nTextures || id1 == id2)
  {
    throw std::invalid_argument("merge_layers: invalid layer id(s)");
  }

  if (id2 < id1)
  {
    std::swap(id2, id1);
  }

  create_temporary_alphamaps_if_needed();

  auto& amap = *tmp_edit_values;

  for (int i = 0; i < 64 * 64; ++i)
  {
    amap[id1][i] += amap[id2][i];
    // no need to set the id alphamap to 0, it'll be done in "eraseTexture(id2)"
  }

  eraseTexture(id2);
  _chunk->registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP); 
}

bool TextureSet::removeDuplicate()
{
  bool changed = apply_alpha_changes();

  for (size_t i = 0; i < nTextures; i++)
  {
    for (size_t j = i + 1; j < nTextures; j++)
    {
      if (textures[i] == textures[j])
      {
        merge_layers(i, j);
        changed = true;
        j--; // otherwise it skips the next texture
      }
    }
  }

  return changed;
}

void TextureSet::uploadAlphamapData(bool upload_ext_layers)
{
  // This method assumes tile's alphamap storage is currently bound to the current texture unit

  if (!(_chunk->getUpdateFlags() & ChunkUpdateFlags::ALPHAMAP) || !nTextures)
    return;

  static std::array<float, 3 * 64 * 64> amap{};
  std::fill(amap.begin(), amap.end(), 0.0f);

  if (tmp_edit_values)
  {
    auto& tmp_amaps = *tmp_edit_values;
    int base_alpha_layers = std::min<int>(static_cast<int>(nTextures) - 1, 3);

    for (int i = 0; i < 64 * 64; ++i)
    {
      for (int alpha_id = 0; alpha_id < 3; ++alpha_id)
      {
        if (alpha_id < base_alpha_layers)
          amap[i * 3 + alpha_id] = tmp_amaps[alpha_id + 1][i] / 255.f;
      }
    }
  }
  else
  {
    uint8_t const* alpha_ptr[3]{ nullptr, nullptr, nullptr };
    int base_alpha_layers = std::min<int>(static_cast<int>(nTextures) - 1, 3);

    for (int i = 0; i < base_alpha_layers; ++i)
    {
      alpha_ptr[i] = alphamaps[i]->getAlpha();
    }

    for (int i = 0; i < 64 * 64; ++i)
    {
      for (int alpha_id = 0; alpha_id < 3; ++alpha_id)
      {
          if (alpha_id < base_alpha_layers)
          {
              amap[i * 3 + alpha_id] = static_cast<float>(*(alpha_ptr[alpha_id]++)) / 255.0f;
          }
      }
    }

  }

  gl.texSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, _chunk->px * 16 + _chunk->py,
                   64, 64, 1, GL_RGB, GL_FLOAT, amap.data());

  if (!upload_ext_layers)
    return;

  // alphamaps of layers 5+ go to the extension slices appended after the
  // 256 base slices, 3 alphamaps per RGB slice
  static std::array<float, EXT_ALPHAMAP_SLICES * 3 * 64 * 64> ext_amap{};
  std::fill(ext_amap.begin(), ext_amap.end(), 0.0f);

  int ext_alpha_layers = std::min<int>(static_cast<int>(nTextures) - BASE_RENDER_TEXTURE_LAYERS,
                                       EXT_RENDER_TEXTURE_LAYERS);

  for (int e = 0; e < ext_alpha_layers; ++e)
  {
    // extension alpha channel e belongs to layer 4 + e, its alphamap index is 3 + e
    std::size_t channel_offset = (e / 3) * 3 * 64 * 64 + e % 3;

    if (tmp_edit_values)
    {
      auto& tmp_amaps = *tmp_edit_values;

      for (int i = 0; i < 64 * 64; ++i)
      {
        ext_amap[channel_offset + i * 3] = tmp_amaps[BASE_RENDER_TEXTURE_LAYERS + e][i] / 255.f;
      }
    }
    else
    {
      uint8_t const* alpha_ptr = alphamaps[BASE_RENDER_TEXTURE_LAYERS - 1 + e]->getAlpha();

      for (int i = 0; i < 64 * 64; ++i)
      {
        ext_amap[channel_offset + i * 3] = static_cast<float>(alpha_ptr[i]) / 255.0f;
      }
    }
  }

  gl.texSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0,
                   256 + (_chunk->px * 16 + _chunk->py) * EXT_ALPHAMAP_SLICES,
                   64, 64, EXT_ALPHAMAP_SLICES, GL_RGB, GL_FLOAT, ext_amap.data());
}

 constexpr std::array<std::uint8_t, 256 * 256> TextureSet::make_alpha_lookup_array()
{
  std::array<std::uint8_t, 256 * 256> array{};

  for (int i = 0; i < 256 * 256; ++i)
  {
    array[i] = i / 255 + (i % 255 <= 127 ? 0 : 1);
  }

  return array;
}



TextureSet::LayerWeights TextureSet::layerWeightsAt(std::size_t texel) const
{
  LayerWeights weights{};
  if (!nTextures) return weights;

  float overlays = 0.f;
  for (std::size_t layer = 1; layer < nTextures; ++layer)
  {
    if (!tmp_edit_values && !alphamaps[layer - 1])
      throw std::runtime_error("Missing terrain alphamap.");
    weights[layer] = tmp_edit_values ? tmp_edit_values->map[layer][texel]
                                     : alphamaps[layer - 1]->getAlpha(texel);
    overlays += weights[layer];
  }
  weights[0] = std::max(0.f, 255.f - overlays);
  return weights;
}

TextureSet::LayerWeights TextureSet::get_textures_weight_for_unit(unsigned unit_x, unsigned unit_y) const
{
  LayerWeights totals{};
  if (!nTextures || unit_x >= 8 || unit_y >= 8) return totals;
  for (unsigned y = 0; y < 8; ++y)
    for (unsigned x = 0; x < 8; ++x)
    {
      auto const weights = layerWeightsAt((unit_y * 8 + y) * 64 + unit_x * 8 + x);
      for (std::size_t layer = 0; layer < nTextures; ++layer)
        totals[layer] += weights[layer];
    }
  for (auto& total : totals) total *= 100.f / (64 * 255);
  return totals;
}

void TextureSet::updateDoodadMapping()
{
  _chunk->clearDoodadMappingNeedsUpdate();
  _previewDoodadMapping.reset();
  auto& result = tmp_edit_values ? _previewDoodadMapping.emplace(_doodadMapping) : _doodadMapping;
  auto const refresh = result.refreshCells;
  result.refreshCells.reset();
  if (result.layout == DoodadMapping::Layout::Opaque) return;
  if (nTextures <= 1)
  {
    result.base.fill(0);
    result.factors.fill(0);
    return;
  }

  for (unsigned y = 0; y < 8; ++y)
    for (unsigned x = 0; x < 8; ++x)
    {
      // Preserve authored choices even where MCAL alone would pick another
      // material. Compare temporary weights at exactly the precision of save.
      bool const lost = refresh && (*refresh & (std::uint64_t{1} << (y * 8 + x)));
      if (!tmp_edit_values && refresh && !lost) continue;
      bool changed = !tmp_edit_values || lost || result.at(x, y) >= nTextures;
      std::array<unsigned, MAX_TEXTURE_LAYERS> totals{};
      for (unsigned dy = 0; dy < 8; ++dy)
        for (unsigned dx = 0; dx < 8; ++dx)
        {
          unsigned const offset = (y * 8 + dy) * 64 + x * 8 + dx;
          unsigned used = 0;
          for (std::size_t layer = 1; layer < nTextures; ++layer)
          {
            auto const& map = alphamaps[layer - 1];
            unsigned const saved = map ? map->getAlpha(offset) : 0;
            unsigned const weight = tmp_edit_values
              ? quantized_alpha(tmp_edit_values->map[layer][offset], used) : saved;
            changed |= weight != saved;
            totals[layer] += weight;
            used += weight;
          }
          totals[0] += 255u - std::min(255u, used);
        }
      if (!changed) continue;
      unsigned best = 0;
      auto const candidates = lost ? std::min<std::size_t>(nTextures, 8) : nTextures;
      for (unsigned layer = 1; layer < candidates; ++layer)
      {
        float const bias = layer < 4 ? 1.f + 0.01f * layer : 1.f;
        if (totals[layer] * bias >= totals[best]) best = layer;
      }
      result.set(x, y, best);
    }
}

unsigned TextureSet::sum_alpha(size_t offset) const
{
  unsigned sum = 0;

  for (auto const& amap : alphamaps)
  {
    if (amap)
    {
      sum += amap->getAlpha(offset);
    }
  }

  return sum;
}

bool TextureSet::apply_alpha_changes()
{
  if (!tmp_edit_values || nTextures < 2)
  {
    tmp_edit_values.reset();
    return false;
  }
  constexpr int ALPHA_SIZE = 64 * 64;

  if (_chunk->doodadMappingNeedsUpdate() || !_previewDoodadMapping)
    updateDoodadMapping();
  auto const selection = *_previewDoodadMapping;
  auto& new_amaps = *tmp_edit_values;
  std::array<std::uint16_t, ALPHA_SIZE> totals;
  totals.fill(0);

  for (int alpha_layer = 0; alpha_layer < nTextures - 1; ++alpha_layer)
  {
    std::array<std::uint8_t, ALPHA_SIZE> values;

    auto& tmp_layer = new_amaps[alpha_layer + 1];

    for (int i = 0; i < ALPHA_SIZE; ++i)
    {
      auto const new_value = quantized_alpha(tmp_layer[i], totals[i]);
      values[i] = new_value;
      totals[i] += new_value;
    }

    alphamaps[alpha_layer]->setAlpha(values.data());
  }

  _chunk->registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP); 
  tmp_edit_values.reset();
  restoreDoodadMapping(selection);
  return true;
}

void TextureSet::create_temporary_alphamaps_if_needed()
{
  if (tmp_edit_values || nTextures < 2)
  {
    return;
  }

  tmp_edit_values = std::make_unique<tmp_edit_alpha_values>();

  tmp_edit_alpha_values& values = *tmp_edit_values;

  for (int i = 0; i < 64 * 64; ++i)
  {
    float base_alpha = 255.f;

    for (int alpha_layer = 0; alpha_layer < nTextures - 1; ++alpha_layer)
    {
      float f = static_cast<float>(alphamaps[alpha_layer]->getAlpha(i));

      values[alpha_layer + 1][i] = f;
      base_alpha -= f;
    }

    values[0][i] = base_alpha;
  }
}

void TextureSet::markDirty()
{
  _chunk->registerChunkUpdate(ChunkUpdateFlags::ALPHAMAP); 
}

void TextureSet::setEffect(size_t id, int value)
{
  _layers_info[id].effectID = value;
  _chunk->registerChunkUpdate(ChunkUpdateFlags::FLAGS);
}

std::array<std::uint16_t, 8> TextureSet::lod_texture_map()
{
  // make sure all changes have been applied
  apply_alpha_changes();

  if (_chunk->doodadMappingNeedsUpdate())
  {
    updateDoodadMapping();
  }

  return _doodadMapping.base;
}

 std::array<std::unique_ptr<Alphamap>, MAX_ALPHAMAPS>* TextureSet::getAlphamaps()
{
  return &alphamaps;
}

 std::unique_ptr<tmp_edit_alpha_values>& TextureSet::getTempAlphamaps()
{
  return tmp_edit_values;
}

 void TextureSet::setAlphamaps(const std::array<std::unique_ptr<Alphamap>, MAX_ALPHAMAPS>& newAlphamaps)
{
  for (int i = 0; i < MAX_ALPHAMAPS; ++i)
  {
    if (newAlphamaps[i])
    {
      alphamaps[i] = std::make_unique<Alphamap>(*newAlphamaps[i]);
    }
    else
      alphamaps[i].reset();
  }
}

std::array<std::uint8_t, 256 * 256> TextureSet::alpha_convertion_lookup = TextureSet::make_alpha_lookup_array();
