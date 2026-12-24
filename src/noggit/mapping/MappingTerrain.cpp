// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/mapping/MappingTerrain.hpp>
#include <noggit/mapping/RowFit.hpp>
#include <noggit/mapping/MappingBrushScript.hpp>
#include <noggit/mapping/TerrainMaskWeights.hpp>
#include <noggit/RoadStroke.hpp>
#include <noggit/Brush.h>
#include <noggit/tool_enums.hpp>
#include <noggit/scripting/scripting_tool.hpp>

#include <noggit/ActionManager.hpp>
#include <noggit/ChunkWater.hpp>
#include <noggit/DBC.h>
#include <noggit/MapChunk.h>
#include <noggit/MapHeaders.h>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/Misc.h>
#include <noggit/Model.h>
#include <noggit/ModelInstance.h>
#include <noggit/WMOInstance.h>
#include <noggit/World.h>
#include <noggit/texture_set.hpp>
#include <noggit/application/NoggitApplication.hpp>
#include <ClientData.hpp>
#include <QJsonArray>
#include <QJsonDocument>
#include <QDir>
#include <QSaveFile>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <stdexcept>

namespace
{
  using Noggit::Mapping::takeField;
  using FileKey = BlizzardArchive::Listfile::FileKey;
  using WmoState = Noggit::Formats::ADT::RetailObjectTransfer::WmoState;
  constexpr double maxCoordinate = 100000;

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

  QJsonArray components(glm::vec3 const& value) { return {value.x, value.y, value.z}; }

  MapTile& loadedTile(World& world, TileIndex const& tile)
  {
    auto* loaded = world.mapIndex.getTile(tile);
    if (!loaded || !loaded->finishedLoading() || loaded->loading_failed())
      throw std::runtime_error(QString("Tile [%1,%2] is not loaded.").arg(tile.x).arg(tile.z).toStdString());
    return *loaded;
  }

}

bool Noggit::Mapping::isDiffuseTerrainPath(QString const& path)
{
  static QRegularExpression const forbidden(R"([<>:"|?*\\\x00-\x1f])");
  static QRegularExpression const reserved(R"(^(con|prn|aux|nul|com[1-9]|lpt[1-9])(\.|$))",
                                             QRegularExpression::CaseInsensitiveOption);
  // Accept every canonical client/project asset path, not only tileset/: custom
  // terrain such as world/wmo/.../terrain/*.blp is paintable too. Height maps
  // (_h.blp) and specular-only maps (_s.blp) are never diffuse terrain textures.
  if (path.size() < 5 || path.size() > 512 || !path.endsWith(".blp")
      || path.endsWith("_s.blp") || path.endsWith("_h.blp") || forbidden.match(path).hasMatch()) return false;
  for (auto const& part : path.split('/'))
    if (part.isEmpty() || part.endsWith('.') || part.endsWith(' ') || reserved.match(part).hasMatch()) return false;
  return true;
}

QJsonObject Noggit::Mapping::describeModel(SceneObject const& obj)
{
  auto const& key = obj.instance_model()->file_key();
  QJsonObject result{{"uid", static_cast<double>(obj.uid)}, {"type", obj.which() == eMODEL ? "m2" : "wmo"},
                     {"asset", QString::fromStdString(key.hasFilepath() ? key.filepath() : key.stringRepr())},
                     {"position", components(obj.pos)}, {"rotation", components(obj.dir)}, {"scale", obj.scale}};
  if (key.hasFileDataID())
    result["file_data_id"] = static_cast<double>(key.fileDataID());
  return result;
}

namespace
{
  using Noggit::Mapping::describeModel;

  QJsonObject listModels(World& world, glm::vec3 pos, QJsonObject const& args)
  {
    float radius = args.contains("radius") ? static_cast<float>(number(args["radius"], "radius", 1, 2048)) : 100.f;
    unsigned limit = args.contains("limit") ? integer(args, "limit", 1, 200) : 50;
    auto models = world.getObjectsInRange(pos, radius, false);
    auto end = models.begin() + std::min<size_t>(models.size(), limit);
    std::partial_sort(models.begin(), end, models.end(), [pos](SceneObject* a, SceneObject* b) {
      auto deltaA = a->pos - pos, deltaB = b->pos - pos;
      float distanceA = glm::dot(deltaA, deltaA), distanceB = glm::dot(deltaB, deltaB);
      return distanceA == distanceB ? a->uid < b->uid : distanceA < distanceB;
    });
    QJsonArray result;
    for (auto it = models.begin(); it != end; ++it)
      result.append(describeModel(**it));
    return {{"models", result}, {"total", static_cast<double>(models.size())}};
  }

  QString clientAsset(QJsonValue const& input)
  {
    auto path = input.toString().replace('\\', '/');
    static QRegularExpression const forbidden(R"([<>:"|?*\x00-\x1f])");
    static QRegularExpression const reserved(R"(^(con|prn|aux|nul|com[1-9]|lpt[1-9])(\.|$))",
                                               QRegularExpression::CaseInsensitiveOption);
    if (path.size() < 4 || path.size() > 512 || forbidden.match(path).hasMatch() ||
        !(path.endsWith(".m2", Qt::CaseInsensitive) || path.endsWith(".wmo", Qt::CaseInsensitive)))
      throw std::runtime_error("asset must be a client-relative .m2 or .wmo path.");
    for (auto const& segment : path.split('/'))
      if (segment.isEmpty() || segment.endsWith('.') || segment.endsWith(' ') || reserved.match(segment).hasMatch())
        throw std::runtime_error("Invalid client asset path.");
    return path;
  }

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

  bool insideMap(glm::vec3 const& pos)
  {
    return pos.x >= 0 && pos.x < TILESIZE * 64 && pos.z >= 0 && pos.z < TILESIZE * 64;
  }

  void requirePlacementTiles(World& world, glm::vec3 lower, glm::vec3 upper)
  {
    if (!insideMap(lower) || !insideMap(upper))
      throw std::runtime_error("The model would extend outside the map.");
    TileIndex first(lower), last(upper);
    for (auto z = first.z; z <= last.z; ++z)
      for (auto x = first.x; x <= last.x; ++x)
      {
        TileIndex tile(x, z);
        if (world.mapIndex.hasTile(tile))
          loadedTile(world, tile);
      }
  }

  void preparePlacement(World& world, SceneObject& instance, glm::vec3 pos, glm::vec3 rotation, float scale)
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
    requirePlacementTiles(world, bounds[0], bounds[1]);
  }

  SceneObject& modelByUid(World& world, QJsonObject const& args)
  {
    auto* source = world.getObjectInstance(integer(args, "uid", 0, std::numeric_limits<uint32_t>::max()));
    if (!source)
      throw std::runtime_error("No loaded model has that UID.");
    return *source;
  }

  QJsonObject moveModel(MapView& view, glm::vec3 pos, QJsonObject const& args)
  {
    auto& world = *view.getWorld();
    auto& obj = modelByUid(world, args);
    if (!obj.instance_model()->finishedLoading() || obj.instance_model()->loading_failed())
      throw std::runtime_error("The source model has not finished loading successfully.");
    if (obj.pos != pos)
    {
      auto const& bounds = obj.getExtents();
      auto delta = pos - obj.pos;
      requirePlacementTiles(world, bounds[0] + delta, bounds[1] + delta);
      Edit action(view, Noggit::ActionFlags::eOBJECTS_TRANSFORMED);
      world.set_model_pos(&obj, pos);
      world.wait_for_all_tile_updates();
    }
    return describeModel(obj);
  }

  QJsonObject placeModel(MapView& view, glm::vec3 pos, QJsonObject const& args, bool copy)
  {
    World& world = *view.getWorld();
    FileKey key;
    bool isWmo;
    glm::vec3 rotation(0.f);
    float scale = 1.f;
    std::optional<WmoState> state;
    std::shared_ptr<Noggit::Formats::ADT::RetailObjectTransfer::PlacementSource const> modelSource;
    if (copy)
    {
      auto& source = modelByUid(world, args);
      key = source.instance_model()->file_key();
      rotation = source.dir;
      scale = source.scale;
      isWmo = source.which() == eWMO;
      if (isWmo)
      {
        auto& wmo = static_cast<WMOInstance&>(source);
        state = WmoState{wmo.mFlags, wmo.mNameset, wmo.doodadset(), wmo.retail_source()};
      }
      else modelSource = static_cast<ModelInstance&>(source).retailSource;
    }
    else
    {
      auto path = clientAsset(args["asset"]);
      auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
      key = FileKey(path.toStdString());
      key.deduceOtherComponent(client->listfile());
      if (!client->exists(key))
        throw std::runtime_error("Asset not found in the project or client.");
      isWmo = path.endsWith(".wmo", Qt::CaseInsensitive);
      if (args.contains("rotation"))
        rotation = vectorArgument(args, "rotation", 360);
      if (args.contains("scale"))
        scale = static_cast<float>(number(args["scale"], "scale", SceneObject::min_scale(), SceneObject::max_scale()));
    }

    std::uint32_t addedUid;
    if (isWmo)
    {
      WMOInstance instance(key, view.getRenderContext());
      if (state)
        instance.apply_retail_state(*state);
      preparePlacement(world, instance, pos, rotation, scale);
      Edit action(view, Noggit::ActionFlags::eOBJECTS_ADDED);
      instance.uid = world.mapIndex.newGUID();
      addedUid = world.add_wmo_instance(std::move(instance), true, true);
    }
    else
    {
      ModelInstance instance(key, view.getRenderContext());
      instance.retailSource = std::move(modelSource);
      preparePlacement(world, instance, pos, rotation, scale);
      Edit action(view, Noggit::ActionFlags::eOBJECTS_ADDED);
      instance.uid = world.mapIndex.newGUID();
      addedUid = world.add_model_instance(std::move(instance), true, true);
    }
    world.wait_for_all_tile_updates();
    return describeModel(*world.getObjectInstance(addedUid));
  }

  QJsonObject inspectSurface(World& world, glm::vec3 pos)
  {
    if (!insideMap(pos))
      throw std::runtime_error("Point is outside the map.");
    TileIndex index(pos);
    auto& tile = loadedTile(world, index);
    int cx = std::clamp(int((pos.x - tile.xbase) / CHUNKSIZE), 0, 15);
    int cz = std::clamp(int((pos.z - tile.zbase) / CHUNKSIZE), 0, 15);
    auto* chunk = tile.getChunk(cx, cz);
    if (!chunk || !chunk->texture_set)
      throw std::runtime_error("No terrain data at this position.");
    float u = std::clamp((pos.x - chunk->xbase) / UNITSIZE, 0.f, 8.f);
    float v = std::clamp((pos.z - chunk->zbase) / UNITSIZE, 0.f, 8.f);
    int x = std::min(int(u), 7), z = std::min(int(v), 7);
    int tx = std::min(int(u * 8), 63), tz = std::min(int(v * 8), 63);
    bool hole = (chunk->getHighResHoleMask() >> (z * 8 + x)) & 1;
    QJsonObject result{{"tile", QJsonArray{int(index.x), int(index.z)}}, {"chunk", QJsonArray{cx, cz}},
                       {"cell", QJsonArray{x, z}}, {"alpha_texel", QJsonArray{tx, tz}},
                       {"hole", hole}, {"area_id", double(chunk->areaID)}};
    if (!hole)
    {
      // Each ADT cell is a fan of four triangles around vertex 9 of its row.
      int corner = z * 17 + x;
      float dx = u - x - .5f, dz = v - z - .5f;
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
      auto normal = glm::normalize(glm::cross(chunk->mVertices[a] - center, chunk->mVertices[b] - center));
      if (normal.y < 0) normal = -normal;
      result["surface_normal"] = components(normal);
      auto const& buffer = tile.getChunkHeightmapBuffer();
      auto vertexNormal = [&](int vertex) {
        auto offset = ((chunk->px * 16 + chunk->py) * mapbufsize + vertex) * 4;
        // MCNR uses (-world.z, world.y, -world.x), like the terrain shader.
        return glm::vec3(-buffer[offset + 2], buffer[offset + 1], -buffer[offset]);
      };
      bool const verticalEdge = std::abs(dx) > std::abs(dz);
      float const edge = verticalEdge ? std::abs(dx) : std::abs(dz);
      float const along = verticalEdge ? dz : dx;
      auto shading = (1.f - 2.f * edge) * vertexNormal(corner + 9)
                   + (edge - along) * vertexNormal(a) + (edge + along) * vertexNormal(b);
      if (glm::dot(shading, shading) > 1.e-10f) result["shading_normal"] = components(glm::normalize(shading));
      result["ground_height"] = center.y - (normal.x * (pos.x - center.x) + normal.z * (pos.z - center.z)) / normal.y;
      result["slope_degrees"] = glm::degrees(std::acos(std::clamp(normal.y, 0.f, 1.f)));
    }
    auto& set = *chunk->texture_set;
    auto const& textures = *set.getTextures();
    if (textures.size() < set.num())
      throw std::runtime_error("Terrain textures are unavailable.");
    int offset = tz * 64 + tx;
    auto const weights = set.layerWeightsAt(offset);
    QJsonArray layers;
    for (size_t i = 0; i < set.num(); ++i)
    {
      auto const& key = textures[i]->file_key();
      QJsonObject layer{{"layer", int(i)}, {"weight", std::clamp(weights[i] / 255.f, 0.f, 1.f)},
                        {"asset", QString::fromStdString(key.hasFilepath() ? key.filepath() : key.stringRepr())}};
      if (key.hasFileDataID()) layer["file_data_id"] = double(key.fileDataID());
      auto const settings = set.effectiveHeightMappingData(i);
      layer["uv_scale"] = int(settings.uvScale);
      layer["height_scale"] = settings.heightScale;
      layer["height_offset"] = settings.heightOffset;
      layers.append(layer);
    }
    result["layers"] = layers;
    return result;
  }

  QJsonObject textureLayerReport(TextureSet const& set, unsigned limit)
  {
    std::array<double, MAX_TEXTURE_LAYERS> totals{};
    int affected = 0;
    double outside = 0;
    for (unsigned texel = 0; texel < 64 * 64; ++texel)
    {
      auto const weights = set.layerWeightsAt(texel);
      double extra = 0;
      for (std::size_t layer = 0; layer < set.num(); ++layer)
      {
        totals[layer] += weights[layer];
        if (layer >= limit) extra += weights[layer];
      }
      if (extra > 0) ++affected;
      outside += extra;
    }
    QJsonArray fractions;
    for (std::size_t layer = 0; layer < set.num(); ++layer)
      fractions.append(totals[layer] / (4096.0 * 255.0));
    return {{"assumed_layer_limit", int(limit)}, {"layer_count", int(set.num())},
            {"mean_weight_by_layer", fractions}, {"texels_with_weight_beyond_limit", affected},
            {"mean_weight_beyond_limit", outside / (4096.0 * 255.0)}};
  }

  QJsonObject inspectWater(MapTile& tile, glm::vec3 pos)
  {
    int chunkX = std::clamp(static_cast<int>((pos.x - tile.xbase) / CHUNKSIZE), 0, 15);
    int chunkZ = std::clamp(static_cast<int>((pos.z - tile.zbase) / CHUNKSIZE), 0, 15);
    auto* chunk = tile.getChunk(chunkX, chunkZ);
    if (!chunk || !chunk->liquid_chunk())
      throw std::runtime_error("No terrain chunk at this position.");
    int x = std::clamp(static_cast<int>((pos.x - chunk->xbase) / UNITSIZE), 0, 7);
    int z = std::clamp(static_cast<int>((pos.z - chunk->zbase) / UNITSIZE), 0, 7);
    QJsonArray layers;
    for (auto& layer : *chunk->liquid_chunk()->getLayers())
    {
      if (!layer.hasSubchunk(x, z))
        continue;
      auto const& vertices = layer.getVertices();
      QJsonArray heights;
      for (int offset : {0, 1, 9, 10})
        heights.append(vertices[z * 9 + x + offset].position.y);
      layers.append(QJsonObject{{"liquid_id", layer.liquidID()}, {"corner_heights", heights}});
    }
    TileIndex index(pos);
    return {{"position", components(pos)}, {"tile", QJsonArray{int(index.x), int(index.z)}},
            {"chunk", QJsonArray{chunkX, chunkZ}}, {"cell", QJsonArray{x, z}}, {"layers", layers}};
  }

  std::vector<MapTile*> brushTiles(World& world, glm::vec3 pos, float radius)
  {
    if (!insideMap(pos)) throw std::runtime_error("Brush center is outside the map.");
    loadedTile(world, TileIndex(pos));
    std::vector<MapTile*> tiles;
    auto tileNumber = [](float coordinate) { return std::clamp(int(std::floor(coordinate / TILESIZE)), 0, 63); };
    for (int z = tileNumber(pos.z - radius) - 1; z <= tileNumber(pos.z + radius); ++z)
      for (int x = tileNumber(pos.x - radius) - 1; x <= tileNumber(pos.x + radius); ++x)
      {
        if (x < 0 || z < 0)
          continue;
        TileIndex tile(x, z);
        if (world.mapIndex.hasTile(tile) && misc::getShortestDist(pos.x, pos.z, x * TILESIZE, z * TILESIZE, TILESIZE) <= radius)
          tiles.push_back(&loadedTile(world, tile));
      }
    return tiles;
  }

  FileKey terrainTexture(World& world, QJsonValue const& input)
  {
    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    auto path = input.toString().replace('\\', '/').toLower();
    // A numeric FileDataID stands in for the path. Resolve it through the
    // project/client listfile so the safety checks below still inspect the real
    // asset name instead of an opaque id.
    auto key = input.isDouble()
      ? FileKey(integer({{"id", input}}, "id", 1, std::numeric_limits<uint32_t>::max()))
      : FileKey(path.toStdString());
    key.deduceOtherComponent(client->listfile());
    if (key.hasFilepath())
    {
      // Listfile paths are stored with the client's upper-case/backslash form;
      // normalize to the canonical lower-case forward-slash asset path.
      path = QString::fromStdString(key.filepath()).replace('\\', '/').toLower();
      key.setFilepath(path.toStdString());
    }
    bool diffuse = Noggit::Mapping::isDiffuseTerrainPath(path);
    // Retail diffuse identities come from MDID, including paths ending in _s.blp.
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
    if (!diffuse && !key.hasFilepath())
    {
      // The listfile cannot name this FileDataID. CASC archives resolve ids
      // directly; MPQ archives are addressed by filename only, so a bare id is
      // not usable there.
      if (client->storageType() != BlizzardArchive::StorageType::CASC || !client->exists(key))
        throw std::runtime_error("Terrain texture FileDataID is unknown in this project/client.");
      return key;
    }
    if (!diffuse)
      throw std::runtime_error("Expected a diffuse terrain texture: a tileset/ name, "
                               "a canonical client/project .blp path, or a readable FileDataID.");
    if (!client->exists(key)) throw std::runtime_error("Terrain texture is unavailable in this project/client.");
    return key;
  }

  TileIndex tileArgument(QJsonValue const& value, unsigned limit = 63)
  {
    auto pair = value.toArray();
    if (pair.size() != 2) throw std::runtime_error("Expected an [x,z] index.");
    return {integer({{"x", pair[0]}}, "x", 0, limit), integer({{"z", pair[1]}}, "z", 0, limit)};
  }

  QJsonArray indexJson(TileIndex const& index) { return {int(index.x), int(index.z)}; }

  texture_heightmapping_data sampleMaterial(World& world, QJsonValue const& index, FileKey const& key)
  {
    auto settings = loadedTile(world, tileArgument(index)).textureMaterialSettings();
    if (key.hasFileDataID())
      if (auto found = settings.find(key.fileDataID()); found != settings.end()) return found->second;
    throw std::runtime_error("The sample ADT does not use this material.");
  }

  QJsonObject materialSettings(MapView& view, QJsonObject const& args, bool apply)
  {
    auto& world = *view.getWorld();
    auto source = tileArgument(args["source"]);
    auto donor = loadedTile(world, source).textureMaterialSettings();
    auto targets = args["targets"].toArray();
    if (targets.isEmpty() || targets.size() > 64 || donor.empty())
      throw std::runtime_error("Expected a Retail source and 1–64 resident target ADTs.");
    std::set<uint32_t> ids;
    for (auto value : args["materials"].toArray())
      ids.insert(integer({{"id", value}}, "id", 1, std::numeric_limits<uint32_t>::max()));
    bool uv = !args.contains("uv_scale") || args["uv_scale"].toBool();
    bool scale = args["height_scale"].toBool(), offset = args["height_offset"].toBool();
    auto describe = [](texture_heightmapping_data const& p) {
      return QJsonObject{{"uv_scale", int(p.uvScale)}, {"height_scale", p.heightScale}, {"height_offset", p.heightOffset}};
    };
    struct Change { MapTile* tile; uint32_t id; };
    std::vector<Change> edits;
    std::set<std::pair<unsigned, unsigned>> visited;
    QJsonArray tiles;
    for (auto value : targets)
    {
      auto index = tileArgument(value);
      if (!visited.emplace(index.x, index.z).second) continue;
      auto& tile = loadedTile(world, index);
      auto current = tile.textureMaterialSettings();
      QJsonArray differences, missing;
      for (auto const& [id, want] : donor)
      {
        if (!ids.empty() && !ids.count(id)) continue;
        auto found = current.find(id);
        if (found == current.end()) { missing.append(double(id)); continue; }
        auto const& have = found->second;
        if ((uv && want.uvScale != have.uvScale) || (scale && want.heightScale != have.heightScale)
            || (offset && want.heightOffset != have.heightOffset))
        {
          differences.append(QJsonObject{{"file_data_id", double(id)}, {"source", describe(want)}, {"target", describe(have)}});
          edits.push_back({&tile, id});
        }
      }
      tiles.append(QJsonObject{{"tile", indexJson(index)}, {"differences", differences}, {"missing", missing}});
    }
    if (apply && !edits.empty())
    {
      Edit action(view, Noggit::ActionFlags::eCHUNKS_TEXTURE);
      for (auto const& edit : edits) edit.tile->setTextureMaterialSettings(edit.id, donor.at(edit.id), uv, scale, offset);
    }
    return {{"source", indexJson(source)}, {"tiles", tiles}, {"changed_materials", double(edits.size())}, {"applied", apply}};
  }

  int textureLayer(TextureSet& set, uint32_t id)
  {
    auto const& textures = *set.getTextures();
    for (std::size_t i = 0; i < set.num(); ++i)
    {
      auto const& key = textures[i]->file_key();
      if (key.hasFileDataID() && key.fileDataID() == id) return int(i);
    }
    return -1;
  }

  std::array<int, MAX_TEXTURE_LAYERS> texelWeights(TextureSet& set, int pixel)
  {
    std::array<int, MAX_TEXTURE_LAYERS> result{};
    result[0] = 255;
    auto const& pending = set.getTempAlphamaps();
    for (std::size_t i = 1; i < set.num(); ++i)
    {
      result[i] = pending
        ? std::clamp(int(std::lround((*pending)[i][pixel])), 0, result[0])
        : std::min(result[0], int((*set.getAlphamaps())[i - 1]->getAlpha(pixel)));
      result[0] -= result[i];
    }
    return result;
  }

  QString maskPath(QString const& name)
  {
    static QRegularExpression const accepted("^[a-zA-Z0-9_-]{1,64}$");
    if (!accepted.match(name).hasMatch()) throw std::runtime_error("Invalid mask name.");
    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    QDir project(QString::fromStdString(client->projectPath()));
    if (client->projectPath().empty()) throw std::runtime_error("The map has no writable project.");
    return project.filePath(".noggit/masks/" + name + ".json");
  }

  MapChunk& maskChunk(World& world, QJsonObject const& record)
  {
    auto tile = tileArgument(record["tile"]), chunk = tileArgument(record["chunk"], 15);
    auto* result = loadedTile(world, tile).getChunk(chunk.x, chunk.z);
    if (!result || !result->texture_set || result->texture_set->num() == 0)
      throw std::runtime_error("The mask contains a chunk without terrain materials.");
    return *result;
  }

  QJsonObject exportMask(World& world, QJsonObject const& args)
  {
    auto path = maskPath(args["name"].toString());
    if (QFile::exists(path)) throw std::runtime_error("A mask with that name already exists.");
    auto channels = args["materials"].toArray(), chunks = args["chunks"].toArray();
    if (channels.isEmpty() || channels.size() > MAX_TEXTURE_LAYERS || chunks.isEmpty() || chunks.size() > 2048)
      throw std::runtime_error("Expected 1–16 materials and 1–2048 chunks.");
    std::set<uint32_t> ids;
    for (auto value : channels)
      ids.insert(integer({{"id", value}}, "id", 1, std::numeric_limits<uint32_t>::max()));
    QJsonArray records;
    std::set<MapChunk*> visited;
    for (auto value : chunks)
    {
      auto record = value.toObject();
      auto& chunk = maskChunk(world, record);
      if (!visited.insert(&chunk).second) continue;
      auto& set = *chunk.texture_set;
      std::map<uint32_t, std::pair<int, QByteArray>> layers;
      for (auto id : ids)
        if (int index = textureLayer(set, id); index >= 0) layers.emplace(id, std::pair{index, QByteArray(4096, '\0')});
      if (layers.empty()) continue;
      for (int p = 0; p < 4096; ++p)
      {
        auto weights = texelWeights(set, p);
        for (auto& [id, layer] : layers) layer.second[p] = char(weights[layer.first]);
      }
      QJsonObject data, settings;
      for (auto const& [id, layer] : layers)
        if (std::any_of(layer.second.begin(), layer.second.end(), [](char c) { return c != 0; }))
        {
          data[QString::number(id)] = QString::fromLatin1(layer.second.toBase64());
          auto material = set.effectiveHeightMappingData(layer.first);
          settings[QString::number(id)] = QJsonArray{int(material.uvScale), material.heightScale, material.heightOffset};
        }
      if (data.isEmpty()) continue;
      record["channels"] = data;
      record["settings"] = settings;
      records.append(record);
    }
    if (records.isEmpty()) throw std::runtime_error("The requested materials have zero weight in these chunks.");
    QDir root;
    if (!root.mkpath(QFileInfo(path).absolutePath())) throw std::runtime_error("Could not create the mask directory.");
    QSaveFile file(path);
    auto bytes = QJsonDocument(QJsonObject{{"version", 1}, {"map_id", double(world.getMapID())}, {"chunks", records}})
                   .toJson(QJsonDocument::Compact);
    if (bytes.size() > 32 * 1024 * 1024) throw std::runtime_error("The mask exceeds 32 MiB. Export it in smaller regions.");
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
      throw std::runtime_error("Could not write the mask.");
    return {{"name", args["name"]}, {"chunks", records.size()}};
  }

  QJsonObject applyMask(MapView& view, QJsonObject const& args)
  {
    auto& world = *view.getWorld();
    QFile file(maskPath(args["name"].toString()));
    if (!file.open(QIODevice::ReadOnly) || file.size() > 32 * 1024 * 1024)
      throw std::runtime_error("The mask is unavailable or too large.");
    auto root = QJsonDocument::fromJson(file.readAll()).object();
    auto records = root["chunks"].toArray();
    if (root["version"] != 1 || root["map_id"] != double(world.getMapID()) || records.isEmpty() || records.size() > 2048)
      throw std::runtime_error("Invalid mask or mask for a different map.");
    struct Patch
    {
      MapChunk* chunk;
      std::vector<std::pair<uint32_t, std::optional<texture_heightmapping_data>>> added;
      std::vector<std::pair<int, Noggit::Mapping::Weights>> pixels;
    };
    std::vector<Patch> patches;
    std::map<uint32_t, scoped_blp_texture_reference> materials;
    std::set<MapChunk*> visited;
    std::set<std::pair<unsigned, unsigned>> affected;
    std::size_t changed = 0;
    for (auto value : records)
    {
      auto record = value.toObject();
      auto& chunk = maskChunk(world, record);
      if (!visited.insert(&chunk).second) throw std::runtime_error("Duplicate mask chunk.");
      auto& set = *chunk.texture_set;
      Patch patch{&chunk, {}, {}};
      std::map<int, QByteArray> layers;
      auto data = record["channels"].toObject();
      for (auto it = data.begin(); it != data.end(); ++it)
      {
        bool valid;
        auto id = it.key().toUInt(&valid);
        auto bytes = QByteArray::fromBase64(it.value().toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
        if (!valid || !id || bytes.size() != 4096) throw std::runtime_error("Invalid mask channel.");
        int index = textureLayer(set, id);
        if (index < 0)
        {
          index = int(set.num() + patch.added.size());
          if (index >= int(set.paintLayerLimit())) throw std::runtime_error("The mask needs a new visible layer. Compact the chunk first.");
          std::optional<texture_heightmapping_data> settings;
          auto profile = record["settings"].toObject().value(it.key()).toArray();
          if (profile.size() == 3)
            settings.emplace(integer({{"scale", profile[0]}}, "scale", 0, 15),
                             number(profile[1], "height scale", -65536, 65536),
                             number(profile[2], "height offset", -65536, 65536));
          patch.added.emplace_back(id, settings);
          if (!materials.count(id))
          {
            auto& texture = materials.try_emplace(id, terrainTexture(world, double(id)), view.getRenderContext()).first->second;
            texture->wait_until_loaded();
            if (texture->loading_failed()) throw std::runtime_error("Mask material could not be loaded.");
          }
        }
        if (!layers.emplace(index, std::move(bytes)).second) throw std::runtime_error("Duplicate mask channel.");
      }
      for (int p = 0; p < 4096; ++p)
      {
        auto before = texelWeights(set, p);
        Noggit::Mapping::Weights mask;
        mask.fill(-1);
        for (auto const& [i, layer] : layers)
          mask[i] = static_cast<unsigned char>(layer[p]);
        auto after = Noggit::Mapping::overlayMaskWeights(before, mask);
        if (after != before) patch.pixels.emplace_back(p, after);
      }
      if (patch.pixels.empty()) continue;
      auto tile = tileArgument(record["tile"]);
      affected.emplace(tile.x, tile.z);
      changed += patch.pixels.size();
      patches.push_back(std::move(patch));
    }
    bool preview = !args.contains("preview") || args["preview"].toBool();
    if (!preview && !patches.empty())
    {
      Edit action(view, Noggit::ActionFlags::eCHUNKS_TEXTURE);
      for (auto const& patch : patches)
      {
        auto& set = *patch.chunk->texture_set;
        NOGGIT_CUR_ACTION->registerChunkTextureChange(patch.chunk);
        for (auto const& [id, settings] : patch.added) set.addTexture(materials.at(id), settings);
        set.create_temporary_alphamaps_if_needed();
        for (auto const& [pixel, values] : patch.pixels)
          for (std::size_t layer = 0; layer < set.num(); ++layer)
            (*set.getTempAlphamaps())[layer][pixel] = float(values[layer]);
        set.markDirty();
      }
    }
    QJsonArray tiles;
    for (auto [x, z] : affected) tiles.append(QJsonArray{int(x), int(z)});
    return {{"tiles", tiles}, {"changed_chunks", double(patches.size())}, {"changed_texels", double(changed)}, {"applied", !preview}};
  }

  QJsonObject drawRoad(MapView& view, QJsonObject const& args)
  {
    using namespace Noggit::Road;
    Stroke stroke;
    auto paths = args["branches"].toArray();
    if (paths.isEmpty() || paths.size() > 32) throw std::runtime_error("Expected 1–32 branches.");
    std::size_t total = 0;
    for (auto value : paths)
    {
      auto positions = value.toArray();
      if (positions.size() < 2 || (total += positions.size()) > 512)
        throw std::runtime_error("Each road branch needs two nodes. A road can have at most 512 nodes.");
      Branch branch;
      for (auto point : positions)
      {
        auto node = point.toObject();
        branch.vertices.push_back({vectorArgument({{"position", point.isArray() ? point : node["position"]}}, "position"),
                                   node.contains("width") ? float(number(node["width"], "width", .25, 160)) : 0.f});
      }
      stroke.branches.push_back(std::move(branch));
    }
    auto option = [&](QString field, float prior, float lower, float upper) {
      return args.contains(field) ? float(number(args[field], field, lower, upper)) : prior;
    };
    stroke.width = option("width", 6, .25f, 160);
    stroke.leftShoulder = option("left_shoulder", 1.5, 0, 80);
    stroke.rightShoulder = option("right_shoulder", 1.5, 0, 80);
    stroke.opacity = option("opacity", 1, .01, 1);
    stroke.grade = args["grade"].toBool();
    std::optional<scoped_blp_texture_reference> surface, shoulder;
    auto& world = *view.getWorld();
    if (args.contains("surface")) surface.emplace(terrainTexture(world, args["surface"]), view.getRenderContext());
    if (args.contains("shoulder")) shoulder.emplace(terrainTexture(world, args["shoulder"]), view.getRenderContext());
    if (surface && args.contains("sample_tile")) stroke.surfaceSettings = sampleMaterial(world, args["sample_tile"], (*surface)->file_key());
    if (shoulder && args.contains("sample_tile")) stroke.shoulderSettings = sampleMaterial(world, args["sample_tile"], (*shoulder)->file_key());
    if (!surface && !stroke.grade) throw std::runtime_error("Choose a surface texture or enable grading.");
    bool apply = args.contains("preview") && !args["preview"].toBool();
    auto result = edit(view, stroke, surface ? &*surface : nullptr, shoulder ? &*shoulder : nullptr, apply);
    if (!result.ok) throw std::runtime_error(result.error);
    QJsonArray tiles, conflicts, outline;
    for (auto const& t : result.tiles) tiles.append(QJsonArray{t[0], t[1]});
    for (auto const& t : result.scaleConflicts) conflicts.append(QJsonArray{t[0], t[1]});
    if (!apply)
      for (auto const& branch : stroke.branches)
      {
        QJsonArray line;
        for (auto const& v : branch.vertices)
          line.append(QJsonArray{v.position.x, v.position.z, v.width > 0.f ? v.width : stroke.width});
        outline.append(QJsonValue(line));
      }
    return {{"tiles", tiles}, {"scale_conflicts", conflicts}, {"changed_chunks", double(result.changedChunks)},
            {"max_cut", result.maxCut}, {"max_raise", result.maxRaise}, {"applied", apply}, {"changed", result.changed},
            {"draft", QJsonObject{{"branches", outline}, {"left_shoulder", stroke.leftShoulder},
                                  {"right_shoulder", stroke.rightShoulder}}}};
  }

  struct Line
  {
    std::vector<glm::vec3> points;
    std::vector<float> distances;

    explicit Line(QJsonArray const& input)
    {
      if (input.size() < 2 || input.size() > 512) throw std::runtime_error("Expected 2–512 line points.");
      for (auto value : input)
      {
        auto p = vectorArgument({{"position", value}}, "position");
        if (!insideMap(p)) throw std::runtime_error("Line leaves the map.");
        auto distance = points.empty() ? 0.f : glm::length(glm::vec2(p.x - points.back().x, p.z - points.back().z));
        if (!points.empty() && distance < .01f) continue;
        distances.push_back(points.empty() ? 0.f : distances.back() + distance);
        points.push_back(p);
      }
      if (points.size() < 2) throw std::runtime_error("The line has no horizontal length.");
    }

    std::pair<glm::vec3, glm::vec2> sample(float distance) const
    {
      auto end = std::upper_bound(distances.begin(), distances.end(), distance);
      auto i = std::clamp<size_t>(end - distances.begin(), 1, distances.size() - 1);
      auto delta = points[i] - points[i - 1];
      auto length = distances[i] - distances[i - 1];
      return {points[i - 1] + delta * std::clamp((distance - distances[i - 1]) / length, 0.f, 1.f),
              glm::vec2(delta.x, delta.z) / length};
    }
  };

  QJsonObject transects(World& world, QJsonObject const& args)
  {
    Line line(args["positions"].toArray());
    auto intervals = args.contains("intervals") ? integer(args, "intervals", 1, 40) : 8;
    auto halfWidth = args.contains("half_width") ? number(args["half_width"], "half_width", 0, 128) : 6.;
    constexpr std::array offsets{-1., -.5, 0., .5, 1.};
    QJsonArray rows, scaleChanges;
    std::map<uint32_t, std::pair<int, QJsonArray>> lastScale;
    for (unsigned i = 0; i <= intervals; ++i)
    {
      auto distance = line.distances.back() * i / intervals;
      auto [center, tangent] = line.sample(distance);
      auto pointAt = [&](float offset) { return center + glm::vec3(-tangent.y, 0.f, tangent.x) * offset; };
      QJsonArray samples;
      QJsonObject row{{"distance", distance}};
      for (auto multiplier : offsets)
      {
        auto offset = float(halfWidth * multiplier);
        auto point = pointAt(offset);
        QJsonObject sample{{"offset", offset}, {"position", components(point)}};
        try
        {
          auto ground = inspectSurface(world, point);
          sample["tile"] = ground["tile"];
          sample["height"] = ground["ground_height"];
          sample["slope_degrees"] = ground["slope_degrees"];
          if (args["detailed"].toBool()) sample["layers"] = ground["layers"];
          QJsonObject dominant;
          for (auto value : ground["layers"].toArray())
            if (auto layer = value.toObject(); layer["weight"].toDouble() > dominant["weight"].toDouble())
              dominant = std::move(layer);
          sample["dominant"] = dominant;
          if (multiplier == 0. && dominant["file_data_id"].isDouble())
          {
            auto id = uint32_t(dominant["file_data_id"].toDouble());
            auto scale = dominant["uv_scale"].toInt();
            auto tile = ground["tile"].toArray();
            auto seen = lastScale.find(id);
            if (seen != lastScale.end() && seen->second.first != scale && seen->second.second != tile)
              scaleChanges.append(QJsonObject{{"file_data_id", double(id)}, {"from", seen->second.second},
                 {"to", tile}, {"from_scale", seen->second.first}, {"to_scale", scale}});
            lastScale[id] = {scale, tile};
            if (halfWidth > 0 && dominant["weight"].toDouble() >= .5)
            {
              auto edge = [&](float side) -> std::optional<double> {
                double prior = dominant["weight"].toDouble(), spacing = halfWidth / 16;
                for (int k = 1; k <= 16; ++k)
                {
                  auto surface = inspectSurface(world, pointAt(float(side * spacing * k)));
                  if (surface["hole"].toBool()) return {};
                  double weight = 0;
                  for (auto value : surface["layers"].toArray())
                  {
                    auto layer = value.toObject();
                    if (layer["file_data_id"].toDouble() == double(id)) weight += layer["weight"].toDouble();
                  }
                  if (weight < .5) return spacing * (k - 1 + (prior - .5) / (prior - weight));
                  prior = weight;
                }
                return {};
              };
              try
              {
                auto a = edge(-1), b = edge(1);
                if (a && b) row["dominant_width_at_half_weight"] = *a + *b;
              }
              catch (std::runtime_error const&) { /* A boundary without samples has no estimated width. */ }
            }
          }
        }
        catch (std::runtime_error const& error) { sample["error"] = QString::fromUtf8(error.what()); }
        samples.append(sample);
      }
      row["samples"] = samples;
      rows.append(row);
    }
    return {{"length", line.distances.back()}, {"half_width", halfWidth}, {"scale_changes", scaleChanges}, {"transects", rows}};
  }

  QJsonObject editObjectRow(MapView& view, QJsonObject const& args)
  {
    auto& world = *view.getWorld();
    std::vector<SceneObject*> sources;
    std::set<uint32_t> seen;
    auto append = [&](SceneObject* object) {
      if (seen.insert(object->uid).second) sources.push_back(object);
    };
    if (args.contains("uids"))
    {
      for (auto value : args["uids"].toArray()) append(&modelByUid(world, {{"uid", value}}));
    }
    else
      for (auto const& selection : world.current_selection())
        if (auto object = std::get_if<selected_object_type>(&selection)) append(*object);
    auto mode = args["mode"].toString("move");
    if (mode != "move" && mode != "copy") throw std::runtime_error("Expected move or copy mode.");
    bool copy = mode == "copy";
    if ((copy && sources.size() != 1) || (!copy && sources.size() < 2) || sources.size() > 200)
      throw std::runtime_error("Copy requires one source. Move requires 2–200 selected objects.");
    QJsonArray positions = args["positions"].toArray();
    if (positions.isEmpty() && !copy) positions = {components(sources.front()->pos), components(sources.back()->pos)};
    Line line(positions);
    auto option = [&](QString field, double fallback, double min, double max) {
      return args.contains(field) ? number(args[field], field, min, max) : fallback;
    };
    namespace Fit = Noggit::Mapping::RowFit;
    bool const fit = args.contains("edge_gap");
    if (fit && (!copy || args.contains("step")))
      throw std::runtime_error("Edge spacing requires copy mode and replaces step.");
    for (auto* object : sources)
      if (!object->instance_model()->finishedLoading() || object->instance_model()->loading_failed())
        throw std::runtime_error("Wait for the source models to finish loading.");
    float step = copy ? float(option("step", 5, .1, 1024)) : line.distances.back() / (sources.size() - 1);
    float side = float(option("side_offset", 0, -1024, 1024));
    float height = float(option("height_offset", 0, -1024, 1024));
    float yaw = float(option("yaw_offset", 0, -360, 360));
    auto heading = [&](glm::vec2 tangent, float original) {
      return args["orient"].toBool() ? glm::degrees(std::atan2(tangent.x, tangent.y)) + yaw : original;
    };
    std::vector<float> anchors;
    if (fit)
    {
      auto* source = sources.front();
      source->ensureExtents();
      auto box = source->getBoundingBox();
      std::vector<Fit::Span> spans;
      for (std::size_t i = 1; i < line.points.size(); ++i)
      {
        auto const delta = line.points[i] - line.points[i - 1];
        auto const axis = glm::normalize(glm::vec2(delta.x, delta.z));
        spans.push_back(Fit::project(box, source->pos, axis, heading(axis, source->dir.y) - source->dir.y));
      }
      auto const gap = float(option("edge_gap", 0, 0, 1024));
      anchors = Fit::anchors(line.distances, spans, gap);
      step = spans.front().length() + gap;
    }
    auto count = fit ? anchors.size() : copy ? 1 + std::size_t(std::floor(line.distances.back() / step)) : sources.size();
    if (count > 200) throw std::runtime_error("A row can contain at most 200 objects.");
    struct Placement
    {
      SceneObject* source;
      std::shared_ptr<SceneObject> candidate;
    };
    std::vector<Placement> plan;
    for (size_t i = 0; i < count; ++i)
    {
      auto [pos, tangent] = line.sample(fit ? anchors[i] : static_cast<float>(i) * step);
      pos += glm::vec3(-tangent.y, 0.f, tangent.x) * side;
      if (args["snap"].toBool())
      {
        auto level = inspectSurface(world, pos)["ground_height"];
        if (!level.isDouble()) throw std::runtime_error("No terrain beneath an object.");
        pos.y = float(level.toDouble());
      }
      pos.y += height;
      auto* source = sources[copy ? 0 : i];
      auto rotation = source->dir;
      rotation.y = heading(tangent, source->dir.y);
      auto const& key = source->instance_model()->file_key();
      std::shared_ptr<SceneObject> candidate;
      if (source->which() == eWMO)
      {
        auto const& wmo = static_cast<WMOInstance&>(*source);
        auto instance = std::make_shared<WMOInstance>(key, view.getRenderContext());
        instance->apply_retail_state({wmo.mFlags, wmo.mNameset, wmo.doodadset(), wmo.retail_source()});
        candidate = std::move(instance);
      }
      else
      {
        auto instance = std::make_shared<ModelInstance>(key, view.getRenderContext());
        instance->retailSource = static_cast<ModelInstance&>(*source).retailSource;
        candidate = std::move(instance);
      }
      auto const& bounds = source->getExtents();
      requirePlacementTiles(world, bounds[0], bounds[1]);
      preparePlacement(world, *candidate, pos, rotation, source->scale);
      plan.push_back({source, std::move(candidate)});
    }
    bool preview = !args.contains("preview") || args["preview"].toBool();
    auto first = components(plan.front().candidate->pos), last = components(plan.back().candidate->pos);
    QJsonArray objects;
    std::set<TileIndex> footprint;
    for (auto const& p : plan)
    {
      for (auto* object : {p.source, p.candidate.get()})
      {
        auto const& bounds = object->getExtents();
        auto firstTile = TileIndex(bounds[0]), lastTile = TileIndex(bounds[1]);
        for (auto z = firstTile.z; z <= lastTile.z; ++z)
          for (auto x = firstTile.x; x <= lastTile.x; ++x)
            if (world.mapIndex.hasTile({x, z})) footprint.emplace(x, z);
      }
    }
    std::vector<Fit::Footprint> boxes;
    for (auto const& placement : plan)
      boxes.push_back(Fit::footprint(placement.candidate->getBoundingBox(), placement.candidate->dir.y));
    std::vector<bool> overlap(count);
    int overlaps = 0;
    for (std::size_t i = 0; i < count; ++i)
      for (std::size_t j = 0; j < i; ++j)
        if (Fit::overlaps(boxes[i], boxes[j]))
        {
          ++overlaps;
          overlap[i] = overlap[j] = true;
        }
    QJsonArray placements;
    for (std::size_t i = 0; i < count; ++i)
    {
      auto const& object = *plan[i].candidate;
      QJsonArray outline;
      for (auto p : boxes[i].corners()) outline.append(QJsonArray{p.x, p.y});
      placements.append(QJsonObject{{"position", components(object.pos)}, {"rotation", components(object.dir)},
                                    {"scale", object.scale}, {"footprint", outline}, {"overlap", bool(overlap[i])},
                                    {"source_uid", double(plan[i].source->uid)}});
    }
    if (!preview && args.contains("expected_placements") && args["expected_placements"] != QJsonValue(placements))
      throw std::runtime_error("The row has changed. Preview again before applying.");
    if (!preview)
    {
      {
        Edit action(view, copy ? Noggit::ActionFlags::eOBJECTS_ADDED : Noggit::ActionFlags::eOBJECTS_TRANSFORMED);
        for (auto& placement : plan)
        {
          auto& next = *placement.candidate;
          if (copy)
          {
            next.uid = world.mapIndex.newGUID();
            auto uid = next.which() == eWMO
              ? world.add_wmo_instance(std::move(static_cast<WMOInstance&>(next)), true, true)
              : world.add_model_instance(std::move(static_cast<ModelInstance&>(next)), true, true);
            objects.append(double(uid));
          }
          else
          {
            auto* object = placement.source;
            if (object->pos != next.pos || object->dir != next.dir)
            {
              NOGGIT_CUR_ACTION->registerObjectTransformed(object);
              world.updateTilesEntry(object, model_update::remove);
              object->pos = next.pos;
              object->dir = next.dir;
              object->recalcExtents();
              world.updateTilesEntry(object, model_update::add);
            }
            objects.append(double(object->uid));
          }
        }
      }
      world.wait_for_all_tile_updates();
      world.update_selection_pivot();
      view.update();
    }
    QJsonArray tiles;
    for (auto const& t : footprint) tiles.append(indexJson(t));
    return {{"count", double(count)}, {"first", first}, {"last", last}, {"step", step}, {"tiles", tiles},
            {"placements", placements}, {"overlap_count", overlaps},
            {"uids", objects}, {"applied", !preview}};
  }

  struct Stamp
  {
    QString kind;
    glm::vec3 pos;
    float radius, strength = 1.f, hardness = .5f, target = 1.f, delta = 0.f;
    float tilt = 0.f, orientation = 0.f;
    unsigned liquid = 0;
    bool add = true, ocean = false;
    scoped_blp_texture_reference const* texture = nullptr;
    std::optional<texture_heightmapping_data> inherited;
  };

  QJsonObject applyStamps(MapView& view, QJsonArray const& dabs, bool preview)
  {
    if (dabs.isEmpty() || dabs.size() > Noggit::Mapping::maxPatternDabs) throw std::runtime_error("Invalid brush stamp count.");
    auto& world = *view.getWorld();
    std::vector<Stamp> stamps;
    std::map<QString, scoped_blp_texture_reference> textures;
    std::map<MapChunk*, std::vector<scoped_blp_texture_reference>> additions;
    std::set<MapChunk*> touchedChunks;
    int flags = 0;
    double cost = 0;
    for (auto dab : dabs)
    {
      auto a = dab.toObject();
      auto kind = takeField(a, "kind").toString();
      auto pos = vectorArgument(a, "position");
      a.remove("position");
      Stamp s{kind, pos, float(number(takeField(a, "radius"), "radius", 0, kind == "smooth" ? 48 : 256))};
      if (s.radius <= 0) throw std::runtime_error("radius must be positive.");
      cost += s.radius * s.radius * (kind == "smooth" ? s.radius : 1.f);
      if (cost > 524288) throw std::runtime_error("Brush footprint too large for one stroke. Split the stroke.");
      auto tiles = brushTiles(world, pos, s.radius);
      // This is the footprint the world brush helpers iterate over. Track it for
      // the touched-chunk feedback and reuse it for texture-layer validation.
      std::vector<MapChunk*> footprint;
      for (auto* tile : tiles)
        for (auto* chunk : tile->chunks_in_range(pos, s.radius))
          if (misc::getShortestDist(pos.x, pos.z, chunk->xbase, chunk->zbase, CHUNKSIZE) < s.radius)
            footprint.push_back(chunk);
      touchedChunks.insert(footprint.begin(), footprint.end());
      if (kind == "texture")
      {
        flags |= Noggit::ActionFlags::eCHUNKS_TEXTURE;
        auto reference = takeField(a, "texture");
        // Keep large numeric FileDataIDs exact in the per-stroke texture cache.
        auto cacheKey = reference.isDouble()
          ? QString::number(static_cast<qulonglong>(reference.toDouble())) : reference.toString();
        auto texture = textures.find(cacheKey);
        if (texture == textures.end())
          texture = textures.try_emplace(cacheKey, terrainTexture(world, reference), view.getRenderContext()).first;
        s.texture = &texture->second;
        if (a.contains("sample_tile")) s.inherited = sampleMaterial(world, takeField(a, "sample_tile"), (*s.texture)->file_key());
        if (a.contains("hardness")) s.hardness = float(number(takeField(a, "hardness"), "hardness", 0, 1));
        if (a.contains("pressure")) s.strength = float(number(takeField(a, "pressure"), "pressure", 0, 1));
        if (a.contains("target")) s.target = float(number(takeField(a, "target"), "target", 0, 1));
        if (s.target > 0 && s.strength > 0)
          for (auto* chunk : footprint)
          {
            auto* set = chunk->texture_set.get();
            if (!set) throw std::runtime_error("Chunk has no terrain texture set.");
            auto const& current = *set->getTextures();
            auto& planned = additions[chunk];
            auto const existing = std::find(current.begin(), current.end(), *s.texture);
            if (existing != current.end() && std::size_t(existing - current.begin()) >= set->paintLayerLimit())
              throw std::runtime_error("The selected layer is hidden. Swap it into a visible slot first.");
            if (existing != current.end()
                || std::find(planned.begin(), planned.end(), *s.texture) != planned.end()) continue;
            if (set->num() + planned.size() >= set->paintLayerLimit())
              throw std::runtime_error("A touched chunk has no free texture layer. Sample its layers or reduce the footprint.");
            planned.push_back(*s.texture);
          }
      }
      else if (kind == "water")
      {
        flags |= Noggit::ActionFlags::eCHUNKS_WATER;
        s.pos.y = float(number(takeField(a, "height"), "height", -maxCoordinate, maxCoordinate));
        s.liquid = integer(a, "liquid_id", 1, 65535);
        a.remove("liquid_id");
        if (a.contains("add") && !a["add"].isBool()) throw std::runtime_error("Expected boolean add.");
        s.add = takeField(a, "add").toBool(true);
        s.ocean = gLiquidTypeDB.getRecordCount() ? LiquidTypeDB::getLiquidType(s.liquid) == liquid_basic_types_ocean
                                                : s.liquid == 2 || s.liquid == 6;
      }
      else if (kind == "raise" || kind == "lower" || kind == "flatten" || kind == "smooth")
      {
        flags |= Noggit::ActionFlags::eCHUNKS_TERRAIN;
        if (kind == "raise" || kind == "lower")
          s.delta = float(number(takeField(a, "amount"), "amount", 0, 256)) * (kind == "raise" ? 1.f : -1.f);
        else
        {
          if (kind == "flatten")
          {
            s.pos.y = float(number(takeField(a, "height"), "height", -maxCoordinate, maxCoordinate));
            if (a.contains("tilt_degrees")) s.tilt = float(number(takeField(a, "tilt_degrees"), "tilt_degrees", -80, 80));
            if (a.contains("orientation_degrees")) s.orientation = float(number(takeField(a, "orientation_degrees"), "orientation_degrees", -360, 360));
          }
          if (a.contains("strength")) s.strength = float(number(takeField(a, "strength"), "strength", 0, 1));
        }
      }
      else throw std::runtime_error("Unknown brush kind.");
      if (!a.isEmpty()) throw std::runtime_error(("Unexpected brush field: " + a.keys().first()).toStdString());
      stamps.push_back(std::move(s));
    }
    // Deterministic touched-chunk feedback: tile, then chunk coordinates.
    std::vector<MapChunk*> touched(touchedChunks.begin(), touchedChunks.end());
    std::sort(touched.begin(), touched.end(), [](MapChunk const* a, MapChunk const* b)
    {
      if (a->mt->index.x != b->mt->index.x) return a->mt->index.x < b->mt->index.x;
      if (a->mt->index.z != b->mt->index.z) return a->mt->index.z < b->mt->index.z;
      if (a->px != b->px) return a->px < b->px;
      return a->py < b->py;
    });
    std::set<std::pair<std::size_t, std::size_t>> touchedTiles;
    for (auto* chunk : touched) touchedTiles.emplace(chunk->mt->index.x, chunk->mt->index.z);
    QJsonArray tilesJson;
    for (auto const& [x, z] : touchedTiles)
      tilesJson.append(QJsonArray{int(x), int(z)});
    // Retail clients render at most 8 texture layers per chunk. Report every
    // touched chunk that goes beyond that after the stroke so it can be trimmed.
    auto chunksOverEight = [&touched]()
    {
      QJsonArray result;
      for (auto* chunk : touched)
      {
        auto* set = chunk->texture_set.get();
        if (!set || set->num() <= 8) continue;
        result.append(QJsonObject{{"tile", QJsonArray{int(chunk->mt->index.x), int(chunk->mt->index.z)}},
                                  {"chunk", QJsonArray{chunk->px, chunk->py}},
                                  {"layers", int(set->num())}});
      }
      return result;
    };
    if (preview)
      return {{"preview", true}, {"stamps", dabs}, {"applied", false}, {"tiles", tilesJson},
              {"changed_chunks", int(touched.size())}, {"chunks_over_8", chunksOverEight()}};
    Edit action(view, flags);
    int changedTextureStamps = 0;
    for (auto const& s : stamps)
    {
      if (s.texture)
      {
        Brush brush;
        brush.init();
        brush.setRadius(s.radius);
        brush.setHardness(s.hardness);
        changedTextureStamps += world.paintTexture(s.pos, &brush, s.target * 255.f, s.strength, *s.texture, s.inherited);
      }
      else if (s.kind == "water")
        world.paintLiquid(s.pos, s.radius, s.liquid, s.add, math::radians(0.f), math::radians(0.f),
                          true, s.pos, true, true, s.ocean ? .007f : .0337f);
      else if (s.kind == "flatten")
        world.flattenTerrain(s.pos, s.strength, s.radius, eFlattenType_Linear, {true,true}, s.pos, math::degrees(s.tilt), math::degrees(s.orientation));
      else if (s.kind == "smooth")
        world.blurTerrain(s.pos, s.strength, s.radius, eFlattenType_Linear, {true,true});
      else
        world.changeTerrain(s.pos, s.delta, s.radius, eTerrainType_Linear, 0.f);
    }
    return {{"applied_stamps", int(stamps.size())}, {"changed_texture_stamps", changedTextureStamps},
            {"applied", true}, {"tiles", tilesJson},
            {"changed_chunks", int(touched.size())}, {"chunks_over_8", chunksOverEight()}};
  }
}

QJsonObject Noggit::Mapping::editorBrushCommand(MapView& view, Scripting::scripting_tool& panel,
                                                QString const& name, QJsonObject const& args)
{
  if (name == "reload_editor_brushes") panel.doReload();
  if (!panel.get_context()) throw std::runtime_error("The editor scripting context could not be initialized.");
  auto const& brushes = panel.get_context()->get_scripts();
  if (name != "run_editor_brush")
  {
    QJsonArray names;
    for (auto const& brush : brushes) names.append(QString::fromStdString(brush->get_name()));
    QJsonObject result{{"brushes", names}};
    if (name == "reload_editor_brushes") result["log"] = panel.logText().right(8192);
    return result;
  }
  auto requested = args["name"].toString().toStdString();
  std::shared_ptr<Scripting::script_brush> brush;
  for (auto const& entry : brushes)
    if (entry->get_name() == requested)
    {
      if (brush) throw std::runtime_error("Ambiguous editor brush name.");
      brush = entry;
    }
  if (!brush) throw std::runtime_error("No installed editor brush has that name.");
  auto pos = vectorArgument(args, "position");
  auto radius = float(number(args["radius"], "radius", .01, 64));
  auto inner = args.contains("inner") ? float(number(args["inner"], "inner", 0, 1)) : .5f;
  auto dt = args.contains("dt") ? float(number(args["dt"], "dt", .001, 1)) : .1f;
  auto side = args["button"].toString("left");
  if (side != "left" && side != "right") throw std::runtime_error("Expected left or right mouse button.");
  auto& click = side == "left" ? brush->on_left_click : brush->on_right_click;
  auto& hold = side == "left" ? brush->on_left_hold : brush->on_right_hold;
  auto& release = side == "left" ? brush->on_left_release : brush->on_right_release;
  if (!click.exists() && !hold.exists() && !release.exists()) throw std::runtime_error("Brush has no callbacks for that button.");
  auto& world = *view.getWorld();
  auto tiles = brushTiles(world, pos, radius);
  Edit action(view, Noggit::ActionFlags::eNO_FLAG);
  // Existing Lua brushes can write vertices and alphamaps directly. Snapshot the
  // declared footprint before callbacks, including when a later callback fails.
  for (auto* tile : tiles)
  {
    for (auto* chunk : tile->chunks_in_range(pos, radius)) NOGGIT_CUR_ACTION->registerAllChunkChanges(chunk);
    world.mapIndex.setChanged(tile);
  }
  auto event = std::make_shared<Scripting::script_brush_event>(pos, dt, radius, inner);
  try
  {
    click.call_if_exists("brush_event", event);
    hold.call_if_exists("brush_event", event);
    release.call_if_exists("brush_event", event);
  }
  catch (std::exception const& error)
  {
    view.update();
    throw std::runtime_error(std::string("Editor brush stopped. Inspect partial edits before retrying: ") + error.what());
  }
  return {{"brush", QString::fromStdString(requested)}, {"position", components(pos)}};
}

QJsonObject Noggit::Mapping::objectRow(MapView& view, QJsonObject const& args)
{
  return editObjectRow(view, args);
}

QJsonObject Noggit::Mapping::terrainCommand(MapView& view, QString const& name, QJsonObject const& args)
{
  if (name == "compare_adt_materials" || name == "transfer_adt_materials")
    return materialSettings(view, args, name == "transfer_adt_materials" && args.contains("preview") && !args["preview"].toBool());
  if (name == "export_terrain_mask") return exportMask(*view.getWorld(), args);
  if (name == "apply_terrain_mask") return applyMask(view, args);
  if (name == "draw_road") return drawRoad(view, args);
  if (name == "object_row") return objectRow(view, args);
  if (name == "terrain_transects") return transects(*view.getWorld(), args);
  if (name == "select_texture")
  {
    auto key = terrainTexture(*view.getWorld(), args["texture"]);
    // A FileDataID without a listfile name is handed back as a number so it can
    // be reused verbatim by apply_brush.
    QJsonObject result;
    result["texture"] = key.hasFilepath() ? QJsonValue(QString::fromStdString(key.filepath()))
                                          : QJsonValue(double(key.fileDataID()));
    result["file_data_id"] = double(key.fileDataID());
    return result;
  }
  if (name == "check_brush_script")
  {
    planBrushScript(args["source"].toString());
    return {{"valid", true}};
  }
  if (name == "apply_brush" || name == "run_brush_script")
  {
    if (args.contains("preview") && !args["preview"].isBool()) throw std::runtime_error("Expected boolean preview.");
    auto points = args["positions"].toArray();
    bool patterned = args.contains("path") || args.contains("spray");
    if (patterned)
    {
      auto const brush = args["brush"].toObject();
      if (name != "apply_brush" || brush["kind"] != "texture") throw std::runtime_error("Paths and spray are texture brush options.");
      points = planTextureStroke(args, number(brush["radius"], "radius", 0, 256));
    }
    else if (points.isEmpty() || points.size() > 64) throw std::runtime_error("Expected 1 to 64 brush points.");
    QJsonArray stamps;
    if (name == "run_brush_script")
    {
      if (points.size() != 1) throw std::runtime_error("A script brush takes one origin.");
      auto origin = vectorArgument({{"position", points.first()}}, "position");
      if (!insideMap(origin)) throw std::runtime_error("Script origin is outside the map.");
      loadedTile(*view.getWorld(), TileIndex(origin));
      auto radius = number(args["radius"], "radius", 0, 256);
      if (radius <= 0) throw std::runtime_error("radius must be positive.");
      stamps = planBrushScript(args["source"].toString(), components(origin), radius, integer(args, "stroke", 1, 2147483647));
    }
    else
      for (auto point : points)
      {
        auto brush = args["brush"].toObject();
        brush["position"] = point;
        stamps.append(brush);
      }
    return applyStamps(view, stamps, args["preview"].toBool());
  }
  if (name == "inspect_terrain")
  {
    auto points = args["positions"].toArray();
    if (points.isEmpty() || points.size() > 200)
      throw std::runtime_error("Expected 1 to 200 positions.");
    auto const limit = args.contains("assumed_layer_limit")
      ? integer(args, "assumed_layer_limit", 1, MAX_TEXTURE_LAYERS) : 0;
    QJsonArray samples, reports;
    std::set<MapChunk*> inspected;
    for (auto const& point : points)
    {
      auto pos = vectorArgument(QJsonObject{{"position", point}}, "position");
      QJsonObject sample;
      try
      {
        auto& world = *view.getWorld();
        sample = inspectSurface(world, pos);
        if (limit)
        {
          auto& tile = loadedTile(world, TileIndex(pos));
          auto const indices = sample["chunk"].toArray();
          auto* chunk = tile.getChunk(indices[0].toInt(), indices[1].toInt());
          if (inspected.insert(chunk).second)
          {
            auto report = textureLayerReport(*chunk->texture_set, limit);
            report["tile"] = sample.value("tile");
            report["chunk"] = indices;
            reports.append(report);
          }
        }
      }
      catch (std::runtime_error const& error) { sample["error"] = QString::fromUtf8(error.what()); }
      sample["position"] = components(pos);
      samples.append(sample);
    }
    QJsonObject result{{"samples", samples}};
    if (limit) result["chunk_texture_reports"] = reports;
    return result;
  }
  auto pos = vectorArgument(args, "position");
  if (!insideMap(pos))
    throw std::runtime_error("position is outside the map.");
  auto& world = *view.getWorld();
  auto& tile = loadedTile(world, TileIndex(pos));
  if (name == "list_models")
    return listModels(world, pos, args);
  if (name == "place_model" || name == "copy_model")
    return placeModel(view, pos, args, name == "copy_model");
  if (name == "move_model")
    return moveModel(view, pos, args);
  if (name == "inspect_water" || name == "paint_water")
  {
    if (name == "paint_water")
    {
      auto stamp = args;
      stamp["kind"] = "water";
      applyStamps(view, {stamp}, false);
    }
    return inspectWater(tile, pos);
  }
  throw std::runtime_error("Unknown terrain tool.");
}
