// This file is part of Noggit3, licensed under GNU General Public License (version 3).
//
// Water diagnostics and region water editing for the mapping MCP endpoint.
//
// All tools work on the editor's MH2O data model:
//
//   MapTile::Water (TileWater)
//     -> ChunkWater                       per 8x8-cell MapChunk (16x16 per tile)
//        -> std::vector<liquid_layer>     one per MH2O layer
//           -> 9x9 vertex grid, 8x8 subchunk coverage bitmask, cached min/max
//
// The editor only exposes coarse-grained helpers for this data, so the batched
// operations below mutate the layers directly (and refresh the caches through
// the public paint/crop entry points) while the endpoint keeps the usual
// preview -> operation_id -> apply handshake. Every touched chunk is registered
// with Action::registerChunkLiquidChange() before the first write, which gives
// the whole batch a single eCHUNKS_WATER undo step.

#include <noggit/mapping/MappingWaterTools.hpp>

#include <noggit/ActionManager.hpp>
#include <noggit/ChunkWater.hpp>
#include <noggit/MapChunk.h>
#include <noggit/MapHeaders.h>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/Misc.h>
#include <noggit/TileWater.hpp>
#include <noggit/World.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/liquid_layer.hpp>

#include <ClientData.hpp>

#include <math/trig.hpp>

#include <glm/vec3.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
  constexpr int maxChunkScope = 512;
  constexpr unsigned maxInspectTiles = 16;
  constexpr unsigned maxEditTiles = 16; // hard cap from the other batch tools
  constexpr double maxCoordinate = 100000.;

  using WaterLayers = std::vector<liquid_layer>;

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

  bool previewRequested(QJsonObject const& args) { return booleanField(args, "preview", true); }

  void checkFields(QJsonObject const& args, QStringList const& allowed)
  {
    for (auto it = args.begin(); it != args.end(); ++it)
      if (!allowed.contains(it.key()))
        throw std::runtime_error(("Unexpected water tool argument: " + it.key()).toStdString());
  }

  QJsonArray tileJson(TileIndex const& index) { return {int(index.x), int(index.z)}; }
  QJsonArray tileJson(MapTile const& tile) { return tileJson(tile.index); }

  QJsonArray tileJson(std::pair<std::size_t, std::size_t> const& tile)
  {
    return {int(tile.first), int(tile.second)};
  }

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

  // `tiles` from the request, or the first `maximum` resident tiles when the
  // request does not scope the inspection. Identical tiles are de-duplicated and
  // explicit requests keep the caller order; resident scans are sorted by index
  // so repeated inspections return a stable list.
  std::vector<MapTile*> requestTiles(World& world, QJsonObject const& args, unsigned maximum)
  {
    std::vector<MapTile*> result;
    if (args.contains("tiles"))
    {
      auto const values = args["tiles"].toArray();
      if (values.isEmpty() || values.size() > int(maximum))
        throw std::runtime_error(QString("Expected 1-%1 [x,z] tile indices.").arg(maximum).toStdString());
      std::set<std::pair<std::size_t, std::size_t>> seen;
      for (auto value : values)
      {
        auto index = tileArgument(value);
        if (!seen.emplace(index.x, index.z).second) continue;
        result.push_back(&loadedTile(world, index));
      }
    }
    else
    {
      for (auto* tile : world.mapIndex.loaded_tiles())
      {
        if (!tile || !tile->finishedLoading() || tile->loading_failed()) continue;
        result.push_back(tile);
        if (result.size() >= maximum) break;
      }
      std::sort(result.begin(), result.end(), [](MapTile const* a, MapTile const* b) {
        return a->index.x == b->index.x ? a->index.z < b->index.z : a->index.x < b->index.x;
      });
    }
    if (result.empty()) throw std::runtime_error("No resident terrain tile matched the request.");
    return result;
  }

  std::vector<MapTile*> editTiles(World& world, QJsonObject const& args)
  {
    auto const values = args["tiles"].toArray();
    if (values.isEmpty() || values.size() > int(maxEditTiles))
      throw std::runtime_error(QString("Expected 1-%1 [x,z] tile indices.").arg(maxEditTiles).toStdString());
    std::vector<MapTile*> result;
    std::set<std::pair<std::size_t, std::size_t>> seen;
    for (auto value : values)
    {
      auto index = tileArgument(value);
      if (!seen.emplace(index.x, index.z).second) continue;
      result.push_back(&loadedTile(world, index));
    }
    return result;
  }

  // Mirrors the chunk scope of the other batch tools: either explicit chunk
  // records or whole tiles, never more than 512 chunks in one undo step.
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
      auto tiles = editTiles(world, args);
      if (tiles.size() * 256 > std::size_t(maxChunkScope))
        throw std::runtime_error("A whole-tile scope is limited to 2 tiles (512 chunks). "
                                 "Pass chunks for larger regions.");
      for (auto* tile : tiles)
        for (int cz = 0; cz < 16; ++cz)
          for (int cx = 0; cx < 16; ++cx)
            add(*tile, cx, cz);
    }
    else
    {
      throw std::runtime_error("Provide tiles or chunks for the edit scope.");
    }

    if (result.empty()) throw std::runtime_error("The edit scope is empty.");
    if (result.size() > std::size_t(maxChunkScope))
      throw std::runtime_error("The edit scope exceeds 512 chunks.");
    return result;
  }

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

  // --- liquid layer helpers -------------------------------------------------

  bool retailClient()
  {
    auto* app = Noggit::Application::NoggitApplication::instance();
    return app && app->clientData()
        && app->clientData()->version() == BlizzardArchive::ClientVersion::RETAIL;
  }

  int cellCount(std::uint64_t mask)
  {
    return static_cast<int>(std::popcount(mask));
  }

  // Predicted layers bounds after a mask change. Mirrors both branches of
  // liquid_layer::update_min_max(): modern clients use
  // RetailLiquid::active_bounds() (corners of active subchunks only), legacy
  // clients use the (min(x,7), min(z,7)) vertex -> subchunk mapping.
  std::pair<float, float> layerBounds(liquid_layer& layer, std::uint64_t mask)
  {
    auto& vertices = layer.getVertices();
    float minimum = std::numeric_limits<float>::max();
    float maximum = std::numeric_limits<float>::lowest();
    auto add = [&](int index)
    {
      minimum = std::min(minimum, vertices[std::size_t(index)].position.y);
      maximum = std::max(maximum, vertices[std::size_t(index)].position.y);
    };

    if (retailClient())
    {
      for (int z = 0; z < 8; ++z)
        for (int x = 0; x < 8; ++x)
        {
          if (!((mask >> (z * 8 + x)) & 1)) continue;
          int const corner = 9 * z + x;
          add(corner);
          add(corner + 1);
          add(corner + 9);
          add(corner + 10);
        }
      return {minimum, maximum};
    }

    int x = 0, z = 0;
    for (std::size_t index = 0; index < 9 * 9; ++index)
    {
      if ((mask >> (std::min(z, 7) * 8 + std::min(x, 7))) & 1)
        add(static_cast<int>(index));
      if (++x == 9)
      {
        ++z;
        x = 0;
      }
    }
    return {minimum, maximum};
  }

  // Mirrors liquid_layer::crop() without mutating it, so edit_water previews can
  // report exactly which subchunks apply would remove.
  std::uint64_t croppedMask(liquid_layer& layer, MapChunk& chunk)
  {
    std::uint64_t mask = layer.getSubchunks();
    // crop() first drops the whole layer when its maximum is below the chunk
    // terrain minimum (the cached maximum, exactly like the editor path).
    if (layer.max() < chunk.getMinHeight()) return 0;

    auto& vertices = layer.getVertices();
    for (int z = 0; z < 8; ++z)
      for (int x = 0; x < 8; ++x)
      {
        std::uint64_t const bit = std::uint64_t(1) << (z * 8 + x);
        if (!(mask & bit)) continue;
        int const water = 9 * z + x, terrain = 17 * z + x;
        if (vertices[water].position.y < chunk.mVertices[terrain].y
            && vertices[water + 1].position.y < chunk.mVertices[terrain + 1].y
            && vertices[water + 9].position.y < chunk.mVertices[terrain + 17].y
            && vertices[water + 10].position.y < chunk.mVertices[terrain + 18].y)
          mask &= ~bit;
      }
    return mask;
  }

  // Sets all 9x9 heights of one layer while preserving its 8x8 coverage mask and
  // per-vertex depth values.
  //
  // liquid_layer::update_min_max() is private and the cached min/max are only
  // refreshed from paintLiquid()/crop(); leaving them stale would corrupt the
  // chunk/water extents and the saved MH2O header. paintLiquid() with a zero
  // angle writes origin.y to every covered vertex, so a full-coverage paint at
  // the target height refreshes min/max; the original mask and depths are then
  // restored, leaving a pure height edit behind.
  void setLayerHeight(liquid_layer& layer, MapChunk& chunk, float height)
  {
    // `liquid_layer::liquid_vertex` is a private nested type; auto keeps it
    // usable without naming it.
    auto& vertices = layer.getVertices();
    std::uint64_t const mask = layer.getSubchunks();
    std::array<float, 9 * 9> depths{};
    for (std::size_t i = 0; i < depths.size(); ++i) depths[i] = vertices[i].depth;

    ChunkWater& water = *layer.getChunk();
    glm::vec3 const origin(water.xbase, height, water.zbase);
    glm::vec3 const cursor(water.xbase + CHUNKSIZE * .5f, height, water.zbase + CHUNKSIZE * .5f);
    layer.paintLiquid(cursor, CHUNKSIZE * 2.f, true, math::radians(0.f), math::radians(0.f),
                      true, origin, true, &chunk, 1.f);

    for (int z = 0; z < 8; ++z)
      for (int x = 0; x < 8; ++x)
        layer.setSubchunk(x, z, ((mask >> (z * 8 + x)) & 1) != 0);
    for (std::size_t i = 0; i < depths.size(); ++i) vertices[i].depth = depths[i];
  }

  // Erases every liquid layer of one chunk through the same path the water brush
  // uses: paintLiquid(add=false) over the full chunk clears the subchunk masks,
  // then ChunkWater::cleanup() drops the now empty layers and refreshes extents.
  void clearWater(ChunkWater& water)
  {
    glm::vec3 const cursor(water.xbase + CHUNKSIZE * .5f, 0.f, water.zbase + CHUNKSIZE * .5f);
    water.paintLiquid(cursor, CHUNKSIZE * 4.f, 0, false, math::radians(0.f), math::radians(0.f),
                      true, cursor, false, false, water.getChunk(), 1.f);
  }

  // --- edit_water planning --------------------------------------------------

  enum class WaterOp
  {
    set_height,
    set_type,
    clear_chunks,
    crop_under_terrain
  };

  QString opName(WaterOp op)
  {
    switch (op)
    {
    case WaterOp::set_height: return "set_height";
    case WaterOp::set_type: return "set_type";
    case WaterOp::clear_chunks: return "clear_chunks";
    case WaterOp::crop_under_terrain: return "crop_under_terrain";
    }
    return "unknown";
  }

  WaterOp parseOperation(QString const& value)
  {
    if (value == "set_height") return WaterOp::set_height;
    if (value == "set_type") return WaterOp::set_type;
    if (value == "clear_chunks") return WaterOp::clear_chunks;
    if (value == "crop_under_terrain") return WaterOp::crop_under_terrain;
    throw std::runtime_error(("Unknown water operation: " + value).toStdString());
  }

  struct WaterRequest
  {
    WaterOp op = WaterOp::set_height;
    float height = 0.f;
    int liquid_id = 0;
    std::optional<int> layer;
  };

  WaterRequest parseRequest(QJsonObject const& args)
  {
    if (!args.contains("op") || !args["op"].isString())
      throw std::runtime_error("edit_water needs a string op.");

    WaterRequest request;
    request.op = parseOperation(args["op"].toString());

    QStringList allowed{"tiles", "chunks", "op", "preview", "operation_id"};
    switch (request.op)
    {
    case WaterOp::set_height:
      allowed << "height" << "layer";
      request.height = static_cast<float>(number(args.value("height"), "height", -maxCoordinate, maxCoordinate));
      break;
    case WaterOp::set_type:
      allowed << "liquid_id" << "layer";
      request.liquid_id = static_cast<int>(integer(args, "liquid_id", 1, 65535));
      break;
    case WaterOp::clear_chunks:
    case WaterOp::crop_under_terrain:
      break;
    }
    checkFields(args, allowed);

    if (args.contains("layer"))
      request.layer = static_cast<int>(integer(args, "layer", 0, 255));
    return request;
  }

  struct LayerPlan
  {
    int index = 0;
    int liquid_id_before = 0;
    int liquid_id_after = 0;
    float min_before = 0.f;
    float max_before = 0.f;
    float min_after = 0.f;
    float max_after = 0.f;
    int cells_before = 0;
    int cells_after = 0;
    bool changed = false;
  };

  struct ChunkPlan
  {
    MapTile* tile = nullptr;
    MapChunk* chunk = nullptr;
    ChunkWater* water = nullptr;
    std::vector<LayerPlan> layers;
    int cells_before = 0;
    int cells_after = 0;
    bool changed = false;
  };

  std::vector<LayerPlan> planLayers(ChunkWater& water, MapChunk& chunk, WaterRequest const& request)
  {
    std::vector<LayerPlan> result;
    WaterLayers* layers = water.getLayers();
    for (int index = 0; index < int(layers->size()); ++index)
    {
      if (request.layer && *request.layer != index) continue;
      liquid_layer& layer = (*layers)[std::size_t(index)];

      LayerPlan plan;
      plan.index = index;
      plan.liquid_id_before = layer.liquidID();
      plan.liquid_id_after = plan.liquid_id_before;
      plan.min_before = layer.min();
      plan.max_before = layer.max();
      plan.min_after = plan.min_before;
      plan.max_after = plan.max_before;
      plan.cells_before = cellCount(layer.getSubchunks());
      plan.cells_after = plan.cells_before;

      switch (request.op)
      {
      case WaterOp::set_height:
        {
          bool differs = false;
          for (auto const& vertex : layer.getVertices())
          {
            if (!misc::float_equals(vertex.position.y, request.height))
            {
              differs = true;
              break;
            }
          }
          plan.changed = differs && plan.cells_before > 0;
          if (plan.cells_before > 0)
          {
            plan.min_after = request.height;
            plan.max_after = request.height;
          }
        }
        break;
      case WaterOp::set_type:
        plan.liquid_id_after = request.liquid_id;
        plan.changed = plan.cells_before > 0 && plan.liquid_id_before != request.liquid_id;
        break;
      case WaterOp::clear_chunks:
        plan.cells_after = 0;
        plan.changed = plan.cells_before > 0;
        break;
      case WaterOp::crop_under_terrain:
        {
          std::uint64_t const mask_after = croppedMask(layer, chunk);
          plan.cells_after = cellCount(mask_after);
          plan.changed = plan.cells_after != plan.cells_before;
          if (plan.cells_after > 0)
          {
            auto const bounds = layerBounds(layer, mask_after);
            plan.min_after = bounds.first;
            plan.max_after = bounds.second;
          }
        }
        break;
      }
      result.push_back(plan);
    }
    return result;
  }

  std::optional<ChunkPlan> planChunk(ChunkRef const& ref, WaterRequest const& request)
  {
    if (!ref.chunk) return std::nullopt;
    ChunkWater* water = ref.chunk->liquid_chunk();
    if (!water) return std::nullopt;

    auto layers = planLayers(*water, *ref.chunk, request);
    if (layers.empty()) return std::nullopt;

    ChunkPlan plan;
    plan.tile = ref.tile;
    plan.chunk = ref.chunk;
    plan.water = water;
    plan.layers = std::move(layers);
    for (auto const& layer : plan.layers)
    {
      plan.cells_before += layer.cells_before;
      plan.cells_after += layer.cells_after;
      plan.changed = plan.changed || layer.changed;
    }
    return plan;
  }

  QJsonObject chunkPlanJson(ChunkPlan const& plan)
  {
    QJsonArray layers;
    for (auto const& layer : plan.layers)
    {
      QJsonObject entry{
        {"index", layer.index},
        {"liquid_id", layer.liquid_id_after},
        {"liquid_id_before", layer.liquid_id_before},
        {"min_height", double(layer.min_before)},
        {"max_height", double(layer.max_before)},
        {"cells", layer.cells_before},
        {"cells_after", layer.cells_after},
        {"changed", layer.changed}};
      if (layer.cells_after > 0)
      {
        entry["min_height_after"] = double(layer.min_after);
        entry["max_height_after"] = double(layer.max_after);
      }
      layers.append(entry);
    }
    return {{"tile", tileJson(*plan.tile)},
            {"chunk", QJsonArray{plan.chunk->px, plan.chunk->py}},
            {"layers", layers},
            {"cells", plan.cells_before},
            {"cells_after", plan.cells_after},
            {"changed", plan.changed}};
  }

  void applyChunkPlan(ChunkPlan& plan, WaterRequest const& request)
  {
    ChunkWater& water = *plan.water;
    WaterLayers* layers = water.getLayers();

    switch (request.op)
    {
    case WaterOp::set_height:
      for (auto const& layer : plan.layers)
        if (layer.changed)
          setLayerHeight((*layers)[std::size_t(layer.index)], *plan.chunk, request.height);
      // Recomputes the chunk extents/attributes from the refreshed layer caches.
      water.update_layers();
      break;
    case WaterOp::set_type:
      for (auto const& layer : plan.layers)
        if (layer.changed)
          (*layers)[std::size_t(layer.index)].changeLiquidID(request.liquid_id);
      water.update_layers();
      break;
    case WaterOp::clear_chunks:
      clearWater(water);
      break;
    case WaterOp::crop_under_terrain:
      // ChunkWater::CropWater() runs liquid_layer::crop() (which refreshes the
      // layer min/max) and then update_layers() for the whole chunk.
      water.CropWater(plan.chunk);
      break;
    }

    // Mark the owning ADT for "save changed tiles" and rebuild the liquid draw
    // buffers on the next frame.
    plan.tile->changed = true;
    water.tagUpdate();
  }

  // --- inspect_water_region -------------------------------------------------

  QJsonObject inspectWaterRegion(World& world, QJsonObject const& args)
  {
    checkFields(args, {"tiles"});
    auto const tiles = requestTiles(world, args, maxInspectTiles);

    QJsonArray tileSummaries, waterChunks;
    std::map<int, int> liquidHistogram;
    int totalWaterChunks = 0, totalLayers = 0, totalCells = 0;

    for (auto* tile : tiles)
    {
      int tileWaterChunks = 0, tileLayers = 0, tileCells = 0;
      float tileMin = std::numeric_limits<float>::max();
      float tileMax = std::numeric_limits<float>::lowest();

      for (int cz = 0; cz < 16; ++cz)
        for (int cx = 0; cx < 16; ++cx)
        {
          auto* chunk = tile->getChunk(unsigned(cx), unsigned(cz));
          ChunkWater* water = chunk ? chunk->liquid_chunk() : nullptr;
          if (!water || water->layer_count() == 0) continue;

          QJsonArray layerArray;
          WaterLayers& layers = *water->getLayers();
          int chunkCells = 0;
          bool chunkHasCells = false;
          float chunkMin = std::numeric_limits<float>::max();
          float chunkMax = std::numeric_limits<float>::lowest();
          for (int index = 0; index < int(layers.size()); ++index)
          {
            liquid_layer& layer = layers[std::size_t(index)];
            int const cells = cellCount(layer.getSubchunks());
            QJsonObject layerJson{{"index", index}, {"liquid_id", layer.liquidID()}, {"cells", cells}};
            // An empty layer can still be in the vector between a clear and the
            // next save cleanup; its cached min/max are saturated then, so only
            // report heights for layers that actually cover cells.
            if (cells > 0)
            {
              layerJson["min_height"] = double(layer.min());
              layerJson["max_height"] = double(layer.max());
            }
            layerArray.append(layerJson);
            chunkCells += cells;
            if (cells > 0)
            {
              chunkHasCells = true;
              chunkMin = std::min(chunkMin, layer.min());
              chunkMax = std::max(chunkMax, layer.max());
              ++tileLayers;
              // Histogram over layers that actually hold water cells.
              ++liquidHistogram[layer.liquidID()];
            }
          }

          QJsonObject chunkJson{
            {"tile", tileJson(*tile)},
            {"chunk", QJsonArray{cx, cz}},
            {"layers", layerArray},
            {"cells", chunkCells}};
          if (chunkHasCells)
          {
            chunkJson["min_height"] = double(chunkMin);
            chunkJson["max_height"] = double(chunkMax);
            tileMin = std::min(tileMin, chunkMin);
            tileMax = std::max(tileMax, chunkMax);
          }
          waterChunks.append(chunkJson);
          ++tileWaterChunks;
          tileCells += chunkCells;
        }

      QJsonObject summary{
        {"tile", tileJson(*tile)},
        {"chunks", 256},
        {"water_chunks", tileWaterChunks},
        {"layers", tileLayers},
        {"cells", tileCells}};
      if (tileCells > 0)
      {
        summary["min_height"] = double(tileMin);
        summary["max_height"] = double(tileMax);
      }
      tileSummaries.append(summary);

      totalWaterChunks += tileWaterChunks;
      totalLayers += tileLayers;
      totalCells += tileCells;
    }

    QJsonObject histogram;
    for (auto const& [liquidId, count] : liquidHistogram)
      histogram[QString::number(liquidId)] = count;

    return {{"tiles_scanned", int(tiles.size())},
            {"tiles", tileSummaries},
            {"chunks", waterChunks},
            {"total_water_chunks", totalWaterChunks},
            {"total_layers", totalLayers},
            {"total_cells", totalCells},
            {"liquid_ids", histogram}};
  }

  // --- edit_water -----------------------------------------------------------

  QJsonObject editWater(MapView& view, QJsonObject const& args)
  {
    World& world = *view.getWorld();
    bool const preview = previewRequested(args);
    WaterRequest const request = parseRequest(args);
    std::vector<ChunkRef> const scope = resolveChunkScope(world, args);

    std::vector<ChunkPlan> plans;
    plans.reserve(scope.size());
    for (auto const& ref : scope)
    {
      auto plan = planChunk(ref, request);
      if (plan) plans.push_back(std::move(*plan));
    }
    if (plans.empty() && request.layer)
      throw std::runtime_error(QString("No chunk in the scope has water layer %1.").arg(*request.layer).toStdString());

    std::set<std::pair<std::size_t, std::size_t>> tiles;
    int changedChunks = 0, changedLayers = 0, totalLayers = 0, cellsBefore = 0, cellsAfter = 0;
    for (auto const& plan : plans)
    {
      tiles.emplace(plan.tile->index.x, plan.tile->index.z);
      totalLayers += int(plan.layers.size());
      cellsBefore += plan.cells_before;
      cellsAfter += plan.cells_after;
      if (plan.changed) ++changedChunks;
      for (auto const& layer : plan.layers)
        if (layer.changed) ++changedLayers;
    }

    // One action for the whole batch: chunk snapshots are taken before every
    // first write, so undo restores all touched MH2O layers at once.
    bool const applied = !preview && changedChunks > 0;
    if (applied)
    {
      Edit action(view, Noggit::ActionFlags::eCHUNKS_WATER);
      for (auto& plan : plans)
      {
        if (!plan.changed) continue;
        NOGGIT_CUR_ACTION->registerChunkLiquidChange(plan.chunk);
        applyChunkPlan(plan, request);
      }
      view.update();
    }

    QJsonArray detail;
    for (auto const& plan : plans)
      if (plan.changed) detail.append(chunkPlanJson(plan));

    QJsonArray tileArray;
    for (auto const& tile : tiles) tileArray.append(tileJson(tile));

    QJsonObject result{
      {"op", opName(request.op)},
      {"applied", applied},
      {"preview", !applied},
      {"tiles", tileArray},
      {"chunks", int(scope.size())},
      {"skipped_chunks", int(scope.size()) - int(plans.size())},
      {"water_chunks", int(plans.size())},
      {"changed_chunks", changedChunks},
      {"layers", totalLayers},
      {"changed_layers", changedLayers},
      {"cells", cellsBefore},
      {"cells_after", cellsAfter},
      {"removed_cells", std::max(0, cellsBefore - cellsAfter)},
      {"detail", detail}};

    if (request.op == WaterOp::set_height) result["height"] = double(request.height);
    if (request.op == WaterOp::set_type) result["liquid_id"] = request.liquid_id;
    if (request.layer) result["layer"] = *request.layer;
    return result;
  }
}

namespace Noggit::Mapping
{
  QJsonObject waterToolsCommand(MapView& view, QString const& name, QJsonObject const& args)
  {
    if (name == "inspect_water_region") return inspectWaterRegion(*view.getWorld(), args);
    if (name == "edit_water") return editWater(view, args);
    throw std::runtime_error("Unknown water mapping tool.");
  }
}
