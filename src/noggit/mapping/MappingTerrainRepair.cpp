// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/mapping/MappingTerrainRepair.hpp>

#include <noggit/ActionManager.hpp>
#include <noggit/MapChunk.h>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/World.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
  constexpr int maxChunkScope = 512;
  constexpr int maxSeamTiles = 4;
  // MCNK holes only use the low 4x4 coarse mask; anything above it is padding.
  constexpr unsigned coarseHoleMask = 0xFFFFu;

  double number(QJsonValue const& value, QString const& field, double low, double high)
  {
    auto n = value.toDouble();
    if (!value.isDouble() || !std::isfinite(n) || n < low || n > high)
      throw std::runtime_error(QString("%1 must be a finite number between %2 and %3.")
        .arg(field).arg(low).arg(high).toStdString());
    return n;
  }

  unsigned integer(QJsonObject const& args, QString const& field, unsigned low, unsigned high)
  {
    auto n = number(args.value(field), field, low, high);
    if (std::trunc(n) != n)
      throw std::runtime_error((field + " must be an integer.").toStdString());
    return static_cast<unsigned>(n);
  }

  bool booleanField(QJsonObject const& args, QString const& field, bool fallback)
  {
    if (!args.contains(field)) return fallback;
    if (!args.value(field).isBool())
      throw std::runtime_error((field + " must be a boolean.").toStdString());
    return args.value(field).toBool();
  }

  bool previewRequested(QJsonObject const& args)
  {
    return booleanField(args, "preview", true);
  }

  QJsonArray tileJson(TileIndex const& index) { return {int(index.x), int(index.z)}; }

  TileIndex tileArgument(QJsonValue const& value, unsigned limit = 63)
  {
    auto pair = value.toArray();
    if (pair.size() != 2) throw std::runtime_error("Expected an [x,z] index.");
    return {integer({{"x", pair[0]}}, "x", 0, limit), integer({{"z", pair[1]}}, "z", 0, limit)};
  }

  MapTile& loadedTile(World& world, TileIndex const& tile)
  {
    auto* loaded = world.mapIndex.getTile(tile);
    if (!loaded || !loaded->finishedLoading() || loaded->loading_failed())
      throw std::runtime_error(QString("Tile [%1,%2] is not loaded.").arg(tile.x).arg(tile.z).toStdString());
    return *loaded;
  }

  struct ChunkRef
  {
    MapTile* tile = nullptr;
    MapChunk* chunk = nullptr;
  };

  // Shared tiles/chunks scope parser for edit_holes and edit_impass. Exactly one
  // of tiles or chunks is used; a whole-tile scope is capped at 512 chunks.
  std::vector<ChunkRef> resolveChunkScope(World& world, QJsonObject const& args)
  {
    std::vector<ChunkRef> result;
    std::set<std::tuple<std::size_t, std::size_t, int, int>> seen;
    auto add = [&](MapTile& tile, int cx, int cz)
    {
      auto* chunk = tile.getChunk(unsigned(cx), unsigned(cz));
      if (!chunk)
        throw std::runtime_error(QString("Tile [%1,%2] has no chunk [%3,%4].")
          .arg(tile.index.x).arg(tile.index.z).arg(cx).arg(cz).toStdString());
      if (!seen.emplace(tile.index.x, tile.index.z, cx, cz).second) return;
      result.push_back({&tile, chunk});
    };

    if (args.contains("chunks"))
    {
      auto const values = args["chunks"].toArray();
      if (values.isEmpty() || values.size() > maxChunkScope)
        throw std::runtime_error("Expected 1-512 chunk records.");
      for (auto value : values)
      {
        if (!value.isObject()) throw std::runtime_error("Each chunk record must be an object.");
        auto record = value.toObject();
        if (!record.contains("tile") || !record.contains("chunk"))
          throw std::runtime_error("Each chunk record needs tile and chunk [x,z] indices.");
        auto tile = tileArgument(record["tile"]);
        auto chunk = tileArgument(record["chunk"], 15);
        add(loadedTile(world, tile), int(chunk.x), int(chunk.z));
      }
    }
    else if (args.contains("tiles"))
    {
      auto const values = args["tiles"].toArray();
      if (values.isEmpty() || values.size() > 16)
        throw std::runtime_error("Expected 1-16 [x,z] tile indices.");
      std::vector<MapTile*> tiles;
      std::set<std::pair<std::size_t, std::size_t>> seen_tiles;
      for (auto value : values)
      {
        auto index = tileArgument(value);
        if (!seen_tiles.emplace(index.x, index.z).second) continue;
        tiles.push_back(&loadedTile(world, index));
      }
      if (tiles.size() * 256 > std::size_t(maxChunkScope))
        throw std::runtime_error("A whole-tile scope is limited to 2 tiles (512 chunks). "
                                 "Pass chunks for larger regions.");
      for (auto* tile : tiles)
        for (int cz = 0; cz < 16; ++cz)
          for (int cx = 0; cx < 16; ++cx)
            add(*tile, cx, cz);
    }
    else throw std::runtime_error("Provide tiles or chunks for the edit scope.");

    if (result.empty()) throw std::runtime_error("The edit scope is empty.");
    if (result.size() > std::size_t(maxChunkScope))
      throw std::runtime_error("The edit scope exceeds 512 chunks.");
    return result;
  }

  QJsonArray tilesJson(std::set<std::pair<std::size_t, std::size_t>> const& tiles)
  {
    QJsonArray result;
    for (auto const& [x, z] : tiles)
      result.append(QJsonArray{int(x), int(z)});
    return result;
  }

  // One undo step: beginAction on construction, finish() (which snapshots the
  // post state) on destruction.
  struct Edit
  {
    explicit Edit(MapView& view, int flags)
    {
      if (NOGGIT_CUR_ACTION)
        throw std::runtime_error("Finish the active editor action before editing the map.");
      NOGGIT_ACTION_MGR->beginAction(&view, flags);
    }
    ~Edit() { NOGGIT_ACTION_MGR->endAction(); }
  };

  int bitCount(unsigned value)
  {
    int count = 0;
    while (value)
    {
      value &= value - 1;
      ++count;
    }
    return count;
  }

  // ---------------------------------------------------------------------
  // edit_holes
  // ---------------------------------------------------------------------

  struct HoleTarget
  {
    MapTile* tile = nullptr;
    MapChunk* chunk = nullptr;
    unsigned before = 0;
    unsigned after = 0;
  };

  // Coarse 4x4 cells are addressed as [x,z] with the low bit pair index
  // z * 4 + x, matching MapChunk::isHole(x, z).
  unsigned holeCells(QJsonObject const& args)
  {
    if (!args.contains("cells")) return coarseHoleMask;
    auto const values = args["cells"].toArray();
    if (values.isEmpty() || values.size() > 16)
      throw std::runtime_error("Expected 1-16 coarse hole cells.");
    unsigned mask = 0;
    for (auto value : values)
    {
      auto cell = value.toArray();
      if (cell.size() != 2) throw std::runtime_error("Expected [x,z] coarse hole cells.");
      auto x = integer({{"x", cell[0]}}, "x", 0, 3);
      auto z = integer({{"z", cell[1]}}, "z", 0, 3);
      mask |= 1u << (z * 4 + x);
    }
    return mask;
  }

  QJsonObject editHoles(MapView& view, QJsonObject const& args)
  {
    auto& world = *view.getWorld();
    bool const preview = previewRequested(args);
    if (!args.contains("hole") || !args.value("hole").isBool())
      throw std::runtime_error("Pass hole=true to cut holes or hole=false to fill them.");
    bool const hole = args.value("hole").toBool();
    bool const cells_mode = args.contains("cells");
    unsigned const mask = holeCells(args);

    auto const scope = resolveChunkScope(world, args);

    std::vector<HoleTarget> targets;
    std::set<std::pair<std::size_t, std::size_t>> tiles;
    int changed_cells = 0;
    for (auto const& entry : scope)
    {
      HoleTarget target;
      target.tile = entry.tile;
      target.chunk = entry.chunk;
      target.before = unsigned(entry.chunk->holes) & coarseHoleMask;
      target.after = (hole ? (target.before | mask) : (target.before & ~mask)) & coarseHoleMask;
      tiles.insert({entry.tile->index.x, entry.tile->index.z});
      changed_cells += bitCount(target.before ^ target.after);
      targets.push_back(target);
    }

    int changed_chunks = 0;
    for (auto const& target : targets)
      if (target.before != target.after) ++changed_chunks;

    bool const applied = !preview && changed_cells > 0;
    if (applied)
    {
      Edit action(view, Noggit::ActionFlags::eCHUNKS_HOLES);
      for (auto const& target : targets)
      {
        if (target.before == target.after) continue;
        NOGGIT_CUR_ACTION->registerChunkHoleChange(target.chunk);
        target.chunk->holes = int(target.after);
        target.chunk->registerChunkUpdate(ChunkUpdateFlags::HOLES);
        if (target.tile) target.tile->changed = true;
      }
      view.update();
    }

    QJsonArray detail;
    for (auto const& target : targets)
    {
      if (target.before == target.after) continue;
      detail.append(QJsonObject{{"tile", tileJson(target.tile->index)},
                                {"chunk", QJsonArray{target.chunk->px, target.chunk->py}},
                                {"before", int(target.before)},
                                {"after", int(target.after)},
                                {"changed_cells", bitCount(target.before ^ target.after)}});
    }

    return {{"applied", applied},
            {"hole", hole},
            {"mode", cells_mode ? "cells" : "chunks"},
            {"tiles", tilesJson(tiles)},
            {"chunks", int(scope.size())},
            {"changed_chunks", changed_chunks},
            {"changed_cells", changed_cells},
            {"detail", detail}};
  }

  // ---------------------------------------------------------------------
  // edit_impass
  // ---------------------------------------------------------------------

  struct ImpassTarget
  {
    MapTile* tile = nullptr;
    MapChunk* chunk = nullptr;
    bool before = false;
    bool after = false;
  };

  QJsonObject editImpass(MapView& view, QJsonObject const& args)
  {
    auto& world = *view.getWorld();
    bool const preview = previewRequested(args);
    if (!args.contains("impass") || !args.value("impass").isBool())
      throw std::runtime_error("Pass impass=true to block a chunk or impass=false to clear the MCNK flag.");
    bool const impass = args.value("impass").toBool();

    auto const scope = resolveChunkScope(world, args);

    std::vector<ImpassTarget> targets;
    std::set<std::pair<std::size_t, std::size_t>> tiles;
    int changed_chunks = 0;
    for (auto const& entry : scope)
    {
      ImpassTarget target;
      target.tile = entry.tile;
      target.chunk = entry.chunk;
      target.before = entry.chunk->header_flags.flags.impass != 0;
      target.after = impass;
      tiles.insert({entry.tile->index.x, entry.tile->index.z});
      if (target.before != target.after) ++changed_chunks;
      targets.push_back(target);
    }

    bool const applied = !preview && changed_chunks > 0;
    if (applied)
    {
      Edit action(view, Noggit::ActionFlags::eCHUNKS_FLAGS);
      for (auto const& target : targets)
      {
        if (target.before == target.after) continue;
        NOGGIT_CUR_ACTION->registerChunkFlagChange(target.chunk);
        target.chunk->header_flags.flags.impass = impass ? 1u : 0u;
        target.chunk->registerChunkUpdate(ChunkUpdateFlags::FLAGS);
        if (target.tile) target.tile->changed = true;
      }
      view.update();
    }

    QJsonArray detail;
    for (auto const& target : targets)
    {
      if (target.before == target.after) continue;
      detail.append(QJsonObject{{"tile", tileJson(target.tile->index)},
                                {"chunk", QJsonArray{target.chunk->px, target.chunk->py}},
                                {"before", target.before},
                                {"after", target.after}});
    }

    return {{"applied", applied},
            {"impass", impass},
            {"tiles", tilesJson(tiles)},
            {"chunks", int(scope.size())},
            {"changed_chunks", changed_chunks},
            {"detail", detail}};
  }

  // ---------------------------------------------------------------------
  // stitch_terrain_seams
  // ---------------------------------------------------------------------

  // MCVT border vertices on the 9x9 outer grid. getVertexInternal() uses
  // index 17 * (row / 2) + column, so the four chunk edges are:
  //   min x (column 0): 17 * r
  //   max x (column 8): 17 * r + 8
  //   min z (row 0):    i
  //   max z (row 16):   136 + i
  // The +x neighbour's min-x column and the +z neighbour's min-z row line up
  // with this chunk's max-x column and max-z row for r/i = 0..8 respectively.
  constexpr int borderVertexCount = 9;

  int minXBorderVertex(int along) { return along * 17; }
  int maxXBorderVertex(int along) { return along * 17 + 8; }
  int minZBorderVertex(int along) { return along; }
  int maxZBorderVertex(int along) { return 136 + along; }

  struct SeamVertexPair
  {
    MapChunk* first = nullptr;
    int first_vertex = 0;
    MapChunk* second = nullptr;
    int second_vertex = 0;
    double delta = 0.;
  };

  struct SeamScan
  {
    std::vector<SeamVertexPair> pairs;
    int compared = 0;
  };

  void addSeamPair(SeamScan& scan, MapChunk* first, int first_vertex,
                   MapChunk* second, int second_vertex, double threshold)
  {
    ++scan.compared;
    double const delta = std::abs(double(first->mVertices[first_vertex].y)
                                - double(second->mVertices[second_vertex].y));
    if (!std::isfinite(delta) || !(delta > threshold)) return;
    scan.pairs.push_back({first, first_vertex, second, second_vertex, delta});
  }

  // Scans the max-x and max-z edge of every chunk in the selected tiles. Every
  // adjacent chunk pair is visited exactly once: either both chunks are in the
  // same tile, or the neighbour is the matching chunk of the next selected tile
  // on the +x or +z side. Other tile borders are left alone.
  SeamScan findSeamPairs(std::vector<MapTile*> const& tiles, double threshold)
  {
    std::map<std::pair<std::size_t, std::size_t>, MapTile*> selected;
    for (auto* tile : tiles) selected.emplace(std::make_pair(tile->index.x, tile->index.z), tile);

    auto neighbourTile = [&selected](std::size_t x, std::size_t z) -> MapTile*
    {
      auto const found = selected.find({x, z});
      return found == selected.end() ? nullptr : found->second;
    };

    SeamScan scan;
    for (auto* tile : tiles)
    {
      for (int py = 0; py < 16; ++py)
      {
        for (int px = 0; px < 16; ++px)
        {
          auto* chunk = tile->getChunk(unsigned(px), unsigned(py));
          if (!chunk) continue;

          MapChunk* east = px < 15 ? tile->getChunk(unsigned(px + 1), unsigned(py)) : nullptr;
          if (!east)
            if (auto* next = neighbourTile(tile->index.x + 1, tile->index.z))
              east = next->getChunk(0, unsigned(py));
          if (east)
            for (int r = 0; r < borderVertexCount; ++r)
              addSeamPair(scan, chunk, maxXBorderVertex(r), east, minXBorderVertex(r), threshold);

          MapChunk* south = py < 15 ? tile->getChunk(unsigned(px), unsigned(py + 1)) : nullptr;
          if (!south)
            if (auto* next = neighbourTile(tile->index.x, tile->index.z + 1))
              south = next->getChunk(unsigned(px), 0);
          if (south)
            for (int i = 0; i < borderVertexCount; ++i)
              addSeamPair(scan, chunk, maxZBorderVertex(i), south, minZBorderVertex(i), threshold);
        }
      }
    }
    return scan;
  }

  std::vector<MapTile*> resolveSeamTiles(World& world, QJsonObject const& args)
  {
    if (!args.contains("tiles"))
      throw std::runtime_error("Provide 1-4 resident [x,z] tile indices.");
    auto const values = args["tiles"].toArray();
    if (values.isEmpty() || values.size() > maxSeamTiles)
      throw std::runtime_error("Expected 1-4 [x,z] tile indices.");
    std::vector<MapTile*> tiles;
    std::set<std::pair<std::size_t, std::size_t>> seen;
    for (auto value : values)
    {
      auto index = tileArgument(value);
      if (!seen.emplace(index.x, index.z).second) continue;
      tiles.push_back(&loadedTile(world, index));
    }
    if (tiles.empty()) throw std::runtime_error("No resident terrain tile matched the request.");
    return tiles;
  }

  QJsonObject stitchTerrainSeams(MapView& view, QJsonObject const& args)
  {
    auto& world = *view.getWorld();
    bool const preview = previewRequested(args);
    double const threshold = args.contains("threshold")
      ? number(args.value("threshold"), "threshold", 0., 100000.)
      : 0.05;

    auto const tiles = resolveSeamTiles(world, args);
    SeamScan const scan = findSeamPairs(tiles, threshold);

    double max_delta = 0.;
    double total_delta = 0.;
    std::set<std::pair<std::size_t, std::size_t>> changed_tiles;
    std::vector<MapChunk*> changed_chunks;
    std::set<MapChunk*> registered;
    for (auto const& pair : scan.pairs)
    {
      max_delta = std::max(max_delta, pair.delta);
      total_delta += pair.delta;
      if (registered.insert(pair.first).second) changed_chunks.push_back(pair.first);
      if (registered.insert(pair.second).second) changed_chunks.push_back(pair.second);
      if (auto* mt = pair.first->mt) changed_tiles.insert({mt->index.x, mt->index.z});
      if (auto* mt = pair.second->mt) changed_tiles.insert({mt->index.x, mt->index.z});
    }
    double const mean_delta = scan.pairs.empty() ? 0. : total_delta / double(scan.pairs.size());

    bool const applied = !preview && !scan.pairs.empty();
    if (applied)
    {
      Edit action(view, Noggit::ActionFlags::eCHUNKS_TERRAIN);
      for (auto const& pair : scan.pairs)
      {
        // Snapshot the untouched heights before the first mutation of a chunk.
        NOGGIT_CUR_ACTION->registerChunkTerrainChange(pair.first);
        NOGGIT_CUR_ACTION->registerChunkTerrainChange(pair.second);
        float const height = (pair.first->mVertices[pair.first_vertex].y
                            + pair.second->mVertices[pair.second_vertex].y) * 0.5f;
        pair.first->mVertices[pair.first_vertex].y = height;
        pair.second->mVertices[pair.second_vertex].y = height;
        pair.first->registerChunkUpdate(ChunkUpdateFlags::VERTEX);
        pair.second->registerChunkUpdate(ChunkUpdateFlags::VERTEX);
      }
      // Second pass: all shared edges now hold the same heights, so every
      // touched chunk can rebuild its normals from the stitched neighbourhood.
      for (auto* chunk : changed_chunks)
      {
        chunk->recalcNorms();
        if (chunk->mt) chunk->mt->changed = true;
      }
      view.update();
    }

    QJsonArray tile_list;
    for (auto* tile : tiles) tile_list.append(tileJson(tile->index));

    return {{"applied", applied},
            {"threshold", threshold},
            {"tiles", tile_list},
            {"changed_tiles", tilesJson(changed_tiles)},
            {"border_pairs", scan.compared},
            {"differing_pairs", int(scan.pairs.size())},
            {"changed_chunks", int(changed_chunks.size())},
            {"max_delta", max_delta},
            {"mean_delta", mean_delta}};
  }
}

QJsonObject Noggit::Mapping::terrainRepairCommand(MapView& view, QString const& name, QJsonObject const& args)
{
  if (name == "edit_holes") return editHoles(view, args);
  if (name == "edit_impass") return editImpass(view, args);
  if (name == "stitch_terrain_seams") return stitchTerrainSeams(view, args);
  throw std::runtime_error("Unknown terrain repair mapping tool.");
}
