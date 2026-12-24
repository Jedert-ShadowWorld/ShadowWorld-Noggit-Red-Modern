// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <noggit/formats/adt/ShadowlandsADTCodec.hpp>
#include <noggit/formats/adt/TextureMetadata.hpp>
#include <noggit/formats/adt/TextureAlpha.hpp>
#include <noggit/formats/adt/RetailObjectTables.hpp>
#include <noggit/formats/adt/RetailObjectTransfer.hpp>
#include <noggit/formats/adt/UidRepairGeometry.hpp>
#include <noggit/formats/adt/RetailRootLayout.hpp>
#include <noggit/formats/adt/TerrainLodUpdater.hpp>
#include <noggit/formats/adt/RetailLiquidLod.hpp>
#include <noggit/formats/adt/RetailTerrainPatch.hpp>
#include <noggit/formats/adt/SplitAdtSaveTransaction.hpp>
#include <noggit/formats/adt/RetailResourceSave.hpp>
#include <noggit/formats/RetailWorldTables.hpp>

#include <cstdio>

#include <noggit/application/NoggitApplication.hpp>
#include <noggit/MapHeaders.h>
#include <noggit/Log.h>
#include <noggit/project/CurrentProject.hpp>

#include <ClientFile.hpp>
#include <ClientData.hpp>
#include <Listfile.hpp>

#include <QSaveFile>
#include <QFile>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <memory>
#include <optional>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace Noggit::Formats::ADT
{
  namespace
  {
    struct ChunkView
    {
      std::uint32_t magic = 0;
      std::size_t offset = 0;
      std::size_t payload = 0;
      std::uint32_t size = 0;
    };

    constexpr std::uint32_t fourcc(char a, char b, char c, char d) noexcept
    {
      return (static_cast<std::uint32_t>(a) << 24)
           | (static_cast<std::uint32_t>(b) << 16)
           | (static_cast<std::uint32_t>(c) << 8)
           | static_cast<std::uint32_t>(d);
    }

    constexpr std::size_t part_index(ShadowlandsADTPart part) noexcept
    {
      return static_cast<std::size_t>(part);
    }

    std::string split_path(std::string const& root_path, char const* suffix)
    {
      auto const extension = root_path.rfind(".adt");
      if (extension == std::string::npos)
        return root_path + suffix;

      return root_path.substr(0, extension) + suffix + ".adt";
    }

    ShadowlandsADTRawPart read_part(BlizzardArchive::Listfile::FileKey const& key, bool required)
    {
      try
      {
        BlizzardArchive::ClientFile file(
          key,
          Noggit::Application::NoggitApplication::instance()->clientData());

        ShadowlandsADTRawPart result;
        result.present = true;
        auto const size = file.getSize();
        auto const* buffer = reinterpret_cast<std::uint8_t const*>(file.getBuffer());
        result.bytes.assign(buffer, buffer + size);
        return result;
      }
      catch (...)
      {
        if (required)
          throw;
        return {};
      }
    }

    std::vector<ChunkView> parse_chunks(std::vector<std::uint8_t> const& bytes,
                                        std::size_t begin,
                                        std::size_t end,
                                        char const* label,
                                        bool legacy_mcnr_padding = false)
    {
      if (end > bytes.size() || begin > end)
        throw std::runtime_error(std::string(label) + " has an invalid chunk range.");

      std::vector<ChunkView> result;
      std::size_t pos = begin;
      while (pos + 8 <= end)
      {
        ChunkView chunk;
        chunk.offset = pos;
        chunk.payload = pos + 8;
        std::memcpy(&chunk.magic, bytes.data() + pos, 4);
        std::memcpy(&chunk.size, bytes.data() + pos + 4, 4);
        if (chunk.size > end - chunk.payload)
          throw std::runtime_error(std::string(label) + " contains a truncated chunk.");
        result.push_back(chunk);
        pos = chunk.payload + chunk.size;

        // Noggit's canonical WotLK serializer retains the 13 unknown bytes
        // following MCNR. They are padding, not another subchunk header.
        if (legacy_mcnr_padding && chunk.magic == fourcc('M','C','N','R'))
        {
          constexpr std::size_t mcnr_padding_size = 13;
          if (mcnr_padding_size > end - pos)
            throw std::runtime_error(std::string(label) + " has truncated MCNR padding.");
          pos += mcnr_padding_size;
        }
      }
      if (pos != end)
        throw std::runtime_error(std::string(label) + " does not end on a chunk boundary.");
      return result;
    }

    std::vector<ChunkView> parse_chunks(std::vector<std::uint8_t> const& bytes,
                                        char const* label)
    {
      return parse_chunks(bytes, 0, bytes.size(), label);
    }

    ChunkView const* find_chunk(std::vector<ChunkView> const& chunks, std::uint32_t magic)
    {
      auto const it = std::find_if(chunks.begin(), chunks.end(),
        [magic](ChunkView const& chunk) { return chunk.magic == magic; });
      return it == chunks.end() ? nullptr : &*it;
    }

    void append_range(std::vector<std::uint8_t>& output,
                      std::vector<std::uint8_t> const& input,
                      std::size_t begin,
                      std::size_t end)
    {
      output.insert(output.end(), input.begin() + begin, input.begin() + end);
    }

    std::vector<std::uint8_t> make_chunk(std::uint32_t magic,
                                         std::vector<std::uint8_t> const& payload)
    {
      if (payload.size() > std::numeric_limits<std::uint32_t>::max())
        throw std::runtime_error("ADT chunk is too large to serialize.");
      std::vector<std::uint8_t> result(8 + payload.size());
      auto const size = static_cast<std::uint32_t>(payload.size());
      std::memcpy(result.data(), &magic, 4);
      std::memcpy(result.data() + 4, &size, 4);
      if (!payload.empty())
        std::memcpy(result.data() + 8, payload.data(), payload.size());
      return result;
    }

    std::vector<std::uint8_t> chunk_bytes(std::vector<std::uint8_t> const& bytes,
                                          ChunkView const& chunk)
    {
      return {bytes.begin() + chunk.offset, bytes.begin() + chunk.payload + chunk.size};
    }

    struct TexturePaletteRemap
    {
      std::span<std::uint32_t const> old_ids;
      std::span<std::uint32_t const> new_ids;
      bool verifiedPredominantLayout = false;
    };

    struct PredominantSlotChanges
    {
      bool moved = false;
      bool supported = false;
      std::vector<int> target;
      std::array<std::uint16_t, 64> source_coverage{};
      unsigned collapsed_cells = 0;
      std::uint32_t chunk_x = 0;
      std::uint32_t chunk_y = 0;
      std::optional<Noggit::Formats::ADT::PredominantFactors> liveFactors;
      bool layersPreserved = false;
      bool preserveNormals = false;
    };

    using CellTerrainWeights = std::array<std::array<unsigned, 16>, 64>;

    CellTerrainWeights terrainCellWeights(std::vector<std::uint8_t> const& bytes,
      std::vector<ChunkView> const& chunks, std::size_t limit)
    {
      CellTerrainWeights weights{};
      auto const* layer_chunk = find_chunk(chunks, fourcc('M','C','L','Y'));
      if (!layer_chunk || !layer_chunk->size) return weights;
      if (layer_chunk->size % sizeof(ENTRY_MCLY))
        throw std::runtime_error("Misaligned terrain layer table.");
      auto const* alpha = find_chunk(chunks, fourcc('M','C','A','L'));
      std::vector<ENTRY_MCLY> layers(layer_chunk->size / sizeof(ENTRY_MCLY));
      std::memcpy(layers.data(), bytes.data() + layer_chunk->payload, layer_chunk->size);
      auto const count = std::min(limit, layers.size());
      std::vector<TextureAlpha> masks(count);
      for (std::size_t layer = 1; layer < count; ++layer)
      {
        auto const& record = layers[layer];
        if (!(record.flags & FLAG_USE_ALPHA)) continue;
        if (!alpha) throw std::runtime_error("Missing terrain alpha maps.");
        auto const next = std::find_if(layers.begin() + layer + 1, layers.end(),
          [](ENTRY_MCLY const& other) { return other.flags & FLAG_USE_ALPHA; });
        auto const end = next == layers.end() ? alpha->size : next->ofsAlpha;
        if (end > alpha->size || record.ofsAlpha >= end ||
            !decodeTextureAlpha(std::span(bytes).subspan(alpha->payload + record.ofsAlpha, end - record.ofsAlpha),
                                (record.flags & FLAG_ALPHA_COMPRESSED) != 0, masks[layer]))
          throw std::runtime_error("Invalid terrain alpha map.");
      }
      for (unsigned y = 0; y < 64; ++y)
        for (unsigned x = 0; x < 64; ++x)
        {
          unsigned const texel = y * 64 + x;
          auto& cell = weights[(y / 8) * 8 + x / 8];
          unsigned overlays = 0;
          for (std::size_t layer = 1; layer < count; ++layer)
          {
            cell[layer] += masks[layer][texel];
            overlays += masks[layer][texel];
          }
          cell[0] += 255 - std::min(255u, overlays);
        }
      return weights;
    }

    // FileDataIDs are stable across MDID palette reorderings. When a diffuse
    // material occurs twice, its ground effect and flags distinguish the slots.
    PredominantSlotChanges textureSlotChanges(std::vector<std::uint8_t> const& source, ChunkView const* before,
                                               std::vector<std::uint8_t> const& edited, ChunkView const* after,
                                               TexturePaletteRemap const& palette)
    {
      if (!before || !before->size) return {};
      auto materials = [](auto const& bytes, ChunkView const* chunk, auto const& ids) {
        using Material = std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>;
        std::vector<Material> result;
        if (!chunk) return result;
        if (chunk->size % sizeof(ENTRY_MCLY)) throw std::runtime_error("Misaligned terrain layer table.");
        for (std::size_t i = 0; i < chunk->size; i += sizeof(ENTRY_MCLY))
        {
          ENTRY_MCLY layer;
          std::memcpy(&layer, bytes.data() + chunk->payload + i, sizeof(layer));
          if (layer.textureID >= ids.size()) throw std::runtime_error("MCLY texture index is outside MDID.");
          result.emplace_back(ids[layer.textureID],layer.effectID,layer.flags & ~(FLAG_USE_ALPHA | FLAG_ALPHA_COMPRESSED));
        }
        return result;
      };
      auto const old = materials(source, before, palette.old_ids);
      auto const live = materials(edited, after, palette.new_ids);
      PredominantSlotChanges result{old.size() > live.size(), palette.verifiedPredominantLayout && old.size() <= 16 && live.size() <= 16, {}};
      for (std::size_t i = 0; i < old.size(); ++i)
      {
        auto const sameSlot = i < live.size();
        int target = static_cast<int>(i);
        if (!sameSlot || old[i] != live[i])
        {
          auto match = std::ranges::find(live, old[i]);
          if (match != live.end())
            target = std::ranges::count(live, old[i]) == 1 ? static_cast<int>(match - live.begin()) : -1;
          else
          {
            auto diffuse = [](auto const& material) { return std::get<0>(material); };
            auto byId = std::ranges::find(live, diffuse(old[i]), diffuse);
            if (byId != live.end())
              target = std::ranges::count(live, diffuse(old[i]), diffuse) == 1
                ? static_cast<int>(byId - live.begin()) : -1;
            else if (!sameSlot || old.size() != live.size() || std::ranges::find(old, diffuse(live[i]), diffuse) != old.end())
              target = -1;
            // A new material replacing the old one in place retains that slot.
          }
        }
        result.moved |= target != static_cast<int>(i);
        result.target.push_back(target);
      }
      return result;
    }

    std::optional<std::vector<std::uint8_t>> preservedTextureLayers(
      std::vector<std::uint8_t> const& source, std::vector<ChunkView> const& source_chunks,
      std::vector<std::uint8_t> const& edited, std::vector<ChunkView> const& edited_chunks,
      TexturePaletteRemap const& palette)
    {
      constexpr auto mcly = fourcc('M','C','L','Y');
      constexpr auto mcal = fourcc('M','C','A','L');
      auto const* old_layers = find_chunk(source_chunks, mcly);
      auto const* new_layers = find_chunk(edited_chunks, mcly);
      if (!old_layers || !new_layers || old_layers->size != new_layers->size
          || old_layers->size % sizeof(ENTRY_MCLY))
        return std::nullopt;
      auto const* old_alpha = find_chunk(source_chunks, mcal);
      auto const* new_alpha = find_chunk(edited_chunks, mcal);
      auto const count = old_layers->size / sizeof(ENTRY_MCLY);
      std::vector<ENTRY_MCLY> result(count), target(count);
      if (count)
      {
        std::memcpy(result.data(), source.data() + old_layers->payload, old_layers->size);
        std::memcpy(target.data(), edited.data() + new_layers->payload, new_layers->size);
      }
      auto const decode = [](std::vector<std::uint8_t> const& bytes, ChunkView const* alpha,
                             std::vector<ENTRY_MCLY> const& layers, std::size_t i, TextureAlpha& output) {
        auto const& entry = layers[i];
        if (!alpha || entry.ofsAlpha >= alpha->size)
          return false;
        std::size_t end = alpha->size;
        for (std::size_t next = i + 1; next < layers.size(); ++next)
          if (layers[next].flags & FLAG_USE_ALPHA)
          {
            if (layers[next].ofsAlpha > end || layers[next].ofsAlpha <= entry.ofsAlpha)
              return false;
            end = layers[next].ofsAlpha;
            break;
          }
        bool const compressed = (entry.flags & FLAG_ALPHA_COMPRESSED) != 0;
        auto const size = end - entry.ofsAlpha;
        if (!compressed && size != output.size())
          return false; // Older 4-bit alpha remains normalized by the native writer.
        return decodeTextureAlpha(std::span(bytes).subspan(alpha->payload + entry.ofsAlpha, size),
                                  compressed, output);
      };
      for (std::size_t i = 0; i < count; ++i)
      {
        auto& old = result[i];
        auto const& live = target[i];
        auto const alpha_flags = FLAG_ALPHA_COMPRESSED | (i == 0 ? FLAG_USE_ALPHA : 0);
        if (old.textureID >= palette.old_ids.size() || live.textureID >= palette.new_ids.size()
            || palette.old_ids[old.textureID] != palette.new_ids[live.textureID]
            || old.effectID != live.effectID
            || (old.flags & ~alpha_flags) != (live.flags & ~alpha_flags))
          return std::nullopt;
        if (i != 0 && (old.flags & FLAG_USE_ALPHA))
        {
          TextureAlpha old_pixels, new_pixels;
          if (!decode(source, old_alpha, result, i, old_pixels) || !decode(edited, new_alpha, target, i, new_pixels)
              || old_pixels != new_pixels)
            return std::nullopt;
        }
        old.textureID = live.textureID;
      }
      std::vector<std::uint8_t> layers(old_layers->size);
      if (!layers.empty())
        std::memcpy(layers.data(), result.data(), layers.size());
      return make_chunk(mcly, layers);
    }

    std::vector<std::uint8_t> rewrite_mcnk(
      std::vector<std::uint8_t> const& modern,
      ChunkView const& modern_chunk,
      std::vector<std::uint8_t> const& legacy,
      ChunkView const& legacy_chunk,
      bool root_part, ShadowEdit const* shadowEdit, bool& hadTexShadow,
      TexturePaletteRemap const* texture_remap, PredominantSlotChanges* slot_changes = nullptr)
    {
      std::size_t const modern_header_size = root_part ? sizeof(MapChunkHeader) : 0;
      std::size_t const legacy_header_size = sizeof(MapChunkHeader);
      if (modern_chunk.size < modern_header_size || legacy_chunk.size < legacy_header_size)
        throw std::runtime_error("ADT MCNK header is truncated while saving.");

      auto const modern_sub_begin = modern_chunk.payload + modern_header_size;
      auto const legacy_sub_begin = legacy_chunk.payload + legacy_header_size;
      auto const modern_subs = parse_chunks(
        modern, modern_sub_begin, modern_chunk.payload + modern_chunk.size, "modern MCNK");
      auto const legacy_subs = parse_chunks(
        legacy, legacy_sub_begin, legacy_chunk.payload + legacy_chunk.size, "legacy MCNK", true);
      auto const preserved_layers = texture_remap
        ? preservedTextureLayers(modern, modern_subs, legacy, legacy_subs, *texture_remap) : std::nullopt;
      if (texture_remap && slot_changes)
        slot_changes->layersPreserved = preserved_layers.has_value();

      if (texture_remap && !preserved_layers && slot_changes)
      {
        constexpr auto mcly = fourcc('M','C','L','Y');
        *slot_changes = textureSlotChanges(modern, find_chunk(modern_subs, mcly),
                                                 legacy, find_chunk(legacy_subs, mcly), *texture_remap);
        if (slot_changes->supported && slot_changes->moved && slot_changes->target.size() > 8)
        {
          auto const source_weights = terrainCellWeights(modern, modern_subs, 16);
          for (unsigned cell = 0; cell < source_weights.size(); ++cell)
            for (unsigned layer = 0; layer < source_weights[cell].size(); ++layer)
              if (source_weights[cell][layer])
                slot_changes->source_coverage[cell] |= static_cast<std::uint16_t>(1u << layer);
        }
      }

      std::set<std::uint32_t> replaceable = root_part
        ? std::set<std::uint32_t>{fourcc('M','C','V','T'), fourcc('M','C','N','R'),
                                  fourcc('M','C','C','V'), fourcc('M','C','S','H'),
                                  fourcc('M','C','S','E')}
        : std::set<std::uint32_t>{fourcc('M','C','L','Y'), fourcc('M','C','A','L')};

      constexpr auto mcsh = fourcc('M','C','S','H');
      auto const* savedMask = find_chunk(modern_subs, mcsh);
      auto const* editedMask = find_chunk(legacy_subs, mcsh);
      if (!root_part) hadTexShadow = savedMask != nullptr;
      if (shadowEdit)
      {
        constexpr auto mcnr = fourcc('M','C','N','R');
        if (root_part && slot_changes && slot_changes->preserveNormals && find_chunk(modern_subs, mcnr))
          replaceable.erase(mcnr);
        constexpr auto mcse = fourcc('M','C','S','E');
        auto const* editedSounds = find_chunk(legacy_subs, mcse);
        if (root_part && !find_chunk(modern_subs, mcse) && editedSounds && !editedSounds->size)
          replaceable.erase(mcse);
        replaceable.erase(mcsh);
        if ((savedMask && (savedMask->size != 512 || std::ranges::count(modern_subs, mcsh, &ChunkView::magic) != 1))
            || (editedMask && (editedMask->size != 512 || std::ranges::count(legacy_subs, mcsh, &ChunkView::magic) != 1)))
          throw std::runtime_error("Retail MCNK contains an invalid or duplicate MCSH mask.");
      }

      constexpr auto mptx = fourcc('M','P','T','X');
      std::optional<std::array<std::uint8_t, 16>> remappedFactors;
      std::vector<std::uint8_t> payload;
      if (root_part)
      {
        append_range(payload, modern, modern_chunk.payload, modern_chunk.payload + modern_header_size);
        MapChunkHeader modern_header{};
        MapChunkHeader legacy_header{};
        std::memcpy(&modern_header, payload.data(), sizeof(modern_header));
        std::memcpy(&legacy_header, legacy.data() + legacy_chunk.payload, sizeof(legacy_header));
        auto const hadShadowFlag = modern_header.flags.flags.has_mcsh;
        modern_header.flags = legacy_header.flags;
        if (shadowEdit)
        {
          // Retail files use both flag conventions for existing TEX0 masks.
          // Editing pixels keeps the native flag. New masks announce their presence.
          bool const creatingMask = *shadowEdit != ShadowEdit::Preserve && !savedMask && !hadTexShadow && editedMask;
          modern_header.flags.flags.has_mcsh = hadShadowFlag || creatingMask;
        }
        modern_header.ix = legacy_header.ix;
        modern_header.iy = legacy_header.iy;
        modern_header.areaid = legacy_header.areaid;
        if (modern_header.flags.flags.high_res_holes)
        {
          auto high_res = static_cast<std::uint64_t>(modern_header.ofsHeight)
                        | (static_cast<std::uint64_t>(modern_header.ofsNormal) << 32);
          auto const edited_low_res = legacy_header.holes & 0xFFFF;
          for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
            {
              auto const first = 2 * y * 8 + 2 * x;
              auto const block = (std::uint64_t{3} << first)
                               | (std::uint64_t{3} << (first + 8));
              auto const bit = 1u << (y * 4 + x);
              auto const was_hole = (high_res & block) != 0;
              auto const is_hole = (edited_low_res & bit) != 0;
              if (was_hole != is_hole)
                high_res = is_hole ? high_res | block : high_res & ~block;
            }
          modern_header.ofsHeight = static_cast<std::uint32_t>(high_res);
          modern_header.ofsNormal = static_cast<std::uint32_t>(high_res >> 32);
        }
        else
          modern_header.holes = (modern_header.holes & 0xFFFF0000u)
                              | (legacy_header.holes & 0xFFFFu);
        modern_header.ypos = legacy_header.ypos;
        auto const* factors = find_chunk(modern_subs, mptx);
        bool const opaque = std::ranges::any_of(modern_subs, [&](ChunkView const& sub) {
          return sub.magic == mptx && (sub.size != 16 || std::any_of(modern.begin() + sub.payload,
            modern.begin() + sub.payload + sub.size, [](auto byte) { return byte != 0; }));
        });
        bool const needsPlane = slot_changes && slot_changes->supported
          && (factors || std::ranges::any_of(slot_changes->target, [](int slot) { return slot >= 4; }));
        if (slot_changes && slot_changes->liveFactors)
        {
          // The edit state already matches the serialized MCLY slot order,
          // including a paint-only change or an undo after an earlier save.
          using Noggit::Formats::ADT::PredominantMap;
          if (!slot_changes->supported || !PredominantMap::validPlane(*slot_changes->liveFactors)
              || (factors && (std::ranges::count(modern_subs, mptx, &ChunkView::magic) != 1
                  || !PredominantMap::validPlane(std::span(modern).subspan(factors->payload, factors->size)))))
            throw std::runtime_error("Cannot update unverified MPTX in ROOT chunk ("
              + std::to_string(modern_header.ix) + "," + std::to_string(modern_header.iy) + ").");
          remappedFactors = *slot_changes->liveFactors;
          std::copy(std::begin(legacy_header.doodadMapping), std::end(legacy_header.doodadMapping),
                    std::begin(modern_header.doodadMapping));
        }
        else if (slot_changes && slot_changes->moved && (opaque || needsPlane))
        {
          auto const describe = " in ROOT chunk (" + std::to_string(modern_header.ix) + ","
                              + std::to_string(modern_header.iy) + ").";
          if (!slot_changes->supported || (factors && (factors->size != 16 ||
              std::ranges::count(modern_subs,mptx,&ChunkView::magic) != 1)))
            throw std::runtime_error("Unverified MPTX layer remap" + describe);
          auto* base = reinterpret_cast<std::uint8_t*>(modern_header.doodadMapping);
          try
          {
            slot_changes->chunk_x = modern_header.ix;
            slot_changes->chunk_y = modern_header.iy;
            std::optional<CellTerrainWeights> edited_weights;
            remappedFactors = RetailTerrainPatch::remapPredominant70575(std::span<std::uint8_t,16>{base,16},
              factors ? std::span(modern).subspan(factors->payload,16) : std::span<std::uint8_t const>{},
              slot_changes->target, [&](unsigned cell, unsigned slot, unsigned factor) {
                // Imported authoring data can contain higher factors than native 70575 files.
                // Keep the high slot's material only if MCAL supports it and rules out the
                // competing additive interpretation. Output always uses the verified 0..7 range.
                auto const coverage = slot_changes->source_coverage[cell];
                unsigned const additive = (slot & 3u) + 2 * factor;
                if (factor > 1 && slot < slot_changes->target.size() &&
                    (coverage & (1u << slot)) && !(coverage & (1u << additive)))
                {
                  int const target = slot_changes->target[slot];
                  if (target >= 0 && target < 8) return target;
                }
                if (!edited_weights) edited_weights = terrainCellWeights(legacy, legacy_subs, 8);
                auto const& cell_weights = (*edited_weights)[cell];
                return static_cast<int>(std::max_element(cell_weights.begin(), cell_weights.begin() + 8) - cell_weights.begin());
              }, &slot_changes->collapsed_cells);
          }
          catch (std::runtime_error const& error)
          {
            throw std::runtime_error(std::string(error.what()) + describe);
          }
        }
        else if (!opaque)
          std::copy(std::begin(legacy_header.doodadMapping), std::end(legacy_header.doodadMapping),
                    std::begin(modern_header.doodadMapping));
        std::copy(std::begin(legacy_header.doodadStencil), std::end(legacy_header.doodadStencil),
                  std::begin(modern_header.doodadStencil));
        std::memcpy(payload.data(), &modern_header, sizeof(modern_header));
      }

      std::set<std::uint32_t> emitted;
      for (auto const& current : modern_subs)
      {
        if (remappedFactors && current.magic == mptx)
        {
          append_range(payload, modern, current.offset, current.payload);
          payload.insert(payload.end(), remappedFactors->begin(), remappedFactors->end());
          emitted.insert(mptx);
          continue;
        }
        if (preserved_layers && current.magic == fourcc('M','C','L','Y'))
        {
          append_range(payload, *preserved_layers, 0, preserved_layers->size());
          emitted.insert(current.magic);
          continue;
        }
        if (preserved_layers && current.magic == fourcc('M','C','A','L'))
        {
          append_range(payload, modern, current.offset, current.payload + current.size);
          emitted.insert(current.magic);
          continue;
        }
        if (shadowEdit && *shadowEdit != ShadowEdit::Preserve && current.magic == mcsh)
        {
          if (editedMask)
            append_range(payload, legacy, editedMask->offset, editedMask->payload + editedMask->size);
          else
          {
            // The legacy serializer omits an all-clear mask. Keep its native
            // owner and an explicit empty mask, including on clear/undo/save.
            append_range(payload, modern, current.offset, current.payload);
            payload.resize(payload.size() + 512, 0);
          }
          continue;
        }
        auto const* replacement = replaceable.count(current.magic)
          ? find_chunk(legacy_subs, current.magic) : nullptr;
        if (replacement)
        {
          append_range(payload, legacy, replacement->offset, replacement->payload + replacement->size);
          // The vertex painter only edits BGR. The legacy bridge emits zero
          // for the fourth byte even when the native vertex has other data.
          if (root_part && shadowEdit && current.magic == fourcc('M','C','C','V')
              && current.size == 145 * 4 && replacement->size == current.size)
          {
            auto const start = payload.size() - current.size;
            for (std::size_t i = 3; i < current.size; i += 4)
              payload[start + i] = modern[current.payload + i];
          }
          emitted.insert(current.magic);
        }
        else
        {
          append_range(payload, modern, current.offset, current.payload + current.size);
        }
      }

      if (shadowEdit && *shadowEdit == (root_part ? ShadowEdit::Root : ShadowEdit::Tex0) && !savedMask && editedMask)
        append_range(payload, legacy, editedMask->offset, editedMask->payload + editedMask->size);

      for (auto const magic : replaceable)
      {
        if (emitted.count(magic) || (preserved_layers && magic == fourcc('M','C','A','L')))
          continue;
        if (auto const* replacement = find_chunk(legacy_subs, magic))
          append_range(payload, legacy, replacement->offset, replacement->payload + replacement->size);
      }
      if (remappedFactors && !emitted.count(mptx)
          && std::ranges::any_of(*remappedFactors, [](auto value) { return value != 0; }))
      {
        auto chunk = make_chunk(mptx, {remappedFactors->begin(), remappedFactors->end()});
        append_range(payload, chunk, 0, chunk.size());
      }
      if (root_part && Noggit::Application::NoggitApplication::instance()->clientData()->version() == BlizzardArchive::ClientVersion::RETAIL)
        payload = finalizeRetailRootLayout(payload);
      return make_chunk(fourcc('M','C','N','K'), payload);
    }

    std::vector<std::uint8_t> rewrite_mcnks(
      std::vector<std::uint8_t> const& modern,
      std::vector<std::uint8_t> const& legacy,
      bool root_part, RetailShadowEdits const* shadowEdits, std::array<bool, 256>& texShadowMaps,
      TexturePaletteRemap const* texture_remap = nullptr, std::array<PredominantSlotChanges, 256>* slot_changes = nullptr)
    {
      auto const modern_chunks = parse_chunks(modern, root_part ? "modern ROOT" : "modern TEX0");
      auto const legacy_chunks = parse_chunks(legacy, "legacy ADT");
      std::vector<ChunkView const*> legacy_mcnks;
      for (auto const& chunk : legacy_chunks)
        if (chunk.magic == fourcc('M','C','N','K'))
          legacy_mcnks.push_back(&chunk);
      if (legacy_mcnks.size() != 256)
        throw std::runtime_error("Legacy serializer did not produce exactly 256 MCNK chunks.");

      std::vector<std::uint8_t> output;
      std::size_t mcnk_index = 0;
      for (auto const& chunk : modern_chunks)
      {
        if (chunk.magic != fourcc('M','C','N','K'))
        {
          append_range(output, modern, chunk.offset, chunk.payload + chunk.size);
          continue;
        }
        if (mcnk_index >= legacy_mcnks.size())
          throw std::runtime_error("Modern split ADT contains too many MCNK chunks.");
        auto rewritten = rewrite_mcnk(
          modern, chunk, legacy, *legacy_mcnks[mcnk_index], root_part, shadowEdits ? &(*shadowEdits)[mcnk_index] : nullptr,
          texShadowMaps[mcnk_index], texture_remap, slot_changes ? &(*slot_changes)[mcnk_index] : nullptr);
        ++mcnk_index;
        output.insert(output.end(), rewritten.begin(), rewritten.end());
      }
      if (mcnk_index != 256)
        throw std::runtime_error("Modern split ADT does not contain exactly 256 MCNK chunks.");
      return output;
    }

    std::vector<std::uint8_t> rewrite_obj0_refs(
      std::vector<std::uint8_t> const& obj0,
      std::vector<std::uint8_t> const& legacy,
      std::size_t m2_count,
      std::size_t wmo_count)
    {
      auto const modern_chunks = parse_chunks(obj0, "modern OBJ0");
      auto const legacy_chunks = parse_chunks(legacy, "legacy ADT");
      std::vector<ChunkView const*> legacy_mcnks;
      for (auto const& chunk : legacy_chunks)
        if (chunk.magic == fourcc('M','C','N','K'))
          legacy_mcnks.push_back(&chunk);
      if (legacy_mcnks.size() != 256)
        throw std::runtime_error("Legacy ADT does not contain exactly 256 MCNK chunks for OBJ0 references.");

      std::vector<std::uint8_t> output;
      std::size_t mcnk_index = 0;
      for (auto const& chunk : modern_chunks)
      {
        if (chunk.magic != fourcc('M','C','N','K'))
        {
          append_range(output, obj0, chunk.offset, chunk.payload + chunk.size);
          continue;
        }
        if (mcnk_index >= legacy_mcnks.size())
          throw std::runtime_error("Modern OBJ0 contains too many MCNK chunks.");

        auto const& source = *legacy_mcnks[mcnk_index++];
        if (source.size < sizeof(MapChunkHeader))
          throw std::runtime_error("Legacy MCNK header is truncated while rebuilding OBJ0 references.");
        MapChunkHeader header{};
        std::memcpy(&header, legacy.data() + source.payload, sizeof(header));
        auto const legacy_subs = parse_chunks(
          legacy, source.payload + sizeof(header), source.payload + source.size,
          "legacy MCNK", true);
        auto const* refs = find_chunk(legacy_subs, fourcc('M','C','R','F'));
        auto const doodad_bytes = static_cast<std::size_t>(header.nDoodadRefs) * 4;
        auto const wmo_bytes = static_cast<std::size_t>(header.nMapObjRefs) * 4;
        if (!refs || refs->size != doodad_bytes + wmo_bytes)
          throw std::runtime_error("Legacy MCNK MCRF size does not match object reference counts.");

        for (std::size_t i = 0; i < header.nDoodadRefs + header.nMapObjRefs; ++i)
        {
          std::uint32_t index = 0;
          std::memcpy(&index, legacy.data() + refs->payload + i * 4, 4);
          if (index >= (i < header.nDoodadRefs ? m2_count : wmo_count))
            throw std::runtime_error("Legacy MCNK references an invalid OBJ0 placement index.");
        }

        auto const doodad_refs = std::vector<std::uint8_t>(
          legacy.begin() + refs->payload, legacy.begin() + refs->payload + doodad_bytes);
        auto const wmo_refs = std::vector<std::uint8_t>(
          legacy.begin() + refs->payload + doodad_bytes,
          legacy.begin() + refs->payload + doodad_bytes + wmo_bytes);
        auto const modern_subs = parse_chunks(
          obj0, chunk.payload, chunk.payload + chunk.size, "modern OBJ0 MCNK");
        std::vector<std::uint8_t> payload;
        bool emitted_doodads = false;
        bool emitted_wmos = false;
        for (auto const& current : modern_subs)
        {
          if (current.magic == fourcc('M','C','R','D'))
          {
            if (emitted_doodads)
              throw std::runtime_error("Modern OBJ0 MCNK has duplicate MCRD chunks.");
            auto rewritten = make_chunk(current.magic, doodad_refs);
            payload.insert(payload.end(), rewritten.begin(), rewritten.end());
            emitted_doodads = true;
          }
          else if (current.magic == fourcc('M','C','R','W'))
          {
            if (emitted_wmos)
              throw std::runtime_error("Modern OBJ0 MCNK has duplicate MCRW chunks.");
            auto rewritten = make_chunk(current.magic, wmo_refs);
            payload.insert(payload.end(), rewritten.begin(), rewritten.end());
            emitted_wmos = true;
          }
          else
            append_range(payload, obj0, current.offset, current.payload + current.size);
        }
        if (!emitted_doodads && !doodad_refs.empty())
        {
          auto rewritten = make_chunk(fourcc('M','C','R','D'), doodad_refs);
          payload.insert(payload.end(), rewritten.begin(), rewritten.end());
        }
        if (!emitted_wmos && !wmo_refs.empty())
        {
          auto rewritten = make_chunk(fourcc('M','C','R','W'), wmo_refs);
          payload.insert(payload.end(), rewritten.begin(), rewritten.end());
        }
        auto rewritten = make_chunk(fourcc('M','C','N','K'), payload);
        output.insert(output.end(), rewritten.begin(), rewritten.end());
      }
      if (mcnk_index != 256)
        throw std::runtime_error("Modern OBJ0 does not contain exactly 256 MCNK chunks.");
      return output;
    }

    std::vector<std::string> legacy_string_table(std::vector<std::uint8_t> const& legacy,
                                                  std::uint32_t magic)
    {
      auto const chunks = parse_chunks(legacy, "legacy ADT");
      auto const* chunk = find_chunk(chunks, magic);
      if (!chunk)
        return {};
      std::vector<std::string> result;
      std::size_t pos = chunk->payload;
      auto const end = chunk->payload + chunk->size;
      while (pos < end)
      {
        auto const* value = reinterpret_cast<char const*>(legacy.data() + pos);
        auto const remaining = end - pos;
        auto const length = strnlen(value, remaining);
        if (length == remaining)
          throw std::runtime_error("Legacy ADT contains an unterminated string table entry.");
        result.emplace_back(value, length);
        pos += length + 1;
      }
      return result;
    }

    std::vector<std::uint32_t> resolve_file_ids(std::vector<std::string> const& paths,
                                                 RetailResourceSave::MaterialIds& newIds)
    {
      auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
      auto* listfile = client->listfile();
      QStringList unknown;
      for (auto const& path : paths)
        if (!listfile->getFileDataID(path)) unknown.append(QString::fromStdString(path));
      if (!unknown.isEmpty() && client->version() == BlizzardArchive::ClientVersion::RETAIL)
        newIds = RetailResourceSave::materialFileIds(
          QString::fromStdString(Noggit::Project::CurrentProject::get()->ProjectPath), unknown);
      std::vector<std::uint32_t> result;
      result.reserve(paths.size());
      for (auto const& path : paths)
      {
        auto id = listfile->getFileDataID(path);
        auto const fresh = newIds.find(QString::fromStdString(path).replace('\\', '/').toLower());
        if (!id && fresh != newIds.end()) id = fresh->second;
        if (!id)
          throw std::runtime_error("No FileDataID found for modern ADT asset: " + path);
        result.push_back(id);
      }
      return result;
    }

    std::vector<std::uint8_t> uint32_payload(std::vector<std::uint32_t> const& values)
    {
      std::vector<std::uint8_t> result(values.size() * sizeof(std::uint32_t));
      if (!result.empty())
        std::memcpy(result.data(), values.data(), result.size());
      return result;
    }

    std::vector<std::uint8_t> replace_top_level_chunk(
      std::vector<std::uint8_t> const& input,
      std::uint32_t magic,
      std::vector<std::uint8_t> const& replacement)
    {
      auto const chunks = parse_chunks(input, "split ADT");
      std::vector<std::uint8_t> output;
      bool replaced = false;
      for (auto const& chunk : chunks)
      {
        if (chunk.magic == magic)
        {
          if (!replaced)
            output.insert(output.end(), replacement.begin(), replacement.end());
          replaced = true;
        }
        else
          append_range(output, input, chunk.offset, chunk.payload + chunk.size);
      }
      if (!replaced)
        output.insert(output.end(), replacement.begin(), replacement.end());
      return output;
    }

    struct LodExtent
    {
      float min[3];
      float max[3];
      float radius;
    };
    static_assert(sizeof(LodExtent) == 28);

    struct LodMapObject
    {
      std::uint32_t nameID;
      std::uint32_t uniqueID;
      float pos[3];
      float rot[3];
      std::uint16_t flags;
      std::uint16_t doodadSet;
      std::uint16_t nameSet;
      std::uint16_t scale;
    };
    static_assert(sizeof(LodMapObject) == 40);

    template<typename Entry>
    std::vector<Entry> placement_records(std::vector<std::uint8_t> const& bytes,
                                         ChunkView const& chunk,
                                         char const* label)
    {
      if (chunk.size % sizeof(Entry))
        throw std::runtime_error(std::string(label) + " has an invalid record size.");
      std::vector<Entry> records(chunk.size / sizeof(Entry));
      if (chunk.size)
        std::memcpy(records.data(), bytes.data() + chunk.payload, chunk.size);
      return records;
    }

    template<typename Entry>
    std::vector<std::uint8_t> record_bytes(std::vector<Entry> const& records)
    {
      std::vector<std::uint8_t> bytes(records.size() * sizeof(Entry));
      if (!bytes.empty())
        std::memcpy(bytes.data(), records.data(), bytes.size());
      return bytes;
    }

    std::uint64_t placement_key(std::uint32_t name_id, std::uint32_t unique_id)
    {
      return (static_cast<std::uint64_t>(unique_id) << 32) | name_id;
    }

    std::array<float, 3> server_position(float const (&position)[3])
    {
      constexpr float map_midpoint = 17066.666f;
      return {map_midpoint - position[2], map_midpoint - position[0], position[1]};
    }

    LodExtent moved_extent(LodExtent const& old_extent,
                           float const (&old_position)[3],
                           float const (&new_position)[3],
                           float scale_ratio,
                           bool rotation_changed)
    {
      auto const before = server_position(old_position);
      auto const after = server_position(new_position);
      LodExtent result = old_extent;
      float radius = 0.0f;
      for (int axis = 0; axis < 3; ++axis)
      {
        radius = std::max(radius, std::abs(old_extent.min[axis] - before[axis]));
        radius = std::max(radius, std::abs(old_extent.max[axis] - before[axis]));
      }
      for (int axis = 0; axis < 3; ++axis)
      {
        if (rotation_changed)
        {
          result.min[axis] = after[axis] - radius * scale_ratio;
          result.max[axis] = after[axis] + radius * scale_ratio;
        }
        else
        {
          result.min[axis] = after[axis] + (old_extent.min[axis] - before[axis]) * scale_ratio;
          result.max[axis] = after[axis] + (old_extent.max[axis] - before[axis]) * scale_ratio;
        }
      }
      result.radius = old_extent.radius * scale_ratio;
      return result;
    }

    LodExtent new_doodad_extent(ENTRY_MDDF const& placement)
    {
      auto const center = server_position(placement.pos);
      auto const radius = 32.0f * static_cast<float>(placement.scale) / 1024.0f;
      LodExtent result{};
      for (int axis = 0; axis < 3; ++axis)
      {
        result.min[axis] = center[axis] - radius;
        result.max[axis] = center[axis] + radius;
      }
      result.radius = radius;
      return result;
    }

    LodExtent map_object_extent(ENTRY_MODF const& placement)
    {
      LodExtent result{};
      constexpr float map_midpoint = 17066.666f;
      auto const& low = placement.extents[0];
      auto const& high = placement.extents[1];
      result.min[0] = map_midpoint - high.z;
      result.max[0] = map_midpoint - low.z;
      result.min[1] = map_midpoint - high.x;
      result.max[1] = map_midpoint - low.x;
      result.min[2] = low.y;
      result.max[2] = high.y;
      result.radius = std::sqrt(
        std::pow(result.max[0] - result.min[0], 2.0f)
        + std::pow(result.max[1] - result.min[1], 2.0f)
        + std::pow(result.max[2] - result.min[2], 2.0f));
      return result;
    }

    using ModelExtent = std::function<std::array<float, 7>(RetailObjectTransfer::Bytes const&)>;
    using ModelExamples = std::map<std::uint32_t, RetailObjectTransfer::Instance const*>;

    bool same_model_profile(RetailObjectTransfer::Instance const& a, RetailObjectTransfer::Instance const& b)
    {
      return a.levels == b.levels && a.byte == b.byte && a.lod == b.lod && a.definition == b.definition
          && a.record[34] == b.record[34] && a.record[35] == b.record[35];
    }

    // Optional per-placement data and overlapping MLFD ranges may vary within
    // one asset. Only an unambiguous native example can stand in for a new UID.
    ModelExamples model_examples(std::map<std::size_t, RetailObjectTransfer::Instance> const& instances)
    {
      ModelExamples examples;
      for (auto const& [at, data] : instances)
      {
        if (data.wmo || !(RetailObjectTables::word(data.record, 32) >> 16 & 0x40)) continue;
        auto [it, added] = examples.emplace(RetailObjectTables::word(data.record, 0), &data);
        auto const* first = it->second;
        if (!added && first && !same_model_profile(*first, data))
          it->second = nullptr;
      }
      return examples;
    }

    RetailObjectTransfer::Row make_model_lod(ENTRY_MDDF placement, RetailObjectTransfer::Instance const& source,
                                             ModelExtent const& extent)
    {
      if (source.wmo || source.record.size() != sizeof(placement)
          || RetailObjectTables::word(source.record, 0) != placement.nameID)
        throw std::runtime_error("Retail M2 LOD source metadata belongs to a different asset");
      placement.flags = static_cast<std::uint16_t>(RetailObjectTables::word(source.record, 32) >> 16);
      RetailObjectTransfer::Row row{source, {}};
      row.data.record = record_bytes(std::vector<ENTRY_MDDF>{placement});
      row.extent = extent(row.data.record);
      return row;
    }

    std::array<float,7> stored_model_extent(RetailObjectTransfer::Bytes const& obj1,
                                            RetailObjectTables::Chunks const& chunks, std::size_t at)
    {
      auto const index = (at - chunks.at("DDLM").offset) / sizeof(ENTRY_MDDF);
      if (!chunks.contains("XDLM")) throw std::runtime_error("OBJ1 model placement has no MLDX bounds");
      std::array<float,7> extent;
      std::memcpy(extent.data(), obj1.data() + chunks.at("XDLM").offset + index * sizeof(LodExtent), sizeof(LodExtent));
      return extent;
    }

    void verify_model_extent(std::array<float,7> const& native, std::array<float,7> const& expected)
    {
      for (std::size_t i = 0; i < expected.size(); ++i)
        if (!std::isfinite(native[i]) || !std::isfinite(expected[i]) || std::abs(expected[i] - native[i]) > 0.02f)
          throw std::runtime_error("Native MLDX differs from this model's transformed bounds");
    }

    std::optional<RetailObjectTransfer::Instance> repair_model_profile(
      std::map<std::size_t,RetailObjectTransfer::Instance> const& metadata, std::uint32_t id)
    {
      for (auto const& [offset, row] : metadata)
        if (!row.wmo && RetailObjectTables::word(row.record,0) == id &&
            !(RetailObjectTables::word(row.record,32) >> 16 & 0x40))
          throw std::runtime_error("Selected OBJ1 model has ambiguous FileDataID encoding");
      auto const examples = model_examples(metadata);
      auto const it = examples.find(id);
      if (it == examples.end()) return {};
      if (!it->second || !it->second->levels)
        throw std::runtime_error("No unambiguous native OBJ1 LOD profile for the selected model");
      return *it->second;
    }

    bool compatible_donor_layout(RetailObjectTransfer::Bytes const& target, RetailObjectTables::Chunks const& chunks,
                                 RetailObjectTransfer::Bytes const& donor, RetailObjectTables::Chunks const& layout,
                                 bool new_table = false)
    {
      for (auto const* tag : {"REVM","DFLM","DDLM","XDLM"})
        if (!chunks.contains(tag) || !layout.contains(tag)) return false;
      if (chunks.at("REVM").size != 4 || layout.at("REVM").size != 4 ||
          RetailObjectTables::word(target,chunks.at("REVM").offset) != 18 ||
          RetailObjectTables::word(donor,layout.at("REVM").offset) != 18) return false;
      for (auto const* tag : {"BDLM","LDLM","ILDM","DLDM"})
        if (!new_table && chunks.contains(tag) != layout.contains(tag)) return false;
      return true;
    }

    void validate_model_examples(RetailObjectTransfer::Bytes const& bytes, RetailObjectTables::Chunks const& layout,
                                 std::map<std::size_t,RetailObjectTransfer::Instance> const& metadata,
                                 std::uint32_t model, ModelExtent const& extent)
    {
      std::set<std::uint32_t> uids;
      for (auto const& [at,row] : metadata)
        if (!row.wmo && RetailObjectTables::word(row.record,0) == model)
        {
          if (!uids.insert(RetailObjectTables::word(row.record,4)).second)
            throw std::runtime_error("Duplicate native M2 UID in OBJ1");
          verify_model_extent(stored_model_extent(bytes,layout,at),extent(row.record));
        }
    }

    unsigned restore_model_lod(RetailObjectTransfer::Bytes const& obj0, RetailObjectTransfer::Bytes& obj1,
                               std::uint32_t model_id, ModelExtent const& model_extent,
                               RetailObjectTransfer::Bytes const* donor = nullptr, bool* used_donor = nullptr,
                               std::set<std::uint32_t> const& sync_existing = {})
    {
      if (used_donor) *used_donor = false;
      auto const placements = RetailObjectTransfer::read(obj0, false);
      auto const metadata = RetailObjectTransfer::read(obj1, true);
      auto const chunks = RetailObjectTables::chunks(obj1);
      std::map<std::uint32_t, RetailObjectTransfer::Instance const*> selected;
      for (auto const& [offset, data] : placements)
      {
        auto const uid = RetailObjectTables::word(data.record, 4);
        if (data.wmo || RetailObjectTables::word(data.record, 0) != model_id)
        {
          if (sync_existing.contains(uid))
            throw std::runtime_error("Requested sync UID also identifies a different OBJ0 asset: " + std::to_string(uid));
          continue;
        }
        if (!(RetailObjectTables::word(data.record, 32) >> 16 & 0x40))
          throw std::runtime_error("Normalize the selected OBJ0 M2 FileDataID flags before restoring LOD");
        if (!selected.emplace(uid, &data).second)
          throw std::runtime_error("Duplicate primary M2 UID for LOD restoration");
      }
      for (auto uid : sync_existing)
        if (!uid || !selected.contains(uid))
          throw std::runtime_error("Requested sync UID is not a primary placement of this M2: " + std::to_string(uid));
      if (selected.empty()) return 0;
      auto profile = repair_model_profile(metadata, model_id);
      if (!profile && donor)
      {
        auto const other = RetailObjectTransfer::read(*donor, true);
        auto const layout = RetailObjectTables::chunks(*donor);
        profile = repair_model_profile(other, model_id);
        if (!profile) throw std::runtime_error("Donor has no native OBJ1 example for the selected model");
        if (!compatible_donor_layout(obj1, chunks, *donor, layout))
          throw std::runtime_error("Donor and destination require compatible v18 OBJ1 tables");
        if (chunks.at("DDLM").size && std::none_of(metadata.begin(), metadata.end(), [&](auto const& entry) {
              return !entry.second.wmo && entry.second.levels == profile->levels;
            }))
          throw std::runtime_error("Destination model ranges do not use the donor MLFD level membership");
        validate_model_examples(*donor, layout, other, model_id, model_extent);
        if (used_donor) *used_donor = true;
      }
      if (!profile) throw std::runtime_error("Tile has no local OBJ1 example; provide a donor_tile with this model");
      std::vector<RetailObjectTransfer::Row> rows;
      std::set<std::uint32_t> seen;
      auto outstanding = sync_existing;
      for (auto const& [at, data] : metadata)
      {
        auto const uid = RetailObjectTables::word(data.record, 4);
        if (data.wmo)
        {
          if (sync_existing.contains(uid)) throw std::runtime_error("Requested sync UID also identifies an OBJ1 WMO");
          continue;
        }
        if (!seen.insert(uid).second) throw std::runtime_error("Duplicate OBJ1 M2 UID");
        RetailObjectTransfer::Row row{data, stored_model_extent(obj1,chunks,at)};
        if (RetailObjectTables::word(data.record,0) == model_id)
          verify_model_extent(row.extent,model_extent(data.record));
        if (auto match = selected.find(uid); match != selected.end())
        {
          auto const& primary_record = match->second->record;
          if (RetailObjectTables::word(data.record,0) != model_id)
            throw std::runtime_error("M2 UID belongs to a different OBJ1 asset: " + std::to_string(uid));
          if (!std::equal(data.record.begin() + 8, data.record.begin() + 34, primary_record.begin() + 8))
          {
            if (!outstanding.erase(uid))
              throw std::runtime_error("Existing M2 LOD transform differs from OBJ0 for UID " + std::to_string(uid));
            // Retain the native OBJ1 flags, MLFD membership and per-instance metadata.
            std::copy(primary_record.begin() + 8, primary_record.begin() + 34, row.data.record.begin() + 8);
            row.extent = model_extent(row.data.record);
          }
          selected.erase(match);
        }
        rows.push_back(std::move(row));
      }
      if (!outstanding.empty())
        throw std::runtime_error("Requested sync UID has no divergent existing M2 LOD transform: " +
                                 std::to_string(*outstanding.begin()));
      if (selected.empty() && sync_existing.empty()) return 0;
      for (auto const& [uid, data] : selected)
      {
        ENTRY_MDDF placement{};
        std::memcpy(&placement, data->record.data(), sizeof(placement));
        rows.push_back(make_model_lod(placement, *profile, model_extent));
      }
      obj1 = RetailObjectTransfer::write(obj1, std::move(rows), true, false, true);
      return static_cast<unsigned>(selected.size());
    }

    bool same_placement_rotation(float const (&original)[3], float const (&edited)[3]);

    struct ModelLodSaveContext
    {
      std::function<std::vector<RetailObjectTransfer::Bytes>()> loadDonors;
      std::vector<std::string> warnings;
      bool newTable = false;
    };

    struct ModelLodLookup
    {
      std::optional<RetailObjectTransfer::Instance> profile;
      std::string reason;
    };

    ModelLodLookup find_model_lod(std::uint32_t id, RetailObjectTransfer::Bytes const& obj1,
      std::map<std::size_t,RetailObjectTransfer::Instance> const& metadata, ModelExtent const& extent,
      ModelLodSaveContext const* context, std::optional<std::vector<RetailObjectTransfer::Bytes>>& donors)
    {
      try
      {
        auto const target = RetailObjectTables::chunks(obj1);
        if (auto local = repair_model_profile(metadata,id))
        {
          validate_model_examples(obj1,target,metadata,id,extent);
          return {std::move(local), {}};
        }
        std::optional<RetailObjectTransfer::Instance> agreed;
        if (context && context->loadDonors)
        {
          if (!donors) donors = context->loadDonors();
          for (auto const& donor : *donors)
          {
            auto const layout = RetailObjectTables::chunks(donor);
            if (!compatible_donor_layout(obj1,target,donor,layout,context->newTable)) continue;
            auto const& placements = layout.at("DDLM");
            if (placements.size % sizeof(ENTRY_MDDF)) continue;
            bool contains = false;
            for (std::size_t offset = 0; offset < placements.size; offset += sizeof(ENTRY_MDDF))
              if (RetailObjectTables::word(donor,placements.offset + offset) == id) { contains = true; break; }
            if (!contains) continue;
            auto const rows = RetailObjectTransfer::read(donor,true);
            auto profile = repair_model_profile(rows,id);
            if (!profile) continue;
            if (target.at("DDLM").size && std::none_of(metadata.begin(),metadata.end(),[&](auto const& row) {
                  return !row.second.wmo && row.second.levels == profile->levels;
                })) continue;
            validate_model_examples(donor,layout,rows,id,extent);
            if (agreed && !same_model_profile(*agreed,*profile))
              return {{}, "conflicting native OBJ1 profiles on the same map"};
            agreed = std::move(profile);
          }
        }
        if (agreed) return {std::move(agreed),{}};
        return {{}, "no compatible native OBJ1 profile for this model"};
      }
      catch (std::runtime_error const& e)
      {
        return {{}, e.what()};
      }
    }

    std::vector<std::uint8_t> rewrite_obj1(
      std::vector<std::uint8_t> const& obj1,
      std::vector<std::uint8_t> const& mddf_bytes,
      std::vector<std::uint8_t> const& modf_bytes,
      std::map<std::uint32_t, std::array<float, 6>> const* repair_bounds = nullptr,
      std::set<std::uint64_t> const& primary_only_wmos = {},
      RetailObjectTransfer::WmoSources const* wmo_sources = nullptr,
      bool preserve_lod_models = false,
      std::set<std::uint64_t> const* original_models = nullptr,
      RetailObjectTransfer::ModelSources const* model_sources = nullptr,
      ModelExtent const& model_extent = {}, bool preserve_lod_wmos = false,
      std::set<std::uint64_t> const* original_wmos = nullptr,
      std::set<std::uint64_t> const& legacy_models = {}, ModelLodSaveContext* context = nullptr)
    {
      bool const retail = Noggit::Application::NoggitApplication::instance()->clientData()->version()
        == BlizzardArchive::ClientVersion::RETAIL;
      if (retail) RetailObjectTables::validate(obj1, true);
      auto const chunks = parse_chunks(obj1, "modern OBJ1");
      auto const* mldd_chunk = find_chunk(chunks, fourcc('M','L','D','D'));
      auto const* mldx_chunk = find_chunk(chunks, fourcc('M','L','D','X'));
      auto const* mldl_chunk = find_chunk(chunks, fourcc('M','L','D','L'));
      auto const* mdli_chunk = find_chunk(chunks, fourcc('M','D','L','I'));
      auto const* mlmd_chunk = find_chunk(chunks, fourcc('M','L','M','D'));
      auto const* mlmx_chunk = find_chunk(chunks, fourcc('M','L','M','X'));
      auto const* mlfd_chunk = find_chunk(chunks, fourcc('M','L','F','D'));
      if (!mldd_chunk || !mldx_chunk || !mlmd_chunk || !mlmx_chunk
          || (mlfd_chunk && mlfd_chunk->size != 12 * sizeof(std::uint32_t)))
        throw std::runtime_error("OBJ1 has an unsupported LOD placement layout.");

      ChunkView const new_mddf{0, 0, 0, static_cast<std::uint32_t>(mddf_bytes.size())};
      ChunkView const new_modf{0, 0, 0, static_cast<std::uint32_t>(modf_bytes.size())};
      auto const doodads = placement_records<ENTRY_MDDF>(mddf_bytes, new_mddf, "OBJ0 MDDF");
      auto const map_objects = placement_records<ENTRY_MODF>(modf_bytes, new_modf, "OBJ0 MODF");
      auto const old_doodads = placement_records<ENTRY_MDDF>(obj1, *mldd_chunk, "OBJ1 MLDD");
      auto const old_doodad_extents = placement_records<LodExtent>(obj1, *mldx_chunk, "OBJ1 MLDX");
      // Shipped Shadowlands OBJ1 files can omit the optional per-doodad LOD chunk.
      auto const old_doodad_lod = mldl_chunk
        ? placement_records<std::uint32_t>(obj1, *mldl_chunk, "OBJ1 MLDL")
        : std::vector<std::uint32_t>(old_doodads.size(), 0);
      auto const old_doodad_indices = mdli_chunk
        ? placement_records<std::uint32_t>(obj1, *mdli_chunk, "OBJ1 MDLI")
        : std::vector<std::uint32_t>{};
      auto const old_map_objects = placement_records<LodMapObject>(obj1, *mlmd_chunk, "OBJ1 MLMD");
      auto const old_map_extents = placement_records<LodExtent>(obj1, *mlmx_chunk, "OBJ1 MLMX");
      if (retail)
      {
        // Existing OBJ1 instances keep their LOD level memberships and dictionary entries.
        auto metadata = RetailObjectTransfer::read(obj1, true);
        std::map<std::pair<bool, std::uint64_t>, std::size_t> sources;
        for (auto const& [offset, data] : metadata)
          if (!sources.emplace(std::make_pair(data.wmo, placement_key(
              RetailObjectTables::word(data.record, 0), RetailObjectTables::word(data.record, 4))), offset).second)
            throw std::runtime_error("Ambiguous Retail LOD placement identity.");
        auto source = [&](bool wmo, auto const& entry)
        { return sources.find({wmo, placement_key(entry.nameID, entry.uniqueID)}); };
        bool existing = (original_models || wmo_sources || std::all_of(doodads.begin(), doodads.end(),
          [&](auto const& entry) { return source(false, entry) != sources.end(); }))
          && std::all_of(map_objects.begin(), map_objects.end(),
          [&](auto const& entry) { return source(true, entry) != sources.end()
            || primary_only_wmos.count(placement_key(entry.nameID, entry.uniqueID)) || wmo_sources; });
        if (existing)
        {
          std::vector<RetailObjectTransfer::Row> rows;
          std::optional<std::vector<RetailObjectTransfer::Bytes>> donors;
          std::map<std::uint32_t,ModelLodLookup> profiles;
          if (!preserve_lod_models && original_models)
          {
            auto known_near = *original_models;
            for (auto const& placement : doodads)
              known_near.insert(placement_key(placement.nameID, placement.uniqueID));
            for (auto const& [at, data] : metadata)
            {
              if (data.wmo || known_near.contains(placement_key(
                    RetailObjectTables::word(data.record, 0), RetailObjectTables::word(data.record, 4)))) continue;
              // The original OBJ1 can contain independent far-only placements.
              auto const index = (at - mldd_chunk->payload) / sizeof(ENTRY_MDDF);
              RetailObjectTransfer::Row row{data, {}};
              std::memcpy(row.extent.data(), &old_doodad_extents.at(index), sizeof(LodExtent));
              rows.push_back(std::move(row));
            }
          }
          for (auto const& placement : doodads)
          {
            if (preserve_lod_models) break;
            auto const found = source(false, placement);
            if (found == sources.end())
            {
              auto const key = placement_key(placement.nameID, placement.uniqueID);
              bool const repaired = (placement.flags & RetailTerrainPatch::doodadFileDataIdFlag)
                                 && legacy_models.contains(key);
              if (!model_extent || !original_models || (original_models->contains(key) && !repaired)) continue;
              auto const foreign = model_sources ? model_sources->find(placement.uniqueID)
                                                  : RetailObjectTransfer::ModelSources::const_iterator{};
              if (model_sources && foreign != model_sources->end()
                  && (!repaired || foreign->second.lod || !foreign->second.lodKnown))
              {
                if (!foreign->second.lodKnown)
                  throw std::runtime_error("Retail M2 source LOD is unknown; reload its source tile before transfer");
                if (foreign->second.lod)
                  rows.push_back(make_model_lod(placement, *foreign->second.lod, model_extent));
              }
              else
              {
                auto [it, fresh] = profiles.try_emplace(placement.nameID);
                if (fresh) it->second = find_model_lod(placement.nameID, obj1, metadata, model_extent, context, donors);
                if (it->second.profile)
                  rows.push_back(make_model_lod(placement, *it->second.profile, model_extent));
                else if (context)
                  context->warnings.push_back("M2 FileDataID " + std::to_string(placement.nameID) + ", UID " +
                    std::to_string(placement.uniqueID) + ": OBJ0 only (" + it->second.reason + ")");
              }
              continue;
            }
            auto at = found->second;
            auto data = metadata.at(at);
            auto index = (at - mldd_chunk->payload) / sizeof(ENTRY_MDDF);
            auto const& old = old_doodads[index];
            auto entry = placement;
            entry.flags = old.flags;
            if (same_placement_rotation(old.rot, placement.rot))
              std::copy(std::begin(old.rot), std::end(old.rot), std::begin(entry.rot));
            auto extent = old_doodad_extents[index];
            if (!std::equal(std::begin(old.pos), std::end(old.pos), std::begin(placement.pos))
                || !same_placement_rotation(old.rot, placement.rot)
                || old.scale != placement.scale)
            {
              if (model_extent)
              {
                rows.push_back(make_model_lod(placement, data, model_extent));
                continue;
              }
              extent = moved_extent(extent, old.pos, placement.pos,
                static_cast<float>(placement.scale) / std::max(1u, static_cast<unsigned>(old.scale)),
                !std::equal(std::begin(old.rot), std::end(old.rot), std::begin(placement.rot)));
            }
            data.record = record_bytes(std::vector<ENTRY_MDDF>{entry});
            RetailObjectTransfer::Row row{std::move(data), {}};
            std::memcpy(row.extent.data(), &extent, sizeof(extent));
            if (repair_bounds) row.extent = RetailObjectTransfer::extent(repair_bounds->at(entry.uniqueID));
            rows.push_back(std::move(row));
          }
          std::uint8_t new_wmo_levels = 1;
          if (mlfd_chunk)
          {
            auto const ranges = placement_records<std::uint32_t>(obj1, *mlfd_chunk, "OBJ1 MLFD");
            // The converted third-level-only layout uses its existing range
            // for new placements. Native mixed layouts use the base range.
            if (!ranges[9] && !ranges[10]
                && (ranges[11] || (!ranges[3] && !ranges[4] && ranges[5])))
              new_wmo_levels = 4;
          }
          for (auto const& placement : map_objects)
          {
            if (preserve_lod_wmos) break;
            auto it = source(true, placement);
            auto const foreign = wmo_sources ? wmo_sources->find(placement.uniqueID) : RetailObjectTransfer::WmoSources::const_iterator{};
            bool const has_foreign = wmo_sources && foreign != wmo_sources->end();
            if (it == sources.end() && has_foreign && !foreign->second.lodKnown)
              throw std::runtime_error("Retail WMO source LOD is unknown; reload its source tile before transfer");
            if (it == sources.end() && primary_only_wmos.count(placement_key(placement.nameID, placement.uniqueID)))
              continue;
            bool const synthesize = it == sources.end() && (!has_foreign || !foreign->second.lod);
            if (synthesize && !wmo_sources) continue;
            RetailObjectTransfer::Instance data;
            if (synthesize)
            {
              data.wmo = true;
              data.levels = new_wmo_levels;
              if (has_foreign) data.byte = foreign->second.primary.byte;
            }
            else
              data = it != sources.end() ? metadata.at(it->second) : *foreign->second.lod;
            if (!synthesize && (data.record.size() != sizeof(LodMapObject)
                || RetailObjectTables::word(data.record, 0) != placement.nameID))
              throw std::runtime_error("Retail WMO LOD source metadata belongs to a different asset");
            LodMapObject old{};
            if (synthesize)
              old.flags = placement.flags;
            else
              std::memcpy(&old, data.record.data(), sizeof(old));
            auto entry = old;
            std::memcpy(&entry, &placement, 32);
            entry.scale = placement.scale;
            if (wmo_sources)
            {
              entry.flags = (entry.flags & ~std::uint16_t(0x80)) | (placement.flags & 0x80);
              entry.nameSet = placement.nameSet;
              if (entry.flags & 0x80)
              {
                if (!has_foreign) throw std::runtime_error("Retail WMO multiset has no semantic selection for LOD save");
                data.sets = foreign->second.primary.sets;
              }
              else { entry.doodadSet = placement.doodadSet; data.sets.clear(); }
            }
            else if (!(old.flags & 0x80))
            { entry.doodadSet = placement.doodadSet; entry.nameSet = placement.nameSet; }
            auto extent = !repair_bounds && it != sources.end() && std::memcmp(&entry, &old, sizeof(entry)) == 0
              ? old_map_extents[(it->second - mlmd_chunk->payload) / sizeof(LodMapObject)] : map_object_extent(placement);
            data.record = record_bytes(std::vector<LodMapObject>{entry});
            RetailObjectTransfer::Row row{std::move(data), {}};
            std::memcpy(row.extent.data(), &extent, sizeof(extent));
            if (repair_bounds) row.extent = RetailObjectTransfer::extent(repair_bounds->at(entry.uniqueID));
            rows.push_back(std::move(row));
          }
          if (!preserve_lod_wmos && original_wmos)
          {
            auto known_near = *original_wmos;
            for (auto const& placement : map_objects)
              known_near.insert(placement_key(placement.nameID, placement.uniqueID));
            for (auto const& [at, data] : metadata)
            {
              if (!data.wmo || known_near.contains(placement_key(
                    RetailObjectTables::word(data.record, 0), RetailObjectTables::word(data.record, 4)))) continue;
              auto const index = (at - mlmd_chunk->payload) / sizeof(LodMapObject);
              RetailObjectTransfer::Row row{data, {}};
              std::memcpy(row.extent.data(), &old_map_extents.at(index), sizeof(LodExtent));
              rows.push_back(std::move(row));
            }
          }
          // A near-only edit has no effect on native OBJ1 ordering or dictionaries.
          if (!preserve_lod_models && original_models && !repair_bounds)
          {
            std::size_t kept = 0;
            for (auto const& row : rows)
            {
              if (row.data.wmo) continue;
              auto const& record = row.data.record;
              auto const it = sources.find({false, placement_key(
                RetailObjectTables::word(record,0),RetailObjectTables::word(record,4))});
              if (it == sources.end() || metadata.at(it->second) != row.data ||
                  std::memcmp(&old_doodad_extents[(it->second - mldd_chunk->payload) / sizeof(ENTRY_MDDF)],
                              row.extent.data(), sizeof(LodExtent)) != 0) break;
              ++kept;
            }
            preserve_lod_models = kept == old_doodads.size() && static_cast<std::size_t>(std::count_if(
                rows.begin(), rows.end(), [](auto const& row) { return !row.data.wmo; })) == kept;
          }
          if (preserve_lod_models && preserve_lod_wmos) return obj1;
          return RetailObjectTransfer::write(obj1, std::move(rows), true, preserve_lod_models, preserve_lod_wmos);
        }
      }
      // Older split layouts have no group table; all records form the base group.
      auto counts = mlfd_chunk
        ? placement_records<std::uint32_t>(obj1, *mlfd_chunk, "OBJ1 MLFD")
        : std::vector<std::uint32_t>(12, 0);
      if (!mlfd_chunk)
      {
        counts[3] = static_cast<std::uint32_t>(old_doodads.size());
        counts[8] = counts[9] = static_cast<std::uint32_t>(old_map_objects.size());
      }
      // Layout with only the third LOD level populated for both kinds; it is kept as is.
      bool const converted_third_lod = (retail || repair_bounds) && mlfd_chunk
        && std::all_of(counts.begin(), counts.begin()+5, [](auto n){return n==0;})
        && std::all_of(counts.begin()+6, counts.begin()+11, [](auto n){return n==0;})
        && counts[5] == old_doodads.size() && counts[11] == old_map_objects.size();
      if (old_doodads.size() != old_doodad_extents.size()
          || old_doodads.size() != old_doodad_lod.size()
          || old_map_objects.size() != old_map_extents.size()
          || static_cast<std::uint64_t>(counts[3]) + counts[4] + counts[5] != old_doodads.size()
          || counts[8] + counts[11] != old_map_objects.size()
          || counts[8] != counts[9])
        throw std::runtime_error("OBJ1 LOD placement counts do not match MLFD.");

      std::unordered_map<std::uint64_t, std::size_t> doodad_indices;
      std::unordered_map<std::uint64_t, std::size_t> map_indices;
      for (std::size_t i = 0; i < old_doodads.size(); ++i)
        doodad_indices.emplace(placement_key(old_doodads[i].nameID, old_doodads[i].uniqueID), i);
      for (std::size_t i = 0; i < old_map_objects.size(); ++i)
        map_indices.emplace(placement_key(old_map_objects[i].nameID, old_map_objects[i].uniqueID), i);

      std::vector<ENTRY_MDDF> updated_doodads;
      std::vector<LodExtent> updated_doodad_extents;
      std::vector<std::uint32_t> updated_doodad_lod;
      std::vector<std::size_t> updated_doodad_groups;
      // Retail also uses the third MLFD doodad range (including 2720_40_31).
      std::array<std::uint32_t, 3> doodad_groups{};
      for (auto const& placement : doodads)
      {
        auto entry = placement;
        LodExtent extent{};
        std::uint32_t lod = 0;
        std::size_t group = converted_third_lod ? 2 : 0;
        if (auto const it = doodad_indices.find(placement_key(placement.nameID, placement.uniqueID));
            it != doodad_indices.end())
        {
          auto const index = it->second;
          auto const& old = old_doodads[index];
          entry.flags = old.flags;
          auto const unchanged = std::equal(std::begin(old.pos), std::end(old.pos),
                                            std::begin(placement.pos))
            && std::equal(std::begin(old.rot), std::end(old.rot),
                          std::begin(placement.rot))
            && old.scale == placement.scale;
          if (unchanged)
            extent = old_doodad_extents[index];
          else
          {
            auto const changed_rotation = !std::equal(std::begin(old.rot), std::end(old.rot),
                                                      std::begin(placement.rot));
            extent = moved_extent(old_doodad_extents[index], old.pos, placement.pos,
                                  static_cast<float>(placement.scale) / std::max(1u, static_cast<unsigned>(old.scale)),
                                  changed_rotation);
          }
          lod = old_doodad_lod[index];
          group = index < counts[3] ? 0
            : index < static_cast<std::uint64_t>(counts[3]) + counts[4] ? 1 : 2;
        }
        else
        {
          entry.flags = 0x60;
          extent = new_doodad_extent(placement);
          auto const exemplar = std::find_if(old_doodads.begin(), old_doodads.end(),
            [&](ENTRY_MDDF const& old) { return old.nameID == placement.nameID; });
          if (exemplar != old_doodads.end())
          {
            auto const index = static_cast<std::size_t>(exemplar - old_doodads.begin());
            entry.flags = exemplar->flags;
            extent = moved_extent(old_doodad_extents[index], exemplar->pos, placement.pos,
                                  static_cast<float>(placement.scale) / std::max(1u, static_cast<unsigned>(exemplar->scale)),
                                  true);
            lod = old_doodad_lod[index];
          }
        }
        if (repair_bounds)
        {
          auto const& b = repair_bounds->at(entry.uniqueID);
          ENTRY_MODF bounded{};
          bounded.extents = {glm::vec3(b[0], b[1], b[2]), glm::vec3(b[3], b[4], b[5])};
          extent = map_object_extent(bounded);
        }
        updated_doodads.push_back(entry);
        updated_doodad_extents.push_back(extent);
        updated_doodad_lod.push_back(lod);
        updated_doodad_groups.push_back(group);
        ++doodad_groups[group];
      }

      std::vector<LodMapObject> updated_map_objects;
      std::vector<LodExtent> updated_map_extents;
      std::vector<std::size_t> updated_map_groups;
      std::array<std::uint32_t, 2> map_groups{};
      for (auto const& placement : map_objects)
      {
        LodMapObject entry{};
        std::memcpy(&entry, &placement, 32);
        std::memcpy(reinterpret_cast<std::uint8_t*>(&entry) + 32,
                    reinterpret_cast<std::uint8_t const*>(&placement) + 56, 8);
        auto extent = map_object_extent(placement);
        std::size_t group = converted_third_lod ? 1 : 0;
        if (auto const it = map_indices.find(placement_key(placement.nameID, placement.uniqueID));
            it != map_indices.end())
        {
          auto const index = it->second;
          group = index < counts[8] ? 0 : 1;
          // OBJ1 flags control LOD loading and differ from OBJ0 flags.
          if (retail)
          {
            auto const& old = old_map_objects[index];
            entry.flags = old.flags;
            // MWDS selectors index this OBJ1's own tables, not OBJ0's.
            if (old.flags & 0x80)
            {
              entry.doodadSet = old.doodadSet;
              entry.nameSet = old.nameSet;
            }
          }
          // Keep shipped bounds byte-for-byte when the placement has not moved.
          if (!repair_bounds && std::memcmp(&entry, &old_map_objects[index], sizeof(entry)) == 0)
            extent = old_map_extents[index];
        }
        updated_map_objects.push_back(entry);
        updated_map_extents.push_back(extent);
        updated_map_groups.push_back(group);
        ++map_groups[group];
      }
      counts[3] = doodad_groups[0];
      counts[4] = doodad_groups[1];
      counts[5] = doodad_groups[2];
      if (counts[1])
        counts[1] = doodad_groups[0];
      counts[8] = map_groups[0];
      counts[9] = map_groups[0];
      counts[11] = map_groups[1];

      auto group_doodads = [&](std::size_t group)
      {
        std::vector<ENTRY_MDDF> entries;
        std::vector<LodExtent> extents;
        std::vector<std::uint32_t> lod_values;
        std::vector<std::size_t> indices;
        for (std::size_t i = 0; i < updated_doodads.size(); ++i)
          if (updated_doodad_groups[i] == group)
            indices.push_back(i);
        std::stable_sort(indices.begin(), indices.end(), [&](std::size_t lhs, std::size_t rhs)
        {
          return updated_doodad_extents[lhs].radius > updated_doodad_extents[rhs].radius;
        });
        for (auto const index : indices)
        {
          entries.push_back(updated_doodads[index]);
          extents.push_back(updated_doodad_extents[index]);
          lod_values.push_back(updated_doodad_lod[index]);
        }
        return std::make_tuple(std::move(entries), std::move(extents), std::move(lod_values));
      };
      auto [base_doodads, base_extents, base_lod] = group_doodads(0);
      auto [other_doodads, other_extents, other_lod] = group_doodads(1);
      auto [far_doodads, far_extents, far_lod] = group_doodads(2);
      base_doodads.insert(base_doodads.end(), other_doodads.begin(), other_doodads.end());
      base_doodads.insert(base_doodads.end(), far_doodads.begin(), far_doodads.end());
      base_extents.insert(base_extents.end(), other_extents.begin(), other_extents.end());
      base_extents.insert(base_extents.end(), far_extents.begin(), far_extents.end());
      base_lod.insert(base_lod.end(), other_lod.begin(), other_lod.end());
      base_lod.insert(base_lod.end(), far_lod.begin(), far_lod.end());
      updated_doodads = std::move(base_doodads);
      updated_doodad_extents = std::move(base_extents);
      updated_doodad_lod = std::move(base_lod);

      std::vector<std::uint32_t> updated_doodad_indices;
      if (mdli_chunk)
      {
        updated_doodad_indices.reserve(updated_doodads.size());
        for (auto const& entry : updated_doodads)
        {
          auto const it = doodad_indices.find(placement_key(entry.nameID, entry.uniqueID));
          updated_doodad_indices.push_back(
            it != doodad_indices.end() && it->second < old_doodad_indices.size()
              ? old_doodad_indices[it->second]
              : 0xFFFFFFFFu);
        }
      }

      auto group_map_objects = [&](std::size_t group)
      {
        std::vector<LodMapObject> entries;
        std::vector<LodExtent> extents;
        std::vector<std::size_t> indices;
        for (std::size_t i = 0; i < updated_map_objects.size(); ++i)
          if (updated_map_groups[i] == group)
            indices.push_back(i);
        std::stable_sort(indices.begin(), indices.end(), [&](std::size_t lhs, std::size_t rhs)
        {
          return updated_map_extents[lhs].radius > updated_map_extents[rhs].radius;
        });
        for (auto const index : indices)
        {
          entries.push_back(updated_map_objects[index]);
          extents.push_back(updated_map_extents[index]);
        }
        return std::make_pair(std::move(entries), std::move(extents));
      };
      auto [base_map_objects, base_map_extents] = group_map_objects(0);
      auto [other_map_objects, other_map_extents] = group_map_objects(1);
      base_map_objects.insert(base_map_objects.end(), other_map_objects.begin(), other_map_objects.end());
      base_map_extents.insert(base_map_extents.end(), other_map_extents.begin(), other_map_extents.end());
      updated_map_objects = std::move(base_map_objects);
      updated_map_extents = std::move(base_map_extents);

      auto output = replace_top_level_chunk(obj1, fourcc('M','L','D','D'),
        make_chunk(fourcc('M','L','D','D'), record_bytes(updated_doodads)));
      output = replace_top_level_chunk(output, fourcc('M','L','D','X'),
        make_chunk(fourcc('M','L','D','X'), record_bytes(updated_doodad_extents)));
      if (mldl_chunk)
        output = replace_top_level_chunk(output, fourcc('M','L','D','L'),
          make_chunk(fourcc('M','L','D','L'), record_bytes(updated_doodad_lod)));
      if (mdli_chunk)
        output = replace_top_level_chunk(output, fourcc('M','D','L','I'),
          make_chunk(fourcc('M','D','L','I'), record_bytes(updated_doodad_indices)));
      output = replace_top_level_chunk(output, fourcc('M','L','M','D'),
        make_chunk(fourcc('M','L','M','D'), record_bytes(updated_map_objects)));
      output = replace_top_level_chunk(output, fourcc('M','L','M','X'),
        make_chunk(fourcc('M','L','M','X'), record_bytes(updated_map_extents)));
      if (converted_third_lod)
      {
        counts.assign(12, 0);
        counts[5] = static_cast<std::uint32_t>(updated_doodads.size());
        counts[11] = static_cast<std::uint32_t>(updated_map_objects.size());
      }
      if (mlfd_chunk)
        output = replace_top_level_chunk(output, fourcc('M','L','F','D'),
          make_chunk(fourcc('M','L','F','D'), record_bytes(counts)));
      return retail ? RetailObjectTables::remap(obj1, output, true) : output;
    }

    bool same_placement_rotation(float const (&original)[3], float const (&edited)[3])
    {
      // Near 180 degrees, float rounding makes the editor's normalization
      // non-idempotent. Accept its exact one-step result as well as equal
      // normalized representations, without changing on-disk angles.
      auto normalize = [](float angle) {
        return angle - std::floor((angle + 180.f) / 360.f) * 360.f;
      };
      for (std::size_t axis = 0; axis < 3; ++axis)
        if (original[axis] != edited[axis]
            && normalize(original[axis]) != edited[axis]
            && original[axis] != normalize(edited[axis])
            && normalize(original[axis]) != normalize(edited[axis]))
          return false;
      return true;
    }

    bool same_wmo_transform(ENTRY_MODF const& original, ENTRY_MODF const& edited)
    {
      return std::equal(std::begin(original.pos), std::end(original.pos), std::begin(edited.pos))
        && same_placement_rotation(original.rot, edited.rot)
        && (original.scale ? original.scale : 1024) == (edited.scale ? edited.scale : 1024);
    }

    template<typename Entry>
    bool same_placements(std::vector<std::uint8_t> const& original_obj0,
                         std::vector<std::uint8_t> const& updated, std::uint32_t magic)
    {
      auto const chunks = parse_chunks(original_obj0, "original OBJ0");
      auto const* source = find_chunk(chunks, magic);
      auto original = source ? placement_records<Entry>(original_obj0, *source, "original placements")
                             : std::vector<Entry>{};
      ChunkView const payload{0, 0, 0, static_cast<std::uint32_t>(updated.size())};
      auto edited = placement_records<Entry>(updated, payload, "updated placements");
      if (original.size() != edited.size()) return false;
      auto by_identity = [](Entry const& a, Entry const& b) {
        return std::tie(a.uniqueID, a.nameID) < std::tie(b.uniqueID, b.nameID);
      };
      std::sort(original.begin(), original.end(), by_identity);
      std::sort(edited.begin(), edited.end(), by_identity);
      return std::equal(original.begin(), original.end(), edited.begin(), [](Entry const& a, Entry const& b) {
        auto lhs = a;
        auto rhs = b;
        if (!same_placement_rotation(lhs.rot, rhs.rot)) return false;
        std::fill(std::begin(lhs.rot), std::end(lhs.rot), 0.f);
        std::fill(std::begin(rhs.rot), std::end(rhs.rot), 0.f);
        if constexpr (std::is_same_v<Entry, ENTRY_MODF>)
        {
          // Bounds are derived by the editor, not a user placement change.
          // Unchanged transforms keep the original OBJ0 bounds together with OBJ1.
          lhs.extents = {};
          rhs.extents = {};
        }
        return std::memcmp(&lhs, &rhs, sizeof(Entry)) == 0;
      });
    }

    std::vector<std::uint8_t> primary_for_save(
      std::vector<std::uint8_t> const& original, std::vector<std::uint8_t> const& mddf,
      std::vector<std::uint8_t> const& modf, RetailObjectTransfer::WmoSources const& sources,
      bool has_lod, bool* wmo_changed = nullptr, RetailObjectTransfer::ModelSources const* models = nullptr)
    {
      auto updated = replace_top_level_chunk(original, fourcc('M','D','D','F'), make_chunk(fourcc('M','D','D','F'), mddf));
      updated = replace_top_level_chunk(updated, fourcc('M','O','D','F'), make_chunk(fourcc('M','O','D','F'), modf));
      updated = RetailObjectTransfer::writePrimary(original, updated, sources, has_lod, models);
      // The original OBJ0 is kept when placements and selected doodad set values
      // are unchanged. Dictionary indices are file-local and not compared.
      std::map<std::uint64_t, RetailObjectTransfer::Instance> old_wmos;
      for (auto const& [offset, data] : RetailObjectTransfer::read(original, false))
        if (data.wmo) old_wmos.emplace(placement_key(RetailObjectTables::word(data.record, 0),
          RetailObjectTables::word(data.record, 4)), data);
      std::vector<std::uint8_t> comparable_modf;
      bool same_sets = true;
      for (auto const& [offset, data] : RetailObjectTransfer::read(updated, false))
        if (data.wmo)
        {
          auto record = data.record;
          auto old = old_wmos.find(placement_key(RetailObjectTables::word(record, 0), RetailObjectTables::word(record, 4)));
          if (old == old_wmos.end() || old->second.sets != data.sets) same_sets = false;
          else if (RetailObjectTables::word(record, 56) & 0x80)
            std::copy_n(old->second.record.begin() + 58, 2, record.begin() + 58);
          comparable_modf.insert(comparable_modf.end(), record.begin(), record.end());
        }
      bool const same_wmos = same_sets && same_placements<ENTRY_MODF>(original, comparable_modf, fourcc('M','O','D','F'));
      if (wmo_changed) *wmo_changed = !same_wmos;
      if (same_wmos && same_placements<ENTRY_MDDF>(original, mddf, fourcc('M','D','D','F')))
        return original;
      return updated;
    }

    std::vector<std::uint8_t> empty_retail_obj1()
    {
      auto bytes = make_chunk(fourcc('M','V','E','R'), uint32_payload({18}));
      auto append = [&](std::uint32_t magic, std::vector<std::uint8_t> const& payload)
      {
        auto const chunk = make_chunk(magic, payload);
        bytes.insert(bytes.end(), chunk.begin(), chunk.end());
      };
      append(fourcc('M','L','F','D'), std::vector<std::uint8_t>(12 * sizeof(std::uint32_t)));
      for (auto magic : {fourcc('M','L','D','D'), fourcc('M','L','D','X'),
                         fourcc('M','L','M','D'), fourcc('M','L','M','X')})
        append(magic, {});
      return bytes;
    }

    std::vector<std::uint8_t> obj1_for_save(
      std::vector<std::uint8_t> const& original_obj0, std::vector<std::uint8_t> const& obj1,
      std::vector<std::uint8_t> const& mddf, std::vector<std::uint8_t> const& modf,
      RetailObjectTransfer::WmoSources const* wmo_sources = nullptr, bool metadata_changed = false,
      RetailObjectTransfer::ModelSources const* model_sources = nullptr, ModelExtent const& model_extent = {},
      ModelLodSaveContext* context = nullptr)
    {
      bool const retail = Noggit::Application::NoggitApplication::instance()->clientData()->version()
        == BlizzardArchive::ClientVersion::RETAIL;
      if (retail) RetailObjectTables::validate(obj1, true);
      // Painting must not rebuild unrelated, potentially newer LOD placement layouts.
      bool const same_models = same_placements<ENTRY_MDDF>(original_obj0, mddf, fourcc('M','D','D','F'));
      if (!metadata_changed && same_models
          && same_placements<ENTRY_MODF>(original_obj0, modf, fourcc('M','O','D','F')))
        return obj1;
      std::set<std::uint64_t> primary_only_wmos;
      std::set<std::uint64_t> original_models;
      std::set<std::uint64_t> legacy_models;
      std::set<std::uint64_t> original_wmo_keys;
      if (retail)
      {
        auto primary_chunks = parse_chunks(original_obj0, "original OBJ0");
        if (!same_models)
          if (auto const* models = find_chunk(primary_chunks, fourcc('M','D','D','F')))
          {
            auto const* mmid = find_chunk(primary_chunks,fourcc('M','M','I','D'));
            auto const* mmdx = find_chunk(primary_chunks,fourcc('M','M','D','X'));
            bool const file_ids = (!mmid || !mmid->size) && (!mmdx || !mmdx->size);
            for (auto const& e : placement_records<ENTRY_MDDF>(original_obj0, *models, "MDDF"))
            {
              auto const key = placement_key(e.nameID, e.uniqueID);
              original_models.insert(key);
              if (file_ids && !(e.flags & RetailTerrainPatch::doodadFileDataIdFlag))
                legacy_models.insert(key);
            }
          }
        auto const* primary = find_chunk(primary_chunks, fourcc('M','O','D','F'));
        std::map<std::uint64_t, ENTRY_MODF> original_wmos;
        if (primary)
          for (auto const& entry : placement_records<ENTRY_MODF>(original_obj0, *primary, "MODF"))
          {
            original_wmos.emplace(placement_key(entry.nameID, entry.uniqueID), entry);
            original_wmo_keys.insert(placement_key(entry.nameID, entry.uniqueID));
          }
        ChunkView const payload{0, 0, 0, static_cast<std::uint32_t>(modf.size())};
        for (auto const& entry : placement_records<ENTRY_MODF>(modf, payload, "updated MODF"))
        {
          auto const key = placement_key(entry.nameID, entry.uniqueID);
          auto const original = original_wmos.find(key);
          if (original != original_wmos.end())
          {
            if (!wmo_sources || same_wmo_transform(original->second, entry))
              primary_only_wmos.insert(key);
          }
          else if (wmo_sources)
          {
            auto const source = wmo_sources->find(entry.uniqueID);
            if (source == wmo_sources->end() || source->second.lod || !source->second.lodKnown)
              continue;
            if (source->second.primary.record.size() != sizeof(ENTRY_MODF)
                || RetailObjectTables::word(source->second.primary.record, 0) != entry.nameID)
              throw std::runtime_error("Retail WMO source metadata belongs to a different asset");
            ENTRY_MODF prior{};
            std::memcpy(&prior, source->second.primary.record.data(), sizeof(prior));
            // Preserve copies of source placements with no LOD record. For a
            // moved placement, a real transform edit repairs missing LOD data
            // in both old and newly overlapped tiles.
            if (prior.uniqueID != entry.uniqueID || same_wmo_transform(prior, entry))
              primary_only_wmos.insert(key);
          }
        }
      }
      return rewrite_obj1(obj1, mddf, modf, nullptr, primary_only_wmos, wmo_sources, retail && same_models,
                          retail ? &original_models : nullptr, model_sources, model_extent,
                          retail && !metadata_changed && same_placements<ENTRY_MODF>(original_obj0, modf, fourcc('M','O','D','F')),
                          retail ? &original_wmo_keys : nullptr, legacy_models, context);
    }

    void validate_tex0_alpha_layout(std::vector<std::uint8_t> const& tex0)
    {
      auto const chunks = parse_chunks(tex0, "saved TEX0");
      auto const* mdid = find_chunk(chunks, fourcc('M','D','I','D'));
      if (!mdid || mdid->size % sizeof(std::uint32_t) != 0)
        throw std::runtime_error("Saved TEX0 has an invalid MDID chunk.");
      auto const texture_count = mdid->size / sizeof(std::uint32_t);

      std::size_t mcnk_count = 0;
      for (auto const& chunk : chunks)
      {
        if (chunk.magic != fourcc('M','C','N','K'))
          continue;
        ++mcnk_count;

        auto const subchunks = parse_chunks(
          tex0, chunk.payload, chunk.payload + chunk.size, "saved TEX0 MCNK");
        auto const* mcly = find_chunk(subchunks, fourcc('M','C','L','Y'));
        auto const* mcal = find_chunk(subchunks, fourcc('M','C','A','L'));
        if (!mcly || mcly->size % sizeof(ENTRY_MCLY) != 0)
          throw std::runtime_error("Saved TEX0 MCNK has an invalid MCLY chunk.");

        auto const layer_count = mcly->size / sizeof(ENTRY_MCLY);
        std::vector<ENTRY_MCLY> layers(layer_count);
        if (mcly->size)
          std::memcpy(layers.data(), tex0.data() + mcly->payload, mcly->size);

        for (std::size_t layer_index = 0; layer_index < layers.size(); ++layer_index)
        {
          auto const& layer = layers[layer_index];
          if (layer.textureID >= texture_count)
            throw std::runtime_error("Saved TEX0 MCLY references a texture outside MDID.");
          if (layer_index == 0 || !(layer.flags & FLAG_USE_ALPHA))
            continue;
          if (!mcal || layer.ofsAlpha > mcal->size)
            throw std::runtime_error("Saved TEX0 MCLY references an invalid MCAL offset.");

          auto alpha_end = mcal->size;
          for (std::size_t next = layer_index + 1; next < layers.size(); ++next)
          {
            if ((layers[next].flags & FLAG_USE_ALPHA)
                && layers[next].ofsAlpha >= layer.ofsAlpha)
            {
              alpha_end = layers[next].ofsAlpha;
              break;
            }
          }
          if (alpha_end < layer.ofsAlpha)
            throw std::runtime_error("Saved TEX0 alpha maps overlap.");

          auto const alpha_size = alpha_end - layer.ofsAlpha;
          if (!(layer.flags & FLAG_ALPHA_COMPRESSED) && alpha_size != 4096)
          {
            std::ostringstream message;
            message << "Saved TEX0 has an uncompressed alpha map with "
                    << alpha_size << " bytes instead of 4096.";
            throw std::runtime_error(message.str());
          }
        }
      }
      if (mcnk_count != 256)
        throw std::runtime_error("Saved TEX0 does not contain exactly 256 MCNK chunks.");
    }

    std::string indexed_path(std::vector<std::uint8_t> const& legacy,
                             ChunkView const* offsets_chunk,
                             ChunkView const* strings_chunk,
                             std::uint32_t index)
    {
      if (!offsets_chunk || !strings_chunk || index >= offsets_chunk->size / 4)
        throw std::runtime_error("Legacy ADT placement references an invalid filename index.");
      std::uint32_t offset = 0;
      std::memcpy(&offset, legacy.data() + offsets_chunk->payload + index * 4, 4);
      if (offset >= strings_chunk->size)
        throw std::runtime_error("Legacy ADT placement references an invalid filename offset.");
      auto const* value = reinterpret_cast<char const*>(legacy.data() + strings_chunk->payload + offset);
      auto const remaining = strings_chunk->size - offset;
      auto const length = strnlen(value, remaining);
      if (length == remaining)
        throw std::runtime_error("Legacy ADT placement filename is unterminated.");
      return {value, length};
    }

    template<typename Entry>
    std::vector<std::uint8_t> modern_placements(std::vector<std::uint8_t> const& legacy,
                                                std::uint32_t placement_magic,
                                                std::uint32_t offsets_magic,
                                                std::uint32_t strings_magic,
                                                std::vector<std::uint8_t> const& original_obj0,
                                                RetailObjectTransfer::ModelSources const* model_sources = nullptr,
                                                std::function<bool(std::uint32_t)> const& verify_file_id = {})
    {
      auto const chunks = parse_chunks(legacy, "legacy ADT");
      auto const* placements = find_chunk(chunks, placement_magic);
      if (!placements)
        return {};
      if (placements->size % sizeof(Entry) != 0)
        throw std::runtime_error("Legacy ADT placement chunk has an invalid size.");
      auto const* offsets = find_chunk(chunks, offsets_magic);
      auto const* strings = find_chunk(chunks, strings_magic);
      auto* client_data = Noggit::Application::NoggitApplication::instance()->clientData();
      auto* listfile = client_data->listfile();

      std::unordered_map<std::uint64_t, std::uint16_t> original_flags;
      bool raw_file_ids = false;
      if constexpr (std::is_same_v<Entry, ENTRY_MDDF>)
      {
        auto const original_chunks = parse_chunks(original_obj0, "original OBJ0");
        auto const* mmid = find_chunk(original_chunks,offsets_magic);
        auto const* mmdx = find_chunk(original_chunks,strings_magic);
        raw_file_ids = (!mmid || !mmid->size) && (!mmdx || !mmdx->size);
        if (auto const* original = find_chunk(original_chunks, placement_magic))
        {
          if (original->size % sizeof(Entry) != 0)
            throw std::runtime_error("Original OBJ0 MDDF chunk has an invalid size.");
          for (std::size_t i = 0; i < original->size / sizeof(Entry); ++i)
          {
            Entry entry{};
            std::memcpy(&entry, original_obj0.data() + original->payload + i * sizeof(Entry), sizeof(Entry));
            auto const key = (static_cast<std::uint64_t>(entry.uniqueID) << 32) | entry.nameID;
            original_flags.emplace(key, entry.flags);
          }
        }
      }

      std::vector<std::uint8_t> payload(placements->size);
      for (std::size_t i = 0; i < placements->size / sizeof(Entry); ++i)
      {
        Entry entry{};
        std::memcpy(&entry, legacy.data() + placements->payload + i * sizeof(Entry), sizeof(Entry));
        auto const path = indexed_path(legacy, offsets, strings, entry.nameID);
        auto id = listfile->getFileDataID(path);
        if constexpr (std::is_same_v<Entry, ENTRY_MODF>)
        {
          if (!id && client_data->version() == BlizzardArchive::ClientVersion::RETAIL)
          {
            auto alias = RetailObjectTables::nerpaWmoPath(BlizzardArchive::ClientData::normalizeFilenameInternal(path));
            if (!alias.empty()) id = listfile->getFileDataID(alias);
          }
        }
        if (!id)
          throw std::runtime_error("No FileDataID found for modern ADT placement: " + path);
        entry.nameID = id;
        if constexpr (std::is_same_v<Entry, ENTRY_MDDF>)
        {
          auto const key = (static_cast<std::uint64_t>(entry.uniqueID) << 32) | entry.nameID;
          if (auto const it = original_flags.find(key); it != original_flags.end())
          {
            entry.flags = it->second;
            if (raw_file_ids && !(entry.flags & RetailTerrainPatch::doodadFileDataIdFlag) &&
                verify_file_id && !verify_file_id(id))
              throw std::runtime_error("Invalid Retail M2 FileDataID " + std::to_string(id)
                + " for UID " + std::to_string(entry.uniqueID));
          }
          else if (model_sources)
          {
            if (auto const source = model_sources->find(entry.uniqueID); source != model_sources->end())
            {
              auto const& record = source->second.primary.record;
              if (record.size() != sizeof(ENTRY_MDDF) || RetailObjectTables::word(record, 0) != id)
                throw std::runtime_error("Retail primary M2 source metadata belongs to a different asset");
              entry.flags = static_cast<std::uint16_t>(RetailObjectTables::word(record, 32) >> 16);
            }
          }
          // The emitted field is a FileDataID, regardless of the old flags.
          entry.flags |= RetailTerrainPatch::doodadFileDataIdFlag;
        }
        else if constexpr (std::is_same_v<Entry, ENTRY_MODF>)
        {
          // Existing modern OBJ0 WMO placements use these bits with FileDataIDs.
          entry.flags |= 0x000C;
        }
        std::memcpy(payload.data() + i * sizeof(Entry), &entry, sizeof(Entry));
      }
      return payload;
    }

    void transaction_log(QString const& message)
    {
      Log << message.toStdString() << std::endl;
    }

    auto retail_model_id_verifier()
    {
      return [checked = std::set<std::uint32_t>{}](std::uint32_t id) mutable {
        if (checked.contains(id)) return true;
        BlizzardArchive::ClientFile file(BlizzardArchive::Listfile::FileKey(id),
          Noggit::Application::NoggitApplication::instance()->clientData());
        if (file.getSize() < 4 || (std::memcmp(file.getBuffer(), "MD20", 4)
                               && std::memcmp(file.getBuffer(), "MD21", 4))) return false;
        checked.insert(id);
        return true;
      };
    }

    ModelExtent retail_model_extent()
    {
      return [assets = std::map<std::uint32_t, UidBounds>{}](RetailObjectTransfer::Bytes const& record) mutable {
        auto const id = RetailObjectTables::word(record, 0);
        auto it = assets.find(id);
        if (it == assets.end())
        {
          auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
          BlizzardArchive::ClientFile file(BlizzardArchive::Listfile::FileKey(id), client);
          if (!file.getSize()) throw std::runtime_error("Missing M2 for LOD bounds: " + std::to_string(id));
          auto const* begin = reinterpret_cast<std::uint8_t const*>(file.getBuffer());
          it = assets.emplace(id, readUidAssetBounds({begin, begin + file.getSize()}, false, false)).first;
        }
        auto const world = transformModelBounds(it->second, record);
        return RetailObjectTransfer::extent({world.min.x, world.min.y, world.min.z, world.max.x, world.max.y, world.max.z});
      };
    }

    QString transaction_project()
    {
      return QString::fromStdString(Noggit::Project::CurrentProject::get()->ProjectPath);
    }

    // Consult adjacent native tiles and authored OBJ1 files for the same map.
    // Resolve each reference against the same effective WDT as the destination.
    std::vector<RetailObjectTransfer::Bytes> load_model_lod_donors(std::string const& root_path)
    {
      auto const root = QFileInfo(QDir::fromNativeSeparators(QString::fromStdString(root_path)).toLower());
      auto const map = root.dir().dirName();
      auto const name = root.completeBaseName();
      auto const xz = name.mid(map.size() + 1).split('_');
      bool ok_x = false, ok_z = false;
      auto const x = xz.value(0).toInt(&ok_x), z = xz.value(1).toInt(&ok_z);
      if (!name.startsWith(map + '_') || xz.size() != 2 || !ok_x || !ok_z ||
          x < 0 || x >= 64 || z < 0 || z >= 64)
        throw std::runtime_error("Cannot locate OBJ1 donor tiles for " + root_path);
      std::set<QString> candidates;
      for (int tx = std::max(0,x-1); tx <= std::min(63,x+1); ++tx)
        for (int tz = std::max(0,z-1); tz <= std::min(63,z+1); ++tz)
          candidates.insert(map + '_' + QString::number(tx) + '_' + QString::number(tz) + "_obj1.adt");
      QDir directory(QDir(transaction_project()).filePath(root.path()));
      for (auto const& file : directory.entryList({map + "_*_*_obj1.adt"}, QDir::Files))
        candidates.insert(file.toLower());
      candidates.erase(name + "_obj1.adt");

      using Key = BlizzardArchive::Listfile::FileKey;
      BlizzardArchive::ClientFile wdt_file(Key(root.dir().filePath(map + ".wdt").toStdString()),
        Noggit::Application::NoggitApplication::instance()->clientData());
      RetailWorldTables::Bytes const wdt(wdt_file.getBuffer(), wdt_file.getBuffer() + wdt_file.getSize());
      auto const maid = RetailWorldTables::tileFileTable(wdt);
      std::vector<RetailObjectTransfer::Bytes> result;
      for (auto const& file : candidates)
      {
        auto const coords = file.mid(map.size() + 1).split('_');
        auto const tx = coords.value(0).toInt(&ok_x), tz = coords.value(1).toInt(&ok_z);
        if (coords.size() != 3 || !ok_x || !ok_z || tx < 0 || tx >= 64 || tz < 0 || tz >= 64) continue;
        auto const path = root.dir().filePath(file);
        RetailResourceSave::TileFileIds ids;
        if (maid)
        {
          auto const at = RetailWorldTables::tileFileOffset(*maid,tx,tz,RetailWorldTables::TileFile::Obj1);
          ids.emplace().emplace(path,RetailWorldTables::read(wdt,at));
        }
        auto const key = RetailResourceSave::sourceKey(ids,path.toStdString());
        if (!key) continue;
        auto part = read_part(*key,false);
        if (part.present && !part.bytes.empty()) result.push_back(std::move(part.bytes));
      }
      return result;
    }

    void save_parts(std::string const& root_path,
                    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> const& parts,
                    SplitAdtSave::TileParts* staged = nullptr,
                    RetailResourceSave::MaterialIds const& materialIds = {})
    {
      auto* client_data = Noggit::Application::NoggitApplication::instance()->clientData();
      if (client_data->version() == BlizzardArchive::ClientVersion::RETAIL)
      {
        auto const fileIds = RetailResourceSave::tileFileIds(QString::fromStdString(root_path));
        std::vector<SplitAdtSave::Part> changed;
        for (auto const& [logical_path, bytes] : parts)
        {
          BlizzardArchive::Listfile::FileKey const key(logical_path);
          auto const name = QString::fromStdString(key.filepath()).replace('\\', '/').toLower();
          bool const needsLink = fileIds && fileIds->count(name) && !fileIds->at(name);
          if (!needsLink && client_data->exists(key))
          {
            BlizzardArchive::ClientFile current(key, client_data);
            if (current.getSize() == bytes.size()
                && (bytes.empty() || std::memcmp(current.getBuffer(), bytes.data(), bytes.size()) == 0))
              continue;
          }
          if (bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
            throw std::runtime_error("Modern ADT part is too large to stage: " + logical_path);
          changed.push_back({QString::fromStdString(logical_path),
            QByteArray(reinterpret_cast<char const*>(bytes.data()), static_cast<int>(bytes.size()))});
        }
        SplitAdtSave::TileParts tile{QString::fromStdString(root_path), std::move(changed), materialIds};
        if (staged)
          *staged = std::move(tile);
        else
          RetailResourceSave::saveGroup(transaction_project(), {std::move(tile)}, transaction_log);
        return;
      }
      if (staged)
        throw std::runtime_error("Staged split ADT saves require Retail.");

      struct PendingPart
      {
        QString path;
        bool existed;
        QByteArray original;
        std::unique_ptr<QSaveFile> file;
      };
      std::vector<PendingPart> pending;
      pending.reserve(parts.size());
      for (auto const& [logical_path, bytes] : parts)
      {
        BlizzardArchive::Listfile::FileKey key(logical_path);
        auto const disk_path = client_data->getDiskPath(key);
        std::filesystem::create_directories(std::filesystem::path(disk_path).parent_path());
        PendingPart part{QString::fromStdString(disk_path), false, {}, nullptr};
        part.existed = QFile::exists(part.path);
        if (part.existed)
        {
          QFile original(part.path);
          if (!original.open(QIODevice::ReadOnly))
            throw std::runtime_error("Could not read previous modern ADT part: " + disk_path);
          part.original = original.readAll();
          if (original.error() != QFileDevice::NoError)
            throw std::runtime_error("Could not read previous modern ADT part: " + disk_path);
        }
        part.file = std::make_unique<QSaveFile>(part.path);
        part.file->setDirectWriteFallback(false);
        if (!part.file->open(QIODevice::WriteOnly)
            || part.file->write(reinterpret_cast<char const*>(bytes.data()),
                                 static_cast<qint64>(bytes.size())) != static_cast<qint64>(bytes.size()))
          throw std::runtime_error("Could not stage modern ADT part: " + disk_path);
        pending.push_back(std::move(part));
      }

      for (std::size_t committed = 0; committed < pending.size(); ++committed)
      {
        if (pending[committed].file->commit())
          continue;
        std::string message = "Could not commit modern ADT part: " + pending[committed].path.toStdString();
        // A tile spans several files. Restore already committed overrides on failure.
        for (std::size_t i = 0; i < committed; ++i)
        {
          auto const& part = pending[i];
          bool restored = false;
          if (part.existed)
          {
            QSaveFile restore(part.path);
            restored = restore.open(QIODevice::WriteOnly)
              && restore.write(part.original) == part.original.size() && restore.commit();
          }
          else
            restored = QFile::remove(part.path);
          if (!restored)
            message += "; rollback failed for " + part.path.toStdString();
        }
        throw std::runtime_error(message);
      }
    }

    using LodBytes = std::vector<std::uint8_t>;

    QString project_file(std::string const& path)
    {
      auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
      return QString::fromStdString(client->getDiskPath(BlizzardArchive::Listfile::FileKey(path)));
    }

    std::string reference_config_path(std::string const& root_path)
    {
      auto const map = QFileInfo(QString::fromStdString(root_path)).dir().dirName().toLower();
      if (map.isEmpty() || map == "." || map == "..")
        throw std::invalid_argument("LOD reference requires a map ROOT path.");
      return ".noggit/lod-reference/" + map.toStdString() + ".json";
    }

    std::optional<LodBytes> read_reference_file(QString const& path)
    {
      QFile file(path);
      if (!file.exists()) return std::nullopt;
      if (!file.open(QIODevice::ReadOnly) || file.size() > 64 * 1024 * 1024)
        throw std::runtime_error("Cannot read LOD reference: " + path.toStdString());
      auto bytes = file.readAll();
      if (file.error() != QFileDevice::NoError)
        throw std::runtime_error("Cannot read LOD reference: " + path.toStdString());
      return LodBytes(bytes.begin(), bytes.end());
    }

    QString reference_hash(LodBytes const& bytes)
    {
      return QString::fromLatin1(QCryptographicHash::hash(
        QByteArray::fromRawData(reinterpret_cast<char const*>(bytes.data()), static_cast<int>(bytes.size())),
        QCryptographicHash::Sha256).toHex());
    }

    LodBytes json_bytes(QJsonObject const& object)
    {
      auto bytes = QJsonDocument(object).toJson(QJsonDocument::Indented);
      return LodBytes(bytes.begin(), bytes.end());
    }

    struct LodReference
    {
      LodBytes root;
      TerrainLodReferenceInspection inspection;
      std::string origin;
      std::optional<LodBytes> calibrated_lod;
      bool rebuilt_from_retained = false;
    };

    LodReference resolve_lod_reference(ShadowlandsADTBackingStore const& backing,
                                       LodBytes const& lod, bool recover_from_retained = false)
    {
      auto const base = ".noggit/lod-reference/" + backing.source.root_path;
      std::string failures;
      auto attempt = [&](std::string const& origin, auto&& load, bool requireExactLayout = false)
        -> std::optional<LodReference> {
        try
        {
          auto candidate = load();
          if (!candidate) return std::nullopt;
          std::optional<LodBytes> calibrated;
          if (candidate->second != lod)
          {
            try
            {
              calibrated = TerrainLodUpdater::calibrateReference(candidate->first, candidate->second, lod);
            }
            catch (std::exception const&)
            {
              if (!recover_from_retained || (origin != "retained" && origin != "client archives")) throw;
              auto reference = TerrainLodUpdater::inspectReference(candidate->first, candidate->second);
              if (!TerrainLodUpdater::canRebuildFromRetained(backing.part(ShadowlandsADTPart::Root).bytes,
                                                            lod, candidate->second, reference))
                throw;
              return LodReference{std::move(candidate->first), std::move(reference), origin,
                                  std::move(candidate->second), true};
            }
          }
          auto inspection = TerrainLodUpdater::inspectReference(candidate->first,
            calibrated ? *calibrated : lod);
          if (!inspection.usable) throw std::runtime_error(inspection.diagnostics);
          if (requireExactLayout && (!inspection.unique_layout || !inspection.sample_count
              || inspection.matches[static_cast<std::size_t>(*inspection.unique_layout)] != inspection.sample_count))
            throw std::runtime_error("Current heights do not fully match a unique layout: " + inspection.diagnostics);
          return LodReference{std::move(candidate->first), std::move(inspection), origin, std::move(calibrated)};
        }
        catch (std::exception const& error)
        {
          failures += origin + ": " + error.what() + "; ";
          return std::nullopt;
        }
      };
      using Pair = std::pair<LodBytes, LodBytes>;
      if (auto retained = attempt("retained", [&]() -> std::optional<Pair> {
            auto root = read_reference_file(project_file(base + ".root"));
            auto old_lod = read_reference_file(project_file(base + ".lod"));
            if (!root && !old_lod) return std::nullopt;
            if (!root || !old_lod) throw std::runtime_error("Incomplete retained ROOT/LOD pair");
            if (auto metadata = read_reference_file(project_file(base + ".json")))
            {
              auto document = QJsonDocument::fromJson(QByteArray(
                reinterpret_cast<char const*>(metadata->data()), static_cast<int>(metadata->size())));
              auto object = document.object();
              if (!document.isObject() || object.value("version").toInt() != 1
                  || object.value("rootPath").toString().compare(
                       QString::fromStdString(backing.source.root_path), Qt::CaseInsensitive) != 0
                  || object.value("rootSha256").toString() != reference_hash(*root)
                  || object.value("lodSha256").toString() != reference_hash(*old_lod))
                throw std::runtime_error("Retained reference metadata does not match its files");
            }
            return Pair{std::move(*root), std::move(*old_lod)};
          })) return std::move(*retained);

      if (auto configured = attempt("configured folder", [&]() -> std::optional<Pair> {
            auto directory = ShadowlandsADTCodec::lodReferenceDirectory(backing.source.root_path);
            if (directory.empty()) return std::nullopt;
            QDir source(QString::fromStdString(directory));
            auto root = read_reference_file(source.filePath(QFileInfo(
              QString::fromStdString(backing.source.root_path)).fileName()));
            auto old_lod = read_reference_file(source.filePath(QFileInfo(QString::fromStdString(
              backing.source.paths[part_index(ShadowlandsADTPart::Lod)])).fileName()));
            if (!root || !old_lod) throw std::runtime_error("Folder has no ROOT/LOD pair for this tile");
            return Pair{std::move(*root), std::move(*old_lod)};
          })) return std::move(*configured);

      if (auto archive = attempt("client archives", [&]() -> std::optional<Pair> {
            auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
            std::vector<char> root, old_lod;
            if (!client->readFile(BlizzardArchive::Listfile::FileKey(backing.source.root_path), root)
                || !client->readFile(BlizzardArchive::Listfile::FileKey(
                     backing.source.paths[part_index(ShadowlandsADTPart::Lod)]), old_lod))
              return std::nullopt;
            return Pair{LodBytes(root.begin(), root.end()), LodBytes(old_lod.begin(), old_lod.end())};
          })) return std::move(*archive);

      // A previously rebuilt project can lose its retained baseline even
      // though its saved ROOT and LOD still match. Only use the loaded,
      // on-disk project pair, never the edited ROOT being saved.
      if (auto saved = attempt("saved project pair", [&]() -> std::optional<Pair> {
            auto saved_root = read_reference_file(project_file(backing.source.root_path));
            auto saved_lod = read_reference_file(project_file(backing.source.paths[part_index(ShadowlandsADTPart::Lod)]));
            if (!saved_root || !saved_lod) return std::nullopt;
            if (!backing.has(ShadowlandsADTPart::Root) || *saved_root != backing.part(ShadowlandsADTPart::Root).bytes
                || *saved_lod != lod)
              throw std::runtime_error("Saved ROOT/LOD differs from the loaded inputs.");
            return Pair{std::move(*saved_root), std::move(*saved_lod)};
          }, true)) return std::move(*saved);

      throw std::runtime_error("No coherent ROOT/LOD reference. " + failures
        + "Choose a LOD reference folder containing the original pair for this tile.");
    }

    void retain_lod_reference(std::string const& root_path, LodBytes const& root,
      LodBytes const& lod, std::string const& origin,
      std::vector<std::pair<std::string, LodBytes>>& parts,
      TerrainLodReferenceInspection const* verified = nullptr)
    {
      auto const inspection = verified ? *verified : TerrainLodUpdater::inspectReference(root, lod);
      if (!inspection.usable)
        throw std::runtime_error("Generated LOD cannot form a verified reference: " + inspection.diagnostics);
      QJsonObject metadata{{"version", 1}, {"rootPath", QString::fromStdString(root_path)},
        {"rootSha256", reference_hash(root)}, {"lodSha256", reference_hash(lod)},
        {"origin", QString::fromStdString(origin)},
        {"candidateLayouts", static_cast<int>(inspection.candidate_layouts)}};
      // A tied flat reference has equivalent outputs, but no unique orientation.
      if (inspection.unique_layout)
        metadata.insert("layout", static_cast<int>(*inspection.unique_layout));
      auto const base = ".noggit/lod-reference/" + root_path;
      parts.emplace_back(base + ".root", root);
      parts.emplace_back(base + ".lod", lod);
      parts.emplace_back(base + ".json", json_bytes(metadata));
    }

    bool terrain_lod_not_applicable(ShadowlandsADTBackingStore const& backing)
    {
      if (backing.has(ShadowlandsADTPart::Lod)) return false;
      auto const root = BlizzardArchive::ClientData::normalizeFilenameInternal(backing.source.root_path);
      auto const slash = root.find_last_of('/');
      if (slash == std::string::npos) return false;
      auto const directory = root.substr(0, slash);
      auto const name = directory.substr(directory.find_last_of('/') + 1);
      auto const path = directory + "/" + name + ".wdt";
      auto wdt = read_reference_file(project_file(path));
      if (!wdt)
      {
        std::vector<char> bytes;
        if (!Noggit::Application::NoggitApplication::instance()->clientData()->readFile(
              BlizzardArchive::Listfile::FileKey(path), bytes)) return false;
        wdt = LodBytes(bytes.begin(), bytes.end());
      }
      namespace Tables = RetailWorldTables;
      Tables::Bytes bytes(wdt->begin(), wdt->end());
      if (Tables::legacyMapWithoutTerrainLod(bytes)) return true;

      // Newly generated maps only declare ROOT, OBJ0 and TEX0. A missing
      // referenced LOD must still be treated as an error on any map.
      auto* list = Noggit::Application::NoggitApplication::instance()->clientData()->listfile();
      auto id = list->getFileDataID(root);
      // Imported Nerpa terrain has height textures but no terrain LOD files.
      bool const nerpa = directory == "world/maps/2720" && id >= 928000000u && id < 929000000u;
      if (!nerpa && (id < 930000000u || id >= 940000000u)) return false;
      auto entries = Tables::chunks(bytes);
      auto header = Tables::required(entries, "MPHD", 32).payload;
      auto const allowed = 0xeu | (nerpa ? 0x80u : 0u);
      if ((Tables::read(bytes, header) & ~allowed) != FLAG_HAS_MAID) return false;
      auto main = Tables::required(entries, "MAIN", 32768).payload;
      auto maid = Tables::required(entries, "MAID", 32 * 4096).payload;
      for (unsigned i = 0; i < 4096; ++i)
      {
        auto slot = maid + i * 32;
        if (Tables::read(bytes, slot) == id && (Tables::read(bytes, main + i * 8) & 1u))
          return Tables::read(bytes, slot + 4) && Tables::read(bytes, slot + 12)
              && !Tables::read(bytes, slot + 16);
      }
      return false;
    }

    bool update_lod(ShadowlandsADTBackingStore const& backing,
      std::vector<std::uint8_t> const& root, std::vector<std::uint8_t>& obj1,
      std::vector<std::uint8_t>& lod,
      std::vector<std::pair<std::string, std::vector<std::uint8_t>>>& lod_reference_parts,
      std::string* failure = nullptr, bool force_refinement = false, bool recover_from_retained = false)
    {
      bool lod_updated = false;
      auto* client_data = Noggit::Application::NoggitApplication::instance()->clientData();
      auto const version = client_data->version();
      bool const rebuild = version == BlizzardArchive::ClientVersion::RETAIL
        || (version == BlizzardArchive::ClientVersion::FOREVER && backing.has(ShadowlandsADTPart::Lod));
      if (!rebuild)
      {
        if (backing.has(ShadowlandsADTPart::Lod))
          lod = backing.part(ShadowlandsADTPart::Lod).bytes;
      }
      else if (backing.has(ShadowlandsADTPart::Lod))
      {
        lod = backing.part(ShadowlandsADTPart::Lod).bytes;
        std::optional<LodReference> reference;
        try
        {
          reference = resolve_lod_reference(backing, lod, recover_from_retained);
          std::string diagnostics;
          auto updated_lod = TerrainLodUpdater::update(reference->root,
            reference->calibrated_lod ? *reference->calibrated_lod : lod, root,
            &diagnostics, force_refinement);
          auto updated_obj1 = RetailLiquid::update_object_water(root,obj1);
          updated_lod = RetailLiquid::update_object_bounds(updated_obj1,updated_lod);
          // Validate before changing any output, including the retained baseline.
          retain_lod_reference(backing.source.root_path, root, updated_lod,
            reference->origin, lod_reference_parts);
          lod = std::move(updated_lod);
          obj1 = std::move(updated_obj1);
          lod_updated = true;
          Log << "[Terrain LOD] " << backing.source.root_path << ": reference="
              << reference->origin << (reference->rebuilt_from_retained ? " (mesh rebuilt from verified reference topology)"
                : reference->calibrated_lod ? " (terrain indexing verified; heights recalibrated)" : "")
              << "; " << diagnostics << std::endl;
        }
        catch (std::exception const& error)
        {
          if (failure) *failure = error.what();
          LogError << "[Terrain LOD] Preserving original LOD; result remains stale for "
                   << backing.source.root_path << ": " << error.what() << std::endl;
          // Retain only an inspected baseline. A failed guess must never become
          // the reference used by every subsequent retry.
          lod_reference_parts.clear();
          if (reference && !reference->calibrated_lod)
            retain_lod_reference(backing.source.root_path, reference->root, lod,
              reference->origin, lod_reference_parts, &reference->inspection);
        }
      }
      else
      {
        if (terrain_lod_not_applicable(backing))
        {
          Log << "[Terrain LOD] Split map declares no terrain LOD asset: "
              << backing.source.root_path << "; map textures and WDL can be updated." << std::endl;
          return true;
        }
        if (failure) *failure = "No LOD template exists for this tile.";
        LogError << "[Terrain LOD] No template; result remains stale for "
                 << backing.source.root_path << std::endl;
      }

      return lod_updated;
    }

    bool prepare_lod_for_save(ShadowlandsADTBackingStore const& backing,
      std::vector<std::uint8_t> const& root, std::vector<std::uint8_t>& obj1,
      std::vector<std::uint8_t>& lod,
      std::vector<std::pair<std::string, LodBytes>>& reference_parts,
      derived_save_policy policy)
    {
      auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
      if (client->version() != BlizzardArchive::ClientVersion::RETAIL
          || policy != derived_save_policy::defer)
        return update_lod(backing, root, obj1, lod, reference_parts);

      if (terrain_lod_not_applicable(backing)) return true;

      // A custom map may have no archive baseline. Keep its original coherent
      // pair before the first deferred ROOT replacement, without rebuilding it.
      // Existing (even invalid/incomplete) references remain available for diagnosis.
      auto const base = ".noggit/lod-reference/" + backing.source.root_path;
      if (backing.has(ShadowlandsADTPart::Lod)
          && !QFileInfo::exists(project_file(base + ".root"))
          && !QFileInfo::exists(project_file(base + ".lod"))
          && !QFileInfo::exists(project_file(base + ".json")))
      {
        try
        {
          retain_lod_reference(backing.source.root_path,
            backing.part(ShadowlandsADTPart::Root).bytes,
            backing.part(ShadowlandsADTPart::Lod).bytes,
            "before deferred save", reference_parts);
        }
        catch (std::exception const& error)
        {
          // Stale/unsupported LOD must not prevent saving source edits. A later
          // rebuild can still use the configured reference folder or archives.
          reference_parts.clear();
          LogError << "[Terrain LOD] Could not retain a coherent pre-save reference for "
                   << backing.source.root_path << ": " << error.what() << std::endl;
        }
      }
      return false;
    }
  }

  bool ShadowlandsADTBackingStore::has(ShadowlandsADTPart part) const noexcept
  {
    return parts[part_index(part)].present;
  }

  std::string ShadowlandsADTCodec::lodReferenceDirectory(std::string const& root_path)
  {
    auto const bytes = read_reference_file(project_file(reference_config_path(root_path)));
    if (!bytes) return {};
    auto const document = QJsonDocument::fromJson(QByteArray(
      reinterpret_cast<char const*>(bytes->data()), static_cast<int>(bytes->size())));
    auto const object = document.object();
    if (!document.isObject() || object.value("version").toInt() != 1
        || !object.value("directory").isString())
      throw std::runtime_error("Invalid LOD reference folder configuration (preserved without overwriting).");
    auto const directory = object.value("directory").toString();
    if (!QDir::isAbsolutePath(directory))
      throw std::runtime_error("LOD reference folder must be an absolute path.");
    return directory.toStdString();
  }

  void ShadowlandsADTCodec::setLodReferenceDirectory(std::string const& root_path,
                                                     std::string const& directory)
  {
    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    if (client->version() != BlizzardArchive::ClientVersion::RETAIL)
      throw std::runtime_error("LOD reference folders are available only for Retail.");
    auto const source = QFileInfo(QString::fromStdString(directory));
    if (directory.empty() || !source.isDir())
      throw std::runtime_error("Choose an existing folder containing the original ROOT and LOD ADTs.");
    auto const path = project_file(reference_config_path(root_path));
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
      throw std::runtime_error("Cannot create the project LOD reference directory.");
    auto const bytes = QJsonDocument(QJsonObject{{"version", 1},
      {"directory", source.canonicalFilePath()}}).toJson(QJsonDocument::Indented);
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
      throw std::runtime_error("Cannot save the project LOD reference folder.");
  }

  void ShadowlandsADTCodec::rebuildDerived(std::string const& root_path, bool recover_from_retained)
  {
    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    if (client->version() != BlizzardArchive::ClientVersion::RETAIL)
      throw std::runtime_error("Derived terrain repair is available only for Retail.");
    auto const backing = loadBackingStore(root_path);
    auto obj1 = backing.part(ShadowlandsADTPart::Obj1).bytes;
    std::vector<std::uint8_t> lod;
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> parts;
    std::string failure;
    if (!update_lod(backing, backing.part(ShadowlandsADTPart::Root).bytes, obj1, lod, parts,
                    &failure, true, recover_from_retained))
      throw std::runtime_error("LOD could not be rebuilt: " + failure);
    parts.emplace_back(backing.source.paths[part_index(ShadowlandsADTPart::Lod)], std::move(lod));
    if (backing.has(ShadowlandsADTPart::Obj1))
      parts.emplace_back(backing.source.paths[part_index(ShadowlandsADTPart::Obj1)], std::move(obj1));
    save_parts(root_path, parts);
  }

  ShadowlandsADTRawPart const& ShadowlandsADTBackingStore::part(ShadowlandsADTPart part) const noexcept
  {
    return parts[part_index(part)];
  }

  ShadowlandsADTRawPart& ShadowlandsADTBackingStore::part(ShadowlandsADTPart part) noexcept
  {
    return parts[part_index(part)];
  }

  ShadowlandsADTSource ShadowlandsADTCodec::makeSource(std::string const& root_path)
  {
    ShadowlandsADTSource source;
    source.root_path = root_path;
    source.paths[part_index(ShadowlandsADTPart::Root)] = root_path;
    source.paths[part_index(ShadowlandsADTPart::Tex0)] = split_path(root_path, "_tex0");
    source.paths[part_index(ShadowlandsADTPart::Obj0)] = split_path(root_path, "_obj0");
    source.paths[part_index(ShadowlandsADTPart::Obj1)] = split_path(root_path, "_obj1");
    source.paths[part_index(ShadowlandsADTPart::Lod)] = split_path(root_path, "_lod");
    return source;
  }

  namespace
  {
    ChunkView nativeTerrainChunk(std::vector<std::uint8_t> const& root, unsigned x, unsigned z)
    {
      if (x >= 16 || z >= 16)
        throw std::runtime_error("Chunk coordinates must be in 0..15.");
      unsigned index = 0;
      for (auto const& chunk : parse_chunks(root, "Retail ROOT"))
        if (chunk.magic == fourcc('M','C','N','K') && index++ == z * 16 + x)
        {
          auto const offset = chunk.payload;
          if (chunk.size < 128 || RetailLiquid::word(root, offset + 4) != x
                               || RetailLiquid::word(root, offset + 8) != z)
            throw std::runtime_error("Unexpected Retail ROOT chunk order.");
          return chunk;
        }
      throw std::runtime_error("Retail ROOT chunk was not found.");
    }

    std::vector<std::uint8_t> payloadOf(std::vector<std::uint8_t> const& file, ChunkView const& view)
    {
      return {file.begin() + view.payload, file.begin() + view.payload + view.size};
    }
  }

  void ShadowlandsADTCodec::swapRetailOverlays(ShadowlandsADTBackingStore& backing, unsigned x, unsigned z,
                                               unsigned a, unsigned b, std::uint32_t expectedA, std::uint32_t expectedB)
  {
    auto const& root = backing.part(ShadowlandsADTPart::Root).bytes;
    auto const terrain = nativeTerrainChunk(root, x, z);
    auto const rootSubs = parse_chunks(root, terrain.payload + 128, terrain.payload + terrain.size, "Retail ROOT MCNK");
    auto const* extended = find_chunk(rootSubs, fourcc('M','P','T','X'));
    if (std::count_if(rootSubs.begin(), rootSubs.end(), [](auto const& chunk) {
          return chunk.magic == fourcc('M','P','T','X');
        }) > 1)
      throw std::runtime_error("Multiple MPTX blocks require version-specific remapping.");

    auto& tex = backing.part(ShadowlandsADTPart::Tex0).bytes;
    auto const top = parse_chunks(tex, "Retail TEX0");
    auto const* palette = find_chunk(top, fourcc('M','D','I','D'));
    unsigned index = 0;
    for (auto const& chunk : top)
      if (chunk.magic == fourcc('M','C','N','K') && index++ == z * 16 + x)
      {
        auto const subs = parse_chunks(tex, chunk.payload, chunk.payload + chunk.size, "Retail TEX0 MCNK");
        auto const* layers = find_chunk(subs, fourcc('M','C','L','Y'));
        auto const* alpha = find_chunk(subs, fourcc('M','C','A','L'));
        if (!palette || !layers || !alpha || std::max(a, b) >= layers->size / 16)
          throw std::runtime_error("Incomplete Retail overlay records.");
        auto const matches = [&](unsigned layer, std::uint32_t expected)
        {
          auto const entry = RetailLiquid::word(tex, layers->payload + layer * 16);
          return entry < palette->size / 4 && RetailLiquid::word(tex, palette->payload + entry * 4) == expected;
        };
        if (!matches(a, expectedA) || !matches(b, expectedB))
          throw std::runtime_error("The requested slots no longer contain the expected FileDataIDs.");
        auto mcly = payloadOf(tex, *layers);
        auto mcal = payloadOf(tex, *alpha);
        RetailTerrainPatch::swapOverlays(mcly, mcal, a, b, payloadOf(root, terrain),
                                        extended ? payloadOf(root, *extended) : std::vector<std::uint8_t>{});
        std::copy(mcly.begin(), mcly.end(), tex.begin() + layers->payload);
        std::copy(mcal.begin(), mcal.end(), tex.begin() + alpha->payload);
        return;
      }
    throw std::runtime_error("Retail TEX0 chunk was not found.");
  }

  bool ShadowlandsADTCodec::setRetailHole(ShadowlandsADTBackingStore& backing, unsigned x, unsigned z,
                                          unsigned cellX, unsigned cellZ, bool hole)
  {
    auto& root = backing.part(ShadowlandsADTPart::Root).bytes;
    auto const chunk = nativeTerrainChunk(root, x, z);
    auto data = payloadOf(root, chunk);
    if (!RetailTerrainPatch::setHole(data, cellX, cellZ, hole))
      return false;
    std::copy_n(data.begin(), 4, root.begin() + chunk.payload);
    std::copy_n(data.begin() + 20, 8, root.begin() + chunk.payload + 20);
    return true;
  }

  std::array<unsigned, 3> ShadowlandsADTCodec::clipRetailLiquid(ShadowlandsADTBackingStore& backing,
    double localX, double localZ, double radius, double selectionRadius, double level, unsigned type)
  {
    auto& root = backing.part(ShadowlandsADTPart::Root).bytes;
    auto data = RetailLiquid::mh2o(root);
    auto const result = RetailTerrainPatch::clipLiquid(data, localX, localZ, radius, selectionRadius, level, type);
    auto const top = parse_chunks(root, "Retail ROOT");
    auto const* liquid = find_chunk(top, fourcc('M','H','2','O'));
    std::copy(data.begin(), data.end(), root.begin() + liquid->payload);
    return {result.kept, result.removed, result.edge};
  }

  void ShadowlandsADTCodec::saveRetailPart(ShadowlandsADTBackingStore const& backing, ShadowlandsADTPart part)
  {
    save_parts(backing.source.root_path, {{backing.source.paths[part_index(part)], backing.part(part).bytes}});
  }

  unsigned ShadowlandsADTCodec::normalizeRetailDoodadFileIds(ShadowlandsADTBackingStore& backing)
  {
    auto& obj = backing.part(ShadowlandsADTPart::Obj0).bytes;
    auto const top = parse_chunks(obj, "Retail OBJ0");
    for (auto const& chunk : top)
      if (chunk.size && (chunk.magic == fourcc('M','M','I','D') || chunk.magic == fourcc('M','M','D','X')))
        throw std::runtime_error("OBJ0 contains a filename table; inspect the placement encoding first.");
    auto const* doodads = find_chunk(top, fourcc('M','D','D','F'));
    if (!doodads) return 0;
    auto data = payloadOf(obj, *doodads);
    auto const restored = RetailTerrainPatch::normalizeDoodadFileIds(data, retail_model_id_verifier());
    std::copy(data.begin(), data.end(), obj.begin() + doodads->payload);
    return restored;
  }

  unsigned ShadowlandsADTCodec::restoreRetailModelLod(ShadowlandsADTBackingStore& backing, std::uint32_t modelId,
    std::vector<std::uint8_t> const* donor, bool* usedDonor, std::set<std::uint32_t> const& syncExisting)
  {
    if (!backing.has(ShadowlandsADTPart::Obj1)) throw std::runtime_error("Tile has no OBJ1 LOD placements");
    return restore_model_lod(backing.part(ShadowlandsADTPart::Obj0).bytes,
      backing.part(ShadowlandsADTPart::Obj1).bytes, modelId, retail_model_extent(), donor, usedDonor, syncExisting);
  }

  std::vector<std::uint8_t> ShadowlandsADTCodec::loadRetailModelLodDonor(std::string const& rootPath)
  {
    auto const ids = RetailResourceSave::tileFileIds(QString::fromStdString(rootPath));
    auto const source = makeSource(rootPath);
    auto const key = RetailResourceSave::sourceKey(ids,source.paths[part_index(ShadowlandsADTPart::Obj1)]);
    if (!key) throw std::runtime_error("Donor tile has no referenced OBJ1 file");
    return read_part(*key, true).bytes;
  }

  ShadowlandsADTBackingStore ShadowlandsADTCodec::loadBackingStore(std::string const& root_path)
  {
    auto const retail = Noggit::Application::NoggitApplication::instance()->clientData()->version() == BlizzardArchive::ClientVersion::RETAIL;
    if (retail)
      SplitAdtSave::recover(transaction_project(), QString::fromStdString(root_path), transaction_log);
    ShadowlandsADTBackingStore backing;
    backing.source = makeSource(root_path);

    auto const ids = retail ? RetailResourceSave::tileFileIds(QString::fromStdString(root_path)) : std::nullopt;
    for (auto const part : {ShadowlandsADTPart::Root, ShadowlandsADTPart::Tex0, ShadowlandsADTPart::Obj0,
                            ShadowlandsADTPart::Obj1, ShadowlandsADTPart::Lod})
    {
      auto const& path = backing.source.paths[part_index(part)];
      bool const optional = part == ShadowlandsADTPart::Obj1 || part == ShadowlandsADTPart::Lod;
      if (auto const key = RetailResourceSave::sourceKey(ids, path))
      {
        try
        {
          backing.part(part) = read_part(*key, ids.has_value() || !optional);
          continue;
        }
        catch (std::exception const&)
        {
          auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
          if (!retail || part != ShadowlandsADTPart::Tex0 || client->exists(*key)) throw;
        }
      }
      if (part == ShadowlandsADTPart::Tex0)
      {
        auto const& root = backing.part(ShadowlandsADTPart::Root).bytes;
        auto const chunks = parse_chunks(root, "Retail ROOT");
        auto const* version = find_chunk(chunks, fourcc('M','V','E','R'));
        if (!version || version->size != 4) throw std::runtime_error("Invalid Retail ROOT version: " + path);
        auto bytes = chunk_bytes(root, *version);
        auto const palette = make_chunk(fourcc('M','D','I','D'), {});
        bytes.insert(bytes.end(), palette.begin(), palette.end());
        auto const emptyChunk = make_chunk(fourcc('M','C','N','K'), {});
        unsigned count = 0;
        std::array<bool, 256> seen{};
        for (auto const& chunk : chunks)
        {
          if (chunk.magic != fourcc('M','C','N','K')) continue;
          if (chunk.size < 128 || RetailLiquid::word(root, chunk.payload + 12) != 0)
            throw std::runtime_error("TEX0 is missing but ROOT declares texture layers. Supply the original TEX0 for " + path);
          auto const x = RetailLiquid::word(root, chunk.payload + 4);
          auto const z = RetailLiquid::word(root, chunk.payload + 8);
          if (x >= 16 || z >= 16 || seen[z * 16 + x])
            throw std::runtime_error("Invalid terrain chunk coordinates for " + path);
          seen[z * 16 + x] = true;
          bytes.insert(bytes.end(), emptyChunk.begin(), emptyChunk.end());
          ++count;
        }
        if (count != 256) throw std::runtime_error("Invalid terrain chunk count for " + path);
        backing.part(part).bytes = std::move(bytes);
        backing.part(part).present = true;
      }
      else if (!optional)
        throw std::runtime_error("Required Retail resource has no MAID entry or authored project file: " + path);
    }

    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    if (client->version() == BlizzardArchive::ClientVersion::FOREVER
        && (!backing.has(ShadowlandsADTPart::Obj1) || !backing.has(ShadowlandsADTPart::Lod)))
    {
      // The listfile may lack a path even though the archive WDT names the part by ID.
      auto const directory = std::filesystem::path(root_path).parent_path();
      auto const map = directory.filename().string();
      auto const stem = std::filesystem::path(root_path).stem().string();
      unsigned x = 0, y = 0;
      int consumed = 0;
      auto const prefix = map + "_";
      RetailWorldTables::Bytes wdt;
      if (stem.starts_with(prefix)
          && std::sscanf(stem.c_str() + prefix.size(), "%u_%u%n", &x, &y, &consumed) == 2
          && prefix.size() + consumed == stem.size() && x < 64 && y < 64
          && client->readFile(BlizzardArchive::Listfile::FileKey(
               (directory / (map + ".wdt")).generic_string()), wdt))
      {
        for (auto const& chunk : RetailWorldTables::chunks(wdt))
        {
          if (chunk.tag != "MAID") continue;
          if (chunk.size != 4096 * 32) throw std::runtime_error("Invalid Forever WDT MAID");
          auto const tile = chunk.payload + (y * 64 + x) * 32;
          for (auto const& [part, offset] : {std::pair{ShadowlandsADTPart::Obj1, 8u},
                                            std::pair{ShadowlandsADTPart::Lod, 16u}})
            if (auto const id = RetailWorldTables::read(wdt, tile + offset); id && !backing.has(part))
              backing.part(part) = read_part(BlizzardArchive::Listfile::FileKey(backing.source.paths[part_index(part)], id), false);
          break;
        }
      }
    }

    return backing;
  }

  void ShadowlandsADTCodec::recoverPendingSaves()
  {
    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    if (client && client->version() == BlizzardArchive::ClientVersion::RETAIL)
      SplitAdtSave::recoverAll(transaction_project(), transaction_log);
  }

  ShadowlandsADTBackingStore ShadowlandsADTCodec::createBackingStore(
    std::string const& root_path, std::vector<std::uint8_t> const& legacy_adt)
  {
    auto const chunks = parse_chunks(legacy_adt, "new legacy ADT");
    auto const* version = find_chunk(chunks, fourcc('M','V','E','R'));
    if (!version || version->size != sizeof(std::uint32_t))
      throw std::runtime_error("New ADT has no valid MVER chunk.");

    ShadowlandsADTBackingStore backing;
    backing.source = makeSource(root_path);
    for (auto part : {ShadowlandsADTPart::Root, ShadowlandsADTPart::Tex0, ShadowlandsADTPart::Obj0})
    {
      backing.part(part).present = true;
      backing.part(part).bytes = chunk_bytes(legacy_adt, *version);
    }
    auto& root = backing.part(ShadowlandsADTPart::Root).bytes;
    auto& tex0 = backing.part(ShadowlandsADTPart::Tex0).bytes;
    auto& obj0 = backing.part(ShadowlandsADTPart::Obj0).bytes;
    auto append = [](auto& destination, auto const& bytes)
    {
      destination.insert(destination.end(), bytes.begin(), bytes.end());
    };
    append(root, make_chunk(fourcc('M','H','D','R'), std::vector<std::uint8_t>(sizeof(MHDR), 0)));
    append(tex0, make_chunk(fourcc('M','D','I','D'), {}));
    append(obj0, make_chunk(fourcc('M','D','D','F'), {}));
    append(obj0, make_chunk(fourcc('M','O','D','F'), {}));

    std::size_t count = 0;
    for (auto const& chunk : chunks)
    {
      if (chunk.magic != fourcc('M','C','N','K'))
        continue;
      if (chunk.size < sizeof(MapChunkHeader))
        throw std::runtime_error("New ADT has a truncated MCNK header.");
      MapChunkHeader header{};
      std::memcpy(&header, legacy_adt.data() + chunk.payload, sizeof(header));
      header.nLayers = header.nDoodadRefs = header.nMapObjRefs = 0;
      header.ofsHeight = header.ofsNormal = header.ofsLayer = header.ofsRefs = 0;
      header.ofsAlpha = header.sizeAlpha = header.ofsShadow = header.sizeShadow = 0;
      header.ofsSndEmitters = header.nSndEmitters = header.ofsLiquid = header.sizeLiquid = 0;
      header.ofsMCCV = 0;
      std::vector<std::uint8_t> payload(sizeof(header));
      std::memcpy(payload.data(), &header, sizeof(header));
      append(root, make_chunk(fourcc('M','C','N','K'), payload));
      append(tex0, make_chunk(fourcc('M','C','N','K'), {}));
      append(obj0, make_chunk(fourcc('M','C','N','K'), {}));
      ++count;
    }
    if (count != 256)
      throw std::runtime_error("New ADT must contain exactly 256 MCNK chunks.");
    return backing;
  }

  bool ShadowlandsADTCodec::saveFromLegacy(
    ShadowlandsADTBackingStore const& backing,
    std::vector<std::uint8_t> const& legacy_adt,
    RetailObjectTransfer::WmoSources const* wmo_sources,
    derived_save_policy derived, RetailShadowEdits const& shadowEdits,
    TextureParameterEdits const& textureParameters, SplitAdtSave::TileParts* staged,
    RetailObjectTransfer::ModelSources const* model_sources, RetailObjectTransfer::SaveResult* objectResult,
    RetailPredominantEdits const& predominantEdits, RetailNormalEdits const* normalEdits)
  {
    auto const* edits = Noggit::Application::NoggitApplication::instance()->clientData()->version() == BlizzardArchive::ClientVersion::RETAIL
      ? &shadowEdits : nullptr;
    auto const texture_paths = legacy_string_table(legacy_adt, fourcc('M','T','E','X'));
    RetailResourceSave::MaterialIds newMaterialIds;
    auto const texture_ids = resolve_file_ids(texture_paths, newMaterialIds);
    auto const& old_tex0 = backing.part(ShadowlandsADTPart::Tex0).bytes;
    auto const old_chunks = parse_chunks(old_tex0, "original TEX0");
    std::vector<std::uint32_t> old_texture_ids;
    if (auto const* mdid = find_chunk(old_chunks, fourcc('M','D','I','D')))
    {
      if (mdid->size % sizeof(std::uint32_t))
        throw std::runtime_error("Original TEX0 MDID is not uint32 aligned.");
      old_texture_ids.resize(mdid->size / sizeof(std::uint32_t));
      if (mdid->size)
        std::memcpy(old_texture_ids.data(), old_tex0.data() + mdid->payload, mdid->size);
    }
    auto* project = Noggit::Project::CurrentProject::get();
    bool const verifiedPredominantLayout = edits && project->ClientDatabase && RetailTerrainPatch::supportsPredominantRemap(project->buildId());
    TexturePaletteRemap const texture_remap{old_texture_ids, texture_ids, verifiedPredominantLayout};
    std::array<bool, 256> texShadowMaps{};
    std::array<PredominantSlotChanges, 256> slot_changes{};
    auto tex0 = rewrite_mcnks(old_tex0, legacy_adt, false, edits, texShadowMaps, edits ? &texture_remap : nullptr, &slot_changes);
    for (std::size_t i = 0; i < slot_changes.size(); ++i)
    {
      slot_changes[i].preserveNormals = edits && normalEdits && !(*normalEdits)[i];
      if (!predominantEdits[i]) continue;
      if (!verifiedPredominantLayout)
        throw std::runtime_error("Cannot serialize MPTX for an unverified build.");
      slot_changes[i].supported = true;
      slot_changes[i].liveFactors = predominantEdits[i];
    }
    auto root = rewrite_mcnks(backing.part(ShadowlandsADTPart::Root).bytes, legacy_adt, true, edits, texShadowMaps, nullptr, &slot_changes);
    auto obj0 = backing.part(ShadowlandsADTPart::Obj0).bytes;

    auto const legacy_chunks = parse_chunks(legacy_adt, "legacy ADT");
    for (auto const magic : {fourcc('M','H','2','O'), fourcc('M','F','B','O')})
    {
      if (auto const* replacement = find_chunk(legacy_chunks, magic))
        root = replace_top_level_chunk(root, magic, chunk_bytes(legacy_adt, *replacement));
    }
    // The legacy writer sorts the palette by filename. A ROOT-only edit (e.g. a
    // grass stroke) must not reorder MDID, reindex MCLY or drop unused records.
    bool keepNativeTextures = edits && newMaterialIds.empty()
      && std::ranges::all_of(slot_changes, &PredominantSlotChanges::layersPreserved)
      && std::ranges::all_of(shadowEdits, [](auto edit) { return edit == ShadowEdit::Preserve; });
    for (auto const magic : {fourcc('M','H','I','D'), fourcc('M','T','X','P')})
    {
      auto const* table = find_chunk(old_chunks, magic);
      bool const parameters = magic == fourcc('M','T','X','P');
      if (table || (parameters && !textureParameters.empty()))
      {
        std::vector<std::uint8_t> default_record(parameters ? 16 : 4, 0);
        if (parameters)
        {
          float const height_offset = 1.0f;
          std::memcpy(default_record.data() + 8, &height_offset, sizeof(height_offset));
        }
        auto records = remapTextureMetadata(old_texture_ids, texture_ids,
          table ? std::span<std::uint8_t const>(old_tex0.data() + table->payload, table->size)
                : std::span<std::uint8_t const>{}, default_record);
        if (parameters && !textureParameters.empty())
        {
          auto const before = records;
          applyTextureParameterEdits(records, texture_ids, textureParameters);
          keepNativeTextures = keepNativeTextures && table && records == before;
        }
        tex0 = replace_top_level_chunk(tex0, magic, make_chunk(magic, records));
      }
    }
    if (keepNativeTextures)
      tex0 = old_tex0;
    else
      tex0 = replace_top_level_chunk(
        tex0, fourcc('M','D','I','D'), make_chunk(fourcc('M','D','I','D'), uint32_payload(texture_ids)));

    auto const version = Noggit::Application::NoggitApplication::instance()->clientData()->version();
    bool const retail_objects = version == BlizzardArchive::ClientVersion::RETAIL
      || (version == BlizzardArchive::ClientVersion::FOREVER && backing.has(ShadowlandsADTPart::Obj1));
    if (retail_objects) RetailObjectTables::validate(obj0, false);
    auto const original_obj0 = obj0;
    bool const has_obj1 = backing.has(ShadowlandsADTPart::Obj1);
    auto const empty_obj1 = retail_objects && !has_obj1 ? empty_retail_obj1() : std::vector<std::uint8_t>{};
    auto const& original_obj1 = has_obj1 ? backing.part(ShadowlandsADTPart::Obj1).bytes : empty_obj1;
    auto const mddf = modern_placements<ENTRY_MDDF>(
      legacy_adt, fourcc('M','D','D','F'), fourcc('M','M','I','D'), fourcc('M','M','D','X'), obj0, model_sources,
      retail_objects ? std::function<bool(std::uint32_t)>{retail_model_id_verifier()} : nullptr);
    auto modf = modern_placements<ENTRY_MODF>(
      legacy_adt, fourcc('M','O','D','F'), fourcc('M','W','I','D'), fourcc('M','W','M','O'), obj0);
    bool wmo_metadata_changed = false;
    if (retail_objects && wmo_sources)
    {
      obj0 = primary_for_save(original_obj0, mddf, modf, *wmo_sources, !original_obj1.empty(),
                             &wmo_metadata_changed, model_sources);
      auto const table = RetailObjectTables::chunks(obj0);
      auto const entry = table.at("FDOM");
      modf.assign(obj0.begin() + entry.offset, obj0.begin() + entry.offset + entry.size);
    }
    bool const doodads_unchanged = same_placements<ENTRY_MDDF>(original_obj0, mddf, fourcc('M','D','D','F'));
    bool const wmos_unchanged = same_placements<ENTRY_MODF>(original_obj0, modf, fourcc('M','O','D','F'));
    bool const placements_unchanged = doodads_unchanged && wmos_unchanged
      && (!(retail_objects && wmo_sources) || obj0 == original_obj0);
    Log << "[ModernADT][Save] " << backing.source.root_path
        << ": M2 unchanged=" << doodads_unchanged << ", WMO unchanged=" << wmos_unchanged
        << ", preserving original objects=" << placements_unchanged << std::endl;
    std::vector<std::uint8_t> obj1;
    ModelLodSaveContext model_context{[&] { return load_model_lod_donors(backing.source.root_path); },{},!has_obj1};
    if (!original_obj1.empty())
      obj1 = obj1_for_save(original_obj0, original_obj1, mddf, modf,
        wmo_sources, wmo_metadata_changed, model_sources, retail_model_extent(), &model_context);
    if (!placements_unchanged)
    {
      obj0 = replace_top_level_chunk(
        obj0, fourcc('M','D','D','F'), make_chunk(fourcc('M','D','D','F'), mddf));
      obj0 = replace_top_level_chunk(
        obj0, fourcc('M','O','D','F'), make_chunk(fourcc('M','O','D','F'), modf));
      obj0 = rewrite_obj0_refs(obj0, legacy_adt,
                               mddf.size() / sizeof(ENTRY_MDDF),
                               modf.size() / sizeof(ENTRY_MODF));
    }

    if (retail_objects && !placements_unchanged && !wmo_sources)
      obj0 = RetailObjectTables::remap(original_obj0, obj0, false);
    validate_tex0_alpha_layout(tex0);

    std::vector<std::uint8_t> lod;
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> lod_reference_parts;
    bool const defer_lod = retail_objects && derived == derived_save_policy::defer;
    bool const lod_updated = prepare_lod_for_save(backing, root, obj1, lod, lod_reference_parts, derived);

    if (objectResult && retail_objects && (!placements_unchanged || original_obj1 != obj1))
    {
      RetailObjectTransfer::ModelSources old_models;
      auto const old_wmos = RetailObjectTransfer::readWmoSources(original_obj0, original_obj1, true, &old_models);
      objectResult->wmos = RetailObjectTransfer::readWmoSources(obj0, obj1, true, &objectResult->models);
      auto discard_unchanged = [](auto& saved, auto const& old) {
        std::erase_if(saved,[&](auto const& entry) {
          auto it = old.find(entry.first);
          return it != old.end() && it->second == entry.second;
        });
      };
      discard_unchanged(objectResult->wmos,old_wmos);
      discard_unchanged(objectResult->models,old_models);
    }
    for (auto const& warning : model_context.warnings)
    {
      auto const message = backing.source.root_path + ": " + warning;
      if (objectResult) objectResult->warnings.push_back(message);
      else Log << "[ModernADT][Save] " << message << std::endl;
    }
    for (auto const& change : slot_changes)
    {
      if (!change.collapsed_cells) continue;
      auto const message = backing.source.root_path + ": chunk (" + std::to_string(change.chunk_x) + ","
        + std::to_string(change.chunk_y) + "): " + std::to_string(change.collapsed_cells)
        + " MPTX dominant-material cell(s) fell back to slots 0-7 (Retail client cannot address slots above 7).";
      if (objectResult) objectResult->texture_warnings.push_back(message);
      Log << "[ModernADT][Save] " << message << std::endl;
    }

    // Stage the complete tile before replacing any project override.
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> parts;
    parts.emplace_back(backing.source.paths[part_index(ShadowlandsADTPart::Root)], std::move(root));
    parts.emplace_back(backing.source.paths[part_index(ShadowlandsADTPart::Tex0)], std::move(tex0));
    parts.emplace_back(backing.source.paths[part_index(ShadowlandsADTPart::Obj0)], std::move(obj0));
    if (has_obj1 || obj1 != empty_obj1)
      parts.emplace_back(backing.source.paths[part_index(ShadowlandsADTPart::Obj1)], std::move(obj1));
    if (!defer_lod && backing.has(ShadowlandsADTPart::Lod))
      parts.emplace_back(backing.source.paths[part_index(ShadowlandsADTPart::Lod)],
                         std::move(lod));
    for (auto& reference_part : lod_reference_parts)
      parts.push_back(std::move(reference_part));
    save_parts(backing.source.root_path, parts, staged, newMaterialIds);

    if (!staged)
      Log << "[ModernADT][Save] Saved split tile to the project override: "
          << backing.source.root_path << (defer_lod ? "; derived results deferred" : "") << std::endl;
    return lod_updated;
  }

  std::vector<std::uint8_t> ShadowlandsADTCodec::repairObjectLod(
    std::vector<std::uint8_t> const& original, std::vector<std::uint8_t> const& mddf,
    std::vector<std::uint8_t> const& modf,
    std::map<std::uint32_t, std::array<float, 6>> const& worldBounds)
  {
    return rewrite_obj1(original, mddf, modf, &worldBounds);
  }
}
