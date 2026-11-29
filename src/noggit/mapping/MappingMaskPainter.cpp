// This file is part of Noggit3, licensed under GNU General Public License (version 3).
//
// Artist mask painter commands for the mapping MCP:
//
//   inspect_chunk_mask  read-only 64x64 weight inspection of one chunk layer
//   paint_chunk_mask    preview/apply shape mask painting into terrain alphamaps
//
// paint_chunk_mask paints straight into the 64x64 temporary alphamap values of
// every resident chunk touched by the shape and commits one eCHUNKS_TEXTURE
// action, so a whole shape is a single undo step. The pure shape/blend math
// lives in MappingMaskPainter.hpp and is unit-tested by
// tests/mapping_mask_painter.cpp without Qt or OpenGL.
#include <noggit/mapping/MappingMaskPainter.hpp>

#include <noggit/mapping/MappingTerrain.hpp>

#include <noggit/ActionManager.hpp>
#include <noggit/MapChunk.h>
#include <noggit/MapHeaders.h>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/TileIndex.hpp>
#include <noggit/World.h>
#include <noggit/application/NoggitApplication.hpp>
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
#include <exception>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
  using FileKey = BlizzardArchive::Listfile::FileKey;
  using Noggit::Mapping::MaskPainterBlendMode;
  using Noggit::Mapping::MaskPainterBounds;
  using Noggit::Mapping::MaskPainterShape;
  using Noggit::Mapping::MaskPainterWeights;

  constexpr double maxCoordinate = 100000.;
  // A mask paint pass is deliberately capped so the preview and the single
  // undo step stay predictable for an artist.
  constexpr std::size_t maxPaintChunks = 64;

  [[noreturn]] void fail(QString const& message) { throw std::runtime_error(message.toStdString()); }

  double number(QJsonValue const& value, QString const& field, double low, double high)
  {
    double const result = value.toDouble();
    if (!value.isDouble() || !std::isfinite(result) || result < low || result > high)
      fail(QString("%1 must be a finite number between %2 and %3.").arg(field).arg(low).arg(high));
    return result;
  }

  unsigned integer(QJsonValue const& value, QString const& field, unsigned low, unsigned high)
  {
    double const result = number(value, field, double(low), double(high));
    if (std::trunc(result) != result) fail(field + " must be an integer.");
    return static_cast<unsigned>(result);
  }

  QJsonValue required(QJsonObject const& args, QString const& field)
  {
    if (!args.contains(field)) fail(field + " is required.");
    return args.value(field);
  }

  bool boolean(QJsonObject const& args, QString const& field, bool fallback)
  {
    if (!args.contains(field)) return fallback;
    if (!args.value(field).isBool()) fail(field + " must be a boolean.");
    return args.value(field).toBool();
  }

  // Two-phase commands preview unless the caller asks to apply. The MCP endpoint
  // owns the preview -> operation_id handshake and resolves `preview` to false.
  bool previewRequested(QJsonObject const& args) { return boolean(args, "preview", true); }

  TileIndex tileArgument(QJsonValue const& value, unsigned limit = 63)
  {
    auto const pair = value.toArray();
    if (pair.size() != 2) fail("Expected an [x,z] index.");
    return {std::size_t(integer(pair[0], "tile x", 0, limit)),
            std::size_t(integer(pair[1], "tile z", 0, limit))};
  }

  MapTile& loadedTile(World& world, TileIndex const& tile)
  {
    auto* loaded = world.mapIndex.getTile(tile);
    if (!loaded || !loaded->finishedLoading() || loaded->loading_failed())
      fail(QString("Tile [%1,%2] is not loaded.").arg(tile.x).arg(tile.z));
    return *loaded;
  }

  QJsonArray tileJson(TileIndex const& index) { return QJsonArray{int(index.x), int(index.z)}; }

  QJsonObject chunkJson(MapChunk const& chunk)
  {
    QJsonObject result{{QStringLiteral("tile"), tileJson(chunk.mt->index)},
                       {QStringLiteral("chunk"), QJsonArray{chunk.px, chunk.py}}};
    return result;
  }

  QJsonObject textureJson(FileKey const& key)
  {
    QJsonObject result;
    result[QStringLiteral("asset")] =
      QString::fromStdString(key.hasFilepath() ? key.filepath() : key.stringRepr());
    if (key.hasFileDataID()) result[QStringLiteral("file_data_id")] = double(key.fileDataID());
    return result;
  }

  QJsonObject layerJson(TextureSet& set, int slot)
  {
    QJsonObject result;
    auto* textures = set.getTextures();
    if (!textures || slot < 0 || std::size_t(slot) >= textures->size()) return result;
    auto const& key = (*textures)[std::size_t(slot)]->file_key();
    result[QStringLiteral("asset")] =
      QString::fromStdString(key.hasFilepath() ? key.filepath() : key.stringRepr());
    if (key.hasFileDataID()) result[QStringLiteral("file_data_id")] = double(key.fileDataID());
    return result;
  }

  // Resolves `texture` (FileDataID or canonical .blp path) through the project
  // and client listfile. Mirrors the terrain brush texture resolution so masks
  // cannot be painted with height or specular-only maps by accident.
  FileKey resolveTextureKey(World& world, QJsonValue const& input)
  {
    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    if (!client) fail("The editor has no client data source for this map.");

    auto path = input.toString().replace(QLatin1Char('\\'), QLatin1Char('/')).toLower();
    FileKey key;
    if (input.isDouble())
    {
      auto const id = number(input, "texture", 1, double(std::numeric_limits<std::uint32_t>::max()));
      if (std::trunc(id) != id) fail("texture must be an integer FileDataID.");
      key = FileKey(static_cast<std::uint32_t>(id));
    }
    else if (input.isString())
    {
      if (path.isEmpty() || path.size() > 512) fail("texture must be a canonical .blp asset path.");
      key = FileKey(path.toStdString());
    }
    else fail("texture must be a FileDataID or a canonical .blp asset path.");

    key.deduceOtherComponent(client->listfile());
    if (key.hasFilepath())
    {
      // Listfile paths use the client's upper-case/backslash form; normalize.
      path = QString::fromStdString(key.filepath()).replace(QLatin1Char('\\'), QLatin1Char('/')).toLower();
      key.setFilepath(path.toStdString());
    }
    if (!key.hasFilepath() && !key.hasFileDataID())
      fail("texture must be a FileDataID or a canonical .blp asset path.");
    if (!client->exists(key)) fail("The terrain texture is unavailable in this project/client.");

    bool diffuse = Noggit::Mapping::isDiffuseTerrainPath(path);
    // Retail identifies some diffuse materials only through MDID; those may keep
    // the specular _s suffix. Reuse the same acceptance as the terrain brushes.
    if (!diffuse && path.endsWith(QStringLiteral("_s.blp")) && key.hasFileDataID()
        && Noggit::Mapping::isDiffuseTerrainPath(path.left(path.size() - 6) + QStringLiteral(".blp")))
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
      // A bare CASC FileDataID cannot be classified by name; the archive lookup
      // above already verified that the client/data project can serve it.
      if (client->storageType() != BlizzardArchive::StorageType::CASC)
        fail("Terrain texture FileDataID is unknown in this project/client.");
      return key;
    }
    if (!diffuse)
      fail("Expected a diffuse terrain texture (.blp), not a height or specular-only map.");
    return key;
  }

  std::array<double, 2> shapePoint(QJsonObject const& object, QString const& field)
  {
    auto const array = object.value(field).toArray();
    if (array.size() != 2) fail(field + " must be an [x,z] world position.");
    return {number(array[0], field + "[0]", -maxCoordinate, maxCoordinate),
            number(array[1], field + "[1]", -maxCoordinate, maxCoordinate)};
  }

  // Parses args["shape"]. Unknown shape fields are rejected so a typo such as
  // `radius` on a rect is reported instead of being silently ignored.
  MaskPainterShape parseShape(QJsonObject const& args)
  {
    if (!args.contains(QStringLiteral("shape"))) fail("shape is required.");
    if (!args.value(QStringLiteral("shape")).isObject()) fail("shape must be an object.");
    auto const object = args.value(QStringLiteral("shape")).toObject();

    auto const kind_value = object.value(QStringLiteral("kind"));
    if (!kind_value.isString()) fail("shape.kind must be circle, ellipse, rect, ring or gradient.");
    MaskPainterShape shape;
    if (!Noggit::Mapping::parseMaskPainterShapeKind(kind_value.toString().toStdString(), shape.kind))
      fail("shape.kind must be circle, ellipse, rect, ring or gradient.");

    std::set<QString> allowed{QStringLiteral("kind")};
    switch (shape.kind)
    {
      case Noggit::Mapping::MaskPainterShapeKind::Circle:
      {
        allowed.insert(QStringLiteral("center"));
        allowed.insert(QStringLiteral("radius"));
        auto const center = shapePoint(object, QStringLiteral("shape.center"));
        shape.center_x = center[0];
        shape.center_z = center[1];
        shape.radius = number(object.value(QStringLiteral("radius")), QStringLiteral("shape.radius"), 1e-3,
                              maxCoordinate);
        break;
      }
      case Noggit::Mapping::MaskPainterShapeKind::Ellipse:
      {
        allowed.insert(QStringLiteral("center"));
        allowed.insert(QStringLiteral("rx"));
        allowed.insert(QStringLiteral("rz"));
        allowed.insert(QStringLiteral("angle_deg"));
        auto const center = shapePoint(object, QStringLiteral("shape.center"));
        shape.center_x = center[0];
        shape.center_z = center[1];
        shape.rx = number(object.value(QStringLiteral("rx")), QStringLiteral("shape.rx"), 1e-3, maxCoordinate);
        shape.rz = number(object.value(QStringLiteral("rz")), QStringLiteral("shape.rz"), 1e-3, maxCoordinate);
        shape.angle_deg = object.contains(QStringLiteral("angle_deg"))
          ? number(object.value(QStringLiteral("angle_deg")), QStringLiteral("shape.angle_deg"), -360., 360.)
          : 0.;
        break;
      }
      case Noggit::Mapping::MaskPainterShapeKind::Rect:
      {
        allowed.insert(QStringLiteral("min"));
        allowed.insert(QStringLiteral("max"));
        auto const min = shapePoint(object, QStringLiteral("shape.min"));
        auto const max = shapePoint(object, QStringLiteral("shape.max"));
        shape.min_x = min[0];
        shape.min_z = min[1];
        shape.max_x = max[0];
        shape.max_z = max[1];
        if (!(shape.max_x > shape.min_x) || !(shape.max_z > shape.min_z))
          fail("shape.max must be greater than shape.min on both axes.");
        break;
      }
      case Noggit::Mapping::MaskPainterShapeKind::Ring:
      {
        allowed.insert(QStringLiteral("center"));
        allowed.insert(QStringLiteral("inner_radius"));
        allowed.insert(QStringLiteral("outer_radius"));
        auto const center = shapePoint(object, QStringLiteral("shape.center"));
        shape.center_x = center[0];
        shape.center_z = center[1];
        shape.inner_radius = object.contains(QStringLiteral("inner_radius"))
          ? number(object.value(QStringLiteral("inner_radius")), QStringLiteral("shape.inner_radius"), 0.,
                   maxCoordinate)
          : 0.;
        shape.outer_radius = number(object.value(QStringLiteral("outer_radius")),
                                    QStringLiteral("shape.outer_radius"), 1e-3, maxCoordinate);
        if (!(shape.inner_radius < shape.outer_radius))
          fail("shape.inner_radius must be smaller than shape.outer_radius.");
        break;
      }
      case Noggit::Mapping::MaskPainterShapeKind::Gradient:
      {
        allowed.insert(QStringLiteral("from"));
        allowed.insert(QStringLiteral("to"));
        allowed.insert(QStringLiteral("width"));
        auto const from = shapePoint(object, QStringLiteral("shape.from"));
        auto const to = shapePoint(object, QStringLiteral("shape.to"));
        shape.from_x = from[0];
        shape.from_z = from[1];
        shape.to_x = to[0];
        shape.to_z = to[1];
        shape.width = number(object.value(QStringLiteral("width")), QStringLiteral("shape.width"), 1e-3,
                             maxCoordinate);
        if (!(std::hypot(shape.to_x - shape.from_x, shape.to_z - shape.from_z) > 0.))
          fail("shape.from and shape.to must differ.");
        break;
      }
    }

    for (auto const& field : object.keys())
      if (!allowed.count(field)) fail("Unexpected shape field: " + field);
    return shape;
  }

  MaskPainterBlendMode parseBlendMode(QJsonObject const& args)
  {
    MaskPainterBlendMode mode = MaskPainterBlendMode::Blend;
    if (!args.contains(QStringLiteral("mode"))) return mode;
    auto const value = args.value(QStringLiteral("mode"));
    if (!value.isString()) fail("mode must be blend, add, subtract, set or erase.");
    if (!Noggit::Mapping::parseMaskPainterBlendMode(value.toString().toStdString(), mode))
      fail("mode must be blend, add, subtract, set or erase.");
    return mode;
  }

  int layerByFileDataId(TextureSet& set, std::uint32_t file_data_id)
  {
    auto* textures = set.getTextures();
    if (!textures) return -1;
    for (std::size_t slot = 0; slot < set.num() && slot < textures->size(); ++slot)
    {
      auto const& key = (*textures)[slot]->file_key();
      if (key.hasFileDataID() && key.fileDataID() == file_data_id) return int(slot);
    }
    return -1;
  }

  // inspect_chunk_mask `target`: a bare slot 0..15, a bare FileDataID (values
  // above 15), or an object with exactly one of slot / file_data_id.
  int inspectTargetSlot(QJsonValue const& target, TextureSet& set)
  {
    int const layers = int(set.num());
    auto const slotFor = [layers](unsigned slot) -> int {
      if (slot >= unsigned(layers))
        fail(QString("target slot %1 is not present; the chunk has %2 layer(s).").arg(slot).arg(layers));
      return int(slot);
    };
    auto const fileDataIdFor = [&set](std::uint32_t id) -> int {
      int const found = layerByFileDataId(set, id);
      if (found < 0) fail(QString("The chunk has no layer with FileDataID %1.").arg(id));
      return found;
    };

    if (target.isObject())
    {
      auto const object = target.toObject();
      bool const has_slot = object.contains(QStringLiteral("slot"));
      bool const has_id = object.contains(QStringLiteral("file_data_id")) || object.contains(QStringLiteral("fdid"));
      if (has_slot == has_id) fail("target must have exactly one of slot or file_data_id.");
      if (has_slot)
        return slotFor(integer(object.value(QStringLiteral("slot")), QStringLiteral("target.slot"), 0,
                               unsigned(Noggit::Mapping::maskPainterLayerLimit - 1)));
      auto const field = object.contains(QStringLiteral("file_data_id")) ? QStringLiteral("file_data_id")
                                                                        : QStringLiteral("fdid");
      return fileDataIdFor(static_cast<std::uint32_t>(
        number(object.value(field), QStringLiteral("target.") + field, 1,
               double(std::numeric_limits<std::uint32_t>::max()))));
    }
    if (target.isDouble())
    {
      double const value = number(target, QStringLiteral("target"), 0., double(std::numeric_limits<std::uint32_t>::max()));
      if (std::trunc(value) != value) fail("target must be an integer.");
      // Slots are always small; a larger number is an opaque FileDataID.
      if (value < double(Noggit::Mapping::maskPainterLayerLimit)) return slotFor(unsigned(value));
      return fileDataIdFor(static_cast<std::uint32_t>(value));
    }
    fail("target must be a slot 0..15, a FileDataID, or an object with slot/file_data_id.");
  }

  QJsonObject inspectChunkMask(MapView& view, QJsonObject const& args)
  {
    auto* world = view.getWorld();
    if (!world) fail("The map has no world.");

    auto const tile_index = tileArgument(required(args, QStringLiteral("tile")));
    auto const chunk_index = tileArgument(required(args, QStringLiteral("chunk")), 15);
    int const grid_size = args.contains(QStringLiteral("grid_size"))
      ? int(integer(args.value(QStringLiteral("grid_size")), QStringLiteral("grid_size"), 0, 4096))
      : 8;
    if (grid_size != 8 && grid_size != 16) fail("grid_size must be 8 or 16.");

    auto& tile = loadedTile(*world, tile_index);
    MapChunk* chunk = tile.getChunk(unsigned(chunk_index.x), unsigned(chunk_index.z));
    if (!chunk) fail(QString("Chunk [%1,%2] is not available.").arg(chunk_index.x).arg(chunk_index.z));
    if (!chunk->texture_set) fail(QString("Chunk [%1,%2] has no terrain materials.").arg(chunk_index.x).arg(chunk_index.z));
    TextureSet& set = *chunk->texture_set;
    int const layer_count = int(set.num());
    if (layer_count <= 0) fail(QString("Chunk [%1,%2] has no texture layers.").arg(chunk_index.x).arg(chunk_index.z));

    int const slot = inspectTargetSlot(required(args, QStringLiteral("target")), set);

    std::array<double, Noggit::Mapping::maskPainterTexelCount> weights{};
    try
    {
      for (int texel = 0; texel < Noggit::Mapping::maskPainterTexelCount; ++texel)
      {
        auto const layer_weights = set.layerWeightsAt(std::size_t(texel));
        weights[std::size_t(texel)] = std::clamp(double(layer_weights[std::size_t(slot)]), 0., 255.);
      }
    }
    catch (std::exception const& error)
    {
      fail(QString("Could not read the chunk alphamaps: %1").arg(QString::fromUtf8(error.what())));
    }

    auto const stats = Noggit::Mapping::summarizeMaskWeights(weights);
    auto const grid = Noggit::Mapping::downsampleMaskGrid(weights, grid_size);
    QJsonArray grid_json;
    for (int row = 0; row < grid_size; ++row)
    {
      QJsonArray values;
      for (int column = 0; column < grid_size; ++column)
        values.append(grid[std::size_t(row) * std::size_t(grid_size) + std::size_t(column)]);
      grid_json.append(values);
    }

    QJsonObject result;
    result[QStringLiteral("map")] = QString::fromStdString(world->basename);
    result[QStringLiteral("tile")] = tileJson(tile_index);
    result[QStringLiteral("chunk")] = QJsonArray{int(chunk_index.x), int(chunk_index.z)};
    result[QStringLiteral("chunk_world_origin")] = QJsonArray{double(chunk->xbase), double(chunk->zbase)};
    result[QStringLiteral("alpha_size")] = Noggit::Mapping::maskPainterAlphaSize;
    result[QStringLiteral("alpha_texel_world_size")] = double(TEXDETAILSIZE);
    result[QStringLiteral("layer_count")] = layer_count;
    result[QStringLiteral("client_layer_limit")] = Noggit::Mapping::maskPainterClientLayerLimit;
    result[QStringLiteral("slot")] = slot;
    result[QStringLiteral("layer")] = layerJson(set, slot);
    result[QStringLiteral("grid_size")] = grid_size;
    result[QStringLiteral("grid")] = grid_json;
    result[QStringLiteral("coverage_texels")] = stats.coverage_texels;
    result[QStringLiteral("min_weight")] = stats.min_weight;
    result[QStringLiteral("max_weight")] = stats.max_weight;
    result[QStringLiteral("mean_weight")] = stats.mean_weight;
    result[QStringLiteral("bbox_texels")] = QJsonArray{stats.bbox_texels[0], stats.bbox_texels[1],
                                                       stats.bbox_texels[2], stats.bbox_texels[3]};
    result[QStringLiteral("texels")] = Noggit::Mapping::maskPainterTexelCount;
    return result;
  }

  // Every resident chunk whose bbox intersects the shape footprint, in map
  // order (tile x/z, then chunk z/x) so previews are deterministic.
  std::vector<MapChunk*> shapeChunks(World& world, MaskPainterShape const& shape)
  {
    MaskPainterBounds bounds;
    if (!Noggit::Mapping::maskPainterShapeBounds(shape, bounds)) fail("The shape has no paintable area.");

    int const tile_min_x = std::clamp(int(std::floor(bounds.min_x / double(TILESIZE))), 0, 63);
    int const tile_max_x = std::clamp(int(std::floor(bounds.max_x / double(TILESIZE))), 0, 63);
    int const tile_min_z = std::clamp(int(std::floor(bounds.min_z / double(TILESIZE))), 0, 63);
    int const tile_max_z = std::clamp(int(std::floor(bounds.max_z / double(TILESIZE))), 0, 63);

    std::vector<MapChunk*> chunks;
    for (int tile_z = tile_min_z; tile_z <= tile_max_z; ++tile_z)
      for (int tile_x = tile_min_x; tile_x <= tile_max_x; ++tile_x)
      {
        auto* tile = world.mapIndex.getTile(TileIndex(std::size_t(tile_x), std::size_t(tile_z)));
        if (!tile || !tile->finishedLoading() || tile->loading_failed()) continue;
        for (int chunk_z = 0; chunk_z < 16; ++chunk_z)
          for (int chunk_x = 0; chunk_x < 16; ++chunk_x)
          {
            MapChunk* chunk = tile->getChunk(unsigned(chunk_x), unsigned(chunk_z));
            if (!chunk) continue;
            double const x0 = double(chunk->xbase);
            double const z0 = double(chunk->zbase);
            if (!Noggit::Mapping::maskPainterShapeIntersects(shape, x0, z0, x0 + double(CHUNKSIZE),
                                                            z0 + double(CHUNKSIZE)))
              continue;
            chunks.push_back(chunk);
          }
      }
    return chunks;
  }

  struct ChunkPaintPlan
  {
    MapChunk* chunk = nullptr;
    int slot = -1;
    bool add_layer = false;
    int layers_before = 0;
    int changed_texels = 0;
  };

  struct MaskPainterEdit
  {
    explicit MaskPainterEdit(MapView& view, int flags)
    {
      if (NOGGIT_CUR_ACTION)
        throw std::runtime_error("Finish the active editor action before editing the map.");
      NOGGIT_ACTION_MGR->beginAction(&view, flags);
    }
    ~MaskPainterEdit() { NOGGIT_ACTION_MGR->endAction(); }
  };

  QJsonObject paintChunkMask(MapView& view, QJsonObject const& args)
  {
    auto* world = view.getWorld();
    if (!world) fail("The map has no world.");
    bool const preview = previewRequested(args);

    FileKey const texture_key = resolveTextureKey(*world, required(args, QStringLiteral("texture")));
    scoped_blp_texture_reference texture(texture_key, view.getRenderContext());
    texture->wait_until_loaded();
    if (texture->loading_failed()) fail("The terrain texture could not be loaded.");

    MaskPainterShape shape = parseShape(args);
    double const opacity = args.contains(QStringLiteral("opacity"))
      ? number(args.value(QStringLiteral("opacity")), QStringLiteral("opacity"), 0., 1.) : 0.5;
    double const hardness = args.contains(QStringLiteral("hardness"))
      ? number(args.value(QStringLiteral("hardness")), QStringLiteral("hardness"), 0., 1.) : 0.3;
    double const target_weight = args.contains(QStringLiteral("target_weight"))
      ? number(args.value(QStringLiteral("target_weight")), QStringLiteral("target_weight"), 0., 1.) : 1.;
    bool const protect_over_8 = boolean(args, QStringLiteral("protect_over_8"), true);
    MaskPainterBlendMode const mode = parseBlendMode(args);
    shape.hardness = hardness;

    auto const candidates = shapeChunks(*world, shape);
    if (candidates.empty())
      fail("The shape does not intersect any resident terrain chunk. Open the ADTs and retry.");
    if (candidates.size() > maxPaintChunks)
      fail(QString("The shape touches %1 chunks; a mask paint pass is limited to %2 resident chunks. "
                   "Reduce the shape or paint it in smaller pieces.")
             .arg(int(candidates.size()))
             .arg(int(maxPaintChunks)));

    std::vector<ChunkPaintPlan> plans;
    plans.reserve(candidates.size());
    std::set<std::pair<int, int>> changed_tiles;
    QJsonArray skipped_over_8, skipped_full, skipped_base_layer, skipped_empty, skipped_unreadable;
    std::vector<QString> warnings;
    int changed_texels = 0;

    for (MapChunk* chunk : candidates)
    {
      if (!chunk->texture_set || chunk->texture_set->num() == 0)
      {
        skipped_empty.append(chunkJson(*chunk));
        continue;
      }
      TextureSet& set = *chunk->texture_set;
      int const existing_slot = set.texture_id(texture);
      bool const add_layer = existing_slot < 0;
      int const slot = add_layer ? int(set.num()) : existing_slot;
      // The implicit base layer has no alphamap; its weight cannot be painted.
      if (!add_layer && slot == 0)
      {
        skipped_base_layer.append(chunkJson(*chunk));
        continue;
      }

      std::array<double, Noggit::Mapping::maskPainterTexelCount> current{};
      try
      {
        for (int texel = 0; texel < Noggit::Mapping::maskPainterTexelCount; ++texel)
        {
          auto const weights = set.layerWeightsAt(std::size_t(texel));
          current[std::size_t(texel)] = std::clamp(double(weights[std::size_t(slot)]), 0., 255.);
        }
      }
      catch (std::exception const& error)
      {
        auto item = chunkJson(*chunk);
        item[QStringLiteral("reason")] = QString::fromUtf8(error.what());
        skipped_unreadable.append(item);
        continue;
      }

      int texels_changed = 0;
      for (int texel_z = 0; texel_z < Noggit::Mapping::maskPainterAlphaSize; ++texel_z)
        for (int texel_x = 0; texel_x < Noggit::Mapping::maskPainterAlphaSize; ++texel_x)
        {
          double const x = double(chunk->xbase) + (double(texel_x) + .5) * double(TEXDETAILSIZE);
          double const z = double(chunk->zbase) + (double(texel_z) + .5) * double(TEXDETAILSIZE);
          double const coverage = Noggit::Mapping::evalShapeMask(shape, x, z);
          if (!(coverage > 0.)) continue;
          int const texel = texel_z * Noggit::Mapping::maskPainterAlphaSize + texel_x;
          int const current_weight = std::clamp(int(std::lround(current[std::size_t(texel)])), 0, 255);
          int const next = Noggit::Mapping::blendMaskWeight(current_weight, coverage, mode, opacity, target_weight);
          if (next != current_weight) ++texels_changed;
        }
      // Erase/subtract over a missing layer is naturally a no-op, so the layer
      // budget checks below only matter when the shape really writes weight.
      if (texels_changed <= 0) continue;
      if (add_layer)
      {
        if (protect_over_8 && int(set.num()) >= Noggit::Mapping::maskPainterClientLayerLimit)
        {
          auto item = chunkJson(*chunk);
          item[QStringLiteral("layers")] = int(set.num());
          skipped_over_8.append(item);
          continue;
        }
        if (int(set.num()) >= Noggit::Mapping::maskPainterLayerLimit)
        {
          auto item = chunkJson(*chunk);
          item[QStringLiteral("layers")] = int(set.num());
          skipped_full.append(item);
          continue;
        }
      }
      plans.push_back({chunk, slot, add_layer, int(set.num()), texels_changed});
      changed_tiles.insert({int(chunk->mt->index.x), int(chunk->mt->index.z)});
      changed_texels += texels_changed;
    }

    int applied_chunks = 0;
    int applied_texels = 0;
    bool const applied = !preview && !plans.empty();
    if (applied)
    {
      MaskPainterEdit action(view, Noggit::ActionFlags::eCHUNKS_TEXTURE);
      for (auto& plan : plans)
      {
        TextureSet& set = *plan.chunk->texture_set;
        // The undo snapshot must be registered before any mutation.
        NOGGIT_CUR_ACTION->registerChunkTextureChange(plan.chunk);
        int slot = plan.slot;
        if (plan.add_layer)
        {
          int const added = set.addTexture(texture);
          if (added < 0)
          {
            warnings.push_back(QString("Tile [%1,%2] chunk [%3,%4] had no free texture layer during apply.")
                                 .arg(plan.chunk->mt->index.x).arg(plan.chunk->mt->index.z)
                                 .arg(plan.chunk->px).arg(plan.chunk->py));
            continue;
          }
          slot = added;
        }
        if (slot <= 0 || slot >= int(set.num()))
        {
          warnings.push_back(QString("Tile [%1,%2] chunk [%3,%4] changed layer layout during apply.")
                               .arg(plan.chunk->mt->index.x).arg(plan.chunk->mt->index.z)
                               .arg(plan.chunk->px).arg(plan.chunk->py));
          continue;
        }

        set.create_temporary_alphamaps_if_needed();
        auto& temp = set.getTempAlphamaps();
        if (!temp)
        {
          warnings.push_back(QString("Tile [%1,%2] chunk [%3,%4] could not open its alphamaps.")
                               .arg(plan.chunk->mt->index.x).arg(plan.chunk->mt->index.z)
                               .arg(plan.chunk->px).arg(plan.chunk->py));
          continue;
        }

        int painted_texels = 0;
        for (int texel_z = 0; texel_z < Noggit::Mapping::maskPainterAlphaSize; ++texel_z)
          for (int texel_x = 0; texel_x < Noggit::Mapping::maskPainterAlphaSize; ++texel_x)
          {
            double const x = double(plan.chunk->xbase) + (double(texel_x) + .5) * double(TEXDETAILSIZE);
            double const z = double(plan.chunk->zbase) + (double(texel_z) + .5) * double(TEXDETAILSIZE);
            double const coverage = Noggit::Mapping::evalShapeMask(shape, x, z);
            if (!(coverage > 0.)) continue;
            int const texel = texel_z * Noggit::Mapping::maskPainterAlphaSize + texel_x;
            MaskPainterWeights weights{};
            for (std::size_t layer = 0; layer < set.num(); ++layer)
              weights[layer] = double((*temp)[layer][std::size_t(texel)]);
            int const current_weight = std::clamp(int(std::lround(weights[std::size_t(slot)])), 0, 255);
            int const next = Noggit::Mapping::blendMaskWeight(current_weight, coverage, mode, opacity, target_weight);
            if (next == current_weight) continue;
            if (!Noggit::Mapping::setTexelLayerWeight(weights, std::size_t(slot), double(next))) continue;
            for (std::size_t layer = 0; layer < set.num(); ++layer)
              (*temp)[layer][std::size_t(texel)] = static_cast<float>(weights[layer]);
            ++painted_texels;
          }

        set.markDirty();
        set.apply_alpha_changes();
        if (plan.chunk->mt) plan.chunk->mt->changed = true;
        plan.changed_texels = painted_texels;
        if (painted_texels > 0)
        {
          ++applied_chunks;
          applied_texels += painted_texels;
        }
      }
      view.update();
    }

    if (!skipped_over_8.isEmpty())
      warnings.push_back(QString("%1 chunk(s) already have %2 or more layers and were not painted "
                                 "(protect_over_8). Disable it to add layers up to %3.")
                           .arg(skipped_over_8.size())
                           .arg(Noggit::Mapping::maskPainterClientLayerLimit)
                           .arg(Noggit::Mapping::maskPainterLayerLimit));
    if (!skipped_empty.isEmpty())
      warnings.push_back(QString("%1 chunk(s) have no terrain materials and were skipped.")
                           .arg(skipped_empty.size()));
    if (!skipped_base_layer.isEmpty())
      warnings.push_back(QString("%1 chunk(s) already use this texture as the base layer; "
                                 "base weights are implicit and were left unchanged.")
                           .arg(skipped_base_layer.size()));
    if (!skipped_unreadable.isEmpty())
      warnings.push_back(QString("%1 chunk(s) could not be read and were skipped.")
                           .arg(skipped_unreadable.size()));
    if (!skipped_full.isEmpty())
      warnings.push_back(QString("%1 chunk(s) already have all %2 layers and were skipped.")
                           .arg(skipped_full.size())
                           .arg(Noggit::Mapping::maskPainterLayerLimit));

    QJsonArray tiles_json;
    for (auto const& [x, z] : changed_tiles) tiles_json.append(QJsonArray{x, z});

    QJsonObject shape_json{{QStringLiteral("kind"),
                            QString::fromLatin1(Noggit::Mapping::maskPainterShapeKindName(shape.kind))},
                           {QStringLiteral("hardness"), hardness}};

    MaskPainterBounds bounds{};
    Noggit::Mapping::maskPainterShapeBounds(shape, bounds);

    QJsonObject result;
    result[QStringLiteral("texture")] = textureJson(texture_key);
    result[QStringLiteral("shape")] = shape_json;
    result[QStringLiteral("mode")] =
      QString::fromLatin1(Noggit::Mapping::maskPainterBlendModeName(mode));
    result[QStringLiteral("opacity")] = opacity;
    result[QStringLiteral("hardness")] = hardness;
    result[QStringLiteral("target_weight")] = target_weight;
    result[QStringLiteral("protect_over_8")] = protect_over_8;
    result[QStringLiteral("preview")] = preview;
    result[QStringLiteral("applied")] = applied;
    result[QStringLiteral("bbox_world")] = QJsonArray{bounds.min_x, bounds.min_z, bounds.max_x, bounds.max_z};
    result[QStringLiteral("tiles")] = tiles_json;
    result[QStringLiteral("chunks")] = int(candidates.size());
    result[QStringLiteral("changed_chunks")] = applied ? applied_chunks : int(plans.size());
    result[QStringLiteral("changed_texels")] = applied ? applied_texels : changed_texels;
    result[QStringLiteral("added_layers")] =
      int(std::count_if(plans.begin(), plans.end(), [](ChunkPaintPlan const& plan) { return plan.add_layer; }));
    result[QStringLiteral("skipped_over_8")] = skipped_over_8;
    result[QStringLiteral("skipped_base_layer")] = skipped_base_layer;
    result[QStringLiteral("skipped_empty")] = skipped_empty;
    result[QStringLiteral("skipped_unreadable")] = skipped_unreadable;
    QJsonArray warnings_json;
    for (auto const& warning : warnings) warnings_json.append(warning);
    result[QStringLiteral("warnings")] = warnings_json;

    QJsonArray detail;
    for (auto const& plan : plans)
    {
      QJsonObject item = chunkJson(*plan.chunk);
      item[QStringLiteral("slot")] = plan.slot;
      item[QStringLiteral("added_layer")] = plan.add_layer;
      item[QStringLiteral("layers_before")] = plan.layers_before;
      item[QStringLiteral("changed_texels")] = plan.changed_texels;
      detail.append(item);
    }
    result[QStringLiteral("detail")] = detail;
    return result;
  }
}

QJsonObject Noggit::Mapping::maskPainterCommand(MapView& view, QString const& name, QJsonObject const& args)
{
  if (!view.getWorld()) throw std::runtime_error("The map has no world.");
  if (name == QStringLiteral("inspect_chunk_mask")) return inspectChunkMask(view, args);
  if (name == QStringLiteral("paint_chunk_mask")) return paintChunkMask(view, args);
  throw std::runtime_error("Unknown mapping mask painter command: " + name.toStdString());
}
