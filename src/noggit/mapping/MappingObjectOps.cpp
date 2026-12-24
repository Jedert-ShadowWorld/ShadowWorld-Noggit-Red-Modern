// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/mapping/MappingObjectOps.hpp>

#include <noggit/ActionManager.hpp>
#include <noggit/AsyncObject.h>
#include <noggit/ChunkWater.hpp>
#include <noggit/MapChunk.h>
#include <noggit/MapHeaders.h>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/ModelInstance.h>
#include <noggit/WMOInstance.h>
#include <noggit/World.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/texture_set.hpp>

#include <ClientData.hpp>
#include <Listfile.hpp>

#include <QJsonArray>
#include <QJsonValue>
#include <QRegularExpression>
#include <QString>

#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
  using FileKey = BlizzardArchive::Listfile::FileKey;

  constexpr int maxReplacements = 128;
  constexpr int maxScatterObjects = 128;
  // Rejection budget per requested prop. Enough for dense packs while keeping a
  // hostile "count=128, radius=1, min_spacing=250" request fast.
  constexpr int maxScatterAttempts = 256;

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

  QJsonArray components(glm::vec3 const& value)
  {
    return {double(value.x), double(value.y), double(value.z)};
  }

  QJsonArray tileJson(TileIndex const& index) { return {int(index.x), int(index.z)}; }

  QJsonArray tilesJson(std::set<TileIndex> const& tiles)
  {
    QJsonArray result;
    for (auto const& tile : tiles) result.append(tileJson(tile));
    return result;
  }

  bool insideMap(glm::vec3 const& pos)
  {
    return pos.x >= 0.f && pos.x < TILESIZE * 64 && pos.z >= 0.f && pos.z < TILESIZE * 64;
  }

  void requireResidentTile(World& world, glm::vec3 const& pos)
  {
    if (!insideMap(pos)) throw std::runtime_error("The position is outside the map.");
    TileIndex const index(pos);
    auto* tile = world.mapIndex.getTile(index);
    if (!world.mapIndex.hasTile(index) || !tile || !tile->finishedLoading() || tile->loading_failed())
      throw std::runtime_error(QString("Tile [%1,%2] is not loaded.").arg(index.x).arg(index.z).toStdString());
  }

  // Same RAII undo scope the terrain/object tools use: every mutation made while
  // this object is alive becomes one undo step.
  struct Edit
  {
    Edit(MapView& view, int flags)
    {
      if (NOGGIT_CUR_ACTION)
        throw std::runtime_error("Finish the active editor action before editing the map.");
      NOGGIT_ACTION_MGR->beginAction(&view, flags);
    }
    ~Edit() { NOGGIT_ACTION_MGR->endAction(); }
  };

  // Validates a client-relative model path the same way place_model does. Only
  // .m2/.wmo paths are accepted and traversal/unsafe file names are rejected
  // before the listfile is consulted.
  QString clientAsset(QJsonObject const& args, QString const& field, bool allow_wmo)
  {
    auto path = args.value(field).toString().replace('\\', '/');
    static QRegularExpression const forbidden(R"([<>:"|?*\x00-\x1f])");
    static QRegularExpression const reserved(R"(^(con|prn|aux|nul|com[1-9]|lpt[1-9])(\.|$))",
                                               QRegularExpression::CaseInsensitiveOption);
    bool const m2 = path.endsWith(".m2", Qt::CaseInsensitive);
    bool const wmo = path.endsWith(".wmo", Qt::CaseInsensitive);
    if (path.size() < 4 || path.size() > 512 || forbidden.match(path).hasMatch() || !(m2 || (allow_wmo && wmo)))
      throw std::runtime_error(QString("%1 must be a client-relative %2 path.")
        .arg(field, allow_wmo ? ".m2 or .wmo" : ".m2").toStdString());
    for (auto const& segment : path.split('/'))
      if (segment.isEmpty() || segment.endsWith('.') || segment.endsWith(' ')
          || reserved.match(segment).hasMatch())
        throw std::runtime_error("Invalid client asset path.");
    return path;
  }

  FileKey resolveAsset(QString const& path)
  {
    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    if (!client) throw std::runtime_error("Client data is unavailable.");
    FileKey key(path.toStdString());
    key.deduceOtherComponent(client->listfile());
    if (!client->exists(key))
      throw std::runtime_error(QString("Asset not found in the project or client: %1").arg(path).toStdString());
    return key;
  }

  // shared_ptr keeps the concrete deleter: SceneObject has no virtual destructor.
  std::shared_ptr<SceneObject> makeInstance(FileKey const& key, bool is_wmo, MapView& view)
  {
    if (is_wmo) return std::make_shared<WMOInstance>(key, view.getRenderContext());
    return std::make_shared<ModelInstance>(key, view.getRenderContext());
  }

  // Mirrors place_model's placement preparation: load the asset, store the exact
  // transform, then make sure every resident tile the new bounds touch is loaded
  // so the tile update queue can attach it immediately.
  void prepareInstance(World& world, SceneObject& instance, glm::vec3 const& pos,
                       glm::vec3 const& rotation, float scale, std::string& error)
  {
    auto* asset = instance.instance_model();
    asset->wait_until_loaded();
    if (asset->loading_failed())
      throw std::runtime_error("The editor could not load the model asset.");
    instance.pos = pos;
    instance.dir = rotation;
    instance.scale = scale;
    instance.recalcExtents();
    auto const& bounds = instance.getExtents();
    if (!insideMap(bounds[0]) || !insideMap(bounds[1]))
    {
      error = "The model would extend outside the map.";
      return;
    }
    TileIndex const first(bounds[0]);
    TileIndex const last(bounds[1]);
    for (std::size_t z = first.z; z <= last.z; ++z)
      for (std::size_t x = first.x; x <= last.x; ++x)
      {
        TileIndex const tile(x, z);
        if (!world.mapIndex.hasTile(tile)) continue;
        auto* loaded = world.mapIndex.getTile(tile);
        if (!loaded || !loaded->finishedLoading() || loaded->loading_failed())
        {
          error = QString("Tile [%1,%2] is not loaded.").arg(x).arg(z).toStdString();
          return;
        }
      }
  }

  void addFootprint(World& world, std::set<TileIndex>& tiles, SceneObject& object)
  {
    auto const& bounds = object.getExtents();
    if (!insideMap(bounds[0]) || !insideMap(bounds[1])) return;
    TileIndex const first(bounds[0]);
    TileIndex const last(bounds[1]);
    for (std::size_t z = first.z; z <= last.z; ++z)
      for (std::size_t x = first.x; x <= last.x; ++x)
        if (world.mapIndex.hasTile(TileIndex(x, z))) tiles.emplace(x, z);
  }

  enum class TerrainStatus
  {
    ok,
    not_resident,
    no_terrain,
    hole,
    water,
  };

  struct TerrainProbe
  {
    TerrainStatus status = TerrainStatus::not_resident;
    float slope_degrees = 0.f;
  };

  // Samples the resident terrain under a scatter candidate. Holes use the same
  // high-resolution mask and water the same liquid subchunks as inspect_terrain,
  // and the slope comes from the four-triangle cell fan so it matches what the
  // terrain inspector reports for the same point.
  TerrainProbe probeTerrain(World& world, glm::vec3 const& pos)
  {
    TerrainProbe probe;
    if (!insideMap(pos)) return probe;
    TileIndex const index(pos);
    if (!world.mapIndex.hasTile(index)) return probe;
    auto* tile = world.mapIndex.getTile(index);
    if (!tile || !tile->finishedLoading() || tile->loading_failed()) return probe;
    int const chunkX = std::clamp(int((pos.x - tile->xbase) / CHUNKSIZE), 0, 15);
    int const chunkZ = std::clamp(int((pos.z - tile->zbase) / CHUNKSIZE), 0, 15);
    auto* chunk = tile->getChunk(static_cast<unsigned>(chunkX), static_cast<unsigned>(chunkZ));
    if (!chunk || !chunk->texture_set)
    {
      probe.status = TerrainStatus::no_terrain;
      return probe;
    }
    float const u = std::clamp((pos.x - chunk->xbase) / UNITSIZE, 0.f, 8.f);
    float const v = std::clamp((pos.z - chunk->zbase) / UNITSIZE, 0.f, 8.f);
    int const cellX = std::min(int(u), 7);
    int const cellZ = std::min(int(v), 7);
    if ((chunk->getHighResHoleMask() >> (cellZ * 8 + cellX)) & 1u)
    {
      probe.status = TerrainStatus::hole;
      return probe;
    }
    if (auto* liquid = chunk->liquid_chunk())
      for (auto& layer : *liquid->getLayers())
        if (layer.hasSubchunk(cellX, cellZ))
        {
          probe.status = TerrainStatus::water;
          return probe;
        }
    // Each 8x8 cell is a fan of four triangles around vertex 9 of its row; the
    // 145-vertex buffer interleaves 9-vertex outer rows with 8-vertex inner rows
    // so the cell corner advances by 17 per row.
    int const corner = cellZ * 17 + cellX;
    float const dx = u - static_cast<float>(cellX) - .5f;
    float const dz = v - static_cast<float>(cellZ) - .5f;
    int a, b;
    if (std::abs(dx) > std::abs(dz))
    {
      a = corner + (dx > 0 ? 1 : 0);
      b = a + 17;
    }
    else
    {
      a = corner + (dz > 0 ? 17 : 0);
      b = a + 1;
    }
    auto const& center = chunk->mVertices[corner + 9];
    auto const normal = glm::cross(chunk->mVertices[a] - center, chunk->mVertices[b] - center);
    float const lengthSquared = glm::dot(normal, normal);
    if (!(lengthSquared > 1.e-12f))
    {
      probe.status = TerrainStatus::no_terrain;
      return probe;
    }
    float const vertical = std::abs(normal.y) / std::sqrt(lengthSquared);
    probe.slope_degrees = glm::degrees(std::acos(std::clamp(vertical, 0.f, 1.f)));
    probe.status = TerrainStatus::ok;
    return probe;
  }

  QJsonObject replaceModels(MapView& view, QJsonObject const& args)
  {
    World& world = *view.getWorld();
    bool const preview = previewRequested(args);
    bool const preserve_scale = booleanField(args, "preserve_scale", true);
    bool const preserve_rotation = booleanField(args, "preserve_rotation", true);
    auto const path = clientAsset(args, "new_asset", true);
    bool const is_wmo = path.endsWith(".wmo", Qt::CaseInsensitive);

    auto const values = args.value("uids").toArray();
    if (values.isEmpty() || values.size() > maxReplacements)
      throw std::runtime_error("Expected 1-128 object UIDs.");
    std::vector<std::uint32_t> uids;
    std::set<std::uint32_t> seen;
    for (auto value : values)
    {
      auto const uid = number(value, "uids", 1, std::numeric_limits<std::uint32_t>::max());
      if (std::trunc(uid) != uid)
        throw std::runtime_error("UIDs must be integers.");
      auto const id = static_cast<std::uint32_t>(uid);
      if (seen.insert(id).second) uids.push_back(id);
    }

    auto const key = resolveAsset(path);

    struct Replacement
    {
      std::uint32_t old_uid = 0;
      std::uint32_t new_uid = 0;
      QString old_asset;
      glm::vec3 position{0.f};
      glm::vec3 rotation{0.f};
      float scale = 1.f;
      std::shared_ptr<SceneObject> instance;
      std::string error;
    };

    std::vector<Replacement> planned;
    std::vector<std::uint32_t> not_found;
    std::set<TileIndex> tiles;
    int valid = 0;
    for (auto uid : uids)
    {
      auto* source = world.getObjectInstance(uid);
      if (!source)
      {
        not_found.push_back(uid);
        continue;
      }
      Replacement replacement;
      replacement.old_uid = uid;
      auto const& source_key = source->instance_model()->file_key();
      replacement.old_asset = QString::fromStdString(
        source_key.hasFilepath() ? source_key.filepath() : source_key.stringRepr());
      replacement.position = source->pos;
      replacement.rotation = preserve_rotation ? source->dir : glm::vec3(0.f);
      replacement.scale = std::clamp(preserve_scale ? source->scale : 1.f,
                                     SceneObject::min_scale(), SceneObject::max_scale());
      replacement.instance = makeInstance(key, is_wmo, view);
      prepareInstance(world, *replacement.instance, replacement.position, replacement.rotation,
                      replacement.scale, replacement.error);
      addFootprint(world, tiles, *source);
      if (replacement.error.empty())
      {
        ++valid;
        addFootprint(world, tiles, *replacement.instance);
      }
      planned.push_back(std::move(replacement));
    }

    QJsonArray replacements;
    QJsonArray replaced;
    bool applied = false;
    if (!preview && valid > 0)
    {
      {
        Edit action(view, Noggit::ActionFlags::eOBJECTS_ADDED | Noggit::ActionFlags::eOBJECTS_REMOVED);
        // Add first and delete afterwards, like the editor's "Replace Models"
        // menu entry, so the removal never invalidates a replacement transform.
        for (auto& replacement : planned)
        {
          if (!replacement.error.empty()) continue;
          auto& next = *replacement.instance;
          next.uid = world.mapIndex.newGUID();
          replacement.new_uid = next.which() == eWMO
            ? world.add_wmo_instance(std::move(static_cast<WMOInstance&>(next)), true, true)
            : world.add_model_instance(std::move(static_cast<ModelInstance&>(next)), true, true);
        }
        for (auto& replacement : planned)
          if (replacement.error.empty())
            world.deleteInstance(static_cast<int>(replacement.old_uid), true);
      }
      world.wait_for_all_tile_updates();
      view.update();
      applied = true;
    }

    for (auto const& replacement : planned)
    {
      QJsonObject entry{{"old_uid", double(replacement.old_uid)},
                        {"old_asset", replacement.old_asset},
                        {"position", components(replacement.position)},
                        {"rotation", components(replacement.rotation)},
                        {"scale", double(replacement.scale)}};
      if (!replacement.error.empty()) entry["error"] = QString::fromStdString(replacement.error);
      else if (applied && replacement.new_uid)
      {
        entry["new_uid"] = double(replacement.new_uid);
        replaced.append(QJsonObject{{"old_uid", double(replacement.old_uid)},
                                    {"new_uid", double(replacement.new_uid)},
                                    {"position", components(replacement.position)}});
      }
      replacements.append(entry);
    }
    QJsonArray missing;
    for (auto uid : not_found) missing.append(double(uid));

    QJsonObject result{{"applied", applied},
                       {"asset", path},
                       {"type", is_wmo ? "wmo" : "m2"},
                       {"preserve_scale", preserve_scale},
                       {"preserve_rotation", preserve_rotation},
                       {"requested", int(uids.size())},
                       {"count", valid},
                       {"replacements", replacements},
                       {"affected_tiles", tilesJson(tiles)},
                       {"not_found", missing}};
    if (!preview) result["replaced"] = replaced;
    return result;
  }

  std::pair<float, float> scaleRange(QJsonObject const& args)
  {
    QJsonArray range;
    if (args.contains("scale_range"))
    {
      range = args.value("scale_range").toArray();
      if (range.size() != 2)
        throw std::runtime_error("scale_range must be an [min, max] array.");
    }
    auto const lowest = double(SceneObject::min_scale());
    auto const highest = double(SceneObject::max_scale());
    double const min = range.isEmpty() ? 0.85 : number(range[0], "scale_range[0]", lowest, highest);
    double const max = range.isEmpty() ? 1.15 : number(range[1], "scale_range[1]", lowest, highest);
    if (min > max)
      throw std::runtime_error("scale_range must satisfy min <= max.");
    return {float(min), float(max)};
  }

  QJsonObject scatterModels(MapView& view, QJsonObject const& args)
  {
    namespace Scatter = Noggit::Mapping::Scatter;
    World& world = *view.getWorld();
    bool const preview = previewRequested(args);
    bool const palette = args.contains("assets");
    if (palette && args.contains("asset"))
      throw std::runtime_error("Specify either asset or assets, not both.");
    auto const entries = palette ? args.value("assets").toArray() : QJsonArray{args.value("asset")};
    if (entries.isEmpty() || entries.size() > Scatter::maxAssets)
      throw std::runtime_error("assets must contain 1 to 32 distinct .m2 paths.");
    QJsonArray paths;
    std::vector<FileKey> keys;
    std::set<QString> unique;
    for (auto const& entry : entries)
    {
      auto const path = clientAsset(QJsonObject{{"asset", entry}}, "asset", false);
      auto key = resolveAsset(path);
      if (!unique.insert(path.toCaseFolded()).second || std::find(keys.begin(), keys.end(), key) != keys.end())
        throw std::runtime_error("The scatter palette contains a duplicate model.");
      paths.append(path);
      keys.push_back(std::move(key));
    }

    auto const point = args.value("center").toArray();
    if (point.size() != 2)
      throw std::runtime_error("center must be an [x, z] array.");
    auto const upper = double(std::nextafter(double(TILESIZE) * 64, 0.0));
    glm::vec3 const center{float(number(point[0], "center.x", 0, upper)), 0.f,
                           float(number(point[1], "center.z", 0, upper))};
    if (!insideMap(center))
      throw std::runtime_error("center is outside the map.");
    requireResidentTile(world, center);

    auto const radius = float(number(args.value("radius"), "radius", 1, 256));
    auto const count = integer(args, "count", 1, maxScatterObjects);
    auto const seed = args.contains("seed")
      ? integer(args, "seed", 0, std::numeric_limits<std::uint32_t>::max()) : 1u;
    auto const min_spacing = float(args.contains("min_spacing")
      ? number(args.value("min_spacing"), "min_spacing", 0, 1024) : 3.0);
    auto const [min_scale, max_scale] = scaleRange(args);
    bool const random_yaw = booleanField(args, "random_yaw", true);
    auto const max_slope = float(args.contains("max_slope_degrees")
      ? number(args.value("max_slope_degrees"), "max_slope_degrees", 0, 90) : 35.0);
    auto const sink_offset = float(args.contains("sink_offset")
      ? number(args.value("sink_offset"), "sink_offset", -1000, 1000) : -0.1);

    struct Placement
    {
      glm::vec3 position{0.f};
      glm::vec3 rotation{0.f};
      float scale = 1.f;
      float slope_degrees = 0.f;
      int variant = 0;
      std::shared_ptr<SceneObject> instance;
    };
    struct Skips
    {
      int outside_map = 0;
      int spacing = 0;
      int not_resident = 0;
      int no_terrain = 0;
      int hole = 0;
      int water = 0;
      int steep_slope = 0;
      int footprint_not_loaded = 0;
    };

    std::vector<Placement> planned;
    Skips skips;
    int attempts = 0;
    Scatter::Sampler sampler(seed);
    Scatter::Spacing spacing(min_spacing);
    // The local brush paints adjacent stamps. Include only loaded models of
    // this palette near the disk, leaving the old asset command stamp-local.
    if (palette && min_spacing > 0.f)
    {
      float const reach = radius + min_spacing;
      world.getModelInstanceStorage().for_each_m2_instance([&](ModelInstance const& instance)
      {
        auto const& pos = instance.pos;
        if (std::abs(pos.x - center.x) > reach || std::abs(pos.z - center.z) > reach)
          return;
        auto const& key = instance.instance_model()->file_key();
        if (std::find(keys.begin(), keys.end(), key) != keys.end())
          spacing.add(pos.x, pos.z);
      });
    }

    // Rejection sampling on resident terrain: draw a disk point, reject the same
    // deterministically until a candidate passes spacing, hole/water, slope and
    // model-footprint checks. Every random draw comes from the seeded mt19937 so
    // a preview and its apply reproduce the same placements.
    for (unsigned index = 0; index < count; ++index)
    {
      bool accepted = false;
      for (int attempt = 0; attempt < maxScatterAttempts && !accepted; ++attempt)
      {
        ++attempts;
        auto const [dx, dz] = sampler.offset(radius);
        glm::vec3 position{center.x + dx, 0.f, center.z + dz};
        if (!insideMap(position))
        {
          ++skips.outside_map;
          continue;
        }
        if (spacing.blocked(position.x, position.z))
        {
          ++skips.spacing;
          continue;
        }
        auto const probe = probeTerrain(world, position);
        switch (probe.status)
        {
          case TerrainStatus::not_resident: ++skips.not_resident; continue;
          case TerrainStatus::no_terrain: ++skips.no_terrain; continue;
          case TerrainStatus::hole: ++skips.hole; continue;
          case TerrainStatus::water: ++skips.water; continue;
          case TerrainStatus::ok: break;
        }
        if (probe.slope_degrees > max_slope)
        {
          ++skips.steep_slope;
          continue;
        }
        // get_ground_height is the editor's canonical snap; sink_offset plants
        // trunks/props slightly into the terrain so they do not float on slopes.
        position.y = world.get_ground_height(position).y + sink_offset;
        auto const rotation = glm::vec3(0.f, sampler.yaw(random_yaw), 0.f);
        auto const scale = sampler.scale(min_scale, max_scale);
        int const variant = sampler.variant(paths.size());
        auto instance = makeInstance(keys[variant], false, view);
        std::string error;
        prepareInstance(world, *instance, position, rotation, scale, error);
        if (!error.empty())
        {
          ++skips.footprint_not_loaded;
          continue;
        }
        spacing.add(position.x, position.z);
        planned.push_back({position, rotation, scale, probe.slope_degrees, variant, std::move(instance)});
        accepted = true;
      }
      if (!accepted) break;
    }

    std::set<TileIndex> tiles;
    QJsonArray placements;
    QJsonArray positions;
    for (auto const& placement : planned)
    {
      QJsonObject item{{"position", components(placement.position)},
                       {"rotation", components(placement.rotation)},
                       {"scale", double(placement.scale)},
                       {"slope_degrees", double(placement.slope_degrees)}};
      if (palette)
      {
        item["palette_index"] = placement.variant;
        item["asset"] = paths.at(placement.variant);
      }
      placements.append(item);
      positions.append(components(placement.position));
      addFootprint(world, tiles, *placement.instance);
    }

    if (!preview && args.contains("expected_placements")
        && args.value("expected_placements") != QJsonValue(placements))
      throw std::runtime_error("The scatter preview has changed. Preview again before applying.");

    QJsonArray placed_uids;
    bool applied = false;
    if (!preview && !planned.empty())
    {
      // Validate every new ID before starting the brush so a stale UID
      // counter cannot leave half a stamp on the map.
      if (NOGGIT_CUR_ACTION)
        throw std::runtime_error("Finish the current edit first.");
      for (auto& placement : planned)
      {
        auto& next = *placement.instance;
        next.uid = world.mapIndex.newGUID();
        if (!next.uid || world.getObjectInstance(next.uid))
          throw std::runtime_error("Duplicate placement ID. Check map UIDs before placing.");
      }
      NOGGIT_ACTION_MGR->beginAction(&view, Noggit::ActionFlags::eOBJECTS_ADDED);
      try
      {
        for (auto& placement : planned)
          placed_uids.append(double(world.add_model_instance(
            std::move(static_cast<ModelInstance&>(*placement.instance)), true, true)));
        world.wait_for_all_tile_updates();
      }
      catch (...)
      {
        NOGGIT_ACTION_MGR->endAction();
        NOGGIT_ACTION_MGR->undo();
        throw;
      }
      NOGGIT_ACTION_MGR->endAction();
      view.update();
      applied = true;
    }

    QJsonObject const skipped{{"outside_map", skips.outside_map},
                              {"spacing", skips.spacing},
                              {"not_resident", skips.not_resident},
                              {"no_terrain", skips.no_terrain},
                              {"hole", skips.hole},
                              {"water", skips.water},
                              {"steep_slope", skips.steep_slope},
                              {"footprint_not_loaded", skips.footprint_not_loaded}};
    QJsonObject result{{"applied", applied},
                       {"center", QJsonArray{double(center.x), double(center.z)}},
                       {"radius", double(radius)},
                       {"seed", double(seed)},
                       {"requested_count", int(count)},
                       {"count", int(planned.size())},
                       {"positions", positions},
                       {"placements", placements},
                       {"tiles", tilesJson(tiles)},
                       {"attempts", attempts},
                       {"skipped", skipped}};
    if (palette) result["assets"] = paths;
    else result["asset"] = paths.first();
    if (planned.size() < count) result["unplaced"] = int(count - static_cast<unsigned>(planned.size()));
    if (!preview) result["placed_uids"] = placed_uids;
    return result;
  }
}

QJsonObject Noggit::Mapping::objectOpsCommand(MapView& view, QString const& name, QJsonObject const& args)
{
  if (args.contains("operation_id"))
    throw std::runtime_error("The operation_id handshake is handled by the mapping endpoint; "
                             "preview the tool without an operation_id first.");
  if (name == "replace_models") return replaceModels(view, args);
  if (name == "scatter_models") return scatterModels(view, args);
  throw std::runtime_error("Unknown object operation tool.");
}
