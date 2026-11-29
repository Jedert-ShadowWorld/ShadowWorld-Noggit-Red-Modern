// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/mapping/MappingBatchEdit.hpp>
#include <noggit/mapping/MappingTerrain.hpp>

#include <noggit/ActionManager.hpp>
#include <noggit/ChunkWater.hpp>
#include <noggit/MapChunk.h>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/ModelInstance.h>
#include <noggit/WMOInstance.h>
#include <noggit/World.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/formats/adt/RetailObjectTransfer.hpp>
#include <noggit/scoped_blp_texture_reference.hpp>
#include <noggit/texture_set.hpp>

#include <ClientData.hpp>
#include <Listfile.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <algorithm>
#include <array>
#include <cmath>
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
    using Noggit::Mapping::BatchEdit::LayerStats;
    using Noggit::Mapping::BatchEdit::LayerOperationKind;
    using Noggit::Mapping::BatchEdit::ReductionOptions;
    using Noggit::Mapping::BatchEdit::ReductionPlan;
  using FileKey = BlizzardArchive::Listfile::FileKey;

  constexpr double maxCoordinate = 100000;
  constexpr int maxChunkScope = 512;
  constexpr int maxBatchObjects = 256;
  constexpr int maxMaterialCount = 256;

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

  glm::vec3 vectorArgument(QJsonObject const& args, QString const& field, double bound = maxCoordinate)
  {
    auto array = args.value(field).toArray();
    if (array.size() != 3)
      throw std::runtime_error((field + " must be an [x,y,z] array.").toStdString());
    glm::vec3 result;
    for (int axis = 0; axis < 3; ++axis)
      result[axis] = static_cast<float>(number(array[axis], field, -bound, bound));
    return result;
  }

  QJsonArray components(glm::vec3 const& value)
  {
    return {double(value.x), double(value.y), double(value.z)};
  }

  QJsonArray tileJson(TileIndex const& index) { return {int(index.x), int(index.z)}; }

  QJsonArray tileJson(MapTile const& tile) { return tileJson(tile.index); }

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

  std::vector<MapTile*> resolveTiles(World& world, QJsonObject const& args, unsigned maximum = 16)
  {
    std::vector<MapTile*> result;
    std::set<std::pair<std::size_t, std::size_t>> seen;
    if (args.contains("tiles"))
    {
      auto const values = args["tiles"].toArray();
      if (values.isEmpty() || values.size() > int(maximum))
        throw std::runtime_error(QString("Expected 1-%1 [x,z] tile indices.").arg(maximum).toStdString());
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
        if (!seen.emplace(tile->index.x, tile->index.z).second) continue;
        result.push_back(tile);
        if (result.size() >= maximum) break;
      }
    }
    if (result.empty()) throw std::runtime_error("No resident terrain tile matched the request.");
    return result;
  }

  struct ChunkRef
  {
    MapTile* tile = nullptr;
    MapChunk* chunk = nullptr;
  };

  std::vector<ChunkRef> resolveChunkScope(World& world, QJsonObject const& args, bool require_texture)
  {
    std::vector<ChunkRef> result;
    std::set<std::tuple<std::size_t, std::size_t, int, int>> seen;
    auto add = [&](MapTile& tile, int cx, int cz)
    {
      auto* chunk = tile.getChunk(unsigned(cx), unsigned(cz));
      if (!chunk)
        throw std::runtime_error(QString("Tile [%1,%2] has no chunk [%3,%4].")
          .arg(tile.index.x).arg(tile.index.z).arg(cx).arg(cz).toStdString());
      if (require_texture && (!chunk->texture_set || chunk->texture_set->num() == 0))
        throw std::runtime_error("A selected chunk has no terrain materials.");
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
      auto tiles = resolveTiles(world, args, 16);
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

  bool insideMap(glm::vec3 const& pos)
  {
    return pos.x >= 0 && pos.x < TILESIZE * 64 && pos.z >= 0 && pos.z < TILESIZE * 64;
  }

  FileKey terrainTexture(World& world, QJsonValue const& input)
  {
    auto path = input.toString().replace('\\', '/').toLower();
    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    auto key = input.isDouble()
      ? FileKey(integer({{"file_data_id", input}}, "file_data_id", 1, std::numeric_limits<unsigned>::max()))
      : FileKey(path.toStdString());
    key.deduceOtherComponent(client->listfile());
    if (key.hasFilepath()) path = QString::fromStdString(key.filepath()).toLower();
    bool diffuse = Noggit::Mapping::isDiffuseTerrainPath(path);
    if (!diffuse && path.endsWith("_s.blp")
        && Noggit::Mapping::isDiffuseTerrainPath(path.left(path.size() - 6) + ".blp")
        && key.hasFileDataID())
    {
      for (auto* tile : world.mapIndex.loaded_tiles())
      {
        if (!tile || !tile->finishedLoading() || tile->loading_failed()) continue;
        if (tile->textureMaterialSettings().count(key.fileDataID()))
        {
          diffuse = true;
          break;
        }
      }
    }
    if (!diffuse)
      throw std::runtime_error("Expected a diffuse terrain texture path under tileset/.");
    if (!client->exists(key)) throw std::runtime_error("Terrain texture is unavailable in this project/client.");
    return key;
  }

  double roundWeight(double raw) { return std::round(std::clamp(raw / 255.0, 0.0, 1.0) * 10000.0) / 10000.0; }

  // Raw per-layer weight statistics for one chunk.
  struct LayerMetrics
  {
    std::uint32_t file_data_id = 0;
    bool has_file_data_id = false;
    std::string asset;
    unsigned flags = 0;
    unsigned effect_id = 0;
    bool explicit_mtxp = false;
    texture_heightmapping_data material;
    int max_weight = 0; // raw 0..255
    double mean_weight = 0.0; // raw 0..255 over all 4096 texels
    double mean_positive = 0.0; // raw 0..255 over texels with a nonzero weight
    int coverage_texels = 0;
    int dominant_texels = 0;
  };

  std::vector<LayerMetrics> layerMetrics(TextureSet& set)
  {
    auto const count = set.num();
    std::vector<LayerMetrics> result(count);
    if (!count) return result;
    auto const& textures = *set.getTextures();
    if (textures.size() < count) throw std::runtime_error("Terrain textures are unavailable.");

    std::vector<double> totals(count, 0.0), positive_totals(count, 0.0);
    std::vector<int> maxima(count, 0), coverage(count, 0), dominant(count, 0);
    for (std::size_t texel = 0; texel < 64 * 64; ++texel)
    {
      auto const weights = set.layerWeightsAt(texel);
      int best = 0;
      float best_weight = weights[0];
      for (std::size_t layer = 0; layer < count; ++layer)
      {
        auto const value = weights[layer];
        totals[layer] += value;
        if (value > 0.f)
        {
          positive_totals[layer] += value;
          ++coverage[layer];
        }
        auto const rounded = int(std::lround(std::clamp(value, 0.f, 255.f)));
        if (rounded > maxima[layer]) maxima[layer] = rounded;
        if (value > best_weight)
        {
          best_weight = value;
          best = int(layer);
        }
      }
      ++dominant[best];
    }

    for (std::size_t i = 0; i < count; ++i)
    {
      auto const& key = textures[i]->file_key();
      auto& layer = result[i];
      layer.file_data_id = key.hasFileDataID() ? key.fileDataID() : 0;
      layer.has_file_data_id = key.hasFileDataID();
      layer.asset = key.hasFilepath() ? key.filepath() : key.stringRepr();
      layer.flags = set.flag(i);
      layer.effect_id = set.effect(i);
      layer.explicit_mtxp = set.hasHeightMappingData(i);
      layer.material = set.effectiveHeightMappingData(i);
      layer.max_weight = maxima[i];
      layer.mean_weight = totals[i] / (64.0 * 64.0);
      layer.mean_positive = coverage[i] ? positive_totals[i] / coverage[i] : 0.0;
      layer.coverage_texels = coverage[i];
      layer.dominant_texels = dominant[i];
    }
    return result;
  }

  std::string layerIdentity(LayerMetrics const& layer)
  {
    if (layer.has_file_data_id) return "fdid:" + std::to_string(layer.file_data_id);
    return "asset:" + layer.asset;
  }

  QString assetName(FileKey const& key)
  {
    return QString::fromStdString(key.hasFilepath() ? key.filepath() : key.stringRepr());
  }

  QJsonObject materialJson(texture_heightmapping_data const& material)
  {
    return {{"uv_scale", int(material.uvScale)},
            {"height_scale", double(material.heightScale)},
            {"height_offset", double(material.heightOffset)}};
  }

  QJsonObject layerJson(LayerMetrics const& layer, int slot)
  {
    QJsonObject result{{"slot", slot}, {"asset", QString::fromStdString(layer.asset)},
                       {"flags", double(layer.flags)}, {"effect_id", double(layer.effect_id)},
                       {"uv_scale", int(layer.material.uvScale)},
                       {"height_scale", double(layer.material.heightScale)},
                       {"height_offset", double(layer.material.heightOffset)},
                       {"explicit_mtxp", layer.explicit_mtxp},
                       {"max_weight", roundWeight(layer.max_weight)},
                       {"mean_positive", roundWeight(layer.mean_positive)},
                       {"coverage_texels", layer.coverage_texels},
                       {"dominant_texels", layer.dominant_texels}};
    if (layer.has_file_data_id) result["file_data_id"] = double(layer.file_data_id);
    return result;
  }

  int shadowCellCount(MapChunk const& chunk)
  {
    int count = 0;
    for (std::size_t i = 0; i < 64 * 64; ++i)
      if (chunk._shadow_map[i]) ++count;
    return count;
  }

  bool hasWater(MapChunk& chunk)
  {
    auto* water = chunk.liquid_chunk();
    return water && !water->getLayers()->empty();
  }

  QJsonArray waterJson(MapChunk& chunk)
  {
    QJsonArray layers;
    auto* water = chunk.liquid_chunk();
    if (!water) return layers;
    for (auto& layer : *water->getLayers())
    {
      int subchunks = 0;
      for (int z = 0; z < 8; ++z)
        for (int x = 0; x < 8; ++x)
          if (layer.hasSubchunk(x, z)) ++subchunks;
      layers.append(QJsonObject{{"liquid_id", layer.liquidID()},
                                {"subchunks", subchunks},
                                {"min_height", double(layer.min())},
                                {"max_height", double(layer.max())},
                                {"full", layer.full()}});
    }
    return layers;
  }

  struct LayerRow
  {
    bool has_file_data_id = false;
    std::uint32_t file_data_id = 0;
    std::string asset;
    int chunks = 0;
    int slot_count = 0;
    int dominant_chunks = 0;
    int coverage_texels = 0;
    int max_weight = 0;
    int layers = 0;
    double weight_sum = 0.0;
  };

  QJsonArray layerTableJson(std::map<std::string, LayerRow> const& rows)
  {
    std::vector<std::pair<std::string, LayerRow>> ordered(rows.begin(), rows.end());
    std::sort(ordered.begin(), ordered.end(), [](auto const& a, auto const& b) {
      if (a.second.chunks != b.second.chunks) return a.second.chunks > b.second.chunks;
      return a.first < b.first;
    });
    QJsonArray result;
    for (auto const& [key, row] : ordered)
    {
      QJsonObject entry{{"asset", QString::fromStdString(row.asset)},
                        {"chunks", row.chunks}, {"slots", row.slot_count},
                        {"dominant_chunks", row.dominant_chunks},
                        {"coverage_texels", row.coverage_texels},
                        {"mean_weight", row.layers ? roundWeight(row.weight_sum / row.layers) : 0.0},
                        {"max_weight", roundWeight(row.max_weight)}};
      if (row.has_file_data_id) entry["file_data_id"] = double(row.file_data_id);
      result.append(entry);
    }
    return result;
  }

  struct TileScan
  {
    MapTile* tile = nullptr;
    QJsonArray chunks;
    std::map<std::string, LayerRow> rows;
    int chunks_over_layer_limit = 0;
    int duplicate_texture_chunks = 0;
    int max_layers = 0;
    int total_layers = 0;
    int water_chunks = 0;
    int shadowed_chunks = 0;
    int hole_chunks = 0;
    int empty_chunks = 0;
    std::array<int, MAX_TEXTURE_LAYERS + 1> histogram{};
    std::set<unsigned> area_ids;
  };

  TileScan scanTile(MapTile& tile, int layer_limit)
  {
    TileScan scan;
    scan.tile = &tile;
    for (int cz = 0; cz < 16; ++cz)
    {
      QJsonArray row;
      for (int cx = 0; cx < 16; ++cx)
      {
        auto* chunk = tile.getChunk(unsigned(cx), unsigned(cz));
        QJsonObject cell{{"cx", cx}, {"cz", cz}, {"layers", 0}, {"area_id", 0.0},
                         {"top_fdid", 0.0}, {"top_weight", 0.0}, {"holes", 0.0},
                         {"water", false}, {"shadow", false}, {"flags", 0.0}};
        if (!chunk)
        {
          row.append(cell);
          continue;
        }
        cell["area_id"] = double(chunk->areaID);
        cell["holes"] = double(chunk->holes);
        cell["flags"] = double(chunk->header_flags.value);
        cell["water"] = hasWater(*chunk);
        cell["shadow"] = shadowCellCount(*chunk) > 0;
        if (cell["water"].toBool()) ++scan.water_chunks;
        if (cell["shadow"].toBool()) ++scan.shadowed_chunks;
        if (chunk->holes != 0) ++scan.hole_chunks;
        scan.area_ids.insert(chunk->areaID);

        if (!chunk->texture_set || chunk->texture_set->num() == 0)
        {
          ++scan.empty_chunks;
          row.append(cell);
          continue;
        }
        try
        {
          auto& set = *chunk->texture_set;
          auto metrics = layerMetrics(set);
          auto const layers = int(metrics.size());
          cell["layers"] = layers;
          ++scan.total_layers;
          scan.max_layers = std::max(scan.max_layers, layers);
          if (layers <= int(scan.histogram.size()) - 1) ++scan.histogram[std::size_t(layers)];
          if (layers > layer_limit) ++scan.chunks_over_layer_limit;

          int top_slot = 0;
          for (int i = 1; i < layers; ++i)
            if (metrics[std::size_t(i)].mean_weight > metrics[std::size_t(top_slot)].mean_weight)
              top_slot = i;
          if (metrics[std::size_t(top_slot)].has_file_data_id)
            cell["top_fdid"] = double(metrics[std::size_t(top_slot)].file_data_id);
          cell["top_weight"] = roundWeight(metrics[std::size_t(top_slot)].mean_weight);

          std::set<std::string> identities;
          bool duplicate = false;
          for (int i = 0; i < layers; ++i)
          {
            auto const& layer = metrics[std::size_t(i)];
            if (!identities.insert(layerIdentity(layer)).second) duplicate = true;
            auto& entry = scan.rows[layerIdentity(layer)];
            entry.has_file_data_id = layer.has_file_data_id;
            entry.file_data_id = layer.file_data_id;
            entry.asset = layer.asset;
            ++entry.slot_count;
            ++entry.layers;
            entry.weight_sum += layer.mean_weight;
            entry.max_weight = std::max(entry.max_weight, layer.max_weight);
            entry.coverage_texels += layer.coverage_texels;
            if (i == top_slot) ++entry.dominant_chunks;
          }
          if (duplicate) ++scan.duplicate_texture_chunks;
          for (auto const& identity : identities) ++scan.rows[identity].chunks;
        }
        catch (std::runtime_error const& error)
        {
          cell["error"] = QString::fromUtf8(error.what());
          ++scan.empty_chunks;
        }
        row.append(cell);
      }
      scan.chunks.append(row);
    }
    return scan;
  }

  QJsonObject tileScanJson(TileScan const& scan, int layer_limit)
  {
    QJsonArray area_ids;
    for (auto id : scan.area_ids) area_ids.append(double(id));
    QJsonArray histogram;
    for (int count : scan.histogram) histogram.append(count);
    QJsonObject summary{{"layer_limit", layer_limit},
                        {"chunks", 256},
                        {"empty_chunks", scan.empty_chunks},
                        {"chunks_over_layer_limit", scan.chunks_over_layer_limit},
                        {"duplicate_texture_chunks", scan.duplicate_texture_chunks},
                        {"area_ids", area_ids},
                        {"max_layers", scan.max_layers},
                        {"mean_layers", scan.total_layers / 256.0},
                        {"water_chunks", scan.water_chunks},
                        {"shadowed_chunks", scan.shadowed_chunks},
                        {"hole_chunks", scan.hole_chunks},
                        {"layer_histogram", histogram}};
    return {{"tile", tileJson(*scan.tile)},
            {"chunks", scan.chunks},
            {"layer_table", layerTableJson(scan.rows)},
            {"summary", summary}};
  }

  void mergeRows(std::map<std::string, LayerRow>& into, std::map<std::string, LayerRow> const& from)
  {
    for (auto const& [key, row] : from)
    {
      auto& target = into[key];
      target.has_file_data_id = row.has_file_data_id;
      target.file_data_id = row.file_data_id;
      target.asset = row.asset;
      target.chunks += row.chunks;
      target.slot_count += row.slot_count;
      target.dominant_chunks += row.dominant_chunks;
      target.coverage_texels += row.coverage_texels;
      target.max_weight = std::max(target.max_weight, row.max_weight);
      target.layers += row.layers;
      target.weight_sum += row.weight_sum;
    }
  }

  QJsonObject scanTileChunks(World& world, QJsonObject const& args)
  {
    int const layer_limit = args.contains("layer_limit")
      ? int(integer(args, "layer_limit", 1, MAX_TEXTURE_LAYERS))
      : 8;
    auto tiles = resolveTiles(world, args, 16);
    QJsonArray results;
    std::map<std::string, LayerRow> rows;
    int chunks_over = 0, duplicates = 0, max_layers = 0, total_layers = 0, empty_chunks = 0;
    int water_chunks = 0, shadowed_chunks = 0, hole_chunks = 0;
    std::array<int, MAX_TEXTURE_LAYERS + 1> histogram{};
    std::set<unsigned> area_ids;
    for (auto* tile : tiles)
    {
      auto scan = scanTile(*tile, layer_limit);
      results.append(tileScanJson(scan, layer_limit));
      chunks_over += scan.chunks_over_layer_limit;
      duplicates += scan.duplicate_texture_chunks;
      max_layers = std::max(max_layers, scan.max_layers);
      total_layers += scan.total_layers;
      empty_chunks += scan.empty_chunks;
      water_chunks += scan.water_chunks;
      shadowed_chunks += scan.shadowed_chunks;
      hole_chunks += scan.hole_chunks;
      for (std::size_t i = 0; i < histogram.size(); ++i) histogram[i] += scan.histogram[i];
      area_ids.insert(scan.area_ids.begin(), scan.area_ids.end());
      mergeRows(rows, scan.rows);
    }
    QJsonArray area_json;
    for (auto id : area_ids) area_json.append(double(id));
    QJsonArray histogram_json;
    for (int count : histogram) histogram_json.append(count);
    QJsonArray tile_list;
    for (auto* tile : tiles) tile_list.append(tileJson(*tile));
    auto const chunk_count = tiles.size() * 256;
    QJsonObject summary{{"layer_limit", layer_limit},
                        {"tiles", int(tiles.size())},
                        {"chunks", double(chunk_count)},
                        {"empty_chunks", empty_chunks},
                        {"chunks_over_layer_limit", chunks_over},
                        {"duplicate_texture_chunks", duplicates},
                        {"area_ids", area_json},
                        {"max_layers", max_layers},
                        {"mean_layers", chunk_count ? total_layers / double(chunk_count) : 0.0},
                        {"water_chunks", water_chunks},
                        {"shadowed_chunks", shadowed_chunks},
                        {"hole_chunks", hole_chunks},
                        {"layer_histogram", histogram_json}};
    return {{"tiles", results},
            {"tile_indices", tile_list},
            {"layer_table", layerTableJson(rows)},
            {"summary", summary}};
  }

  QJsonObject inspectChunk(World& world, QJsonObject const& args)
  {
    auto tile_index = tileArgument(args.value("tile"));
    auto& tile = loadedTile(world, tile_index);
    auto const values = args["chunks"].toArray();
    if (values.isEmpty() || values.size() > 16)
      throw std::runtime_error("Expected 1-16 chunk [x,z] indices.");
    QJsonArray chunks;
    for (auto value : values)
    {
      auto index = tileArgument(value, 15);
      auto cx = int(index.x), cz = int(index.z);
      auto* chunk = tile.getChunk(unsigned(cx), unsigned(cz));
      if (!chunk)
        throw std::runtime_error(QString("Tile [%1,%2] has no chunk [%3,%4].")
          .arg(tile_index.x).arg(tile_index.z).arg(cx).arg(cz).toStdString());
      QJsonObject report{{"chunk", QJsonArray{cx, cz}},
                         {"area_id", double(chunk->areaID)},
                         {"holes", double(chunk->holes)},
                         {"high_res_holes", double(chunk->getHighResHoleMask())},
                         {"header_flags", double(chunk->header_flags.value)},
                         {"has_mcsh", bool(chunk->header_flags.flags.has_mcsh)},
                         {"shadow_in_root", chunk->shadowsInRoot()},
                         {"shadow_cells", shadowCellCount(*chunk)},
                         {"water", waterJson(*chunk)}};
      QJsonArray layers;
      if (!chunk->texture_set || chunk->texture_set->num() == 0)
        report["layers_unavailable"] = "Chunk has no terrain materials.";
      else
      {
        try
        {
          auto metrics = layerMetrics(*chunk->texture_set);
          for (std::size_t i = 0; i < metrics.size(); ++i)
            layers.append(layerJson(metrics[i], int(i)));
        }
        catch (std::runtime_error const& error)
        {
          report["error"] = QString::fromUtf8(error.what());
        }
      }
      report["layers"] = layers;
      chunks.append(report);
    }
    return {{"tile", tileJson(tile)}, {"chunks", chunks}};
  }

  // ---------------------------------------------------------------------
  // Layer operation planning shared by edit_chunk_layers and reduce_chunk_layers
  // ---------------------------------------------------------------------

  struct LayerTarget
  {
    bool by_file_data_id = false;
    int slot = 0;
    std::uint32_t file_data_id = 0;
  };

  LayerTarget parseLayerTarget(QJsonObject const& source, QString const& field)
  {
    auto const value = source.value(field);
    LayerTarget target;
    if (value.isDouble())
    {
      auto const slot = number(value, field, 0, MAX_TEXTURE_LAYERS - 1);
      if (std::trunc(slot) != slot)
        throw std::runtime_error((field + " slot must be an integer.").toStdString());
      target.slot = int(slot);
      return target;
    }
    if (!value.isObject())
      throw std::runtime_error((field + " must be a slot number or an object with slot/file_data_id.").toStdString());
    auto object = value.toObject();
    bool const has_slot = object.contains("slot");
    bool const has_file_data_id = object.contains("file_data_id") || object.contains("fdid");
    if (has_slot == has_file_data_id)
      throw std::runtime_error((field + " must have exactly one of slot or file_data_id.").toStdString());
    if (has_slot)
    {
      auto const slot = number(object.value("slot"), field, 0, MAX_TEXTURE_LAYERS - 1);
      if (std::trunc(slot) != slot)
        throw std::runtime_error((field + " slot must be an integer.").toStdString());
      target.slot = int(slot);
      return target;
    }
    auto const key = object.contains("file_data_id") ? QString("file_data_id") : QString("fdid");
    auto const id = number(object.value(key), field, 1, std::numeric_limits<unsigned>::max());
    if (std::trunc(id) != id)
      throw std::runtime_error((field + " file_data_id must be an integer.").toStdString());
    target.by_file_data_id = true;
    target.file_data_id = static_cast<std::uint32_t>(id);
    return target;
  }

  int resolveLayerSlot(std::vector<LayerMetrics> const& layers, LayerTarget const& target,
                       QString const& field)
  {
    if (!target.by_file_data_id)
    {
      if (target.slot < 0 || target.slot >= int(layers.size()))
        throw std::runtime_error((field + " slot is out of range in this chunk.").toStdString());
      return target.slot;
    }
    for (int i = 0; i < int(layers.size()); ++i)
      if (layers[std::size_t(i)].has_file_data_id
          && layers[std::size_t(i)].file_data_id == target.file_data_id)
        return i;
    throw std::runtime_error((field + " does not match a layer in this chunk.").toStdString());
  }

  int resolveLayerSlot(TextureSet& set, LayerTarget const& target, QString const& field)
  {
    if (!target.by_file_data_id)
    {
      if (target.slot < 0 || std::size_t(target.slot) >= set.num())
        throw std::runtime_error((field + " slot is out of range in this chunk.").toStdString());
      return target.slot;
    }
    auto const& textures = *set.getTextures();
    for (std::size_t i = 0; i < set.num(); ++i)
    {
      auto const& key = textures[i]->file_key();
      if (key.hasFileDataID() && key.fileDataID() == target.file_data_id) return int(i);
    }
    throw std::runtime_error((field + " does not match a layer in this chunk.").toStdString());
  }

  struct EditOperation
  {
    enum class Kind
    {
      remove,
      merge,
      swap,
      replace,
      compact,
      mtxp
    };
    Kind kind = Kind::remove;
    LayerTarget first, second;
    std::string condition = "always";
    double below = 0.0;
    FileKey replacement;
    bool has_replacement = false;
    texture_heightmapping_data material;
    bool set_uv = false, set_height_scale = false, set_height_offset = false;
  };

  std::vector<EditOperation> parseEditOperations(World& world, QJsonObject const& args)
  {
    auto const values = args["operations"].toArray();
    if (values.isEmpty() || values.size() > 128)
      throw std::runtime_error("Expected 1-128 layer operations.");
    std::vector<EditOperation> result;
    for (auto value : values)
    {
      if (!value.isObject()) throw std::runtime_error("Each layer operation must be an object.");
      auto object = value.toObject();
      auto const name = object.value("op").toString();
      EditOperation operation;
      if (name == "remove")
      {
        operation.kind = EditOperation::Kind::remove;
        operation.first = parseLayerTarget(object, "target");
        operation.condition = object.value("if").toString("always").toStdString();
        if (operation.condition != "always" && operation.condition != "zero" && operation.condition != "below")
          throw std::runtime_error("remove.if must be always, zero or below.");
        if (operation.condition == "below")
          operation.below = number(object.value("below"), "below", 0, 255);
      }
      else if (name == "merge")
      {
        operation.kind = EditOperation::Kind::merge;
        operation.first = parseLayerTarget(object, "from");
        operation.second = parseLayerTarget(object, "into");
      }
      else if (name == "swap")
      {
        operation.kind = EditOperation::Kind::swap;
        operation.first = parseLayerTarget(object, "a");
        operation.second = parseLayerTarget(object, "b");
      }
      else if (name == "replace")
      {
        operation.kind = EditOperation::Kind::replace;
        operation.first = parseLayerTarget(object, "from");
        if (!object.contains("to")) throw std::runtime_error("replace needs a to texture.");
        operation.replacement = terrainTexture(world, object.value("to"));
        operation.has_replacement = true;
      }
      else if (name == "compact") operation.kind = EditOperation::Kind::compact;
      else if (name == "mtxp")
      {
        operation.kind = EditOperation::Kind::mtxp;
        operation.first = parseLayerTarget(object, "target");
        if (object.contains("uv_scale"))
        {
          auto const scale = number(object.value("uv_scale"), "uv_scale", 0, 15);
          if (std::trunc(scale) != scale)
            throw std::runtime_error("uv_scale must be an integer.");
          operation.material.uvScale = static_cast<std::uint32_t>(scale);
          operation.set_uv = true;
        }
        if (object.contains("height_scale"))
        {
          operation.material.heightScale
            = static_cast<float>(number(object.value("height_scale"), "height_scale", -65536, 65536));
          operation.set_height_scale = true;
        }
        if (object.contains("height_offset"))
        {
          operation.material.heightOffset
            = static_cast<float>(number(object.value("height_offset"), "height_offset", -65536, 65536));
          operation.set_height_offset = true;
        }
        if (!operation.set_uv && !operation.set_height_scale && !operation.set_height_offset)
          throw std::runtime_error("mtxp needs uv_scale, height_scale or height_offset.");
      }
      else throw std::runtime_error(("Unknown layer operation: " + name).toStdString());
      result.push_back(std::move(operation));
    }
    return result;
  }

  struct ResolvedEdit
  {
    EditOperation::Kind kind = EditOperation::Kind::remove;
    int slot = -1;
    int other = -1;
    std::uint32_t file_data_id = 0;
    FileKey replacement;
    bool has_replacement = false;
    texture_heightmapping_data material;
  };

  struct ChunkPlan
  {
    MapChunk* chunk = nullptr;
    int before = 0;
    int after = 0;
    bool changed = false;
    bool structural = false;
    int removed = 0;
    int merged = 0;
    int swapped = 0;
    int replaced = 0;
    int mtxp = 0;
    int skipped = 0;
    std::vector<ResolvedEdit> edits;
    std::vector<std::string> warnings;
  };

  void addWarning(std::vector<std::string>& warnings, int& overflow, std::string message)
  {
    if (warnings.size() < 128) warnings.push_back(std::move(message));
    else ++overflow;
  }

  QJsonArray warningsJson(std::vector<std::string> const& warnings, int overflow)
  {
    QJsonArray result;
    for (auto const& warning : warnings) result.append(QString::fromStdString(warning));
    if (overflow) result.append(QString("(+%1 more warnings)").arg(overflow));
    return result;
  }

  bool sameLayerIdentity(LayerMetrics const& left, LayerMetrics const& right)
  {
    if (left.has_file_data_id && right.has_file_data_id)
      return left.file_data_id == right.file_data_id;
    if (left.has_file_data_id != right.has_file_data_id) return false;
    return left.asset == right.asset;
  }

  void simulateErase(std::vector<LayerMetrics>& layers, int slot)
  {
    layers.erase(layers.begin() + slot);
  }

  void simulateMerge(std::vector<LayerMetrics>& layers, int target, int source)
  {
    auto& into = layers[std::size_t(target)];
    auto const from = layers[std::size_t(source)];
    into.max_weight = std::max(into.max_weight, from.max_weight);
    into.mean_weight = std::min(255.0, into.mean_weight + from.mean_weight);
    into.mean_positive = std::min(255.0, into.mean_positive + from.mean_positive);
    into.coverage_texels = std::max(into.coverage_texels, from.coverage_texels);
    into.dominant_texels = std::min(4096, into.dominant_texels + from.dominant_texels);
    layers.erase(layers.begin() + source);
  }

  ChunkPlan simulateChunkEdits(MapChunk& chunk, std::vector<EditOperation> const& operations)
  {
    ChunkPlan plan;
    plan.chunk = &chunk;
    auto& set = *chunk.texture_set;
    auto layers = layerMetrics(set);
    plan.before = int(layers.size());
    auto warning = [&plan](std::string message)
    {
      if (plan.warnings.size() < 32) plan.warnings.push_back(std::move(message));
    };

    for (auto const& operation : operations)
    {
      switch (operation.kind)
      {
      case EditOperation::Kind::remove:
      {
        int slot;
        try { slot = resolveLayerSlot(layers, operation.first, "target"); }
        catch (std::runtime_error const& error) { warning(error.what()); ++plan.skipped; break; }
        if (slot == 0)
        {
          warning("slot 0 (base layer) cannot be removed.");
          ++plan.skipped;
          break;
        }
        auto const& layer = layers[std::size_t(slot)];
        bool const zero = layer.max_weight <= 0 || layer.coverage_texels == 0;
        if (operation.condition == "zero" && !zero) { ++plan.skipped; break; }
        if (operation.condition == "below" && !(layer.mean_weight < operation.below))
        {
          ++plan.skipped;
          break;
        }
        plan.edits.push_back({operation.kind, slot, -1, layer.file_data_id});
        simulateErase(layers, slot);
        ++plan.removed;
        break;
      }
      case EditOperation::Kind::merge:
      {
        int from, into;
        try
        {
          from = resolveLayerSlot(layers, operation.first, "from");
          into = resolveLayerSlot(layers, operation.second, "into");
        }
        catch (std::runtime_error const& error) { warning(error.what()); ++plan.skipped; break; }
        if (from == into)
        {
          warning("merge from and into refer to the same layer; skipped.");
          ++plan.skipped;
          break;
        }
        plan.edits.push_back({operation.kind, from, into, layers[std::size_t(from)].file_data_id});
        simulateMerge(layers, into, from);
        ++plan.merged;
        break;
      }
      case EditOperation::Kind::swap:
      {
        int a, b;
        try
        {
          a = resolveLayerSlot(layers, operation.first, "a");
          b = resolveLayerSlot(layers, operation.second, "b");
        }
        catch (std::runtime_error const& error) { warning(error.what()); ++plan.skipped; break; }
        if (a == b)
        {
          warning("swap a and b refer to the same layer; skipped.");
          ++plan.skipped;
          break;
        }
        plan.edits.push_back({operation.kind, a, b});
        std::swap(layers[std::size_t(a)], layers[std::size_t(b)]);
        ++plan.swapped;
        break;
      }
      case EditOperation::Kind::replace:
      {
        int from;
        try { from = resolveLayerSlot(layers, operation.first, "from"); }
        catch (std::runtime_error const& error) { warning(error.what()); ++plan.skipped; break; }
        auto const& key = operation.replacement;
        bool const replacement_has_id = key.hasFileDataID();
        std::string const replacement_asset = key.hasFilepath() ? key.filepath() : key.stringRepr();
        int existing = -1;
        for (int i = 0; i < int(layers.size()); ++i)
        {
          if (i == from) continue;
          auto const& candidate = layers[std::size_t(i)];
          bool const matches = replacement_has_id
            ? (candidate.has_file_data_id && candidate.file_data_id == key.fileDataID())
            : (!candidate.has_file_data_id && candidate.asset == replacement_asset);
          if (matches) { existing = i; break; }
        }
        plan.edits.push_back({operation.kind, from, existing, 0, operation.replacement, true});
        if (existing >= 0)
        {
          int const merged = std::min(from, existing);
          simulateMerge(layers, merged, std::max(from, existing));
          layers[std::size_t(merged)].has_file_data_id = replacement_has_id;
          layers[std::size_t(merged)].file_data_id = replacement_has_id ? key.fileDataID() : 0;
          layers[std::size_t(merged)].asset = replacement_asset;
          layers[std::size_t(merged)].material = texture_heightmapping_data{};
          layers[std::size_t(merged)].explicit_mtxp = false;
        }
        else
        {
          layers[std::size_t(from)].has_file_data_id = replacement_has_id;
          layers[std::size_t(from)].file_data_id = replacement_has_id ? key.fileDataID() : 0;
          layers[std::size_t(from)].asset = replacement_asset;
          layers[std::size_t(from)].material = texture_heightmapping_data{};
          layers[std::size_t(from)].explicit_mtxp = false;
        }
        ++plan.replaced;
        break;
      }
      case EditOperation::Kind::compact:
      {
        for (int i = 0; i < int(layers.size()); ++i)
        {
          for (int j = i + 1; j < int(layers.size());)
          {
            if (!sameLayerIdentity(layers[std::size_t(i)], layers[std::size_t(j)]))
            {
              ++j;
              continue;
            }
            plan.edits.push_back({EditOperation::Kind::merge, j, i,
                                  layers[std::size_t(i)].file_data_id});
            simulateMerge(layers, i, j);
            ++plan.merged;
          }
        }
        for (int i = int(layers.size()) - 1; i >= 1; --i)
        {
          auto const& layer = layers[std::size_t(i)];
          if (layer.max_weight > 0 && layer.coverage_texels > 0) continue;
          plan.edits.push_back({EditOperation::Kind::remove, i, -1, layer.file_data_id});
          simulateErase(layers, i);
          ++plan.removed;
        }
        break;
      }
      case EditOperation::Kind::mtxp:
      {
        int slot;
        try { slot = resolveLayerSlot(layers, operation.first, "target"); }
        catch (std::runtime_error const& error) { warning(error.what()); ++plan.skipped; break; }
        auto updated = layers[std::size_t(slot)].material;
        if (operation.set_uv) updated.uvScale = operation.material.uvScale;
        if (operation.set_height_scale) updated.heightScale = operation.material.heightScale;
        if (operation.set_height_offset) updated.heightOffset = operation.material.heightOffset;
        auto const& previous = layers[std::size_t(slot)].material;
        if (updated.uvScale == previous.uvScale && updated.heightScale == previous.heightScale
            && updated.heightOffset == previous.heightOffset)
        {
          ++plan.skipped;
          break;
        }
        plan.edits.push_back({EditOperation::Kind::mtxp, slot, -1, 0, FileKey{}, false, updated});
        layers[std::size_t(slot)].material = updated;
        layers[std::size_t(slot)].explicit_mtxp = true;
        ++plan.mtxp;
        break;
      }
      }
    }

    plan.after = int(layers.size());
    plan.changed = !plan.edits.empty();
    plan.structural = std::any_of(plan.edits.begin(), plan.edits.end(), [](ResolvedEdit const& edit)
    {
      return edit.kind != EditOperation::Kind::mtxp;
    });
    return plan;
  }

  void mergeLayerInto(TextureSet& set, int target, int source)
  {
    if (target == source || target < 0 || source < 0) return;
    if (std::size_t(target) >= set.num() || std::size_t(source) >= set.num()) return;
    set.create_temporary_alphamaps_if_needed();
    auto& temporary = set.getTempAlphamaps();
    if (temporary)
    {
      auto& map = *temporary;
      constexpr std::size_t texels = 64 * 64;
      for (std::size_t i = 0; i < texels; ++i)
        map[std::size_t(target)][i] += map[std::size_t(source)][i];
    }
    set.eraseTexture(std::size_t(source));
  }

  void applyChunkEdits(TextureSet& set, ChunkPlan const& plan, Noggit::NoggitRenderContext context)
  {
    for (auto const& edit : plan.edits)
    {
      switch (edit.kind)
      {
      case EditOperation::Kind::remove:
        set.eraseTexture(std::size_t(edit.slot));
        break;
      case EditOperation::Kind::merge:
        mergeLayerInto(set, edit.other, edit.slot);
        break;
      case EditOperation::Kind::swap:
        set.swap_layers(edit.slot, edit.other);
        break;
      case EditOperation::Kind::replace:
      {
        auto previous = set.texture(std::size_t(edit.slot));
        set.replace_texture(previous, scoped_blp_texture_reference(edit.replacement, context));
        break;
      }
      case EditOperation::Kind::mtxp:
        set.setHeightMappingData(std::size_t(edit.slot), edit.material);
        break;
      default:
        break;
      }
    }
  }

  struct EditTotals
  {
    int before = 0;
    int after = 0;
    int changed_chunks = 0;
    int structural_chunks = 0;
    int material_only_chunks = 0;
    int removed = 0;
    int merged = 0;
    int swapped = 0;
    int replaced = 0;
    int mtxp = 0;
    int skipped = 0;
  };

  QJsonObject chunkPlanJson(ChunkPlan const& plan)
  {
    return {{"tile", tileJson(*plan.chunk->mt)},
            {"chunk", QJsonArray{plan.chunk->px, plan.chunk->py}},
            {"before", plan.before},
            {"after", plan.after},
            {"changed", plan.changed},
            {"structural", plan.structural},
            {"removed", plan.removed},
            {"merged", plan.merged},
            {"swapped", plan.swapped},
            {"replaced", plan.replaced},
            {"mtxp", plan.mtxp},
            {"skipped", plan.skipped}};
  }

  QJsonObject editChunkLayers(MapView& view, QJsonObject const& args)
  {
    auto& world = *view.getWorld();
    bool const preview = previewRequested(args);
    auto const operations = parseEditOperations(world, args);
    auto const scope = resolveChunkScope(world, args, true);

    std::vector<ChunkPlan> plans;
    plans.reserve(scope.size());
    EditTotals totals;
    std::set<std::pair<std::size_t, std::size_t>> tiles;
    std::vector<std::string> warnings;
    int warning_overflow = 0;
    for (auto const& entry : scope)
    {
      tiles.insert({entry.tile->index.x, entry.tile->index.z});
      plans.push_back(simulateChunkEdits(*entry.chunk, operations));
      auto& plan = plans.back();
      totals.before += plan.before;
      totals.after += plan.after;
      totals.removed += plan.removed;
      totals.merged += plan.merged;
      totals.swapped += plan.swapped;
      totals.replaced += plan.replaced;
      totals.mtxp += plan.mtxp;
      totals.skipped += plan.skipped;
      if (plan.changed)
      {
        ++totals.changed_chunks;
        if (plan.structural) ++totals.structural_chunks;
        else ++totals.material_only_chunks;
      }
      for (auto const& warning : plan.warnings)
        addWarning(warnings, warning_overflow,
                   QString("Tile [%1,%2] chunk [%3,%4]: %5")
                     .arg(entry.tile->index.x).arg(entry.tile->index.z)
                     .arg(entry.chunk->px).arg(entry.chunk->py)
                     .arg(QString::fromStdString(warning)).toStdString());
    }

    bool const applied = !preview && totals.changed_chunks > 0;
    if (applied)
    {
      Edit action(view, Noggit::ActionFlags::eCHUNKS_TEXTURE);
      for (auto& plan : plans)
      {
        if (!plan.changed) continue;
        auto& set = *plan.chunk->texture_set;
        NOGGIT_CUR_ACTION->registerChunkTextureChange(plan.chunk, !plan.structural);
        applyChunkEdits(set, plan, view.getRenderContext());
        set.apply_alpha_changes();
        set.markDirty();
        if (plan.chunk->mt) plan.chunk->mt->changed = true;
        plan.after = int(set.num());
      }
      totals.after = 0;
      for (auto const& plan : plans) totals.after += plan.after;
      view.update();
    }

    QJsonArray detail;
    for (auto const& plan : plans)
      if (plan.changed) detail.append(chunkPlanJson(plan));

    return {{"applied", applied},
            {"tiles", tilesJson(tiles)},
            {"chunks", int(scope.size())},
            {"operations", int(operations.size())},
            {"before_layers", totals.before},
            {"after_layers", totals.after},
            {"changed_chunks", totals.changed_chunks},
            {"structural_chunks", totals.structural_chunks},
            {"material_only_chunks", totals.material_only_chunks},
            {"removed", totals.removed},
            {"merged", totals.merged},
            {"swapped", totals.swapped},
            {"replaced", totals.replaced},
            {"mtxp", totals.mtxp},
            {"skipped", totals.skipped},
            {"warnings", warningsJson(warnings, warning_overflow)},
            {"detail", detail}};
  }

  QJsonObject reduceChunkLayers(MapView& view, QJsonObject const& args)
  {
    auto& world = *view.getWorld();
    bool const preview = previewRequested(args);
    ReductionOptions options;
    if (args.contains("target_layers"))
      options.target_layers = int(integer(args, "target_layers", 1, MAX_TEXTURE_LAYERS - 1));
    if (args.contains("drop_below_weight"))
      options.drop_below_weight = number(args.value("drop_below_weight"), "drop_below_weight", 0, 255);
    if (args.contains("protect_dominant_ratio"))
      options.protect_dominant_ratio
        = number(args.value("protect_dominant_ratio"), "protect_dominant_ratio", 0, 1);
    if (args.contains("merge_into"))
    {
      auto const mode = args.value("merge_into").toString("largest");
      if (mode != "largest" && mode != "base")
        throw std::runtime_error("merge_into must be largest or base.");
      options.merge_into_largest = mode == "largest";
    }
    if (args.contains("protect_fdids"))
    {
      auto const values = args["protect_fdids"].toArray();
      if (values.size() > MAX_TEXTURE_LAYERS)
        throw std::runtime_error("protect_fdids accepts at most 16 FileDataIDs.");
      for (auto value : values)
      {
        auto const id = number(value, "protect_fdids", 1, std::numeric_limits<unsigned>::max());
        if (std::trunc(id) != id)
          throw std::runtime_error("protect_fdids must contain integer FileDataIDs.");
        options.protect_file_data_ids.push_back(static_cast<std::uint32_t>(id));
      }
    }

    auto const scope = resolveChunkScope(world, args, true);
    struct ChunkReduction
    {
      ChunkRef entry;
      ReductionPlan plan;
    };
    std::vector<ChunkReduction> plans;
    plans.reserve(scope.size());
    for (auto const& entry : scope)
    {
      auto metrics = layerMetrics(*entry.chunk->texture_set);
      std::vector<LayerStats> layers(metrics.size());
      for (std::size_t i = 0; i < metrics.size(); ++i)
      {
        layers[i].file_data_id = metrics[i].has_file_data_id ? metrics[i].file_data_id : 0;
        layers[i].max_weight = metrics[i].max_weight;
        layers[i].mean_weight = metrics[i].mean_weight;
        layers[i].dominant_fraction = metrics[i].dominant_texels / 4096.0;
        layers[i].coverage_texels = metrics[i].coverage_texels;
      }
      plans.push_back({entry, Noggit::Mapping::BatchEdit::planLayerReduction(layers, options)});
    }

    struct Totals
    {
      int before_layers = 0;
      int after_layers = 0;
      int max_layers_before = 0;
      int max_layers_after = 0;
      int merges = 0;
      int removed = 0;
      int blocked = 0;
      int changed_chunks = 0;
      double max_weight_delta = 0.0;
    };
    Totals totals;
    std::set<std::pair<std::size_t, std::size_t>> tiles;
    QJsonArray blocked;
    std::vector<std::string> warnings;
    int warning_overflow = 0;
    for (auto& [entry, plan] : plans)
    {
      tiles.insert({entry.tile->index.x, entry.tile->index.z});
      totals.before_layers += plan.before;
      totals.after_layers += plan.after;
      totals.max_layers_before = std::max(totals.max_layers_before, plan.before);
      totals.max_layers_after = std::max(totals.max_layers_after, plan.after);
      totals.merges += plan.merges;
      totals.removed += plan.removed;
      totals.max_weight_delta = std::max(totals.max_weight_delta, plan.max_weight_delta);
      if (plan.changed()) ++totals.changed_chunks;
      if (plan.blocked)
      {
        ++totals.blocked;
        blocked.append(QJsonObject{{"tile", tileJson(*entry.tile)},
                                   {"chunk", QJsonArray{entry.chunk->px, entry.chunk->py}},
                                   {"after", plan.after},
                                   {"reason", QString::fromStdString(plan.blocked_reason)}});
        addWarning(warnings, warning_overflow,
                   QString("Tile [%1,%2] chunk [%3,%4] could not reach %5 layers: %6")
                     .arg(entry.tile->index.x).arg(entry.tile->index.z)
                     .arg(entry.chunk->px).arg(entry.chunk->py)
                     .arg(options.target_layers)
                     .arg(QString::fromStdString(plan.blocked_reason)).toStdString());
      }
    }

    bool const applied = !preview && totals.changed_chunks > 0;
    if (applied)
    {
      Edit action(view, Noggit::ActionFlags::eCHUNKS_TEXTURE);
      for (auto& [entry, plan] : plans)
      {
        if (!plan.changed()) continue;
        auto& set = *entry.chunk->texture_set;
        NOGGIT_CUR_ACTION->registerChunkTextureChange(entry.chunk, false);
        for (auto const& operation : plan.operations)
        {
          if (operation.kind == LayerOperationKind::remove)
            set.eraseTexture(std::size_t(operation.slot));
          else
            mergeLayerInto(set, operation.into, operation.slot);
        }
        set.apply_alpha_changes();
        set.markDirty();
        if (entry.chunk->mt) entry.chunk->mt->changed = true;
      }
      view.update();
    }

    QJsonArray detail;
    for (auto const& [entry, plan] : plans)
    {
      QJsonObject item{{"tile", tileJson(*entry.tile)},
                       {"chunk", QJsonArray{entry.chunk->px, entry.chunk->py}},
                       {"before", plan.before},
                       {"after", plan.after},
                       {"merges", plan.merges},
                       {"removed", plan.removed},
                       {"blocked", plan.blocked},
                       {"changed", plan.changed()},
                       {"max_weight_delta", plan.max_weight_delta},
                       {"appearance_risk", QString::fromStdString(plan.appearance_risk)}};
      if (plan.blocked) item["reason"] = QString::fromStdString(plan.blocked_reason);
      detail.append(item);
    }

    QJsonArray protect;
    for (auto id : options.protect_file_data_ids) protect.append(double(id));
    QJsonObject before{{"chunks", int(scope.size())},
                       {"total_layers", totals.before_layers},
                       {"max_layers", totals.max_layers_before},
                       {"chunks_over_target", 0},
                       {"chunks_over_layer_limit", 0}};
    QJsonObject after{{"chunks", int(scope.size())},
                      {"total_layers", totals.after_layers},
                      {"max_layers", totals.max_layers_after}};
    int over_before = 0, over_after = 0;
    for (auto const& [entry, plan] : plans)
    {
      if (plan.before > options.target_layers) ++over_before;
      if (plan.after > options.target_layers) ++over_after;
    }
    before["chunks_over_target"] = over_before;
    before["chunks_over_layer_limit"] = over_before;
    after["chunks_over_target"] = over_after;
    after["chunks_over_layer_limit"] = over_after;

    return {{"applied", applied},
            {"tiles", tilesJson(tiles)},
            {"chunks", int(scope.size())},
            {"options", QJsonObject{{"target_layers", options.target_layers},
                                    {"drop_below_weight", options.drop_below_weight},
                                    {"protect_fdids", protect},
                                    {"protect_dominant_ratio", options.protect_dominant_ratio},
                                    {"merge_into", options.merge_into_largest ? "largest" : "base"}}},
            {"before", before},
            {"after", after},
            {"merges", totals.merges},
            {"removed", totals.removed},
            {"max_weight_delta", totals.max_weight_delta},
            {"appearance_risk",
             QString::fromStdString(Noggit::Mapping::BatchEdit::appearanceRisk(totals.max_weight_delta))},
            {"blocked_chunks", totals.blocked},
            {"blocked", blocked},
            {"changed_chunks", totals.changed_chunks},
            {"warnings", warningsJson(warnings, warning_overflow)},
            {"detail", detail}};
  }

  // ---------------------------------------------------------------------
  // Object batch tools
  // ---------------------------------------------------------------------

  std::vector<std::uint32_t> uniqueUids(QJsonObject const& args)
  {
    auto const values = args["uids"].toArray();
    if (values.isEmpty() || values.size() > maxBatchObjects)
      throw std::runtime_error("Expected 1-256 object UIDs.");
    std::vector<std::uint32_t> result;
    std::set<std::uint32_t> seen;
    for (auto value : values)
    {
      auto const uid = number(value, "uids", 1, std::numeric_limits<unsigned>::max());
      if (std::trunc(uid) != uid) throw std::runtime_error("UIDs must be integers.");
      auto const id = static_cast<std::uint32_t>(uid);
      if (seen.insert(id).second) result.push_back(id);
    }
    return result;
  }

  void collectObjectTiles(SceneObject& object, std::set<std::pair<std::size_t, std::size_t>>& tiles)
  {
    for (auto* tile : object.getTiles())
      if (tile) tiles.insert({tile->index.x, tile->index.z});
    if (!object.getTiles().empty()) return;
    auto const& extents = object.getExtents();
    TileIndex const first(extents[0]), last(extents[1]);
    if (!first.is_valid() || !last.is_valid()) return;
    for (auto z = std::min(first.z, last.z); z <= std::max(first.z, last.z); ++z)
      for (auto x = std::min(first.x, last.x); x <= std::max(first.x, last.x); ++x)
        tiles.insert({x, z});
  }

  QJsonObject deleteModels(MapView& view, QJsonObject const& args)
  {
    auto& world = *view.getWorld();
    auto const uids = uniqueUids(args);
    bool const preview = booleanField(args, "preview", false);

    std::vector<std::uint32_t> existing, not_found;
    std::set<std::pair<std::size_t, std::size_t>> tiles;
    for (auto uid : uids)
    {
      auto* object = world.getObjectInstance(uid);
      if (!object)
      {
        not_found.push_back(uid);
        continue;
      }
      existing.push_back(uid);
      collectObjectTiles(*object, tiles);
    }

    std::vector<std::uint32_t> would_delete(existing);
    if (!preview && !existing.empty())
    {
      Edit action(view, Noggit::ActionFlags::eOBJECTS_REMOVED);
      for (auto uid : existing) world.deleteInstance(int(uid), true);
      world.wait_for_all_tile_updates();
      view.update();
    }

    QJsonArray deleted, failed, missing, pending;
    for (auto uid : existing)
    {
      if (preview) pending.append(double(uid));
      else if (world.getObjectInstance(uid)) failed.append(double(uid));
      else deleted.append(double(uid));
    }
    for (auto uid : not_found) missing.append(double(uid));
    return {{"applied", !preview && !existing.empty()},
            {"deleted", deleted},
            {"would_delete", pending},
            {"failed", failed},
            {"not_found", missing},
            {"requested", int(uids.size())},
            {"deleted_count", deleted.size()},
            {"affected_tiles", tilesJson(tiles)}};
  }

  struct ObjectTransform
  {
    bool has_translate = false, has_position = false;
    bool has_rotate = false, has_rotation = false;
    bool has_scale = false, has_scale_mult = false;
    bool snap_to_ground = false;
    glm::vec3 translate{0.f}, position{0.f}, rotate{0.f}, rotation{0.f};
    float scale = 1.f, scale_mult = 1.f;
  };

  ObjectTransform parseObjectTransform(QJsonObject const& args)
  {
    ObjectTransform transform;
    if (args.contains("translate")) transform.has_translate = true, transform.translate = vectorArgument(args, "translate");
    if (args.contains("position")) transform.has_position = true, transform.position = vectorArgument(args, "position");
    if (args.contains("rotate"))
    {
      transform.has_rotate = true;
      transform.rotate = vectorArgument(args, "rotate", 3600);
    }
    if (args.contains("rotation"))
    {
      transform.has_rotation = true;
      transform.rotation = vectorArgument(args, "rotation", 3600);
    }
    if (args.contains("scale"))
    {
      transform.has_scale = true;
      transform.scale = static_cast<float>(number(args.value("scale"), "scale",
                                                  SceneObject::min_scale(), SceneObject::max_scale()));
    }
    if (args.contains("scale_mult"))
    {
      transform.has_scale_mult = true;
      transform.scale_mult = static_cast<float>(number(args.value("scale_mult"), "scale_mult", 0.001, 1024));
    }
    transform.snap_to_ground = booleanField(args, "snap_to_ground", false);
    if (transform.has_translate && transform.has_position)
      throw std::runtime_error("Use translate or position, not both.");
    if (transform.has_rotate && transform.has_rotation)
      throw std::runtime_error("Use rotate or rotation, not both.");
    if (transform.has_scale && transform.has_scale_mult)
      throw std::runtime_error("Use scale or scale_mult, not both.");
    if (!transform.has_translate && !transform.has_position && !transform.has_rotate
        && !transform.has_rotation && !transform.has_scale && !transform.has_scale_mult
        && !transform.snap_to_ground)
      throw std::runtime_error("Provide at least one of translate, position, rotate, rotation, "
                               "scale, scale_mult or snap_to_ground.");
    return transform;
  }

  struct PlannedObjectTransform
  {
    std::uint32_t uid = 0;
    SceneObject* object = nullptr;
    glm::vec3 before_pos{0.f}, before_dir{0.f};
    float before_scale = 1.f;
    glm::vec3 after_pos{0.f}, after_dir{0.f};
    float after_scale = 1.f;
    bool changed = false;
    std::string error;
  };

  QJsonObject updateModels(MapView& view, QJsonObject const& args)
  {
    auto& world = *view.getWorld();
    bool const preview = previewRequested(args);
    auto const transform = parseObjectTransform(args);
    auto const uids = uniqueUids(args);

    std::vector<PlannedObjectTransform> planned;
    std::vector<std::uint32_t> not_found;
    std::set<std::pair<std::size_t, std::size_t>> tiles;
    for (auto uid : uids)
    {
      auto* object = world.getObjectInstance(uid);
      if (!object)
      {
        not_found.push_back(uid);
        continue;
      }
      PlannedObjectTransform item;
      item.uid = uid;
      item.object = object;
      item.before_pos = item.after_pos = object->pos;
      item.before_dir = item.after_dir = object->dir;
      item.before_scale = item.after_scale = object->scale;
      collectObjectTiles(*object, tiles);

      auto position = object->pos;
      auto direction = object->dir;
      auto scale = object->scale;
      if (transform.has_translate) position += transform.translate;
      else if (transform.has_position) position = transform.position;
      if (transform.has_rotation) direction = transform.rotation;
      else if (transform.has_rotate) direction += transform.rotate;
      if (transform.has_scale) scale = transform.scale;
      else if (transform.has_scale_mult) scale *= transform.scale_mult;
      scale = std::clamp(scale, SceneObject::min_scale(), SceneObject::max_scale());
      if (transform.snap_to_ground)
      {
        auto const ground = world.get_ground_height(position);
        position.y = ground.y;
      }
      if (!insideMap(position)) item.error = "The new object position is outside the map.";
      item.after_pos = position;
      item.after_dir = direction;
      item.after_scale = scale;
      item.changed = item.after_pos != item.before_pos
                  || item.after_dir != item.before_dir
                  || item.after_scale != item.before_scale;
      if (item.changed)
        tiles.insert({std::size_t(std::clamp(int(item.after_pos.x / TILESIZE), 0, 63)),
                      std::size_t(std::clamp(int(item.after_pos.z / TILESIZE), 0, 63))});
      planned.push_back(std::move(item));
    }

    int changed = 0;
    for (auto const& item : planned)
      if (item.changed && item.error.empty()) ++changed;

    bool const applied = !preview && changed > 0;
    if (applied)
    {
      Edit action(view, Noggit::ActionFlags::eOBJECTS_TRANSFORMED);
      for (auto& item : planned)
      {
        if (!item.changed || !item.error.empty()) continue;
        NOGGIT_CUR_ACTION->registerObjectTransformed(item.object);
        world.updateTilesEntry(item.object, model_update::remove);
        item.object->pos = item.after_pos;
        item.object->dir = item.after_dir;
        item.object->scale = item.after_scale;
        item.object->recalcExtents();
        world.updateTilesEntry(item.object, model_update::add);
      }
      world.wait_for_all_tile_updates();
      world.update_selection_pivot();
      view.update();
    }

    QJsonArray objects, missing;
    for (auto const& item : planned)
    {
      auto const& key = item.object->instance_model()->file_key();
      QJsonObject entry{{"uid", double(item.uid)},
                        {"type", item.object->which() == eMODEL ? "m2" : "wmo"},
                        {"asset", assetName(key)},
                        {"changed", item.changed && item.error.empty()},
                        {"before", QJsonObject{{"position", components(item.before_pos)},
                                               {"rotation", components(item.before_dir)},
                                               {"scale", double(item.before_scale)}}},
                        {"after", QJsonObject{{"position", components(item.after_pos)},
                                              {"rotation", components(item.after_dir)},
                                              {"scale", double(item.after_scale)}}}};
      if (!item.error.empty()) entry["error"] = QString::fromStdString(item.error);
      objects.append(entry);
    }
    for (auto uid : not_found) missing.append(double(uid));
    return {{"applied", applied},
            {"tiles", tilesJson(tiles)},
            {"objects", objects},
            {"changed", changed},
            {"not_found", missing},
            {"requested", int(uids.size())}};
  }

  struct ObjectLodInfo
  {
    bool has_source = false;
    bool lod_known = false;
    bool has_lod = false;
    bool has_lod_level = false;
    std::uint32_t lod_level = 0;
    std::uint32_t levels = 0;
    bool has_definition = false;
  };

  ObjectLodInfo objectLodInfo(SceneObject& object)
  {
    ObjectLodInfo info;
    Noggit::Formats::ADT::RetailObjectTransfer::PlacementSource const* source = nullptr;
    if (object.which() == eMODEL)
      source = static_cast<ModelInstance&>(object).retailSource.get();
    else
    {
      auto const& optional = static_cast<WMOInstance&>(object).retail_source();
      if (optional) source = &*optional;
    }
    if (!source) return info;
    info.has_source = true;
    info.lod_known = source->lodKnown;
    if (source->lod)
    {
      info.has_lod = true;
      info.levels = source->lod->levels;
      if (source->lod->lod)
      {
        info.has_lod_level = true;
        info.lod_level = *source->lod->lod;
      }
      info.has_definition = source->lod->definition.has_value();
    }
    return info;
  }

  QJsonObject inspectObjectLod(World& world, QJsonObject const& args)
  {
    auto const tiles = resolveTiles(world, args, 16);
    struct Group
    {
      std::string type;
      bool has_file_data_id = false;
      std::uint32_t file_data_id = 0;
      std::string asset;
      int placements = 0;
      int with_source = 0;
      int lod_known = 0;
      int with_lod = 0;
      int obj0_only = 0;
      int no_source = 0;
      bool truncated = false;
      std::vector<std::uint32_t> obj0_only_uids;
      std::map<unsigned, int> levels;
    };
    std::map<std::string, Group> groups;
    std::set<std::uint32_t> seen_uids;
    std::set<std::pair<std::size_t, std::size_t>> tile_set;
    int objects = 0, with_source = 0, obj0_only = 0, no_source = 0;
    for (auto* tile : tiles)
    {
      tile_set.insert({tile->index.x, tile->index.z});
      for (auto const& entry : tile->getObjectInstances())
      {
        for (auto* object : entry.second)
        {
          if (!object) continue;
          if (!seen_uids.insert(object->uid).second) continue;
          ++objects;
          auto const& key = object->instance_model()->file_key();
          auto const info = objectLodInfo(*object);
          auto const type = object->which() == eMODEL ? std::string("m2") : std::string("wmo");
          auto const group_key = type + ":" + (key.hasFileDataID()
            ? "fdid:" + std::to_string(key.fileDataID())
            : "asset:" + (key.hasFilepath() ? key.filepath() : key.stringRepr()));
          auto& group = groups[group_key];
          group.type = type;
          group.has_file_data_id = key.hasFileDataID();
          group.file_data_id = key.hasFileDataID() ? key.fileDataID() : 0;
          group.asset = key.hasFilepath() ? key.filepath() : key.stringRepr();
          ++group.placements;
          if (!info.has_source)
          {
            ++group.no_source;
            ++no_source;
            continue;
          }
          ++with_source;
          ++group.with_source;
          if (info.lod_known) ++group.lod_known;
          if (info.has_lod)
          {
            ++group.with_lod;
            ++group.levels[info.levels];
          }
          else
          {
            ++obj0_only;
            ++group.obj0_only;
            if (group.obj0_only_uids.size() < 256) group.obj0_only_uids.push_back(object->uid);
            else group.truncated = true;
          }
        }
      }
    }

    std::vector<std::pair<std::string, Group const*>> ordered;
    for (auto const& entry : groups) ordered.push_back({entry.first, &entry.second});
    std::sort(ordered.begin(), ordered.end(), [](auto const& a, auto const& b) {
      if (a.second->obj0_only != b.second->obj0_only)
        return a.second->obj0_only > b.second->obj0_only;
      return a.first < b.first;
    });
    QJsonArray group_json;
    for (auto const& [key, group] : ordered)
    {
      QJsonObject entry{{"type", QString::fromStdString(group->type)},
                        {"asset", QString::fromStdString(group->asset)},
                        {"placements", group->placements},
                        {"with_retail_source", group->with_source},
                        {"lod_known", group->lod_known},
                        {"with_lod", group->with_lod},
                        {"obj0_only", group->obj0_only},
                        {"no_retail_source", group->no_source},
                        {"lod_missing", group->obj0_only != 0}};
      if (group->has_file_data_id) entry["file_data_id"] = double(group->file_data_id);
      QJsonObject levels;
      for (auto const& [mask, count] : group->levels)
        levels[QString::number(mask)] = count;
      entry["lod_levels"] = levels;
      QJsonArray uid_list;
      for (auto uid : group->obj0_only_uids) uid_list.append(double(uid));
      entry["obj0_only_uids"] = uid_list;
      if (group->truncated) entry["obj0_only_uids_truncated"] = true;
      group_json.append(entry);
    }
    return {{"tiles", tilesJson(tile_set)},
            {"groups", group_json},
            {"summary", QJsonObject{{"tiles", int(tiles.size())},
                                    {"objects", objects},
                                    {"groups", int(groups.size())},
                                    {"with_retail_source", with_source},
                                    {"obj0_only", obj0_only},
                                    {"no_retail_source", no_source}}}};
  }

  // ---------------------------------------------------------------------
  // Retail ADT material (MTXP) batch editing
  // ---------------------------------------------------------------------

  void requireRetailClient()
  {
    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    if (!client || client->version() != BlizzardArchive::ClientVersion::RETAIL)
      throw std::runtime_error("ADT material (MTXP) edits require a Retail map.");
  }

  struct MaterialRequest
  {
    std::uint32_t file_data_id = 0;
    bool set_uv = false, set_height_scale = false, set_height_offset = false;
    texture_heightmapping_data values;
  };

  std::vector<MaterialRequest> parseMaterialRequests(QJsonObject const& args)
  {
    auto const values = args["materials"].toArray();
    if (values.isEmpty() || values.size() > maxMaterialCount)
      throw std::runtime_error("Expected 1-256 material records.");
    std::vector<MaterialRequest> result;
    std::set<std::uint32_t> seen;
    for (auto value : values)
    {
      if (!value.isObject()) throw std::runtime_error("Each material record must be an object.");
      auto object = value.toObject();
      auto const id = number(object.value("file_data_id"), "file_data_id", 1,
                             std::numeric_limits<unsigned>::max());
      if (std::trunc(id) != id) throw std::runtime_error("file_data_id must be an integer.");
      MaterialRequest request;
      request.file_data_id = static_cast<std::uint32_t>(id);
      if (!seen.insert(request.file_data_id).second)
        throw std::runtime_error("Duplicate file_data_id in materials.");
      if (object.contains("uv_scale"))
      {
        auto const scale = number(object.value("uv_scale"), "uv_scale", 0, 15);
        if (std::trunc(scale) != scale) throw std::runtime_error("uv_scale must be an integer.");
        request.values.uvScale = static_cast<std::uint32_t>(scale);
        request.set_uv = true;
      }
      if (object.contains("height_scale"))
      {
        request.values.heightScale
          = static_cast<float>(number(object.value("height_scale"), "height_scale", -65536, 65536));
        request.set_height_scale = true;
      }
      if (object.contains("height_offset"))
      {
        request.values.heightOffset
          = static_cast<float>(number(object.value("height_offset"), "height_offset", -65536, 65536));
        request.set_height_offset = true;
      }
      if (!request.set_uv && !request.set_height_scale && !request.set_height_offset)
        throw std::runtime_error("Each material needs uv_scale, height_scale or height_offset.");
      result.push_back(request);
    }
    return result;
  }

  struct MaterialPlan
  {
    MaterialRequest request;
    bool present = false;
    int chunks = 0;
    int changed_chunks = 0;
    bool has_current = false;
    texture_heightmapping_data current;
    texture_heightmapping_data updated;
  };

  QJsonObject setAdtMaterial(MapView& view, QJsonObject const& args)
  {
    requireRetailClient();
    auto& world = *view.getWorld();
    bool const preview = previewRequested(args);
    auto const tiles = resolveTiles(world, args, 16);
    auto const requests = parseMaterialRequests(args);

    std::set<std::pair<std::size_t, std::size_t>> tile_set;
    QJsonArray tile_json;
    int total_changed_materials = 0, total_changed_chunks = 0, total_missing = 0;
    struct TilePlan
    {
      MapTile* tile = nullptr;
      std::vector<MaterialPlan> materials;
    };
    std::vector<TilePlan> plans;
    for (auto* tile : tiles)
    {
      tile_set.insert({tile->index.x, tile->index.z});
      TilePlan plan;
      plan.tile = tile;
      for (auto const& request : requests)
      {
        MaterialPlan material;
        material.request = request;
        for (int cz = 0; cz < 16; ++cz)
        {
          for (int cx = 0; cx < 16; ++cx)
          {
            auto* chunk = tile->getChunk(unsigned(cx), unsigned(cz));
            if (!chunk || !chunk->texture_set) continue;
            auto& set = *chunk->texture_set;
            auto const& textures = *set.getTextures();
            bool chunk_has_material = false;
            for (std::size_t layer = 0; layer < set.num(); ++layer)
            {
              auto const& key = textures[layer]->file_key();
              if (!key.hasFileDataID() || key.fileDataID() != request.file_data_id) continue;
              chunk_has_material = true;
              auto updated = set.effectiveHeightMappingData(layer);
              auto const current = updated;
              if (request.set_uv) updated.uvScale = request.values.uvScale;
              if (request.set_height_scale) updated.heightScale = request.values.heightScale;
              if (request.set_height_offset) updated.heightOffset = request.values.heightOffset;
              if (updated.uvScale == current.uvScale && updated.heightScale == current.heightScale
                  && updated.heightOffset == current.heightOffset)
                continue;
              if (!material.has_current)
              {
                material.has_current = true;
                material.current = current;
                material.updated = updated;
              }
              ++material.changed_chunks;
            }
            if (chunk_has_material) ++material.chunks;
          }
        }
        material.present = material.chunks > 0;
        if (!material.present) ++total_missing;
        else if (material.changed_chunks > 0) ++total_changed_materials;
        total_changed_chunks += material.changed_chunks;
        plan.materials.push_back(std::move(material));
      }
      plans.push_back(std::move(plan));
    }

    bool const applied = !preview && total_changed_chunks > 0;
    if (applied)
    {
      Edit action(view, Noggit::ActionFlags::eCHUNKS_TEXTURE);
      for (auto& plan : plans)
      {
        for (auto const& material : plan.materials)
        {
          if (!material.present || material.changed_chunks == 0) continue;
          plan.tile->setTextureMaterialSettings(material.request.file_data_id,
                                                material.updated,
                                                material.request.set_uv,
                                                material.request.set_height_scale,
                                                material.request.set_height_offset);
        }
      }
      view.update();
    }

    for (auto const& plan : plans)
    {
      QJsonArray materials;
      int tile_changed = 0;
      for (auto const& material : plan.materials)
      {
        tile_changed += material.changed_chunks;
        QJsonObject entry{{"file_data_id", double(material.request.file_data_id)},
                          {"present", material.present},
                          {"chunks", material.chunks},
                          {"changed_chunks", material.changed_chunks}};
        if (material.has_current)
        {
          entry["current"] = materialJson(material.current);
          entry["requested"] = materialJson(material.updated);
        }
        materials.append(entry);
      }
      tile_json.append(QJsonObject{{"tile", tileJson(*plan.tile)},
                                   {"materials", materials},
                                   {"changed_chunks", tile_changed}});
    }

    return {{"applied", applied},
            {"tiles", tile_json},
            {"tile_indices", tilesJson(tile_set)},
            {"materials", int(requests.size())},
            {"changed_materials", total_changed_materials},
            {"changed_chunks", total_changed_chunks},
            {"missing_materials", total_missing}};
  }

  // ---------------------------------------------------------------------
  // Area ID and MCSH batch editing
  // ---------------------------------------------------------------------

  QJsonObject histogramJson(std::map<unsigned, int> const& histogram)
  {
    QJsonObject result;
    for (auto const& [id, count] : histogram)
      result[QString::number(id)] = count;
    return result;
  }

  QJsonObject editAreaId(MapView& view, QJsonObject const& args)
  {
    auto& world = *view.getWorld();
    bool const preview = previewRequested(args);
    auto const area_id = integer(args, "area_id", 0, 2147483647);
    auto const scope = resolveChunkScope(world, args, false);

    std::map<unsigned, int> histogram;
    std::set<std::pair<std::size_t, std::size_t>> tiles;
    std::vector<ChunkRef> changed;
    for (auto const& entry : scope)
    {
      tiles.insert({entry.tile->index.x, entry.tile->index.z});
      ++histogram[entry.chunk->areaID];
      if (entry.chunk->areaID != area_id) changed.push_back(entry);
    }

    std::map<unsigned, int> after = histogram;
    for (auto const& entry : changed)
    {
      auto const previous = entry.chunk->areaID;
      if (--after[previous] <= 0) after.erase(previous);
      ++after[unsigned(area_id)];
    }

    if (!preview && !changed.empty())
    {
      Edit action(view, Noggit::ActionFlags::eCHUNKS_AREAID);
      for (auto const& entry : changed)
      {
        NOGGIT_CUR_ACTION->registerChunkAreaIDChange(entry.chunk);
        entry.chunk->setAreaID(int(area_id));
      }
      view.update();
    }

    return {{"applied", !preview && !changed.empty()},
            {"area_id", double(area_id)},
            {"tiles", tilesJson(tiles)},
            {"chunks", int(scope.size())},
            {"changed_chunks", int(changed.size())},
            {"histogram", histogramJson(histogram)},
            {"after_histogram", histogramJson(after)}};
  }

  struct ShadowTarget
  {
    MapTile* tile = nullptr;
    MapChunk* chunk = nullptr;
    std::vector<std::pair<int, int>> cells; // empty = whole chunk
  };

  int shadowChangedCells(MapChunk& chunk, std::vector<std::pair<int, int>> const& cells, int target)
  {
    if (cells.empty())
    {
      int changed = 0;
      for (std::size_t i = 0; i < 64 * 64; ++i)
        if (chunk._shadow_map[i] != target) ++changed;
      return changed;
    }
    int changed = 0;
    for (auto const& [x, z] : cells)
      if (chunk._shadow_map[z * 64 + x] != target) ++changed;
    return changed;
  }

  QJsonObject editShadows(MapView& view, QJsonObject const& args)
  {
    auto& world = *view.getWorld();
    bool const preview = previewRequested(args);
    if (!args.contains("shadow") || !args.value("shadow").isBool())
      throw std::runtime_error("Pass shadow=true to paint or shadow=false to clear MCSH cells.");
    bool const shadow = args.value("shadow").toBool();
    int const mcsh_value = shadow ? 85 : 0;

    std::vector<ShadowTarget> targets;
    bool cells_mode = false;
    if (args.contains("cells"))
    {
      cells_mode = true;
      auto const values = args["cells"].toArray();
      if (values.isEmpty() || values.size() > 4096)
        throw std::runtime_error("Expected 1-4096 MCSH cells.");
      std::map<std::tuple<std::size_t, std::size_t, int, int>, std::size_t> index;
      for (auto value : values)
      {
        if (!value.isObject()) throw std::runtime_error("Each MCSH cell must be an object.");
        auto object = value.toObject();
        auto tile = tileArgument(object.value("tile"));
        auto chunk_index = tileArgument(object.value("chunk"), 15);
        auto cell = tileArgument(object.value("cell"), 63);
        auto key = std::make_tuple(tile.x, tile.z, int(chunk_index.x), int(chunk_index.z));
        auto found = index.find(key);
        if (found == index.end())
        {
          auto& tile_ref = loadedTile(world, tile);
          auto* chunk = tile_ref.getChunk(unsigned(chunk_index.x), unsigned(chunk_index.z));
          if (!chunk)
            throw std::runtime_error(QString("Tile [%1,%2] has no chunk [%3,%4].")
              .arg(tile.x).arg(tile.z).arg(chunk_index.x).arg(chunk_index.z).toStdString());
          found = index.emplace(key, targets.size()).first;
          targets.push_back({&tile_ref, chunk, {}});
        }
        targets[found->second].cells.emplace_back(int(cell.x), int(cell.z));
      }
    }
    else
    {
      auto const scope = resolveChunkScope(world, args, false);
      for (auto const& entry : scope) targets.push_back({entry.tile, entry.chunk, {}});
    }

    std::set<std::pair<std::size_t, std::size_t>> tiles;
    int changed_cells = 0, changed_chunks = 0;
    for (auto const& entry : targets)
    {
      tiles.insert({entry.tile->index.x, entry.tile->index.z});
      int const cell_count = shadowChangedCells(*entry.chunk, entry.cells, mcsh_value);
      if (cell_count > 0) ++changed_chunks;
      changed_cells += cell_count;
    }

    bool const applied = !preview && changed_cells > 0;
    if (applied)
    {
      Edit action(view, Noggit::ActionFlags::eCHUNK_SHADOWS);
      for (auto const& entry : targets)
      {
        auto const cell_count = shadowChangedCells(*entry.chunk, entry.cells, mcsh_value);
        if (cell_count == 0) continue;
        NOGGIT_CUR_ACTION->registerChunkShadowChange(entry.chunk);
        if (entry.cells.empty())
          std::fill(entry.chunk->_shadow_map, entry.chunk->_shadow_map + 64 * 64,
                    static_cast<std::uint8_t>(mcsh_value));
        else
          for (auto const& [x, z] : entry.cells)
            entry.chunk->_shadow_map[z * 64 + x] = static_cast<std::uint8_t>(mcsh_value);
        entry.chunk->registerChunkUpdate(ChunkUpdateFlags::SHADOW);
        if (entry.chunk->mt) entry.chunk->mt->changed = true;
      }
      view.update();
    }

    QJsonArray detail;
    for (auto const& entry : targets)
    {
      auto const cell_count = shadowChangedCells(*entry.chunk, entry.cells, mcsh_value);
      if (cell_count == 0 && !preview) continue;
      detail.append(QJsonObject{{"tile", tileJson(*entry.tile)},
                                {"chunk", QJsonArray{entry.chunk->px, entry.chunk->py}},
                                {"cells", int(entry.cells.size())},
                                {"changed_cells", cell_count}});
    }
    return {{"applied", applied},
            {"shadow", shadow},
            {"mode", cells_mode ? "cells" : "chunks"},
            {"tiles", tilesJson(tiles)},
            {"chunks", int(targets.size())},
            {"chunks_changed", changed_chunks},
            {"changed_cells", changed_cells},
            {"detail", detail}};
  }

  // === PART3 ===
}

QJsonObject Noggit::Mapping::batchCommand(MapView& view, QString const& name, QJsonObject const& args)
{
  if (name == "scan_tile_chunks") return scanTileChunks(*view.getWorld(), args);
  if (name == "inspect_chunk") return inspectChunk(*view.getWorld(), args);
  if (name == "inspect_object_lod") return inspectObjectLod(*view.getWorld(), args);
  if (name == "edit_chunk_layers") return editChunkLayers(view, args);
  if (name == "reduce_chunk_layers") return reduceChunkLayers(view, args);
  if (name == "delete_models") return deleteModels(view, args);
  if (name == "update_models") return updateModels(view, args);
  if (name == "set_adt_material") return setAdtMaterial(view, args);
  if (name == "edit_area_id") return editAreaId(view, args);
  if (name == "edit_shadows") return editShadows(view, args);
  throw std::runtime_error("Unknown batch mapping tool.");
}
