// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <noggit/application/NoggitApplication.hpp>
#include <noggit/Log.h>
#include <noggit/MapChunk.h>
#include <noggit/MapTile.h>
#include <noggit/formats/adt/TextureAlpha.hpp>
#include <noggit/formats/adt/ShadowlandsADTCodec.hpp>
#include <noggit/MapHeaders.h>
#include <noggit/TextureManager.h>
#include <noggit/texture_set.hpp>

#include <ClientFile.hpp>
#include <Listfile.hpp>
#include <QtCore/QByteArray>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace
{
  constexpr std::uint32_t on_disk_fourcc(char a, char b, char c, char d)
  {
    return (static_cast<std::uint32_t>(a) << 24)
         | (static_cast<std::uint32_t>(b) << 16)
         | (static_cast<std::uint32_t>(c) << 8)
         | static_cast<std::uint32_t>(d);
  }

  struct ModernHeightDiagnostic
  {
    bool found_mcvt = false;
    float raw_header_zpos = 0.0f;
    float raw_header_xpos = 0.0f;
    float raw_header_ypos = 0.0f;
    float mcvt_min = 0.0f;
    float mcvt_max = 0.0f;
    std::vector<float> heights;
    std::vector<float> first_heights;
  };

  ModernHeightDiagnostic inspect_modern_height_data(
    char const* file_data,
    std::size_t file_size,
    std::size_t mcnk_offset)
  {
    ModernHeightDiagnostic result;

    if (mcnk_offset + 8 + sizeof(MapChunkHeader) > file_size)
      return result;

    MapChunkHeader raw_header{};
    std::memcpy(&raw_header, file_data + mcnk_offset + 8, sizeof(raw_header));
    result.raw_header_zpos = raw_header.zpos;
    result.raw_header_xpos = raw_header.xpos;
    result.raw_header_ypos = raw_header.ypos;

    std::uint32_t declared_size = 0;
    std::memcpy(&declared_size, file_data + mcnk_offset + 4, sizeof(declared_size));

    auto const payload_begin = mcnk_offset + 8;
    auto const payload_end = payload_begin + declared_size;
    if (payload_end > file_size || declared_size < 128)
      return result;

    std::size_t sub = payload_begin + 128;
    while (sub + 8 <= payload_end)
    {
      std::uint32_t magic = 0;
      std::uint32_t size = 0;
      std::memcpy(&magic, file_data + sub, sizeof(magic));
      std::memcpy(&size, file_data + sub + 4, sizeof(size));

      auto const data_begin = sub + 8;
      if (size > payload_end - data_begin)
        break;

      if (magic == on_disk_fourcc('M', 'C', 'V', 'T') && size >= 145 * sizeof(float))
      {
        result.found_mcvt = true;
        result.mcvt_min = std::numeric_limits<float>::max();
        result.mcvt_max = std::numeric_limits<float>::lowest();
        result.heights.reserve(145);
        result.first_heights.reserve(10);

        for (std::size_t i = 0; i < 145; ++i)
        {
          float height = 0.0f;
          std::memcpy(&height, file_data + data_begin + i * sizeof(float), sizeof(height));
          result.heights.push_back(height);
          result.mcvt_min = std::min(result.mcvt_min, height);
          result.mcvt_max = std::max(result.mcvt_max, height);
          if (i < 10)
            result.first_heights.push_back(height);
        }
        break;
      }

      sub = data_begin + size;
    }

    return result;
  }

  void log_modern_height_diagnostic(
    MapTile const* tile,
    MapChunk const* chunk,
    std::size_t chunk_index,
    ModernHeightDiagnostic const& raw)
  {
    float final_min_y = std::numeric_limits<float>::max();
    float final_max_y = std::numeric_limits<float>::lowest();
    for (auto const& vertex : chunk->mVertices)
    {
      final_min_y = std::min(final_min_y, vertex.y);
      final_max_y = std::max(final_max_y, vertex.y);
    }

    std::ostringstream heights;
    heights << std::fixed << std::setprecision(3);
    for (std::size_t i = 0; i < raw.first_heights.size(); ++i)
    {
      if (i)
        heights << ',';
      heights << raw.first_heights[i];
    }

    LogDebug << "[ModernADT][HeightDiag] tile=" << tile->index.x << ',' << tile->index.z
             << " chunk=" << chunk_index
             << " grid(parsed)=" << chunk->px << ',' << chunk->py
             << " rawHeaderPos(z,x,y)=" << raw.raw_header_zpos << ','
             << raw.raw_header_xpos << ',' << raw.raw_header_ypos
             << " MapChunkBase(x,y,z)=" << chunk->xbase << ',' << chunk->ybase << ',' << chunk->zbase
             << " directMCVT=" << (raw.found_mcvt ? "yes" : "no")
             << " MCVT[min,max]=" << raw.mcvt_min << ',' << raw.mcvt_max
             << " finalY[min,max]=" << final_min_y << ',' << final_max_y
             << " first10={" << heights.str() << "}"
             << std::endl;
  }

  void rebuild_modern_chunk_geometry(
    MapChunk* chunk,
    MapTile const* tile,
    ModernHeightDiagnostic const& raw)
  {
    if (chunk->px < 0 || chunk->px >= 16 || chunk->py < 0 || chunk->py >= 16)
      throw std::runtime_error("Shadowlands ROOT MCNK contains an invalid chunk grid coordinate.");

    if (!raw.found_mcvt || raw.heights.size() != 145)
      throw std::runtime_error("Shadowlands ROOT MCNK is missing a valid 145-float MCVT subchunk.");

    chunk->xbase = tile->xbase + static_cast<float>(chunk->px) * CHUNKSIZE;
    chunk->zbase = tile->zbase + static_cast<float>(chunk->py) * CHUNKSIZE;
    chunk->ybase = 0.0f;

    auto* vertex = chunk->mVertices;
    std::size_t height_index = 0;
    float min_y = std::numeric_limits<float>::max();
    float max_y = std::numeric_limits<float>::lowest();

    for (int row = 0; row < 17; ++row)
    {
      for (int column = 0; column < ((row % 2) ? 8 : 9); ++column)
      {
        float local_x = static_cast<float>(column) * UNITSIZE;
        float const local_z = static_cast<float>(row) * 0.5f * UNITSIZE;
        if (row % 2)
          local_x += UNITSIZE * 0.5f;

        float const y = raw.raw_header_ypos + raw.heights[height_index++];
        vertex->x = chunk->xbase + local_x;
        vertex->y = y;
        vertex->z = chunk->zbase + local_z;
        min_y = std::min(min_y, y);
        max_y = std::max(max_y, y);
        ++vertex;
      }
    }

    chunk->vmin = glm::vec3(chunk->xbase, min_y, chunk->zbase);
    chunk->vmax = glm::vec3(chunk->xbase + 8.0f * UNITSIZE,
                            max_y,
                            chunk->zbase + 8.0f * UNITSIZE);
    chunk->vcenter = (chunk->vmin + chunk->vmax) * 0.5f;
  }

  glm::vec3 get_modern_tile_local_neighbor(MapTile* tile, MapChunk* chunk, int vertex_index, unsigned dir)
  {
    constexpr float half_unit = UNITSIZE / 2.f;
    static constexpr std::array<float, 4> xdiff{-half_unit, half_unit, half_unit, -half_unit};
    static constexpr std::array<float, 4> zdiff{-half_unit, -half_unit, half_unit, half_unit};

    float const vertex_x = chunk->mVertices[vertex_index].x + xdiff[dir];
    float const vertex_z = chunk->mVertices[vertex_index].z + zdiff[dir];
    TileIndex const neighbor_tile({vertex_x, 0.0f, vertex_z});

    if (neighbor_tile.x == tile->index.x && neighbor_tile.z == tile->index.z)
    {
      glm::vec3 result{};
      tile->getVertexInternal(vertex_x, vertex_z, &result);
      return result;
    }

    // Loading modern tiles happens in parallel (normally a ~5x5 neighborhood).
    // Never query another tile from an AsyncLoader worker here: another tile may
    // still be waiting on this one. Mirror Noggit's unloaded-neighbor fallback
    // instead and keep the edge height flat until a later seam refresh exists.
    return {vertex_x, chunk->mVertices[vertex_index].y, vertex_z};
  }

  void recalc_modern_tile_local_normals(MapTile* tile, MapChunk* chunk)
  {
    auto& tile_buffer = tile->getChunkHeightmapBuffer();
    int const chunk_start = (chunk->px * 16 + chunk->py) * mapbufsize * 4;

    for (int i = 0; i < mapbufsize; ++i)
    {
      glm::vec3 const P1 = get_modern_tile_local_neighbor(tile, chunk, i, 0);
      glm::vec3 const P2 = get_modern_tile_local_neighbor(tile, chunk, i, 1);
      glm::vec3 const P3 = get_modern_tile_local_neighbor(tile, chunk, i, 2);
      glm::vec3 const P4 = get_modern_tile_local_neighbor(tile, chunk, i, 3);

      glm::vec3 const N1 = glm::cross(P2 - chunk->mVertices[i], P1 - chunk->mVertices[i]);
      glm::vec3 const N2 = glm::cross(P3 - chunk->mVertices[i], P2 - chunk->mVertices[i]);
      glm::vec3 const N3 = glm::cross(P4 - chunk->mVertices[i], P3 - chunk->mVertices[i]);
      glm::vec3 const N4 = glm::cross(P1 - chunk->mVertices[i], P4 - chunk->mVertices[i]);

      glm::vec3 norm = glm::normalize(N1 + N2 + N3 + N4);
      norm.x = std::floor(norm.x * 127.0f) / 127.0f;
      norm.y = std::floor(norm.y * 127.0f) / 127.0f;
      norm.z = std::floor(norm.z * 127.0f) / 127.0f;

      int const pixel_start = chunk_start + i * 4;
      tile_buffer[pixel_start] = -norm.z;
      tile_buffer[pixel_start + 1] = norm.y;
      tile_buffer[pixel_start + 2] = -norm.x;
    }

    chunk->requeueChunkUpdate(ChunkUpdateFlags::NORMALS);
  }

  struct ModernTextureLayer
  {
    std::uint32_t texture_id = 0;
    std::uint32_t file_data_id = 0;
    std::uint32_t flags = 0;
    std::uint32_t alpha_offset = 0;
    std::uint32_t effect_id = 0xFFFFFFFF;
    std::uint32_t height_file_data_id = 0;
    bool has_height_id_table = false;
    bool disable_height_texture = false;
    bool has_mtxp = false;
    texture_heightmapping_data height_mapping;
  };

  struct ModernTexChunk
  {
    std::size_t source_layer_count = 0;
    std::vector<ModernTextureLayer> layers;
    std::vector<std::uint8_t> mcal;
    std::vector<std::uint8_t> shadow;
  };

  struct ModernTextureParameters
  {
    std::uint32_t flags = 0;
    float height_scale = 0.0f;
    float height_offset = 1.0f;
  };

  struct ModernTex0Data
  {
    std::vector<std::uint32_t> diffuse_ids;
    std::vector<std::uint32_t> height_ids;
    std::vector<ModernTextureParameters> texture_parameters;
    bool has_height_ids_chunk = false;
    std::vector<ModernTexChunk> chunks;
  };

  bool decode_modern_alpha(ModernTexChunk const& tex_chunk,
                           ModernTextureLayer const& layer,
                           std::size_t layer_index,
                           std::vector<std::uint8_t>& output)
  {
    if (!(layer.flags & FLAG_USE_ALPHA) || layer.alpha_offset >= tex_chunk.mcal.size())
      return false;

    std::size_t stored_size = tex_chunk.mcal.size() - layer.alpha_offset;
    for (std::size_t next_index = layer_index + 1;
         next_index < tex_chunk.layers.size(); ++next_index)
    {
      auto const& next_layer = tex_chunk.layers[next_index];
      if (!(next_layer.flags & FLAG_USE_ALPHA))
        continue;
      if (next_layer.alpha_offset <= layer.alpha_offset || next_layer.alpha_offset > tex_chunk.mcal.size())
        return false;
      stored_size = next_layer.alpha_offset - layer.alpha_offset;
      break;
    }

    using namespace Noggit::Formats::ADT;
    TextureAlpha decoded;
    if (!decodeTextureAlpha(std::span(tex_chunk.mcal).subspan(layer.alpha_offset, stored_size),
                            (layer.flags & FLAG_ALPHA_COMPRESSED) != 0, decoded))
      return false;
    output.assign(decoded.begin(), decoded.end());
    return true;
  }

  ModernTex0Data inspect_modern_tex0(std::vector<std::uint8_t> const& bytes, int tile_x, int tile_z, bool retail)
  {
    ModernTex0Data result;
    auto const* data = reinterpret_cast<char const*>(bytes.data());
    auto const file_size = bytes.size();
    std::size_t pos = 0;
    result.chunks.reserve(256);

    while (pos + 8 <= file_size)
    {
      std::uint32_t magic = 0;
      std::uint32_t size = 0;
      std::memcpy(&magic, data + pos, 4);
      std::memcpy(&size, data + pos + 4, 4);
      auto const payload = pos + 8;
      if (size > file_size - payload)
        throw std::runtime_error("Shadowlands TEX0 contains a truncated top-level chunk.");

      if (magic == on_disk_fourcc('M','D','I','D') || magic == on_disk_fourcc('M','H','I','D'))
      {
        if (magic == on_disk_fourcc('M','H','I','D'))
          result.has_height_ids_chunk = true;
        auto& out = magic == on_disk_fourcc('M','D','I','D') ? result.diffuse_ids : result.height_ids;
        if (size % 4 != 0)
          throw std::runtime_error("Shadowlands TEX0 texture-ID chunk is not uint32 aligned.");
        out.resize(size / 4);
        if (size)
          std::memcpy(out.data(), data + payload, size);
      }
      else if (magic == on_disk_fourcc('M','T','X','P'))
      {
        if (size % 16 != 0)
          throw std::runtime_error("Shadowlands TEX0 MTXP is not aligned to 16-byte entries.");

        result.texture_parameters.resize(size / 16);
        for (std::size_t i = 0; i < result.texture_parameters.size(); ++i)
        {
          auto const entry = payload + i * 16;
          auto& parameters = result.texture_parameters[i];
          std::memcpy(&parameters.flags, data + entry, 4);
          std::memcpy(&parameters.height_scale, data + entry + 4, 4);
          std::memcpy(&parameters.height_offset, data + entry + 8, 4);
        }
      }
      else if (magic == on_disk_fourcc('M','C','N','K'))
      {
        ModernTexChunk tex_chunk;
        std::size_t sub = payload;
        while (sub + 8 <= payload + size)
        {
          std::uint32_t sub_magic = 0, sub_size = 0;
          std::memcpy(&sub_magic, data + sub, 4);
          std::memcpy(&sub_size, data + sub + 4, 4);
          auto const sub_data = sub + 8;
          if (sub_size > payload + size - sub_data)
            throw std::runtime_error("Shadowlands TEX0 MCNK contains a truncated subchunk.");

          if (sub_magic == on_disk_fourcc('M','C','L','Y'))
          {
            // WMO-only Shadowlands tiles (including Torghast) legitimately
            // contain an empty MCLY in every TEX0 MCNK.
            if (sub_size % 16 != 0)
              throw std::runtime_error("Shadowlands TEX0 MCLY has an invalid size.");

            auto const entry_count = sub_size / 16;
            tex_chunk.source_layer_count = entry_count;
            auto const load_count = std::min<std::size_t>(entry_count, MAX_TEXTURE_LAYERS);
            tex_chunk.layers.reserve(load_count);

            for (std::size_t i = 0; i < load_count; ++i)
            {
              ModernTextureLayer layer;
              auto const entry = sub_data + i * 16;
              std::memcpy(&layer.texture_id, data + entry, 4);
              std::memcpy(&layer.flags, data + entry + 4, 4);
              std::memcpy(&layer.alpha_offset, data + entry + 8, 4);
              std::memcpy(&layer.effect_id, data + entry + 12, 4);
              tex_chunk.layers.push_back(layer);
            }
          }
          else if (retail && sub_magic == on_disk_fourcc('M','C','S','H'))
          {
            if (sub_size != 512 || !tex_chunk.shadow.empty())
              throw std::runtime_error("Retail TEX0 MCNK has an invalid or duplicate MCSH.");
            auto const* mask = reinterpret_cast<std::uint8_t const*>(data + sub_data);
            tex_chunk.shadow.assign(mask, mask + sub_size);
          }
          else if (sub_magic == on_disk_fourcc('M','C','A','L'))
          {
            tex_chunk.mcal.assign(
              reinterpret_cast<std::uint8_t const*>(data + sub_data),
              reinterpret_cast<std::uint8_t const*>(data + sub_data + sub_size));
          }

          sub = sub_data + sub_size;
        }

        result.chunks.push_back(std::move(tex_chunk));
      }

      pos = payload + size;
    }

    if (result.chunks.size() != 256)
      throw std::runtime_error("Shadowlands TEX0 texture decoder expected exactly 256 MCNK chunks.");

    for (auto& tex_chunk : result.chunks)
    {
      for (auto& layer : tex_chunk.layers)
      {
        if (layer.texture_id >= result.diffuse_ids.size())
          throw std::runtime_error("Shadowlands TEX0 MCLY references a diffuse texture outside MDID.");
        layer.file_data_id = result.diffuse_ids[layer.texture_id];
        layer.has_height_id_table = result.has_height_ids_chunk;
        if (layer.texture_id < result.height_ids.size())
          layer.height_file_data_id = result.height_ids[layer.texture_id];

        if (layer.texture_id < result.texture_parameters.size())
        {
          auto const& parameters = result.texture_parameters[layer.texture_id];
          layer.has_mtxp = true;
          layer.disable_height_texture = (parameters.flags & 0x1u) != 0;
          layer.height_mapping.uvScale = (parameters.flags >> 4) & 0x0Fu;
          layer.height_mapping.heightScale = parameters.height_scale;
          layer.height_mapping.heightOffset = parameters.height_offset;
        }
      }
    }

    LogDebug << "[ModernADT][TexDiag] tile=" << tile_x << ',' << tile_z
             << " TEX0 diffuseIDs=" << result.diffuse_ids.size()
             << " heightIDs=" << result.height_ids.size()
             << " MCNK=" << result.chunks.size() << std::endl;

    // Match a diagnostic layer to the source TEX0 palette without dumping
    // every loaded tile. NOGGIT_TERRAIN_TRACE takes tile X,Z (e.g. 39,23).
    static auto const trace = qgetenv("NOGGIT_TERRAIN_TRACE").toStdString();
    bool const selected = !trace.empty() && trace == std::to_string(tile_x) + ',' + std::to_string(tile_z);
    if (selected || (tile_x == 34 && tile_z == 49))
    {
      auto const count = selected ? result.chunks.size() : std::min<std::size_t>(4, result.chunks.size());
      for (std::size_t chunk_index = 0; chunk_index < count; ++chunk_index)
      {
        auto const& tex_chunk = result.chunks[chunk_index];
        std::ostringstream layers;
        for (std::size_t i = 0; i < tex_chunk.layers.size(); ++i)
        {
          auto const& layer = tex_chunk.layers[i];
          if (i) layers << ' ';
          layers << '[' << i << ":tex=" << layer.texture_id
                 << ",fdid=" << layer.file_data_id
                 << ",mhid=" << layer.height_file_data_id
                 << ",heightDisabled=" << layer.disable_height_texture
                 << ",uvExponent=" << layer.height_mapping.uvScale
                 << ",heightScale=" << layer.height_mapping.heightScale
                 << ",heightOffset=" << layer.height_mapping.heightOffset
                 << ",flags=0x" << std::hex << layer.flags << std::dec
                 << ",alpha=" << layer.alpha_offset
                 << ",effect=" << layer.effect_id << ']';
        }
        LogDebug << "[ModernADT][TexDiag] tile=" << tile_x << ',' << tile_z
                 << " chunk=" << chunk_index
                 << " MCLY entries=" << tex_chunk.layers.size()
                 << " MCAL bytes=" << tex_chunk.mcal.size()
                 << " :: " << layers.str() << std::endl;
      }
    }

    return result;
  }

  std::size_t bind_modern_texture_layers(MapChunk* chunk,
                                         ModernTexChunk const& tex_chunk,
                                         Noggit::NoggitRenderContext context,
                                         bool emit_diag,
                                         std::size_t chunk_index, std::string& incompleteReason)
  {
    auto* client_data = Noggit::Application::NoggitApplication::instance()->clientData();
    std::size_t bound = 0;
    auto incomplete = [&](std::string const& reason) {
      if (incompleteReason.empty())
        incompleteReason = "TEX0 chunk (" + std::to_string(chunk->px) + "," + std::to_string(chunk->py)
          + ") cannot round-trip: " + reason;
      LogError << "[ModernADT] TEX0 chunk " << chunk_index << ": " << reason << std::endl;
    };
    if (tex_chunk.source_layer_count > MAX_TEXTURE_LAYERS)
      incomplete("found " + std::to_string(tex_chunk.source_layer_count) + " terrain layers; editor capacity is "
        + std::to_string(MAX_TEXTURE_LAYERS));

    for (std::size_t layer_index = 0; layer_index < tex_chunk.layers.size(); ++layer_index)
    {
      auto const& source_layer = tex_chunk.layers[layer_index];
      auto const texture_path = client_data->listfile()->getPath(source_layer.file_data_id);
      if (texture_path.empty())
      {
        incomplete("unresolved diffuse FileDataID " + std::to_string(source_layer.file_data_id));
        break;
      }

      BlizzardArchive::Listfile::FileKey const texture_key(texture_path,
                                                            source_layer.file_data_id);
      int const added_layer = chunk->addTexture(scoped_blp_texture_reference(texture_key, context));
      if (added_layer != static_cast<int>(layer_index))
      {
        incomplete("cannot bind terrain layer " + std::to_string(layer_index));
        break;
      }

      auto* info = chunk->texture_set->getMCLYEntries();
      info[layer_index].flags = source_layer.flags;
      info[layer_index].effectID = source_layer.effect_id;

      if (layer_index < MAX_TEXTURE_LAYERS)
      {
        if (source_layer.has_mtxp)
        {
          chunk->texture_set->setHeightMappingData(layer_index, source_layer.height_mapping);
          // MTXP belongs to the tile texture palette. Keep it available when
          // painting this texture into a chunk that has no layer for it yet.
          chunk->mt->retailTextureParameters[(*chunk->texture_set->getTextures())[layer_index]->file_key().filepath()]
            = source_layer.height_mapping;
        }

        if (source_layer.has_height_id_table || source_layer.disable_height_texture)
        {
          std::unique_ptr<scoped_blp_texture_reference> height_texture;
          if (!source_layer.disable_height_texture && source_layer.height_file_data_id)
          {
            auto const height_path = client_data->listfile()->getPath(source_layer.height_file_data_id);
            if (!height_path.empty())
            {
              BlizzardArchive::Listfile::FileKey const height_key(height_path,
                                                                  source_layer.height_file_data_id);
              if (client_data->exists(height_key))
                height_texture = std::make_unique<scoped_blp_texture_reference>(height_key, context);
              else
                LogError << "[ModernADT] Height texture is unavailable: " << height_path << std::endl;
            }
            else
            {
              LogError << "[ModernADT] Unable to resolve height texture FileDataID "
                       << source_layer.height_file_data_id
                       << " through the project listfile." << std::endl;
            }
          }
          chunk->texture_set->setHeightTextureOverride(layer_index, std::move(height_texture));
        }
      }
      ++bound;

      if (layer_index > 0 && (source_layer.flags & FLAG_USE_ALPHA))
      {
        std::vector<std::uint8_t> alpha;
        if (!decode_modern_alpha(tex_chunk, source_layer, layer_index, alpha))
        {
          incomplete("invalid MCAL for layer " + std::to_string(layer_index)
            + " at offset " + std::to_string(source_layer.alpha_offset));
          continue;
        }

        auto& alphamaps = *chunk->texture_set->getAlphamaps();
        if (!alphamaps[layer_index - 1])
          alphamaps[layer_index - 1] = std::make_unique<Alphamap>();
        alphamaps[layer_index - 1]->setAlpha(alpha.data());

        if (emit_diag)
        {
          auto const minmax = std::minmax_element(alpha.begin(), alpha.end());
          auto const nonzero = std::count_if(alpha.begin(), alpha.end(), [](std::uint8_t v) { return v != 0; });
          LogDebug << "[ModernADT][AlphaDiag] chunk=" << chunk_index
                   << " layer=" << layer_index
                   << " min=" << static_cast<int>(*minmax.first)
                   << " max=" << static_cast<int>(*minmax.second)
                   << " nonzero=" << nonzero << "/4096"
                   << (source_layer.flags & FLAG_ALPHA_COMPRESSED ? " compressed" : " raw")
                   << std::endl;
        }
      }
    }

    chunk->requeueChunkUpdate(ChunkUpdateFlags::ALPHAMAP);
    return bound;
  }
}

void MapTile::finishLoadingShadowlandsTerrainOnly(Noggit::Formats::ADT::ShadowlandsADTBackingStore const& backing)
{
  if (finished)
    return;

  using Part = Noggit::Formats::ADT::ShadowlandsADTPart;
  auto const& bytes = backing.part(Part::Root).bytes;
  BlizzardArchive::ClientFile root_file(_file_key, Noggit::Application::NoggitApplication::instance()->clientData(),
                                         BlizzardArchive::ClientFile::NEW_FILE);
  root_file.setBuffer({bytes.begin(), bytes.end()});
  root_file.seek(0);

  auto const* data = root_file.getBuffer();
  auto const file_size = root_file.getSize();

  std::vector<std::size_t> mcnk_offsets;
  mcnk_offsets.reserve(256);

  std::size_t pos = 0;
  while (pos + 8 <= file_size)
  {
    std::uint32_t magic = 0;
    std::uint32_t declared_size = 0;
    std::memcpy(&magic, data + pos, sizeof(magic));
    std::memcpy(&declared_size, data + pos + 4, sizeof(declared_size));

    auto const payload_pos = pos + 8;
    auto const remaining = file_size - payload_pos;
    if (declared_size > remaining)
      throw std::runtime_error("Shadowlands terrain loader encountered a truncated top-level ADT chunk.");

    if (magic == 0x4D434E4Bu)
      mcnk_offsets.push_back(pos);

    pos = payload_pos + declared_size;
  }

  if (pos != file_size)
    throw std::runtime_error("Shadowlands terrain loader did not end on the root ADT file boundary.");

  if (mcnk_offsets.size() != 256)
  {
    LogError << "[ModernADT] Terrain-only loader expected 256 ROOT MCNK chunks but found "
             << mcnk_offsets.size() << " in '" << _file_key.stringRepr() << "'." << std::endl;
    throw std::runtime_error("Shadowlands terrain loader requires exactly 256 ROOT MCNK chunks.");
  }

  bool const retail = Noggit::Application::NoggitApplication::instance()->clientData()->version() == BlizzardArchive::ClientVersion::RETAIL;
  auto const tex0_data = inspect_modern_tex0(backing.part(Part::Tex0).bytes, index.x, index.z, retail);

  LogDebug << "[ModernADT] Building fully textured MapTile " << index.x << ',' << index.z
           << " from 256 ROOT MCNK chunks. TEX0 MCLY layers and MCAL blending enabled."
           << std::endl;

  _incomplete_texture_reason.clear();
  std::size_t textured_chunks = 0;
  std::size_t texture_layers_bound = 0;
  for (std::size_t next_chunk = 0; next_chunk < mcnk_offsets.size(); ++next_chunk)
  {
    auto const raw_height = inspect_modern_height_data(data, file_size, mcnk_offsets[next_chunk]);
    root_file.seek(mcnk_offsets[next_chunk]);

    unsigned const x = static_cast<unsigned>(next_chunk / 16);
    unsigned const z = static_cast<unsigned>(next_chunk % 16);

    mChunks[x][z] = std::make_unique<MapChunk>(
      this, &root_file, mBigAlpha, _mode, _context, false, 0, false, true, retail);

    auto* chunk = mChunks[x][z].get();
    rebuild_modern_chunk_geometry(chunk, this, raw_height);

    bool const emit_diag = (index.x == 34 && index.z == 49 && next_chunk < 4);
    if (emit_diag)
      log_modern_height_diagnostic(this, chunk, next_chunk, raw_height);

    if (next_chunk < tex0_data.chunks.size())
    {
      auto const& shadow = tex0_data.chunks[next_chunk].shadow;
      if (!shadow.empty()) chunk->loadShadowMask(shadow.data(), false);
      auto const bound = bind_modern_texture_layers(
        chunk, tex0_data.chunks[next_chunk], _context, emit_diag, next_chunk, _incomplete_texture_reason);
      texture_layers_bound += bound;
      if (bound)
        ++textured_chunks;
    }
  }

  LogDebug << "[ModernADT] Recalculating tile-local terrain normals for tile "
           << index.x << ',' << index.z
           << " without cross-tile streaming dependencies." << std::endl;

  for (unsigned x = 0; x < 16; ++x)
  {
    for (unsigned z = 0; z < 16; ++z)
      recalc_modern_tile_local_normals(this, mChunks[x][z].get());
  }

  for (unsigned x = 0; x < 16; ++x)
  {
    for (unsigned z = 0; z < 16; ++z)
      _renderer.initChunkData(mChunks[x][z].get());
  }

  mTextureFilenames.clear();
  _mtxf_entries.clear();
  // The chunk table is complete, but the BLP references queued above can
  // still be loading. Let texturesFinishedLoading publish residency.
  _textures_finished_loading = false;
  _objects_finished_loading = true;

  root_file.close();
  recalcExtents();

  _tile_is_being_reloaded = false;
  complete_loading();

  LogDebug << "[ModernADT] Shadowlands tile loaded: " << index.x << ',' << index.z
           << ". Direct MCVT terrain + TEX0 MCLY/MCAL textures on "
           << textured_chunks << "/256 chunks, " << texture_layers_bound
           << " layers bound; normals recalculated tile-locally for streaming safety."
           << std::endl;
}
