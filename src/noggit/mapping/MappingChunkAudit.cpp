// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/mapping/MappingChunkAudit.hpp>

#include <noggit/MapChunk.h>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/World.h>
#include <noggit/texture_set.hpp>

#include <QJsonArray>
#include <QJsonValue>
#include <QStringList>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Noggit::Mapping
{
  namespace
  {
    constexpr int maxTileCount = 16;
    constexpr int defaultTileLimit = 16;
    constexpr int maxFlaggedCount = 1024;
    constexpr int defaultFlaggedLimit = 256;
    constexpr int retailLayerLimit = 8;
    constexpr int chunksPerTile = 16 * 16;

    void checkFields(QJsonObject const& args, QStringList const& allowed)
    {
      for (auto it = args.begin(); it != args.end(); ++it)
        if (!allowed.contains(it.key()))
          throw std::invalid_argument(("Unexpected chunk audit argument: " + it.key()).toStdString());
    }

    double number(QJsonValue const& value, QString const& field, double low, double high)
    {
      auto const n = value.toDouble();
      if (!value.isDouble() || !std::isfinite(n) || n < low || n > high)
        throw std::invalid_argument((field + " must be a finite number between "
          + QString::number(low) + " and " + QString::number(high) + ".").toStdString());
      return n;
    }

    unsigned integer(QJsonObject const& args, QString const& field, unsigned low, unsigned high)
    {
      auto const n = number(args.value(field), field, low, high);
      if (std::trunc(n) != n)
        throw std::invalid_argument((field + " must be an integer.").toStdString());
      return static_cast<unsigned>(n);
    }

    unsigned tileCoordinate(QJsonValue const& value, QString const& field)
    {
      auto const n = number(value, field, 0, 63);
      if (std::trunc(n) != n)
        throw std::invalid_argument((field + " must be an integer.").toStdString());
      return static_cast<unsigned>(n);
    }

    TileIndex tileArgument(QJsonValue const& value, QString const& field)
    {
      auto const pair = value.toArray();
      if (pair.size() != 2)
        throw std::invalid_argument((field + " must be an [x,z] tile index.").toStdString());
      return TileIndex(static_cast<std::size_t>(tileCoordinate(pair[0], field + ".x")),
                       static_cast<std::size_t>(tileCoordinate(pair[1], field + ".z")));
    }

    MapTile* residentTile(World& world, TileIndex const& index)
    {
      auto* tile = world.mapIndex.getTile(index);
      if (!tile || !tile->finishedLoading() || tile->loading_failed())
        throw std::runtime_error(QString("Tile [%1,%2] is not resident.").arg(index.x).arg(index.z).toStdString());
      return tile;
    }

    std::vector<MapTile*> residentTiles(World& world, QJsonObject const& args)
    {
      std::vector<MapTile*> tiles;
      std::set<std::pair<std::size_t, std::size_t>> seen;
      if (args.contains("tiles"))
      {
        if (args.contains("tile_limit"))
          throw std::invalid_argument("Pass either tiles or tile_limit, not both.");
        auto const values = args["tiles"].toArray();
        if (values.isEmpty() || values.size() > maxTileCount)
          throw std::invalid_argument("tiles must list 1-16 [x,z] resident tile indices.");
        for (auto value : values)
        {
          auto const index = tileArgument(value, "tiles");
          if (!seen.emplace(index.x, index.z).second) continue;
          tiles.push_back(residentTile(world, index));
        }
      }
      else
      {
        auto const limit = args.contains("tile_limit")
          ? integer(args, "tile_limit", 1, maxTileCount)
          : static_cast<unsigned>(defaultTileLimit);
        for (auto* tile : world.mapIndex.loaded_tiles())
        {
          if (!tile || tile->loading_failed()) continue;
          if (!seen.emplace(tile->index.x, tile->index.z).second) continue;
          tiles.push_back(tile);
          if (tiles.size() >= limit) break;
        }
      }
      if (tiles.empty())
        throw std::runtime_error("No resident terrain tile matched the request.");
      return tiles;
    }

    struct ChunkFlag
    {
      int tile_x = 0;
      int tile_z = 0;
      int chunk_x = 0;
      int chunk_z = 0;
      int coarse_holes = 0;
      int hole_cells = 0;
      int layers = 0;
      char const* empty_reason = "";
    };

    struct AuditLists
    {
      std::vector<ChunkFlag> holes;
      std::vector<ChunkFlag> impass;
      std::vector<ChunkFlag> empty;
      std::vector<ChunkFlag> over_8;
    };

    struct TileAudit
    {
      int tile_x = 0;
      int tile_z = 0;
      int chunks = 0;
      int hole_chunks = 0;
      int hole_cells = 0;
      int impass_chunks = 0;
      int empty_chunks = 0;
      int over_8_chunks = 0;
      int flagged_chunks = 0;
      int max_layers = 0;
      int has_mcsh_chunks = 0;
      int has_mccv_chunks = 0;
      int do_not_fix_alpha_map_chunks = 0;
    };

    int popcountCells(std::uint64_t mask)
    {
      return static_cast<int>(std::popcount(mask));
    }

    TileAudit scanTile(MapTile& tile, AuditLists& lists)
    {
      TileAudit audit;
      audit.tile_x = static_cast<int>(tile.index.x);
      audit.tile_z = static_cast<int>(tile.index.z);
      audit.chunks = chunksPerTile;

      for (int chunk_z = 0; chunk_z < 16; ++chunk_z)
      {
        for (int chunk_x = 0; chunk_x < 16; ++chunk_x)
        {
          ChunkFlag flag;
          flag.tile_x = audit.tile_x;
          flag.tile_z = audit.tile_z;
          flag.chunk_x = chunk_x;
          flag.chunk_z = chunk_z;

          auto* chunk = tile.getChunk(static_cast<unsigned>(chunk_x), static_cast<unsigned>(chunk_z));
          if (!chunk)
          {
            flag.empty_reason = "missing_chunk";
            ++audit.empty_chunks;
            ++audit.flagged_chunks;
            lists.empty.push_back(flag);
            continue;
          }

          // Holes: the coarse 4x4 MCNK mask and the 8x8 high-res mask the
          // client actually cuts the surface with.
          auto const high_res_holes = chunk->getHighResHoleMask();
          auto const coarse_holes = static_cast<int>(static_cast<std::uint16_t>(chunk->holes));
          auto const hole_cells = popcountCells(high_res_holes);
          bool const has_holes = coarse_holes != 0 || high_res_holes != 0;
          if (has_holes)
          {
            flag.coarse_holes = coarse_holes;
            flag.hole_cells = hole_cells;
            ++audit.hole_chunks;
            audit.hole_cells += hole_cells;
            lists.holes.push_back(flag);
          }

          // Impassable terrain flag.
          bool const impassable = chunk->header_flags.flags.impass != 0;
          if (impassable)
          {
            ++audit.impass_chunks;
            lists.impass.push_back(flag);
          }

          // Terrain materials: a missing/empty texture set renders untextured.
          auto const layers = chunk->texture_set ? static_cast<int>(chunk->texture_set->num()) : 0;
          flag.layers = layers;
          bool const empty = !chunk->texture_set || layers == 0;
          if (empty)
          {
            flag.empty_reason = chunk->texture_set ? "zero_layers" : "no_texture_set";
            ++audit.empty_chunks;
            lists.empty.push_back(flag);
          }
          else
          {
            audit.max_layers = std::max(audit.max_layers, layers);
          }

          // The Retail client renders at most eight terrain layers per chunk.
          if (layers > retailLayerLimit)
          {
            ++audit.over_8_chunks;
            lists.over_8.push_back(flag);
          }

          if (chunk->header_flags.flags.has_mcsh != 0) ++audit.has_mcsh_chunks;
          if (chunk->header_flags.flags.has_mccv != 0) ++audit.has_mccv_chunks;
          if (chunk->header_flags.flags.do_not_fix_alpha_map != 0) ++audit.do_not_fix_alpha_map_chunks;

          if (has_holes || impassable || empty || layers > retailLayerLimit) ++audit.flagged_chunks;
        }
      }
      return audit;
    }

    void add(TileAudit& total, TileAudit const& part)
    {
      total.chunks += part.chunks;
      total.hole_chunks += part.hole_chunks;
      total.hole_cells += part.hole_cells;
      total.impass_chunks += part.impass_chunks;
      total.empty_chunks += part.empty_chunks;
      total.over_8_chunks += part.over_8_chunks;
      total.flagged_chunks += part.flagged_chunks;
      total.max_layers = std::max(total.max_layers, part.max_layers);
      total.has_mcsh_chunks += part.has_mcsh_chunks;
      total.has_mccv_chunks += part.has_mccv_chunks;
      total.do_not_fix_alpha_map_chunks += part.do_not_fix_alpha_map_chunks;
    }

    QJsonObject flagJson(ChunkFlag const& flag)
    {
      return {{"tile", QJsonArray{flag.tile_x, flag.tile_z}},
              {"chunk", QJsonArray{flag.chunk_x, flag.chunk_z}}};
    }

    template<typename Decorate>
    QJsonArray cappedList(std::vector<ChunkFlag> const& values, unsigned limit, Decorate&& decorate)
    {
      auto const count = std::min(values.size(), static_cast<std::size_t>(limit));
      QJsonArray result;
      for (std::size_t i = 0; i < count; ++i)
      {
        auto record = flagJson(values[i]);
        decorate(record, values[i]);
        result.append(record);
      }
      return result;
    }

    QJsonObject tileJson(TileAudit const& audit)
    {
      return {{"tile", QJsonArray{audit.tile_x, audit.tile_z}},
              {"chunks", audit.chunks},
              {"hole_chunks", audit.hole_chunks},
              {"hole_cells", audit.hole_cells},
              {"impass_chunks", audit.impass_chunks},
              {"empty_chunks", audit.empty_chunks},
              {"over_8_chunks", audit.over_8_chunks},
              {"flagged_chunks", audit.flagged_chunks},
              {"max_layers", audit.max_layers},
              {"has_mcsh_chunks", audit.has_mcsh_chunks},
              {"has_mccv_chunks", audit.has_mccv_chunks},
              {"do_not_fix_alpha_map_chunks", audit.do_not_fix_alpha_map_chunks}};
    }
  }

  QJsonObject chunkAuditCommand(MapView& view, QString const& name, QJsonObject const& args)
  {
    if (name != "inspect_chunk_visibility")
      throw std::invalid_argument("Unknown chunk audit command.");
    checkFields(args, {"tiles", "tile_limit", "max_flagged"});

    auto* world = view.getWorld();
    if (!world) throw std::runtime_error("No map is open.");

    auto const tiles = residentTiles(*world, args);
    auto const flagged_limit = args.contains("max_flagged")
      ? integer(args, "max_flagged", 1, static_cast<unsigned>(maxFlaggedCount))
      : static_cast<unsigned>(defaultFlaggedLimit);

    AuditLists lists;
    std::vector<TileAudit> tile_audits;
    tile_audits.reserve(tiles.size());
    TileAudit totals;
    for (auto* tile : tiles)
    {
      tile_audits.push_back(scanTile(*tile, lists));
      add(totals, tile_audits.back());
    }

    QJsonArray tile_summaries;
    QJsonArray tile_indices;
    for (auto const& audit : tile_audits)
    {
      tile_summaries.append(tileJson(audit));
      tile_indices.append(QJsonArray{audit.tile_x, audit.tile_z});
    }

    QJsonArray truncated;
    if (lists.holes.size() > flagged_limit) truncated.append("hole_chunks");
    if (lists.impass.size() > flagged_limit) truncated.append("impass_chunks");
    if (lists.empty.size() > flagged_limit) truncated.append("empty_chunks");
    if (lists.over_8.size() > flagged_limit) truncated.append("over_8_chunks");

    return {{"map", QString::fromStdString(world->basename)},
            {"tiles", tile_summaries},
            {"tile_indices", tile_indices},
            {"summary", QJsonObject{{"tiles", static_cast<int>(tile_audits.size())},
                                    {"chunks", totals.chunks},
                                    {"hole_chunks", totals.hole_chunks},
                                    {"hole_cells", totals.hole_cells},
                                    {"impass_chunks", totals.impass_chunks},
                                    {"empty_chunks", totals.empty_chunks},
                                    {"over_8_chunks", totals.over_8_chunks},
                                    {"flagged_chunks", totals.flagged_chunks},
                                    {"max_layers", totals.max_layers},
                                    {"has_mcsh_chunks", totals.has_mcsh_chunks},
                                    {"has_mccv_chunks", totals.has_mccv_chunks},
                                    {"do_not_fix_alpha_map_chunks", totals.do_not_fix_alpha_map_chunks}}},
            {"hole_chunks", cappedList(lists.holes, flagged_limit,
               [](QJsonObject& record, ChunkFlag const& flag)
               {
                 record["holes"] = flag.coarse_holes;
                 record["hole_cells"] = flag.hole_cells;
               })},
            {"impass_chunks", cappedList(lists.impass, flagged_limit,
               [](QJsonObject&, ChunkFlag const&) {})},
            {"empty_chunks", cappedList(lists.empty, flagged_limit,
               [](QJsonObject& record, ChunkFlag const& flag)
               {
                 record["reason"] = QString::fromLatin1(flag.empty_reason);
               })},
            {"over_8_chunks", cappedList(lists.over_8, flagged_limit,
               [](QJsonObject& record, ChunkFlag const& flag)
               {
                 record["layers"] = flag.layers;
               })},
            {"max_flagged", static_cast<int>(flagged_limit)},
            {"truncated_lists", truncated}};
  }
}
