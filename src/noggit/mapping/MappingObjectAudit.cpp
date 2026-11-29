// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/mapping/MappingObjectAudit.hpp>

#include <noggit/AsyncObject.h>
#include <noggit/MapTile.h>
#include <noggit/ModelInstance.h>
#include <noggit/SceneObject.hpp>
#include <noggit/TileIndex.hpp>
#include <noggit/WMOInstance.h>
#include <noggit/World.h>
#include <noggit/MapView.h>
#include <noggit/formats/adt/RetailObjectTransfer.hpp>
#include <noggit/map_index.hpp>

#include <Listfile.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <cmath>
#include <cstdint>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
  constexpr int maxScanTiles = 16;
  constexpr int defaultObjectLimit = 200;
  constexpr int maxObjectLimit = 500;
  constexpr double defaultFloatingThreshold = 0.5;
  constexpr double defaultSunkThreshold = -2.0;
  constexpr double maxThreshold = 100000.0;
  constexpr int maxAssetFilterLength = 256;

  [[noreturn]] void reject(QString const& message)
  {
    throw std::runtime_error(message.toStdString());
  }

  double finiteNumber(QJsonValue const& value, QString const& field)
  {
    auto const number = value.toDouble();
    if (!value.isDouble() || !std::isfinite(number))
      reject(field + " must be a finite number.");
    return number;
  }

  double thresholdArgument(QJsonObject const& args, QString const& field, double fallback)
  {
    if (!args.contains(field)) return fallback;
    auto const value = finiteNumber(args.value(field), field);
    if (value < -maxThreshold || value > maxThreshold)
      reject(QString("%1 must be between %2 and %3.").arg(field).arg(-maxThreshold).arg(maxThreshold));
    return value;
  }

  int integerArgument(QJsonObject const& args, QString const& field, int fallback, int low, int high)
  {
    if (!args.contains(field)) return fallback;
    auto const value = finiteNumber(args.value(field), field);
    if (std::trunc(value) != value || value < low || value > high)
      reject(QString("%1 must be an integer between %2 and %3.").arg(field).arg(low).arg(high));
    return static_cast<int>(value);
  }

  bool booleanArgument(QJsonObject const& args, QString const& field, bool fallback)
  {
    if (!args.contains(field)) return fallback;
    if (!args.value(field).isBool()) reject(field + " must be a boolean.");
    return args.value(field).toBool();
  }

  int tileCoordinate(QJsonValue const& value)
  {
    auto const number = finiteNumber(value, "tile");
    if (std::trunc(number) != number || number < 0 || number > 63)
      reject("Tile indices must be integers between 0 and 63.");
    return static_cast<int>(number);
  }

  TileIndex tileArgument(QJsonValue const& value)
  {
    auto const pair = value.toArray();
    if (pair.size() != 2) reject("Each tile must be an [x,z] index.");
    return TileIndex(static_cast<std::size_t>(tileCoordinate(pair[0])),
                     static_cast<std::size_t>(tileCoordinate(pair[1])));
  }

  std::vector<MapTile*> residentTiles(World& world, QJsonObject const& args)
  {
    std::vector<MapTile*> tiles;
    std::set<std::pair<std::size_t, std::size_t>> seen;
    auto add = [&tiles, &seen](MapTile* tile)
    {
      if (seen.emplace(tile->index.x, tile->index.z).second) tiles.push_back(tile);
    };

    if (args.contains("tiles"))
    {
      auto const values = args.value("tiles").toArray();
      if (values.isEmpty() || values.size() > maxScanTiles)
        reject(QString("tiles must contain 1-%1 [x,z] indices.").arg(maxScanTiles));
      for (auto const value : values)
      {
        auto const index = tileArgument(value);
        auto* tile = world.mapIndex.getTile(index);
        if (!tile || !tile->finishedLoading() || tile->loading_failed())
          reject(QString("Tile [%1,%2] is not resident.").arg(index.x).arg(index.z));
        add(tile);
      }
    }
    else
    {
      for (auto* tile : world.mapIndex.loaded_tiles())
      {
        if (!tile || !tile->finishedLoading() || tile->loading_failed()) continue;
        add(tile);
        if (static_cast<int>(tiles.size()) >= maxScanTiles) break;
      }
    }

    if (tiles.empty()) reject("No resident terrain tile matched the request.");
    return tiles;
  }

  QJsonArray tilesJson(std::vector<MapTile*> const& tiles)
  {
    QJsonArray result;
    for (auto const* tile : tiles)
      result.append(QJsonArray{static_cast<int>(tile->index.x), static_cast<int>(tile->index.z)});
    return result;
  }

  // Terrain height under the placement pivot, or nullopt when the terrain tile
  // that owns it is not resident. World::get_ground_height() samples through
  // MapIndex::for_chunk_at(), which marks the tile as changed; restore the
  // previous flag so a read-only audit never creates pending map edits.
  std::optional<double> groundHeightAt(World& world, glm::vec3 const& position)
  {
    TileIndex const index(position);
    if (!index.is_valid()) return std::nullopt;
    auto* tile = world.mapIndex.getTile(index);
    if (!tile || !tile->finishedLoading() || tile->loading_failed()) return std::nullopt;

    bool const was_changed = world.mapIndex.has_unsaved_changes(index);
    auto const ground = world.get_ground_height(position);
    if (!was_changed) world.mapIndex.unsetChanged(index);
    if (!std::isfinite(ground.y)) return std::nullopt;
    return double(ground.y);
  }

  struct PlacementSourceInfo
  {
    bool retail_source = false;
    bool has_lod = false;
  };

  PlacementSourceInfo placementSource(SceneObject& object)
  {
    if (object.which() == eMODEL)
    {
      auto const& source = static_cast<ModelInstance&>(object).retailSource;
      return source ? PlacementSourceInfo{true, source->lod.has_value()} : PlacementSourceInfo{};
    }
    auto const& source = static_cast<WMOInstance&>(object).retail_source();
    return source ? PlacementSourceInfo{true, source->lod.has_value()} : PlacementSourceInfo{};
  }

  struct ObjectRecord
  {
    SceneObject* object = nullptr;
    std::uint32_t uid = 0;
    bool wmo = false;
    bool has_file_data_id = false;
    std::uint32_t file_data_id = 0;
    QString asset;
    bool loading_failed = false;
    bool retail_source = false;
    bool obj0_only = false;
    std::optional<double> ground_y;
    bool floating = false;
    bool sunk = false;

    [[nodiscard]] bool hasIssue() const { return floating || sunk || loading_failed || obj0_only; }
  };

  QString assetPath(AsyncObject* asset)
  {
    if (!asset) return {};
    auto const& key = asset->file_key();
    return QString::fromStdString(key.hasFilepath() ? key.filepath() : key.stringRepr());
  }

  ObjectRecord readObject(World& world, SceneObject& object, double floating_threshold,
                          double sunk_threshold)
  {
    ObjectRecord record;
    record.object = &object;
    record.uid = object.uid;
    record.wmo = object.which() == eWMO;

    auto* asset = object.instance_model();
    record.loading_failed = !asset || asset->loading_failed();
    if (asset)
    {
      auto const& key = asset->file_key();
      record.has_file_data_id = key.hasFileDataID();
      record.file_data_id = key.hasFileDataID() ? key.fileDataID() : 0;
    }
    record.asset = assetPath(asset);

    auto const source = placementSource(object);
    record.retail_source = source.retail_source;
    record.obj0_only = !source.has_lod;

    record.ground_y = groundHeightAt(world, object.pos);
    if (record.ground_y)
    {
      auto const delta = double(object.pos.y) - *record.ground_y;
      record.floating = delta > floating_threshold;
      record.sunk = delta < sunk_threshold;
    }
    return record;
  }

  QJsonArray issuesJson(ObjectRecord const& record)
  {
    QJsonArray issues;
    if (record.floating) issues.append(QStringLiteral("floating"));
    if (record.sunk) issues.append(QStringLiteral("sunk"));
    if (record.loading_failed) issues.append(QStringLiteral("loading_failed"));
    if (record.obj0_only) issues.append(QStringLiteral("obj0_only"));
    return issues;
  }

  QJsonObject objectJson(ObjectRecord const& record)
  {
    auto const& position = record.object->pos;
    QJsonObject const flags{{"floating", record.floating},
                            {"sunk", record.sunk},
                            {"loading_failed", record.loading_failed},
                            {"obj0_only", record.obj0_only}};
    QJsonObject entry{{"uid", double(record.uid)},
                      {"type", record.wmo ? QStringLiteral("wmo") : QStringLiteral("m2")},
                      {"asset", record.asset},
                      {"position", QJsonArray{double(position.x), double(position.y), double(position.z)}},
                      {"rotation", QJsonArray{double(record.object->dir.x), double(record.object->dir.y),
                                              double(record.object->dir.z)}},
                      {"scale", double(record.object->scale)},
                      {"retail_source", record.retail_source},
                      {"flags", flags},
                      {"issues", issuesJson(record)}};
    if (record.has_file_data_id) entry["file_data_id"] = double(record.file_data_id);
    if (record.ground_y)
    {
      entry["ground_y"] = *record.ground_y;
      entry["ground_delta"] = double(position.y) - *record.ground_y;
    }
    else
    {
      entry["ground_y"] = QJsonValue(QJsonValue::Null);
      entry["ground_delta"] = QJsonValue(QJsonValue::Null);
    }
    return entry;
  }

  QJsonObject scanObjects(MapView& view, QJsonObject const& args)
  {
    auto* world = view.getWorld();
    if (!world) reject("The mapping world is unavailable.");

    auto const type = args.contains("type") ? args.value("type").toString() : QStringLiteral("all");
    if (type != "all" && type != "m2" && type != "wmo")
      reject("type must be all, m2 or wmo.");

    QString asset_filter;
    if (args.contains("asset_contains"))
    {
      auto const value = args.value("asset_contains");
      if (!value.isString()) reject("asset_contains must be a string.");
      asset_filter = value.toString().trimmed().toLower();
      if (asset_filter.isEmpty() || asset_filter.size() > maxAssetFilterLength)
        reject(QString("asset_contains must contain 1-%1 characters.").arg(maxAssetFilterLength));
    }

    auto const floating_threshold = thresholdArgument(args, "floating_threshold", defaultFloatingThreshold);
    auto const sunk_threshold = thresholdArgument(args, "sunk_threshold", defaultSunkThreshold);
    bool const only_issues = booleanArgument(args, "only_issues", false);
    int const limit = integerArgument(args, "limit", defaultObjectLimit, 1, maxObjectLimit);
    auto const tiles = residentTiles(*world, args);

    std::vector<ObjectRecord> records;
    std::unordered_set<SceneObject*> seen;
    int m2_count = 0, wmo_count = 0;
    for (auto* tile : tiles)
    {
      auto* uids = tile->get_uids();
      if (!uids) continue;
      for (auto const uid : *uids)
      {
        auto* object = world->getObjectInstance(uid);
        if (!object || !seen.insert(object).second) continue;
        bool const wmo = object->which() == eWMO;
        if (type == "m2" && wmo) continue;
        if (type == "wmo" && !wmo) continue;
        if (!asset_filter.isEmpty()
            && !assetPath(object->instance_model()).toLower().contains(asset_filter))
          continue;
        if (wmo) ++wmo_count;
        else ++m2_count;
        records.push_back(readObject(*world, *object, floating_threshold, sunk_threshold));
      }
    }

    int floating = 0, sunk = 0, loading_failed = 0, obj0_only = 0, ground_sampled = 0;
    for (auto const& record : records)
    {
      if (record.floating) ++floating;
      if (record.sunk) ++sunk;
      if (record.loading_failed) ++loading_failed;
      if (record.obj0_only) ++obj0_only;
      if (record.ground_y) ++ground_sampled;
    }

    QJsonArray objects;
    bool truncated = false;
    for (auto const& record : records)
    {
      if (only_issues && !record.hasIssue()) continue;
      if (static_cast<int>(objects.size()) >= limit)
      {
        truncated = true;
        break;
      }
      objects.append(objectJson(record));
    }

    return {{"tiles", tilesJson(tiles)},
            {"total_objects", static_cast<int>(records.size())},
            {"m2_count", m2_count},
            {"wmo_count", wmo_count},
            {"ground_sampled", ground_sampled},
            {"issue_counts", QJsonObject{{"floating", floating},
                                         {"sunk", sunk},
                                         {"loading_failed", loading_failed},
                                         {"obj0_only", obj0_only}}},
            {"objects", objects},
            {"returned", static_cast<int>(objects.size())},
            {"truncated", truncated},
            {"only_issues", only_issues},
            {"limit", limit},
            {"floating_threshold", floating_threshold},
            {"sunk_threshold", sunk_threshold}};
  }
}

QJsonObject Noggit::Mapping::objectAuditCommand(MapView& view, QString const& name,
                                                QJsonObject const& args)
{
  if (name == QLatin1String("scan_objects")) return scanObjects(view, args);
  throw std::runtime_error(QStringLiteral("Unknown object audit command: %1").arg(name).toStdString());
}
