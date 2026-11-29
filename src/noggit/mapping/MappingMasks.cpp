// This file is part of Noggit3, licensed under GNU General Public License (version 3).
//
// P1 mapping diagnostics: CPU mask evaluation + QPainter overlay compositing.
// Everything here is read-only: no ActionManager edit, no save, no GL calls.
#include "MappingMasks.hpp"

#include "MappingMinimap.hpp"
#include "MappingSideView.hpp"

#include <noggit/ChunkWater.hpp>
#include <noggit/MapChunk.h>
#include <noggit/MapHeaders.h>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/ModelInstance.h>
#include <noggit/SceneObject.hpp>
#include <noggit/Sky.h>
#include <noggit/WMOInstance.h>
#include <noggit/World.h>
#include <noggit/client_data/RetailMapLightFile.hpp>
#include <noggit/formats/wdt/RetailMapLights.hpp>
#include <noggit/liquid_layer.hpp>
#include <noggit/rendering/WorldRender.hpp>
#include <noggit/texture_set.hpp>

#include <glm/geometric.hpp>
#include <glm/vec3.hpp>

#include <QBuffer>
#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QPainter>
#include <QPen>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QSize>
#include <QStringList>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Noggit::Mapping
{
  namespace
  {
    // ---------------------------------------------------------------------
    // Constants and small helpers
    // ---------------------------------------------------------------------
    constexpr double tileSize = double(TILESIZE);
    constexpr double chunkSize = double(CHUNKSIZE);
    constexpr double radToDeg = 57.295779513082320876798154814105;
    constexpr int chunksPerTile = 16;
    constexpr int maxMapTile = 63;
    constexpr int maxRenderTiles = 16;
    constexpr int maxSceneTiles = 4;
    constexpr int maxRenderMasks = 8;
    constexpr int maxInspectMasks = 12;
    constexpr double alphaTexelSize = chunkSize / 64.;
    constexpr int maxWarnings = 64;

    // The pure helpers in MappingMasks.hpp use maskClientLayerLimit so the unit
    // test stays dependency free; it must match the client limit owned by the
    // texture layer headers.
    static_assert(maskClientLayerLimit == RETAIL_CLIENT_TEXTURE_LAYERS,
                  "maskClientLayerLimit must match the client texture layer limit.");

    [[noreturn]] void fail(QString const& message) { throw std::runtime_error(message.toStdString()); }
    [[noreturn]] void fail(char const* message) { throw std::runtime_error(message); }

    QColor colorFromHex(char const* value) { return QColor(QString::fromLatin1(value)); }

    QString colorHex(QColor const& color) { return color.name(QColor::HexRgb); }

    bool readDouble(QJsonValue const& value, double& out)
    {
      out = value.toDouble(std::numeric_limits<double>::quiet_NaN());
      return value.isDouble() && std::isfinite(out);
    }

    double readNumber(QJsonObject const& args, QString const& key, double fallback, double low, double high)
    {
      if (!args.contains(key)) return fallback;
      double value = 0.;
      if (!readDouble(args.value(key), value) || value < low || value > high)
        fail(QString::fromLatin1("%1 must be a finite number between %2 and %3.").arg(key).arg(low).arg(high));
      return value;
    }

    int readInteger(QJsonObject const& args, QString const& key, int fallback, int low, int high)
    {
      if (!args.contains(key)) return fallback;
      double value = 0.;
      if (!readDouble(args.value(key), value) || value != std::floor(value) || value < low || value > high)
        fail(QString::fromLatin1("%1 must be an integer between %2 and %3.").arg(key).arg(low).arg(high));
      return int(value);
    }

    bool readBoolean(QJsonObject const& args, QString const& key, bool fallback)
    {
      if (!args.contains(key)) return fallback;
      if (!args.value(key).isBool()) fail(key + QString::fromLatin1(" must be a boolean."));
      return args.value(key).toBool();
    }

    QString readString(QJsonObject const& args, QString const& key, QString const& fallback = {})
    {
      if (!args.contains(key)) return fallback;
      if (!args.value(key).isString()) fail(key + QString::fromLatin1(" must be a string."));
      return args.value(key).toString();
    }

    QColor readColor(QJsonValue const& value, QColor const& fallback, QString const& field)
    {
      if (value.isUndefined() || value.isNull()) return fallback;
      if (!value.isString()) fail(field + QString::fromLatin1(" must be a color string such as #38bdf8."));
      QColor parsed{value.toString()};
      if (!parsed.isValid()) fail(field + QString::fromLatin1(" must be a color string such as #38bdf8."));
      parsed.setAlpha(255);
      return parsed;
    }

    QJsonArray jsonPoint(double x, double z) { return QJsonArray{x, z}; }

    QColor maskDefaultColor(QString const& kind)
    {
      if (kind == QString::fromLatin1("texture_alpha")) return colorFromHex("#38bdf8");
      if (kind == QString::fromLatin1("dominant_layer")) return colorFromHex("#f472b6");
      if (kind == QString::fromLatin1("layer_count")) return colorFromHex("#ef4444");
      if (kind == QString::fromLatin1("uv_scale")) return colorFromHex("#a78bfa");
      if (kind == QString::fromLatin1("holes")) return colorFromHex("#fb923c");
      if (kind == QString::fromLatin1("water")) return colorFromHex("#3b82f6");
      if (kind == QString::fromLatin1("impass")) return colorFromHex("#dc2626");
      if (kind == QString::fromLatin1("slope")) return colorFromHex("#eab308");
      if (kind == QString::fromLatin1("mcsh")) return colorFromHex("#14b8a6");
      if (kind == QString::fromLatin1("objects")) return colorFromHex("#60a5fa");
      if (kind == QString::fromLatin1("point_lights")) return colorFromHex("#f59e0b");
      if (kind == QString::fromLatin1("zone_lights")) return colorFromHex("#22c55e");
      return colorFromHex("#94a3b8");
    }

    bool isMaskKind(QString const& kind)
    {
      return kind == QString::fromLatin1("texture_alpha") || kind == QString::fromLatin1("dominant_layer")
          || kind == QString::fromLatin1("layer_count") || kind == QString::fromLatin1("uv_scale")
          || kind == QString::fromLatin1("holes") || kind == QString::fromLatin1("water")
          || kind == QString::fromLatin1("impass") || kind == QString::fromLatin1("slope")
          || kind == QString::fromLatin1("mcsh") || kind == QString::fromLatin1("objects")
          || kind == QString::fromLatin1("point_lights") || kind == QString::fromLatin1("zone_lights");
    }

    QColor layerColor(int layer)
    {
      static std::array<char const*, MAX_TEXTURE_LAYERS> const palette{{
        "#38bdf8", "#f472b6", "#facc15", "#4ade80", "#a78bfa", "#fb923c", "#22d3ee", "#f87171",
        "#84cc16", "#e879f9", "#60a5fa", "#fbbf24", "#2dd4bf", "#c084fc", "#f97316", "#eab308"}};
      return colorFromHex(palette[std::clamp(layer, 0, MAX_TEXTURE_LAYERS - 1)]);
    }

    QColor uvScaleColor(std::uint32_t scale)
    {
      // Stable diagnostic palette: identical scales always share one color.
      return QColor::fromHsv(int((scale * 47u) % 360u), 180, 235);
    }

    QString targetDescription(bool by_id, std::uint32_t id, QString const& path)
    {
      return by_id ? QString::fromLatin1("#%1").arg(id) : path;
    }

    // ---------------------------------------------------------------------
    // Argument model
    // ---------------------------------------------------------------------
    struct TileBounds
    {
      int min_x = 0;
      int min_z = 0;
      int max_x = 0;
      int max_z = 0;
    };

    struct Marker
    {
      MaskPoint world{};
      QString label;
      QColor color = colorFromHex("#22d3ee");
    };

    struct GridOptions
    {
      bool tiles = true;
      bool chunks = false;
      bool ticks = true;
      bool scale_bar = true;
      bool north = true;

      [[nodiscard]] bool any() const { return tiles || chunks || ticks || scale_bar || north; }
    };

    struct MaskRequest
    {
      QString kind;
      QColor color = colorFromHex("#94a3b8");
      double opacity = .6;
      QJsonObject params;
    };

    struct EvalOptions
    {
      bool render = false;
      int max_items = 0;
    };

    TileBounds readTileBounds(MapView& view, QJsonObject const& args)
    {
      TileBounds bounds;
      if (args.contains(QString::fromLatin1("tiles")))
      {
        auto const value = args.value(QString::fromLatin1("tiles"));
        if (!value.isArray()) fail(QString::fromLatin1("tiles must be [min_x,min_z,max_x,max_z], inclusive."));
        auto const tiles = value.toArray();
        if (tiles.size() != 4)
          fail(QString::fromLatin1("tiles must be [min_x,min_z,max_x,max_z], inclusive."));
        std::array<int, 4> values{};
        for (int i = 0; i < 4; ++i)
        {
          double coordinate = 0.;
          if (!readDouble(tiles.at(i), coordinate) || coordinate != std::floor(coordinate)
              || coordinate < 0. || coordinate > double(maxMapTile))
            fail(QString::fromLatin1("tiles must contain four integers between 0 and 63."));
          values[std::size_t(i)] = int(coordinate);
        }
        bounds = {values[0], values[1], values[2], values[3]};
        if (bounds.max_x < bounds.min_x || bounds.max_z < bounds.min_z)
          fail(QString::fromLatin1("Tile bounds are reversed."));
        return bounds;
      }

      auto const* camera = view.getCamera();
      if (!camera) fail(QString::fromLatin1("The viewport has no camera. Specify tile bounds."));
      auto const index = TileIndex(camera->position);
      if (!index.is_valid()) fail(QString::fromLatin1("Camera is outside the map. Specify tile bounds."));
      bounds = {int(index.x), int(index.z), int(index.x), int(index.z)};
      return bounds;
    }

    int tileColumns(TileBounds const& bounds) { return bounds.max_x - bounds.min_x + 1; }
    int tileRows(TileBounds const& bounds) { return bounds.max_z - bounds.min_z + 1; }

    // Reads a required `[x, z]` pair of integers in [0, high] stored under `key`.
    std::array<int, 2> readIntegerPair(QJsonObject const& args, QString const& key, int high)
    {
      if (!args.contains(key)) fail(key + QString::fromLatin1(" is required as [x, z]."));
      auto const value = args.value(key);
      if (!value.isArray() || value.toArray().size() != 2)
        fail(key + QString::fromLatin1(" must be [x, z]."));
      auto const coordinates = value.toArray();
      std::array<int, 2> result{};
      for (int i = 0; i < 2; ++i)
      {
        double coordinate = 0.;
        if (!readDouble(coordinates.at(i), coordinate) || coordinate != std::floor(coordinate)
            || coordinate < 0. || coordinate > double(high))
          fail(QString::fromLatin1("%1 must contain two integers between 0 and %2.").arg(key).arg(high));
        result[std::size_t(i)] = int(coordinate);
      }
      return result;
    }

    MaskFrame makeFrame(TileBounds const& bounds, int width, int height)
    {
      MaskFrame frame;
      frame.min_x = double(bounds.min_x) * tileSize;
      frame.min_z = double(bounds.min_z) * tileSize;
      frame.max_x = double(bounds.max_x + 1) * tileSize;
      frame.max_z = double(bounds.max_z + 1) * tileSize;
      frame.width = width;
      frame.height = height;
      return frame;
    }

    QSize expectedImageSize(TileBounds const& bounds, int max_size)
    {
      // getMinimap("scene") uses QSize::scaled(limit, limit, KeepAspectRatio).
      return QSize(tileColumns(bounds), tileRows(bounds)).scaled(QSize(max_size, max_size), Qt::KeepAspectRatio);
    }

    int cellsPerChunkFor(TileBounds const& bounds, int max_grid_dimension)
    {
      int const chunk_columns = std::max(tileColumns(bounds), tileRows(bounds)) * chunksPerTile;
      return std::clamp(max_grid_dimension / std::max(chunk_columns, 1), 1, 8);
    }

    GridOptions readGrid(QJsonObject const& args)
    {
      GridOptions grid;
      if (!args.contains(QString::fromLatin1("grid"))) return grid;
      auto const value = args.value(QString::fromLatin1("grid"));
      if (value.isBool())
      {
        if (!value.toBool()) return GridOptions{false, false, false, false, false};
        return grid;
      }
      if (!value.isObject()) fail(QString::fromLatin1("grid must be a boolean or an object."));
      auto const object = value.toObject();
      grid.tiles = readBoolean(object, QString::fromLatin1("tiles"), grid.tiles);
      grid.chunks = readBoolean(object, QString::fromLatin1("chunks"), grid.chunks);
      grid.ticks = readBoolean(object, QString::fromLatin1("ticks"), grid.ticks);
      grid.scale_bar = readBoolean(object, QString::fromLatin1("scale_bar"), grid.scale_bar);
      grid.north = readBoolean(object, QString::fromLatin1("north"), grid.north);
      return grid;
    }

    std::vector<MaskRequest> readMasks(QJsonObject const& args, int maximum)
    {
      if (!args.contains(QString::fromLatin1("masks")))
        fail(QString::fromLatin1("masks must be an array of 1 to %1 mask objects.").arg(maximum));
      auto const value = args.value(QString::fromLatin1("masks"));
      if (!value.isArray()) fail(QString::fromLatin1("masks must be an array of mask objects."));
      auto const array = value.toArray();
      if (array.isEmpty() || array.size() > maximum)
        fail(QString::fromLatin1("masks must contain 1 to %1 entries.").arg(maximum));
      std::vector<MaskRequest> requests;
      requests.reserve(std::size_t(array.size()));
      for (int i = 0; i < array.size(); ++i)
      {
        auto const entry = array.at(i);
        if (!entry.isObject()) fail(QString::fromLatin1("Each mask must be an object with a kind."));
        auto const object = entry.toObject();
        MaskRequest request;
        request.kind = readString(object, QString::fromLatin1("kind"));
        if (request.kind.isEmpty()) fail(QString::fromLatin1("Each mask requires a kind."));
        if (!isMaskKind(request.kind)) fail(QString::fromLatin1("Unknown mask kind: ") + request.kind);
        request.color = readColor(object.value(QString::fromLatin1("color")), maskDefaultColor(request.kind),
                                  QString::fromLatin1("mask color"));
        request.opacity = readNumber(object, QString::fromLatin1("opacity"), .6, 0., 1.);
        request.params = object;
        requests.push_back(std::move(request));
      }
      return requests;
    }

    std::vector<Marker> readMarkers(QJsonObject const& args)
    {
      std::vector<Marker> markers;
      if (!args.contains(QString::fromLatin1("markers"))) return markers;
      auto const value = args.value(QString::fromLatin1("markers"));
      if (!value.isArray()) fail(QString::fromLatin1("markers must be an array of at most 16 entries."));
      auto const array = value.toArray();
      if (array.size() > 16) fail(QString::fromLatin1("markers accepts at most 16 entries."));
      auto readPosition = [](QJsonArray const& input, MaskPoint& out) {
        if (input.size() != 2 && input.size() != 3)
          fail(QString::fromLatin1("Each marker needs [x,z] or [x,height,z]."));
        double x = 0., z = 0.;
        if (!readDouble(input.at(0), x) || !readDouble(input.at(input.size() == 3 ? 2 : 1), z)
            || std::abs(x) > 100000. || std::abs(z) > 100000.)
          fail(QString::fromLatin1("Marker coordinates must be finite world positions."));
        out = {x, z};
      };
      for (int i = 0; i < array.size(); ++i)
      {
        auto const entry = array.at(i);
        Marker marker;
        if (entry.isArray())
        {
          readPosition(entry.toArray(), marker.world);
        }
        else if (entry.isObject())
        {
          auto const object = entry.toObject();
          auto const position = object.value(QString::fromLatin1("position"));
          if (!position.isArray()) fail(QString::fromLatin1("Each marker requires a position."));
          readPosition(position.toArray(), marker.world);
          marker.label = readString(object, QString::fromLatin1("label"), QString());
          marker.color = readColor(object.value(QString::fromLatin1("color")), marker.color,
                                   QString::fromLatin1("marker color"));
        }
        else
        {
          fail(QString::fromLatin1("Each marker must be [x,z] or an object with a position."));
        }
        markers.push_back(std::move(marker));
      }
      return markers;
    }

    // ---------------------------------------------------------------------
    // Tile/scene snapshot
    // ---------------------------------------------------------------------
    struct TileEntry
    {
      int x = 0;
      int z = 0;
      MapTile* tile = nullptr;
      bool loaded = false;
      std::array<MapChunk*, chunksPerTile * chunksPerTile> chunks{};
    };

    std::vector<TileEntry> collectTiles(World& world, TileBounds const& bounds)
    {
      std::vector<TileEntry> entries;
      entries.reserve(std::size_t(tileColumns(bounds)) * std::size_t(tileRows(bounds)));
      for (int z = bounds.min_z; z <= bounds.max_z; ++z)
      {
        for (int x = bounds.min_x; x <= bounds.max_x; ++x)
        {
          TileEntry entry;
          entry.x = x;
          entry.z = z;
          auto* tile = world.mapIndex.getTile(TileIndex(std::size_t(x), std::size_t(z)));
          if (tile && tile->finishedLoading() && !tile->loading_failed())
          {
            entry.tile = tile;
            entry.loaded = true;
            for (int cz = 0; cz < chunksPerTile; ++cz)
              for (int cx = 0; cx < chunksPerTile; ++cx)
                entry.chunks[std::size_t(cz * chunksPerTile + cx)] =
                    tile->getChunk(unsigned(cx), unsigned(cz));
          }
          entries.push_back(entry);
        }
      }
      return entries;
    }

    struct MaskEvalContext
    {
      World& world;
      TileBounds bounds;
      std::vector<TileEntry> const& tiles;
      int cells_per_chunk = 8;
      MaskFrame frame;
      int chunk_columns = 0;
      int chunk_rows = 0;
      int cell_columns = 0;
      int cell_rows = 0;
      double cell_world_size = 0.;

      void compute()
      {
        chunk_columns = tileColumns(bounds) * chunksPerTile;
        chunk_rows = tileRows(bounds) * chunksPerTile;
        cell_columns = chunk_columns * cells_per_chunk;
        cell_rows = chunk_rows * cells_per_chunk;
        cell_world_size = chunkSize / double(cells_per_chunk);
      }

      [[nodiscard]] TileEntry const* tileAt(int x, int z) const
      {
        if (x < bounds.min_x || x > bounds.max_x || z < bounds.min_z || z > bounds.max_z) return nullptr;
        auto const column = std::size_t(x - bounds.min_x);
        auto const row = std::size_t(z - bounds.min_z);
        return &tiles[row * std::size_t(tileColumns(bounds)) + column];
      }

      [[nodiscard]] MapChunk* chunkAt(int chunk_x, int chunk_z) const
      {
        if (chunk_x < 0 || chunk_z < 0 || chunk_x >= chunk_columns || chunk_z >= chunk_rows) return nullptr;
        auto const tile_x = bounds.min_x + chunk_x / chunksPerTile;
        auto const tile_z = bounds.min_z + chunk_z / chunksPerTile;
        auto const* entry = tileAt(tile_x, tile_z);
        if (!entry || !entry->loaded) return nullptr;
        auto const local = std::size_t((chunk_z % chunksPerTile) * chunksPerTile + (chunk_x % chunksPerTile));
        return entry->chunks[local];
      }

      [[nodiscard]] MaskPoint cellWorld(int cell_x, int cell_z) const
      {
        return {bounds.min_x * tileSize + double(cell_x) * cell_world_size,
                bounds.min_z * tileSize + double(cell_z) * cell_world_size};
      }
    };

    // ---------------------------------------------------------------------
    // Raster model shared by all mask evaluators
    // ---------------------------------------------------------------------
    struct LegendRow
    {
      QString label;
      QColor color;
      double opacity = 1.;
      QString count;
    };

    enum class ShapeKind
    {
      Polygon,
      Rect,
      Circle,
      Cross,
      Line,
      Label
    };

    struct MaskShape
    {
      ShapeKind kind = ShapeKind::Polygon;
      std::vector<MaskPoint> points;
      double radius = 0.;
      QColor color;
      double fill_alpha = .2;
      double pen_alpha = .9;
      double pen_width = 1.;
      bool filled = true;
      bool outlined = true;
      bool dashed = false;
      QString text;
      MaskPoint anchor{};
      int font_px = 10;
    };

    struct CellRaster
    {
      bool enabled = false;
      QImage image;
      int active = 0;
      int sampled = 0;

      void init(int columns, int rows)
      {
        enabled = true;
        image = QImage(columns, rows, QImage::Format_ARGB32);
        image.fill(Qt::transparent);
      }

      void set(int x, int y, QRgb color)
      {
        if (!enabled || image.isNull()) return;
        if (x < 0 || y < 0 || x >= image.width() || y >= image.height()) return;
        reinterpret_cast<QRgb*>(image.scanLine(y))[x] = color;
      }
    };

    struct MaskRaster
    {
      QString kind;
      QString label;
      CellRaster cells;
      std::vector<MaskShape> shapes;
      QJsonObject stats;
      QJsonArray items;
      bool items_truncated = false;
      std::vector<LegendRow> legend;
      QStringList warnings;
      bool has_bbox = false;
      MaskPoint bbox_min{0., 0.};
      MaskPoint bbox_max{0., 0.};

      void grow(MaskPoint const& point)
      {
        if (!std::isfinite(point[0]) || !std::isfinite(point[1])) return;
        if (!has_bbox)
        {
          bbox_min = point;
          bbox_max = point;
          has_bbox = true;
          return;
        }
        bbox_min[0] = std::min(bbox_min[0], point[0]);
        bbox_min[1] = std::min(bbox_min[1], point[1]);
        bbox_max[0] = std::max(bbox_max[0], point[0]);
        bbox_max[1] = std::max(bbox_max[1], point[1]);
      }

      void growRect(double x0, double z0, double x1, double z1)
      {
        grow({x0, z0});
        grow({x1, z1});
      }
    };

    void addWarning(MaskRaster& raster, QString const& message)
    {
      if (raster.warnings.size() < maxWarnings) raster.warnings.append(message);
    }

    void addWarning(QStringList& warnings, std::set<QString>& seen, QString const& message)
    {
      if (warnings.size() >= maxWarnings) return;
      if (seen.insert(message).second) warnings.append(message);
    }

    void addRasterItem(MaskRaster& raster, EvalOptions const& options, QJsonObject item, MaskPoint center)
    {
      raster.grow(center);
      // Rendering only needs the aggregate bbox; item details are for inspection.
      if (options.max_items <= 0) return;
      if (raster.items.size() >= options.max_items)
      {
        raster.items_truncated = true;
        return;
      }
      item[QString::fromLatin1("world")] = jsonPoint(center[0], center[1]);
      raster.items.append(item);
    }

    void setDefaultLegend(MaskRaster& raster, MaskRequest const& request, QString const& count)
    {
      if (!raster.legend.empty()) return;
      raster.legend.push_back({raster.label, request.color, request.opacity, count});
    }

    // ---------------------------------------------------------------------
    // Texture layer helpers
    // ---------------------------------------------------------------------
    struct TextureTarget
    {
      bool by_id = false;
      std::uint32_t id = 0;
      QString path;

      [[nodiscard]] QString describe() const { return targetDescription(by_id, id, path); }
    };

    TextureTarget readTextureTarget(QJsonValue const& value, QString const& field)
    {
      TextureTarget target;
      if (value.isDouble())
      {
        double id = 0.;
        if (!readDouble(value, id) || id != std::floor(id) || id < 1.
            || id > double(std::numeric_limits<std::uint32_t>::max()))
          fail(field + QString::fromLatin1(" must be a positive FileDataID or a texture path."));
        target.by_id = true;
        target.id = std::uint32_t(id);
        return target;
      }
      if (!value.isString() || value.toString().isEmpty() || value.toString().size() > 512)
        fail(field + QString::fromLatin1(" must be a positive FileDataID or a texture path."));
      target.path = value.toString().trimmed().replace('\\', '/').toLower();
      return target;
    }

    bool textureMatches(BlizzardArchive::Listfile::FileKey const& key, TextureTarget const& target)
    {
      if (target.by_id) return key.hasFileDataID() && key.fileDataID() == target.id;
      if (!key.hasFilepath()) return false;
      auto const path = QString::fromStdString(key.filepath()).replace('\\', '/').toLower();
      return path == target.path || path.endsWith(target.path) || path.endsWith(QString::fromLatin1("/") + target.path);
    }

    int findTextureLayer(TextureSet& set, TextureTarget const& target)
    {
      auto* textures = set.getTextures();
      if (!textures) return -1;
      auto const count = std::min<std::size_t>(set.num(), textures->size());
      for (std::size_t i = 0; i < count; ++i)
        if (textureMatches((*textures)[i]->file_key(), target)) return int(i);
      return -1;
    }

    // ---------------------------------------------------------------------
    // Mask evaluators: texture layers
    // ---------------------------------------------------------------------
    MaskRaster evaluateLayerMask(MaskEvalContext const& ctx, MaskRequest const& request, bool dominant,
                                 EvalOptions const& options)
    {
      MaskRaster raster;
      raster.kind = request.kind;
      if (options.render) raster.cells.init(ctx.cell_columns, ctx.cell_rows);

      double const threshold = readNumber(request.params, QString::fromLatin1("threshold"), .02, 0., 1.);
      bool const has_target = request.params.contains(QString::fromLatin1("texture"));
      TextureTarget target;
      if (has_target) target = readTextureTarget(request.params.value(QString::fromLatin1("texture")),
                                                QString::fromLatin1("texture"));
      if (!dominant && !has_target)
        fail(QString::fromLatin1("texture_alpha requires a texture path or FileDataID."));
      int forced_layer = -1;
      if (dominant && request.params.contains(QString::fromLatin1("layer")))
        forced_layer = readInteger(request.params, QString::fromLatin1("layer"), 0, 0, MAX_TEXTURE_LAYERS - 1);

      int active_cells = 0, sampled_cells = 0, chunks_sampled = 0, chunks_with_texture = 0;
      int skipped_chunks = 0;
      double weight_sum = 0.;
      std::array<int, MAX_TEXTURE_LAYERS> layer_cells{};

      for (auto const& tile : ctx.tiles)
      {
        if (!tile.loaded) continue;
        for (int cz = 0; cz < chunksPerTile; ++cz)
        {
          for (int cx = 0; cx < chunksPerTile; ++cx)
          {
            MapChunk* chunk = tile.chunks[std::size_t(cz * chunksPerTile + cx)];
            if (!chunk || !chunk->texture_set) continue;
            TextureSet& set = *chunk->texture_set;
            auto* textures = set.getTextures();
            if (!textures || textures->size() < set.num() || set.num() == 0) continue;

            ++chunks_sampled;
            int layer = -1;
            if (has_target)
            {
              layer = findTextureLayer(set, target);
              if (layer < 0)
              {
                sampled_cells += ctx.cells_per_chunk * ctx.cells_per_chunk;
                continue;
              }
              ++chunks_with_texture;
            }

            auto const chunk_column = (tile.x - ctx.bounds.min_x) * chunksPerTile + cx;
            auto const chunk_row = (tile.z - ctx.bounds.min_z) * chunksPerTile + cz;
            int chunk_active = 0;
            double chunk_weight = 0.;
            try
            {
              for (int sy = 0; sy < ctx.cells_per_chunk; ++sy)
              {
                for (int sx = 0; sx < ctx.cells_per_chunk; ++sx)
                {
                  int const texel_x = std::min(63, (sx * 64) / ctx.cells_per_chunk);
                  int const texel_z = std::min(63, (sy * 64) / ctx.cells_per_chunk);
                  auto const weights = set.layerWeightsAt(std::size_t(texel_z * 64 + texel_x));
                  ++sampled_cells;

                  int index = -1;
                  double value = 0.;
                  if (dominant)
                  {
                    if (forced_layer >= 0)
                    {
                      index = forced_layer;
                      value = double(weights[std::size_t(index)]) / 255.;
                    }
                    else
                    {
                      for (int i = 0; i < int(set.num()); ++i)
                      {
                        auto const candidate = double(weights[std::size_t(i)]) / 255.;
                        if (candidate > value)
                        {
                          value = candidate;
                          index = i;
                        }
                      }
                    }
                  }
                  else
                  {
                    index = layer;
                    value = double(weights[std::size_t(index)]) / 255.;
                  }

                  if (index < 0 || value < threshold) continue;
                  ++active_cells;
                  ++chunk_active;
                  weight_sum += value;
                  chunk_weight += value;
                  if (dominant) ++layer_cells[std::size_t(index)];

                  auto const cell_x = chunk_column * ctx.cells_per_chunk + sx;
                  auto const cell_z = chunk_row * ctx.cells_per_chunk + sy;
                  auto const color = dominant ? layerColor(index) : request.color;
                  auto const alpha = dominant ? request.opacity
                                             : request.opacity * (.35 + .65 * std::clamp(value, 0., 1.));
                  raster.cells.set(cell_x, cell_z,
                                   qRgba(color.red(), color.green(), color.blue(),
                                         int(std::lround(std::clamp(alpha, 0., 1.) * 255.))));
                }
              }
            }
            catch (std::exception const&)
            {
              ++skipped_chunks;
              continue;
            }

            if (chunk_active > 0)
            {
              raster.growRect(double(chunk->xbase), double(chunk->zbase),
                              double(chunk->xbase) + chunkSize, double(chunk->zbase) + chunkSize);
              QJsonObject item{{QString::fromLatin1("tile"), QJsonArray{tile.x, tile.z}},
                               {QString::fromLatin1("chunk"), QJsonArray{cx, cz}},
                               {QString::fromLatin1("cells"), chunk_active}};
              if (!dominant)
                item[QString::fromLatin1("mean_weight")] = chunk_weight / double(chunk_active);
              else if (forced_layer >= 0)
                item[QString::fromLatin1("layer")] = forced_layer;
              addRasterItem(raster, options, item,
                            {double(chunk->xbase) + chunkSize * .5, double(chunk->zbase) + chunkSize * .5});
            }
          }
        }
      }

      if (skipped_chunks > 0)
        addWarning(raster, QString::fromLatin1("%1 chunk(s) were skipped because their alphamap data is unavailable.")
                               .arg(skipped_chunks));

      if (dominant)
      {
        QJsonArray histogram;
        int present_layers = 0;
        for (int layer = 0; layer < MAX_TEXTURE_LAYERS; ++layer)
        {
          if (layer_cells[std::size_t(layer)] <= 0) continue;
          ++present_layers;
          histogram.append(QJsonObject{{QString::fromLatin1("layer"), layer},
                                       {QString::fromLatin1("cells"), layer_cells[std::size_t(layer)]}});
          raster.legend.push_back({QString::fromLatin1("layer %1").arg(layer), layerColor(layer), request.opacity,
                                   QString::fromLatin1("%1 cells").arg(layer_cells[std::size_t(layer)])});
        }
        raster.label = forced_layer >= 0 ? QString::fromLatin1("layer %1").arg(forced_layer)
                                          : QString::fromLatin1("dominant layer");
        raster.stats = QJsonObject{{QString::fromLatin1("active_cells"), active_cells},
                                   {QString::fromLatin1("sampled_cells"), sampled_cells},
                                   {QString::fromLatin1("coverage"),
                                    sampled_cells ? double(active_cells) / double(sampled_cells) : 0.},
                                   {QString::fromLatin1("mean_weight"),
                                    active_cells ? weight_sum / double(active_cells) : 0.},
                                   {QString::fromLatin1("layers_present"), present_layers},
                                   {QString::fromLatin1("layers"), histogram}};
        if (forced_layer >= 0) raster.stats[QString::fromLatin1("layer")] = forced_layer;
        setDefaultLegend(raster, request, QString::fromLatin1("%1 cells").arg(active_cells));
      }
      else
      {
        raster.label = QString::fromLatin1("alpha ") + target.describe();
        raster.stats = QJsonObject{{QString::fromLatin1("texture"), target.describe()},
                                   {QString::fromLatin1("threshold"), threshold},
                                   {QString::fromLatin1("chunks_sampled"), chunks_sampled},
                                   {QString::fromLatin1("chunks_with_texture"), chunks_with_texture},
                                   {QString::fromLatin1("active_cells"), active_cells},
                                   {QString::fromLatin1("sampled_cells"), sampled_cells},
                                   {QString::fromLatin1("coverage"),
                                    sampled_cells ? double(active_cells) / double(sampled_cells) : 0.},
                                   {QString::fromLatin1("mean_weight"),
                                    active_cells ? weight_sum / double(active_cells) : 0.}};
        if (chunks_with_texture == 0)
          addWarning(raster, QString::fromLatin1("The requested texture %1 is not used by any resident chunk.")
                                 .arg(target.describe()));
        setDefaultLegend(raster, request, QString::fromLatin1("%1 cells").arg(active_cells));
      }
      return raster;
    }

    // ---------------------------------------------------------------------
    // Mask evaluators: holes / water / slope
    // ---------------------------------------------------------------------
    MaskRaster evaluateHoles(MaskEvalContext const& ctx, MaskRequest const& request, EvalOptions const& options)
    {
      MaskRaster raster;
      raster.kind = request.kind;
      raster.label = QString::fromLatin1("holes");
      if (options.render) raster.cells.init(ctx.cell_columns, ctx.cell_rows);
      int active_cells = 0, sampled_cells = 0, chunks_with_holes = 0;
      for (auto const& tile : ctx.tiles)
      {
        if (!tile.loaded) continue;
        for (int cz = 0; cz < chunksPerTile; ++cz)
        {
          for (int cx = 0; cx < chunksPerTile; ++cx)
          {
            MapChunk* chunk = tile.chunks[std::size_t(cz * chunksPerTile + cx)];
            if (!chunk) continue;
            auto const holes = chunk->getHighResHoleMask();
            auto const chunk_column = (tile.x - ctx.bounds.min_x) * chunksPerTile + cx;
            auto const chunk_row = (tile.z - ctx.bounds.min_z) * chunksPerTile + cz;
            int chunk_active = 0;
            for (int sy = 0; sy < ctx.cells_per_chunk; ++sy)
            {
              for (int sx = 0; sx < ctx.cells_per_chunk; ++sx)
              {
                ++sampled_cells;
                int const hole_x = (sx * 8) / ctx.cells_per_chunk;
                int const hole_z = (sy * 8) / ctx.cells_per_chunk;
                if (((holes >> (hole_z * 8 + hole_x)) & 1ull) == 0) continue;
                ++active_cells;
                ++chunk_active;
                if (options.render)
                {
                  auto const cell_x = chunk_column * ctx.cells_per_chunk + sx;
                  auto const cell_z = chunk_row * ctx.cells_per_chunk + sy;
                  raster.cells.set(cell_x, cell_z,
                                   qRgba(request.color.red(), request.color.green(), request.color.blue(),
                                         int(std::lround(std::clamp(request.opacity, 0., 1.) * 255.))));
                }
              }
            }
            if (chunk_active <= 0) continue;
            ++chunks_with_holes;
            raster.growRect(double(chunk->xbase), double(chunk->zbase),
                            double(chunk->xbase) + chunkSize, double(chunk->zbase) + chunkSize);
            addRasterItem(raster, options,
                          QJsonObject{{QString::fromLatin1("tile"), QJsonArray{tile.x, tile.z}},
                                      {QString::fromLatin1("chunk"), QJsonArray{cx, cz}},
                                      {QString::fromLatin1("cells"), chunk_active}},
                          {double(chunk->xbase) + chunkSize * .5, double(chunk->zbase) + chunkSize * .5});
          }
        }
      }
      raster.stats = QJsonObject{{QString::fromLatin1("chunks_with_holes"), chunks_with_holes},
                                 {QString::fromLatin1("hole_cells"), active_cells},
                                 {QString::fromLatin1("sampled_cells"), sampled_cells},
                                 {QString::fromLatin1("coverage"),
                                  sampled_cells ? double(active_cells) / double(sampled_cells) : 0.}};
      setDefaultLegend(raster, request, QString::fromLatin1("%1 cells").arg(active_cells));
      return raster;
    }

    MaskRaster evaluateWater(MaskEvalContext const& ctx, MaskRequest const& request, EvalOptions const& options)
    {
      MaskRaster raster;
      raster.kind = request.kind;
      raster.label = QString::fromLatin1("water");
      if (options.render) raster.cells.init(ctx.cell_columns, ctx.cell_rows);
      int active_cells = 0, sampled_cells = 0, chunks_with_water = 0, water_layers = 0;
      std::set<int> liquid_ids;
      for (auto const& tile : ctx.tiles)
      {
        if (!tile.loaded) continue;
        for (int cz = 0; cz < chunksPerTile; ++cz)
        {
          for (int cx = 0; cx < chunksPerTile; ++cx)
          {
            MapChunk* chunk = tile.chunks[std::size_t(cz * chunksPerTile + cx)];
            if (!chunk) continue;
            auto* liquid = chunk->liquid_chunk();
            if (!liquid)
            {
              sampled_cells += ctx.cells_per_chunk * ctx.cells_per_chunk;
              continue;
            }
            auto* layers = liquid->getLayers();
            if (!layers) continue;
            water_layers += int(layers->size());
            for (auto const& layer : *layers) liquid_ids.insert(layer.liquidID());
            auto const chunk_column = (tile.x - ctx.bounds.min_x) * chunksPerTile + cx;
            auto const chunk_row = (tile.z - ctx.bounds.min_z) * chunksPerTile + cz;
            int chunk_active = 0;
            for (int sy = 0; sy < ctx.cells_per_chunk; ++sy)
            {
              for (int sx = 0; sx < ctx.cells_per_chunk; ++sx)
              {
                ++sampled_cells;
                int const sub_x = (sx * 8) / ctx.cells_per_chunk;
                int const sub_z = (sy * 8) / ctx.cells_per_chunk;
                bool wet = false;
                for (auto const& layer : *layers)
                {
                  if (!layer.hasSubchunk(sub_x, sub_z)) continue;
                  wet = true;
                  break;
                }
                if (!wet) continue;
                ++active_cells;
                ++chunk_active;
                if (options.render)
                {
                  auto const cell_x = chunk_column * ctx.cells_per_chunk + sx;
                  auto const cell_z = chunk_row * ctx.cells_per_chunk + sy;
                  raster.cells.set(cell_x, cell_z,
                                   qRgba(request.color.red(), request.color.green(), request.color.blue(),
                                         int(std::lround(std::clamp(request.opacity, 0., 1.) * 255.))));
                }
              }
            }
            if (chunk_active <= 0) continue;
            ++chunks_with_water;
            raster.growRect(double(chunk->xbase), double(chunk->zbase),
                            double(chunk->xbase) + chunkSize, double(chunk->zbase) + chunkSize);
            addRasterItem(raster, options,
                          QJsonObject{{QString::fromLatin1("tile"), QJsonArray{tile.x, tile.z}},
                                      {QString::fromLatin1("chunk"), QJsonArray{cx, cz}},
                                      {QString::fromLatin1("cells"), chunk_active},
                                      {QString::fromLatin1("layers"), int(layers->size())}},
                          {double(chunk->xbase) + chunkSize * .5, double(chunk->zbase) + chunkSize * .5});
          }
        }
      }
      QJsonArray liquids;
      for (auto id : liquid_ids) liquids.append(id);
      raster.stats = QJsonObject{{QString::fromLatin1("chunks_with_water"), chunks_with_water},
                                 {QString::fromLatin1("water_cells"), active_cells},
                                 {QString::fromLatin1("sampled_cells"), sampled_cells},
                                 {QString::fromLatin1("coverage"),
                                  sampled_cells ? double(active_cells) / double(sampled_cells) : 0.},
                                 {QString::fromLatin1("water_layers"), water_layers},
                                 {QString::fromLatin1("liquid_ids"), liquids}};
      setDefaultLegend(raster, request, QString::fromLatin1("%1 cells").arg(active_cells));
      return raster;
    }

    MaskRaster evaluateSlope(MaskEvalContext const& ctx, MaskRequest const& request, EvalOptions const& options)
    {
      MaskRaster raster;
      raster.kind = request.kind;
      double const min_degrees = readNumber(request.params, QString::fromLatin1("min_degrees"), 30., 0., 89.);
      double const max_degrees = readNumber(request.params, QString::fromLatin1("max_degrees"), 90., 0., 90.);
      if (max_degrees <= min_degrees)
        fail(QString::fromLatin1("max_degrees must be greater than min_degrees."));
      raster.label = QString::fromLatin1("slope >= %1 deg").arg(min_degrees, 0, 'g', 4);
      if (options.render) raster.cells.init(ctx.cell_columns, ctx.cell_rows);
      int active_cells = 0, sampled_cells = 0, chunks_with_slope = 0;
      double max_slope = 0., slope_sum = 0.;
      for (auto const& tile : ctx.tiles)
      {
        if (!tile.loaded) continue;
        for (int cz = 0; cz < chunksPerTile; ++cz)
        {
          for (int cx = 0; cx < chunksPerTile; ++cx)
          {
            MapChunk* chunk = tile.chunks[std::size_t(cz * chunksPerTile + cx)];
            if (!chunk) continue;
            auto const chunk_column = (tile.x - ctx.bounds.min_x) * chunksPerTile + cx;
            auto const chunk_row = (tile.z - ctx.bounds.min_z) * chunksPerTile + cz;
            int chunk_active = 0;
            double chunk_max = 0.;
            for (int sy = 0; sy < ctx.cells_per_chunk; ++sy)
            {
              for (int sx = 0; sx < ctx.cells_per_chunk; ++sx)
              {
                int const vx = (sx * 8) / ctx.cells_per_chunk;
                int const vz = (sy * 8) / ctx.cells_per_chunk;
                auto const& p00 = chunk->mVertices[vz * 17 + vx];
                auto const& p10 = chunk->mVertices[vz * 17 + vx + 1];
                auto const& p01 = chunk->mVertices[(vz + 1) * 17 + vx];
                auto normal = glm::cross(p10 - p00, p01 - p00);
                auto const length = glm::length(normal);
                double slope = 0.;
                if (length > 1.e-6f)
                {
                  normal /= length;
                  if (normal.y < 0.f) normal = -normal;
                  slope = std::acos(std::clamp(double(normal.y), 0., 1.)) * radToDeg;
                }
                ++sampled_cells;
                max_slope = std::max(max_slope, slope);
                if (slope < min_degrees || slope > max_degrees) continue;
                ++active_cells;
                ++chunk_active;
                chunk_max = std::max(chunk_max, slope);
                slope_sum += slope;
                if (options.render)
                {
                  auto const cell_x = chunk_column * ctx.cells_per_chunk + sx;
                  auto const cell_z = chunk_row * ctx.cells_per_chunk + sy;
                  auto const t = std::clamp((slope - min_degrees) / (max_degrees - min_degrees), 0., 1.);
                  auto const alpha = request.opacity * (.35 + .65 * t);
                  raster.cells.set(cell_x, cell_z,
                                   qRgba(request.color.red(), request.color.green(), request.color.blue(),
                                         int(std::lround(std::clamp(alpha, 0., 1.) * 255.))));
                }
              }
            }
            if (chunk_active <= 0) continue;
            ++chunks_with_slope;
            raster.growRect(double(chunk->xbase), double(chunk->zbase),
                            double(chunk->xbase) + chunkSize, double(chunk->zbase) + chunkSize);
            addRasterItem(raster, options,
                          QJsonObject{{QString::fromLatin1("tile"), QJsonArray{tile.x, tile.z}},
                                      {QString::fromLatin1("chunk"), QJsonArray{cx, cz}},
                                      {QString::fromLatin1("cells"), chunk_active},
                                      {QString::fromLatin1("max_slope_degrees"), chunk_max}},
                          {double(chunk->xbase) + chunkSize * .5, double(chunk->zbase) + chunkSize * .5});
          }
        }
      }
      raster.stats = QJsonObject{{QString::fromLatin1("min_degrees"), min_degrees},
                                 {QString::fromLatin1("max_degrees"), max_degrees},
                                 {QString::fromLatin1("cells_above"), active_cells},
                                 {QString::fromLatin1("chunks_with_slope"), chunks_with_slope},
                                 {QString::fromLatin1("sampled_cells"), sampled_cells},
                                 {QString::fromLatin1("coverage"),
                                  sampled_cells ? double(active_cells) / double(sampled_cells) : 0.},
                                 {QString::fromLatin1("max_slope_degrees"), max_slope},
                                 {QString::fromLatin1("mean_slope_degrees"),
                                  active_cells ? slope_sum / double(active_cells) : 0.}};
      setDefaultLegend(raster, request, QString::fromLatin1("%1 cells").arg(active_cells));
      return raster;
    }

    // ---------------------------------------------------------------------
    // Mask evaluators: chunk flags and counts
    // ---------------------------------------------------------------------
    enum class ChunkMaskKind
    {
      Impass,
      Mcsh,
      LayerCount
    };

    MaskRaster evaluateChunkMask(MaskEvalContext const& ctx, MaskRequest const& request, ChunkMaskKind kind,
                                 EvalOptions const& options)
    {
      MaskRaster raster;
      raster.kind = request.kind;
      int const threshold = readInteger(request.params, QString::fromLatin1("threshold"), 8, 1, MAX_TEXTURE_LAYERS);
      int chunks_sampled = 0, flagged = 0, max_layers = 0;
      for (auto const& tile : ctx.tiles)
      {
        if (!tile.loaded) continue;
        for (int cz = 0; cz < chunksPerTile; ++cz)
        {
          for (int cx = 0; cx < chunksPerTile; ++cx)
          {
            MapChunk* chunk = tile.chunks[std::size_t(cz * chunksPerTile + cx)];
            if (!chunk) continue;
            ++chunks_sampled;
            int layers = chunk->texture_set ? int(chunk->texture_set->num()) : 0;
            max_layers = std::max(max_layers, layers);
            bool hit = false;
            switch (kind)
            {
              case ChunkMaskKind::Impass: hit = chunk->header_flags.flags.impass != 0; break;
              case ChunkMaskKind::Mcsh: hit = chunk->header_flags.flags.has_mcsh != 0; break;
              case ChunkMaskKind::LayerCount:
                hit = layerCountExceedsThreshold(layers, threshold);
                break;
            }
            if (!hit) continue;
            ++flagged;
            auto const x0 = double(chunk->xbase);
            auto const z0 = double(chunk->zbase);
            raster.growRect(x0, z0, x0 + chunkSize, z0 + chunkSize);
            if (options.render)
            {
              MaskShape shape;
              shape.kind = ShapeKind::Rect;
              shape.points = {{x0, z0}, {x0 + chunkSize, z0 + chunkSize}};
              shape.color = request.color;
              shape.fill_alpha = request.opacity * .28;
              shape.pen_alpha = std::min(1., request.opacity + .35);
              shape.pen_width = 1.25;
              raster.shapes.push_back(std::move(shape));
              if (kind == ChunkMaskKind::LayerCount)
              {
                MaskShape badge;
                badge.kind = ShapeKind::Label;
                badge.anchor = {x0 + chunkSize * .5, z0 + chunkSize * .5};
                badge.color = request.color;
                badge.text = QString::number(layers);
                badge.font_px = std::clamp(int(ctx.frame.scale_x() * chunkSize * .45), 6, 12);
                raster.shapes.push_back(std::move(badge));
              }
            }
            QJsonObject item{{QString::fromLatin1("tile"), QJsonArray{tile.x, tile.z}},
                             {QString::fromLatin1("chunk"), QJsonArray{cx, cz}}};
            if (kind == ChunkMaskKind::LayerCount)
            {
              item[QString::fromLatin1("layers")] = layers;
              item[QString::fromLatin1("threshold")] = threshold;
            }
            addRasterItem(raster, options, item, {x0 + chunkSize * .5, z0 + chunkSize * .5});
          }
        }
      }
      if (kind == ChunkMaskKind::LayerCount)
      {
        // The mask is strict: threshold 8 flags chunks with more than eight
        // layers, matching the client's eight-layer limit.
        raster.label = QString::fromLatin1("> %1 layers").arg(threshold);
        raster.stats = QJsonObject{{QString::fromLatin1("threshold"), threshold},
                                   {QString::fromLatin1("chunks_over_threshold"), flagged},
                                   {QString::fromLatin1("chunks_sampled"), chunks_sampled},
                                   {QString::fromLatin1("max_layers"), max_layers},
                                   {QString::fromLatin1("coverage"),
                                    chunks_sampled ? double(flagged) / double(chunks_sampled) : 0.}};
      }
      else if (kind == ChunkMaskKind::Impass)
      {
        raster.label = QString::fromLatin1("impassable");
        raster.stats = QJsonObject{{QString::fromLatin1("chunks_impassable"), flagged},
                                   {QString::fromLatin1("chunks_sampled"), chunks_sampled},
                                   {QString::fromLatin1("coverage"),
                                    chunks_sampled ? double(flagged) / double(chunks_sampled) : 0.}};
      }
      else
      {
        raster.label = QString::fromLatin1("MCSH shadow");
        raster.stats = QJsonObject{{QString::fromLatin1("chunks_with_mcsh"), flagged},
                                   {QString::fromLatin1("chunks_sampled"), chunks_sampled},
                                   {QString::fromLatin1("coverage"),
                                    chunks_sampled ? double(flagged) / double(chunks_sampled) : 0.}};
      }
      setDefaultLegend(raster, request, QString::fromLatin1("%1 chunks").arg(flagged));
      return raster;
    }

    // ---------------------------------------------------------------------
    // Mask evaluators: texture UV scale
    // ---------------------------------------------------------------------
    MaskRaster evaluateUvScale(MaskEvalContext const& ctx, MaskRequest const& request, EvalOptions const& options)
    {
      MaskRaster raster;
      raster.kind = request.kind;
      bool const has_target = request.params.contains(QString::fromLatin1("texture"));
      TextureTarget target;
      if (has_target) target = readTextureTarget(request.params.value(QString::fromLatin1("texture")),
                                                QString::fromLatin1("texture"));
      raster.label = QString::fromLatin1("uv scale");
      if (options.render) raster.cells.init(ctx.cell_columns, ctx.cell_rows);
      std::map<std::uint32_t, int> histogram;
      int chunks_sampled = 0, skipped = 0;
      for (auto const& tile : ctx.tiles)
      {
        if (!tile.loaded) continue;
        for (int cz = 0; cz < chunksPerTile; ++cz)
        {
          for (int cx = 0; cx < chunksPerTile; ++cx)
          {
            MapChunk* chunk = tile.chunks[std::size_t(cz * chunksPerTile + cx)];
            if (!chunk || !chunk->texture_set) continue;
            TextureSet& set = *chunk->texture_set;
            auto* textures = set.getTextures();
            if (!textures || textures->size() < set.num() || set.num() == 0) continue;
            ++chunks_sampled;
            int layer = -1;
            try
            {
              if (has_target)
              {
                layer = findTextureLayer(set, target);
                if (layer < 0) continue;
              }
              else
              {
                auto const weights = set.layerWeightsAt(std::size_t(32 * 64 + 32));
                double best = 0.;
                for (int i = 0; i < int(set.num()); ++i)
                {
                  auto const candidate = double(weights[std::size_t(i)]);
                  if (candidate > best)
                  {
                    best = candidate;
                    layer = i;
                  }
                }
                if (layer < 0) continue;
              }
              auto const settings = set.effectiveHeightMappingData(std::size_t(layer));
              auto const scale = settings.uvScale;
              ++histogram[scale];
              auto const x0 = double(chunk->xbase);
              auto const z0 = double(chunk->zbase);
              raster.growRect(x0, z0, x0 + chunkSize, z0 + chunkSize);
              if (options.render)
              {
                auto color = uvScaleColor(scale);
                auto const start_x = (tile.x - ctx.bounds.min_x) * chunksPerTile + cx;
                auto const start_z = (tile.z - ctx.bounds.min_z) * chunksPerTile + cz;
                for (int sy = 0; sy < ctx.cells_per_chunk; ++sy)
                  for (int sx = 0; sx < ctx.cells_per_chunk; ++sx)
                    raster.cells.set(start_x * ctx.cells_per_chunk + sx,
                                     start_z * ctx.cells_per_chunk + sy,
                                     qRgba(color.red(), color.green(), color.blue(),
                                           int(std::lround(std::clamp(request.opacity * .45, 0., 1.) * 255.))));
              }
              addRasterItem(raster, options,
                            QJsonObject{{QString::fromLatin1("tile"), QJsonArray{tile.x, tile.z}},
                                        {QString::fromLatin1("chunk"), QJsonArray{cx, cz}},
                                        {QString::fromLatin1("layer"), layer},
                                        {QString::fromLatin1("uv_scale"), double(scale)}},
                            {x0 + chunkSize * .5, z0 + chunkSize * .5});
            }
            catch (std::exception const&)
            {
              ++skipped;
              continue;
            }
          }
        }
      }
      QJsonArray scales;
      for (auto const& [scale, count] : histogram)
      {
        scales.append(QJsonObject{{QString::fromLatin1("uv_scale"), double(scale)},
                                  {QString::fromLatin1("chunks"), count}});
        raster.legend.push_back({QString::fromLatin1("uv scale %1").arg(double(scale), 0, 'g', 8),
                                 uvScaleColor(scale), request.opacity, QString::fromLatin1("%1 chunks").arg(count)});
      }
      if (has_target) raster.label = QString::fromLatin1("uv scale ") + target.describe();
      raster.stats = QJsonObject{{QString::fromLatin1("texture"), has_target ? target.describe() : QString::fromLatin1("dominant layer")},
                                 {QString::fromLatin1("chunks_sampled"), chunks_sampled},
                                 {QString::fromLatin1("chunks_skipped"), skipped},
                                 {QString::fromLatin1("distinct_scales"), int(histogram.size())},
                                 {QString::fromLatin1("scales"), scales}};
      if (skipped > 0)
        addWarning(raster, QString::fromLatin1("%1 chunk(s) were skipped while resolving heightmapping data.").arg(skipped));
      setDefaultLegend(raster, request, QString::fromLatin1("%1 chunks").arg(chunks_sampled));
      return raster;
    }

    // ---------------------------------------------------------------------
    // Mask evaluators: objects
    // ---------------------------------------------------------------------
    MaskRaster evaluateObjects(World& world, MaskEvalContext const& ctx, MaskRequest const& request,
                               EvalOptions const& options)
    {
      MaskRaster raster;
      raster.kind = request.kind;
      raster.label = QString::fromLatin1("objects");
      bool const draw_hull = readBoolean(request.params, QString::fromLatin1("hull"), true);
      bool const draw_aabb = readBoolean(request.params, QString::fromLatin1("aabb"), false);
      bool const draw_pivot = readBoolean(request.params, QString::fromLatin1("pivot"), true);
      bool const obj0_only = readBoolean(request.params, QString::fromLatin1("obj0_only"), false);
      auto const needle = readString(request.params, QString::fromLatin1("asset_contains")).toLower();
      auto const m2_color = colorFromHex("#3b82f6");
      auto const wmo_color = colorFromHex("#a855f7");
      auto const selected_color = colorFromHex("#fbbf24");
      int m2 = 0, wmo = 0, selected = 0, skipped = 0;
      std::set<std::pair<std::uint32_t, SceneObject const*>> seen;
      for (auto const& tile : ctx.tiles)
      {
        if (!tile.loaded) continue;
        for (auto const& entry : tile.tile->getObjectInstances())
        {
          for (SceneObject* object : entry.second)
          {
            if (!object) continue;
            if (!seen.emplace(object->uid, static_cast<SceneObject const*>(object)).second) continue;
            bool const is_wmo = object->which() == eWMO;
            if (obj0_only && is_wmo) continue;
            auto* model = object->instance_model();
            if (!model || !model->finishedLoading() || model->loading_failed())
            {
              ++skipped;
              continue;
            }
            auto const& key = model->file_key();
            QString const asset = QString::fromStdString(key.hasFilepath() ? key.filepath() : key.stringRepr());
            if (!needle.isEmpty() && !asset.toLower().contains(needle)) continue;

            std::array<glm::vec3, 8> corners{};
            try
            {
              corners = object->getBoundingBox();
            }
            catch (std::exception const&)
            {
              ++skipped;
              continue;
            }
            std::vector<MaskPoint> box_points;
            box_points.reserve(corners.size());
            double min_x = std::numeric_limits<double>::max(), min_z = min_x;
            double max_x = std::numeric_limits<double>::lowest(), max_z = max_x;
            bool finite = true;
            for (auto const& corner : corners)
            {
              if (!std::isfinite(corner.x) || !std::isfinite(corner.z))
              {
                finite = false;
                break;
              }
              box_points.push_back({double(corner.x), double(corner.z)});
              min_x = std::min(min_x, double(corner.x));
              max_x = std::max(max_x, double(corner.x));
              min_z = std::min(min_z, double(corner.z));
              max_z = std::max(max_z, double(corner.z));
            }
            if (!finite)
            {
              ++skipped;
              continue;
            }

            bool const is_selected = world.is_selected(object->uid);
            if (is_selected) ++selected;
            if (is_wmo) ++wmo;
            else ++m2;
            auto const color = is_selected ? selected_color : (is_wmo ? wmo_color : m2_color);
            auto const hull = convexHull2D(box_points);
            auto const center = MaskPoint{(min_x + max_x) * .5, (min_z + max_z) * .5};

            raster.growRect(min_x, min_z, max_x, max_z);
            raster.grow({double(object->pos.x), double(object->pos.z)});

            if (options.render)
            {
              if (draw_hull && hull.size() >= 3)
              {
                MaskShape shape;
                shape.kind = ShapeKind::Polygon;
                shape.points = hull;
                shape.color = color;
                shape.fill_alpha = request.opacity * .28;
                shape.pen_alpha = std::min(1., request.opacity + .35);
                shape.pen_width = 1.25;
                raster.shapes.push_back(std::move(shape));
              }
              if (draw_aabb)
              {
                try
                {
                  auto const& extents = object->getExtents();
                  MaskShape shape;
                  shape.kind = ShapeKind::Rect;
                  shape.points = {{double(extents[0].x), double(extents[0].z)},
                                  {double(extents[1].x), double(extents[1].z)}};
                  shape.color = color;
                  shape.filled = false;
                  shape.pen_alpha = std::min(1., request.opacity + .35);
                  shape.pen_width = 1.;
                  shape.dashed = true;
                  raster.shapes.push_back(std::move(shape));
                }
                catch (std::exception const&)
                {
                }
              }
              if (draw_pivot)
              {
                MaskShape pivot;
                pivot.kind = ShapeKind::Cross;
                pivot.anchor = {double(object->pos.x), double(object->pos.z)};
                pivot.radius = 4.5;
                pivot.color = color;
                pivot.pen_alpha = 1.;
                pivot.pen_width = 1.25;
                raster.shapes.push_back(std::move(pivot));
              }
            }

            QJsonArray hull_json;
            for (auto const& point : hull) hull_json.append(jsonPoint(point[0], point[1]));
            QJsonObject item{{QString::fromLatin1("uid"), double(object->uid)},
                             {QString::fromLatin1("type"), is_wmo ? QString::fromLatin1("wmo") : QString::fromLatin1("m2")},
                             {QString::fromLatin1("asset"), asset},
                             {QString::fromLatin1("selected"), is_selected},
                             {QString::fromLatin1("pivot"), jsonPoint(double(object->pos.x), double(object->pos.z))},
                             {QString::fromLatin1("hull"), hull_json},
                             {QString::fromLatin1("aabb"), QJsonArray{jsonPoint(min_x, min_z), jsonPoint(max_x, max_z)}}};
            if (key.hasFileDataID()) item[QString::fromLatin1("file_data_id")] = double(key.fileDataID());
            addRasterItem(raster, options, item, center);
          }
        }
      }
      if (m2 > 0) raster.legend.push_back({QString::fromLatin1("M2 doodads"), m2_color, request.opacity,
                                           QString::fromLatin1("%1").arg(m2)});
      if (wmo > 0) raster.legend.push_back({QString::fromLatin1("WMO objects"), wmo_color, request.opacity,
                                            QString::fromLatin1("%1").arg(wmo)});
      if (selected > 0) raster.legend.push_back({QString::fromLatin1("selected"), selected_color, request.opacity,
                                                 QString::fromLatin1("%1").arg(selected)});
      raster.stats = QJsonObject{{QString::fromLatin1("objects"), m2 + wmo},
                                 {QString::fromLatin1("m2"), m2},
                                 {QString::fromLatin1("wmo"), wmo},
                                 {QString::fromLatin1("selected"), selected},
                                 {QString::fromLatin1("skipped_not_loaded"), skipped},
                                 {QString::fromLatin1("obj0_only"), obj0_only},
                                 {QString::fromLatin1("asset_contains"), needle}};
      if (skipped > 0)
        addWarning(raster, QString::fromLatin1("%1 object(s) were not loaded and cannot be outlined.").arg(skipped));
      setDefaultLegend(raster, request, QString::fromLatin1("%1 objects").arg(m2 + wmo));
      return raster;
    }

    // ---------------------------------------------------------------------
    // Mask evaluators: lights
    // ---------------------------------------------------------------------
    MaskRaster evaluatePointLights(World& world, MaskEvalContext const& ctx, MaskRequest const& request,
                                   EvalOptions const& options)
    {
      MaskRaster raster;
      raster.kind = request.kind;
      raster.label = QString::fromLatin1("point lights");
      auto* renderer = world.renderer();
      auto* file = renderer ? renderer->mapLights() : nullptr;
      if (!file || !file->lights)
      {
        auto const message = file && !file->error.empty()
            ? QString::fromStdString(file->error)
            : QString::fromLatin1("Map point lights are unavailable for this map.");
        addWarning(raster, message);
        raster.stats = QJsonObject{{QString::fromLatin1("available"), false},
                                   {QString::fromLatin1("lights"), 0},
                                   {QString::fromLatin1("in_bounds"), 0}};
        setDefaultLegend(raster, request, QString::fromLatin1("0 lights"));
        return raster;
      }
      int total = 0, in_bounds = 0;
      double radius_min = std::numeric_limits<double>::max(), radius_max = 0.;
      for (auto const& light : *file->lights)
      {
        if (!std::isfinite(light.position.x) || !std::isfinite(light.position.z)) continue;
        double const outer = double(light.attenuationEnd);
        if (!(outer > 0.) || !std::isfinite(outer)) continue;
        ++total;
        MaskPoint const center{double(light.position.x), double(light.position.z)};
        if (center[0] + outer < ctx.frame.min_x || center[0] - outer > ctx.frame.max_x
            || center[1] + outer < ctx.frame.min_z || center[1] - outer > ctx.frame.max_z)
          continue;
        ++in_bounds;
        radius_min = std::min(radius_min, outer);
        radius_max = std::max(radius_max, outer);
        raster.growRect(center[0] - outer, center[1] - outer, center[0] + outer, center[1] + outer);
        if (options.render)
        {
          MaskShape outer_shape;
          outer_shape.kind = ShapeKind::Circle;
          outer_shape.anchor = center;
          outer_shape.radius = outer;
          outer_shape.color = request.color;
          outer_shape.fill_alpha = request.opacity * .12;
          outer_shape.pen_alpha = std::min(1., request.opacity + .3);
          outer_shape.pen_width = 1.;
          raster.shapes.push_back(std::move(outer_shape));
          if (light.attenuationStart > 0.f && double(light.attenuationStart) < outer)
          {
            MaskShape inner_shape;
            inner_shape.kind = ShapeKind::Circle;
            inner_shape.anchor = center;
            inner_shape.radius = double(light.attenuationStart);
            inner_shape.color = request.color;
            inner_shape.filled = false;
            inner_shape.pen_alpha = std::min(1., request.opacity + .3);
            inner_shape.pen_width = 1.;
            inner_shape.dashed = true;
            raster.shapes.push_back(std::move(inner_shape));
          }
          MaskShape pivot;
          pivot.kind = ShapeKind::Cross;
          pivot.anchor = center;
          pivot.radius = 4.;
          pivot.color = request.color;
          pivot.pen_alpha = 1.;
          pivot.pen_width = 1.;
          raster.shapes.push_back(std::move(pivot));
        }
        auto const light_color = QColor(int(light.color[0]), int(light.color[1]), int(light.color[2]));
        addRasterItem(raster, options,
                      QJsonObject{{QString::fromLatin1("id"), double(light.id)},
                                  {QString::fromLatin1("position"), QJsonArray{light.position.x, light.position.y, light.position.z}},
                                  {QString::fromLatin1("color"), colorHex(light_color)},
                                  {QString::fromLatin1("inner_radius"), double(light.attenuationStart)},
                                  {QString::fromLatin1("outer_radius"), outer},
                                  {QString::fromLatin1("intensity"), double(light.intensity)},
                                  {QString::fromLatin1("tile"), QJsonArray{int(light.tileX), int(light.tileY)}}},
                      center);
      }
      raster.stats = QJsonObject{{QString::fromLatin1("available"), true},
                                 {QString::fromLatin1("lights"), total},
                                 {QString::fromLatin1("in_bounds"), in_bounds},
                                 {QString::fromLatin1("radius_min"), in_bounds ? radius_min : 0.},
                                 {QString::fromLatin1("radius_max"), radius_max}};
      setDefaultLegend(raster, request, QString::fromLatin1("%1 lights").arg(in_bounds));
      return raster;
    }

    MaskRaster evaluateZoneLights(World& world, MaskEvalContext const& ctx, MaskRequest const& request,
                                  EvalOptions const& options)
    {
      MaskRaster raster;
      raster.kind = request.kind;
      raster.label = QString::fromLatin1("zone lights");
      auto* renderer = world.renderer();
      if (!renderer || !renderer->skies())
      {
        addWarning(raster, QString::fromLatin1("Zone light tables are unavailable for this map."));
        raster.stats = QJsonObject{{QString::fromLatin1("available"), false},
                                   {QString::fromLatin1("zones"), 0},
                                   {QString::fromLatin1("total_zones"), 0}};
        setDefaultLegend(raster, request, QString::fromLatin1("0 zones"));
        return raster;
      }
      auto const& zones = renderer->skies()->zoneLightsWotlk;
      int zones_drawn = 0, total_points = 0;
      double area_sum = 0.;
      for (auto const& zone : zones)
      {
        if (zone.points.size() < 3) continue;
        std::vector<MaskPoint> polygon;
        polygon.reserve(zone.points.size());
        double min_x = std::numeric_limits<double>::max(), min_z = min_x;
        double max_x = std::numeric_limits<double>::lowest(), max_z = max_x;
        bool finite = true;
        for (auto const& point : zone.points)
        {
          double const x = double(point.x), z = double(point.y);
          if (!std::isfinite(x) || !std::isfinite(z))
          {
            finite = false;
            break;
          }
          polygon.push_back({x, z});
          min_x = std::min(min_x, x);
          max_x = std::max(max_x, x);
          min_z = std::min(min_z, z);
          max_z = std::max(max_z, z);
        }
        if (!finite) continue;
        auto const area = polygonArea2D(polygon);
        if (!(area > 0.)) continue;
        ++zones_drawn;
        total_points += int(polygon.size());
        area_sum += area;
        raster.growRect(min_x, min_z, max_x, max_z);
        if (options.render)
        {
          MaskShape shape;
          shape.kind = ShapeKind::Polygon;
          shape.points = polygon;
          shape.color = request.color;
          shape.fill_alpha = request.opacity * .18;
          shape.pen_alpha = std::min(1., request.opacity + .3);
          shape.pen_width = 1.25;
          raster.shapes.push_back(std::move(shape));
        }
        QJsonArray polygon_json;
        auto const limit = std::min<std::size_t>(polygon.size(), 64);
        for (std::size_t i = 0; i < limit; ++i) polygon_json.append(jsonPoint(polygon[i][0], polygon[i][1]));
        addRasterItem(raster, options,
                      QJsonObject{{QString::fromLatin1("id"), double(zone.id)},
                                  {QString::fromLatin1("light_id"), double(zone.lightId)},
                                  {QString::fromLatin1("points"), int(polygon.size())},
                                  {QString::fromLatin1("z_min"), double(zone.zMin)},
                                  {QString::fromLatin1("z_max"), double(zone.zMax)},
                                  {QString::fromLatin1("polygon"), polygon_json},
                                  {QString::fromLatin1("bbox"), QJsonArray{jsonPoint(min_x, min_z), jsonPoint(max_x, max_z)}}},
                      {(min_x + max_x) * .5, (min_z + max_z) * .5});
      }
      raster.stats = QJsonObject{{QString::fromLatin1("available"), true},
                                 {QString::fromLatin1("zones"), zones_drawn},
                                 {QString::fromLatin1("total_zones"), int(zones.size())},
                                 {QString::fromLatin1("points"), total_points},
                                 {QString::fromLatin1("polygon_area"), area_sum}};
      setDefaultLegend(raster, request, QString::fromLatin1("%1 zones").arg(zones_drawn));
      return raster;
    }

    MaskRaster evaluateMask(MaskEvalContext const& ctx, MaskRequest const& request, EvalOptions const& options)
    {
      if (request.kind == QString::fromLatin1("texture_alpha"))
        return evaluateLayerMask(ctx, request, false, options);
      if (request.kind == QString::fromLatin1("dominant_layer"))
        return evaluateLayerMask(ctx, request, true, options);
      if (request.kind == QString::fromLatin1("layer_count"))
        return evaluateChunkMask(ctx, request, ChunkMaskKind::LayerCount, options);
      if (request.kind == QString::fromLatin1("uv_scale"))
        return evaluateUvScale(ctx, request, options);
      if (request.kind == QString::fromLatin1("holes"))
        return evaluateHoles(ctx, request, options);
      if (request.kind == QString::fromLatin1("water"))
        return evaluateWater(ctx, request, options);
      if (request.kind == QString::fromLatin1("impass"))
        return evaluateChunkMask(ctx, request, ChunkMaskKind::Impass, options);
      if (request.kind == QString::fromLatin1("slope"))
        return evaluateSlope(ctx, request, options);
      if (request.kind == QString::fromLatin1("mcsh"))
        return evaluateChunkMask(ctx, request, ChunkMaskKind::Mcsh, options);
      if (request.kind == QString::fromLatin1("objects"))
        return evaluateObjects(ctx.world, ctx, request, options);
      if (request.kind == QString::fromLatin1("point_lights"))
        return evaluatePointLights(ctx.world, ctx, request, options);
      return evaluateZoneLights(ctx.world, ctx, request, options);
    }

    // ---------------------------------------------------------------------
    // QPainter rendering
    // ---------------------------------------------------------------------
    QFont scaledFont(int pixel_size, bool bold = false)
    {
      QFont font(QString::fromLatin1("Segoe UI"));
      font.setPixelSize(std::max(pixel_size, 5));
      font.setBold(bold);
      return font;
    }

    void drawShadowText(QPainter& painter, QPointF position, QString const& text, QColor const& color,
                        QFont const& font)
    {
      if (text.isEmpty()) return;
      painter.setFont(font);
      painter.setPen(QColor(0, 0, 0, 190));
      painter.drawText(position + QPointF(1., 1.), text);
      painter.setPen(color);
      painter.drawText(position, text);
    }

    void drawShape(QPainter& painter, MaskFrame const& frame, MaskShape const& shape)
    {
      QColor fill = shape.color;
      fill.setAlphaF(float(std::clamp(shape.fill_alpha, 0., 1.)));
      QColor line = shape.color;
      line.setAlphaF(float(std::clamp(shape.pen_alpha, 0., 1.)));
      QPen pen(line);
      pen.setWidthF(shape.pen_width);
      pen.setStyle(shape.dashed ? Qt::DashLine : Qt::SolidLine);

      switch (shape.kind)
      {
        case ShapeKind::Polygon:
        {
          if (shape.points.size() < 3) return;
          QPolygonF polygon;
          for (auto const& point : shape.points)
          {
            auto const pixel = frame.pixel(point);
            polygon.append(QPointF(pixel[0], pixel[1]));
          }
          painter.setBrush(shape.filled ? QBrush(fill) : QBrush(Qt::NoBrush));
          painter.setPen(shape.outlined ? pen : QPen(Qt::NoPen));
          painter.drawPolygon(polygon);
          break;
        }
        case ShapeKind::Rect:
        {
          if (shape.points.size() < 2) return;
          auto const a = frame.pixel(shape.points[0]);
          auto const b = frame.pixel(shape.points[1]);
          QRectF const rect = QRectF(QPointF(a[0], a[1]), QPointF(b[0], b[1])).normalized();
          painter.setBrush(shape.filled ? QBrush(fill) : QBrush(Qt::NoBrush));
          painter.setPen(shape.outlined ? pen : QPen(Qt::NoPen));
          painter.drawRect(rect);
          break;
        }
        case ShapeKind::Circle:
        {
          auto const center = frame.pixel(shape.anchor);
          auto const radius_x = shape.radius * frame.scale_x();
          auto const radius_z = shape.radius * frame.scale_z();
          QRectF const rect(center[0] - radius_x, center[1] - radius_z, radius_x * 2., radius_z * 2.);
          painter.setBrush(shape.filled ? QBrush(fill) : QBrush(Qt::NoBrush));
          painter.setPen(shape.outlined ? pen : QPen(Qt::NoPen));
          painter.drawEllipse(rect);
          break;
        }
        case ShapeKind::Cross:
        {
          auto const center = frame.pixel(shape.anchor);
          auto const arm = std::max(2., shape.radius);
          painter.setBrush(Qt::NoBrush);
          painter.setPen(pen);
          painter.drawLine(QPointF(center[0] - arm, center[1]), QPointF(center[0] + arm, center[1]));
          painter.drawLine(QPointF(center[0], center[1] - arm), QPointF(center[0], center[1] + arm));
          break;
        }
        case ShapeKind::Line:
        {
          if (shape.points.size() < 2) return;
          auto const a = frame.pixel(shape.points[0]);
          auto const b = frame.pixel(shape.points[1]);
          painter.setBrush(Qt::NoBrush);
          painter.setPen(pen);
          painter.drawLine(QPointF(a[0], a[1]), QPointF(b[0], b[1]));
          break;
        }
        case ShapeKind::Label:
        {
          auto const center = frame.pixel(shape.anchor);
          auto const font = scaledFont(shape.font_px, true);
          QFontMetrics const metrics(font);
          auto const width = metrics.horizontalAdvance(shape.text);
          auto const height = metrics.height();
          QRectF const badge(center[0] - width * .5 - 3., center[1] - height * .5 - 1.,
                             width + 6., height + 2.);
          QColor badge_fill = shape.color;
          badge_fill.setAlphaF(float(std::clamp(shape.fill_alpha + .35, 0., 1.)));
          painter.setPen(QPen(line, 1.));
          painter.setBrush(QBrush(badge_fill));
          painter.drawRoundedRect(badge, 2., 2.);
          drawShadowText(painter, QPointF(badge.left() + 3., badge.top() + metrics.ascent()),
                         shape.text, QColor(255, 255, 255), font);
          break;
        }
      }
    }

    void drawTileGrid(QPainter& painter, MaskFrame const& frame, TileBounds const& bounds,
                      GridOptions const& grid, QStringList& warnings, std::set<QString>& seen)
    {
      if (!grid.tiles && !grid.chunks) return;
      QPen tile_pen(QColor(148, 163, 184, 90));
      tile_pen.setWidthF(1.);
      QPen chunk_pen(QColor(148, 163, 184, 45));
      chunk_pen.setWidthF(1.);
      if (grid.tiles)
      {
        for (int x = bounds.min_x; x <= bounds.max_x + 1; ++x)
        {
          auto const pixel = frame.pixel(double(x) * tileSize, frame.min_z)[0];
          painter.setPen(tile_pen);
          painter.drawLine(QPointF(pixel, 0.), QPointF(pixel, double(frame.height)));
        }
        for (int z = bounds.min_z; z <= bounds.max_z + 1; ++z)
        {
          auto const pixel = frame.pixel(frame.min_x, double(z) * tileSize)[1];
          painter.setPen(tile_pen);
          painter.drawLine(QPointF(0., pixel), QPointF(double(frame.width), pixel));
        }
      }
      if (grid.chunks)
      {
        auto const spacing = chunkSize * frame.scale_x();
        if (spacing < 3.)
        {
          addWarning(warnings, seen,
                     QString::fromLatin1("Chunk grid skipped: lines would be closer than 3 px. Reduce the tile area or lower max_size."));
          return;
        }
        auto const columns = tileColumns(bounds) * chunksPerTile;
        auto const rows = tileRows(bounds) * chunksPerTile;
        for (int x = 0; x <= columns; ++x)
        {
          auto const pixel = frame.pixel(frame.min_x + double(x) * chunkSize, frame.min_z)[0];
          painter.setPen(chunk_pen);
          painter.drawLine(QPointF(pixel, 0.), QPointF(pixel, double(frame.height)));
        }
        for (int z = 0; z <= rows; ++z)
        {
          auto const pixel = frame.pixel(frame.min_x, frame.min_z + double(z) * chunkSize)[1];
          painter.setPen(chunk_pen);
          painter.drawLine(QPointF(0., pixel), QPointF(double(frame.width), pixel));
        }
      }
    }

    QString tickLabel(double value, double step)
    {
      int decimals = 0;
      if (step < 1.) decimals = step < 0.1 ? 2 : 1;
      return QString::number(value, 'f', decimals);
    }

    void drawEdgeTicks(QPainter& painter, MaskFrame const& frame)
    {
      auto const font = scaledFont(8);
      QFontMetrics const metrics(font);
      QColor const color(226, 232, 240);
      double const span_x = frame.max_x - frame.min_x;
      double const span_z = frame.max_z - frame.min_z;
      double const step_x = niceTickStep(span_x, std::max(2, std::min(10, frame.width / 110)));
      double const step_z = niceTickStep(span_z, std::max(2, std::min(10, frame.height / 90)));
      QPen const tick_pen(QColor(203, 213, 225, 180));
      for (auto const value : tickValues(frame.min_x, frame.max_x, step_x))
      {
        auto const pixel = frame.pixel(value, frame.min_z)[0];
        painter.setPen(tick_pen);
        painter.drawLine(QPointF(pixel, 1.), QPointF(pixel, 5.));
        auto const label = tickLabel(value, step_x);
        drawShadowText(painter, QPointF(pixel - metrics.horizontalAdvance(label) * .5, 15.), label, color, font);
      }
      for (auto const value : tickValues(frame.min_z, frame.max_z, step_z))
      {
        auto const pixel = frame.pixel(frame.min_x, value)[1];
        painter.setPen(tick_pen);
        painter.drawLine(QPointF(1., pixel), QPointF(5., pixel));
        auto const label = tickLabel(value, step_z);
        drawShadowText(painter, QPointF(7., pixel + metrics.ascent() * .5 + 1.), label, color, font);
      }
    }

    double niceStepNoMoreThan(double maximum)
    {
      if (!(maximum > 0.) || !std::isfinite(maximum)) return 1.;
      double const magnitude = std::pow(10., std::floor(std::log10(maximum)));
      double const normalized = maximum / magnitude;
      double const nice = normalized >= 5. ? 5. : normalized >= 2. ? 2. : 1.;
      return nice * magnitude;
    }

    void drawScaleBar(QPainter& painter, MaskFrame const& frame)
    {
      auto const font = scaledFont(8);
      QFontMetrics const metrics(font);
      QColor const color(226, 232, 240);
      double const available = double(frame.width) * .5;
      double const maximum_world = frame.scale_x() > 0. ? available / frame.scale_x() : 0.;
      double const step = niceStepNoMoreThan(maximum_world);
      double const length = step * frame.scale_x();
      if (!(length >= 8.)) return;
      double const y = double(frame.height) - 14.;
      double const x = 12.;
      QPen pen(color);
      pen.setWidthF(1.25);
      painter.setPen(pen);
      painter.drawLine(QPointF(x, y), QPointF(x + length, y));
      painter.drawLine(QPointF(x, y - 4.), QPointF(x, y + 4.));
      painter.drawLine(QPointF(x + length, y - 4.), QPointF(x + length, y + 4.));
      auto const label = QString::fromLatin1("%1 world units").arg(step, 0, 'g', 8);
      drawShadowText(painter, QPointF(x + (length - metrics.horizontalAdvance(label)) * .5, y - 7.), label, color, font);
    }

    void drawNorth(QPainter& painter, MaskFrame const& frame)
    {
      auto const font = scaledFont(11, true);
      QColor const color(241, 245, 249);
      QPen pen(color);
      pen.setWidthF(1.6);
      double const x = double(frame.width) - 18.;
      double const top = 18.;
      double const bottom = 38.;
      painter.setPen(pen);
      painter.drawLine(QPointF(x, bottom), QPointF(x, top));
      painter.drawLine(QPointF(x, top), QPointF(x - 4., top + 7.));
      painter.drawLine(QPointF(x, top), QPointF(x + 4., top + 7.));
      drawShadowText(painter, QPointF(x - 4., top - 5.), QString::fromLatin1("N"), color, font);
    }

    void drawMissingTiles(QPainter& painter, MaskFrame const& frame, TileBounds const& bounds,
                          std::vector<TileEntry> const& tiles)
    {
      auto const width = double(frame.width) / double(tileColumns(bounds));
      auto const height = double(frame.height) / double(tileRows(bounds));
      for (auto const& tile : tiles)
      {
        if (tile.loaded) continue;
        auto const anchor = frame.pixel(double(tile.x) * tileSize, double(tile.z) * tileSize);
        QRectF const rect(anchor[0], anchor[1], width, height);
        painter.save();
        painter.setClipRect(rect);
        painter.fillRect(rect, QColor(17, 24, 39, 170));
        QPen hatch(QColor(248, 113, 113, 115));
        hatch.setWidthF(1.);
        painter.setPen(hatch);
        auto const spacing = 9.;
        for (double offset = rect.left() - rect.height(); offset < rect.right() + rect.height(); offset += spacing)
        {
          painter.drawLine(QPointF(offset, rect.top()), QPointF(offset + rect.height(), rect.bottom()));
        }
        if (rect.width() >= 30. && rect.height() >= 12.)
        {
          auto const font = scaledFont(std::clamp(int(rect.height() / 5.), 6, 10), true);
          QFontMetrics const metrics(font);
          auto const label = QString::fromLatin1("no ADT");
          auto const text_width = metrics.horizontalAdvance(label);
          if (text_width <= rect.width() - 4.)
            drawShadowText(painter, QPointF(rect.center().x() - text_width * .5,
                                            rect.center().y() + metrics.ascent() * .5),
                           label, QColor(254, 226, 226), font);
        }
        painter.restore();
      }
    }

    void drawMarkers(QPainter& painter, MaskFrame const& frame, std::vector<Marker> const& markers)
    {
      auto const font = scaledFont(9);
      for (auto const& marker : markers)
      {
        auto const center = frame.pixel(marker.world);
        QColor fill = marker.color;
        fill.setAlpha(230);
        painter.setPen(QPen(QColor(15, 23, 42, 220), 1.));
        painter.setBrush(QBrush(fill));
        painter.drawEllipse(QPointF(center[0], center[1]), 4., 4.);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor(15, 23, 42, 200), 1.5));
        painter.drawLine(QPointF(center[0] - 8., center[1]), QPointF(center[0] + 8., center[1]));
        painter.drawLine(QPointF(center[0], center[1] - 8.), QPointF(center[0], center[1] + 8.));
        if (!marker.label.isEmpty())
          drawShadowText(painter, QPointF(center[0] + 9., center[1] - 7.), marker.label,
                         QColor(236, 254, 255), font);
      }
    }

    void drawLegend(QPainter& painter, MaskFrame const& frame, std::vector<LegendRow> const& rows)
    {
      if (rows.empty()) return;
      auto const font = scaledFont(9);
      auto const title_font = scaledFont(9, true);
      QFontMetrics const metrics(font);
      QFontMetrics const title_metrics(title_font);
      int const max_rows = std::min(16, std::max(1, (frame.height - 24) / 14));
      auto const visible = std::min<int>(int(rows.size()), max_rows);
      auto const hidden = int(rows.size()) - visible;
      int text_width = title_metrics.horizontalAdvance(QString::fromLatin1("masks"));
      for (int i = 0; i < visible; ++i)
      {
        auto const& row = rows[std::size_t(i)];
        text_width = std::max(text_width, metrics.horizontalAdvance(row.label));
        text_width = std::max(text_width, metrics.horizontalAdvance(row.label + QString::fromLatin1("  ") + row.count));
      }
      if (hidden > 0)
        text_width = std::max(text_width, metrics.horizontalAdvance(QString::fromLatin1("+%1 more").arg(hidden)));
      double const pad = 6.;
      double const swatch = 9.;
      double const row_height = 14.;
      double const title_height = 15.;
      double const panel_width = std::min<double>(frame.width - 16., text_width + swatch + pad * 2. + 6.);
      double const panel_height = title_height + row_height * (visible + (hidden > 0 ? 1 : 0)) + pad;
      QRectF const panel(8., 8., panel_width, panel_height);
      painter.setPen(QPen(QColor(148, 163, 184, 150), 1.));
      painter.setBrush(QBrush(QColor(15, 23, 42, 222)));
      painter.drawRoundedRect(panel, 4., 4.);
      drawShadowText(painter, QPointF(panel.left() + pad, panel.top() + pad + title_metrics.ascent() - 2.),
                     QString::fromLatin1("masks"), QColor(241, 245, 249), title_font);
      double y = panel.top() + pad + title_height - 3.;
      for (int i = 0; i < visible; ++i)
      {
        auto const& row = rows[std::size_t(i)];
        QColor swatch_color = row.color;
        swatch_color.setAlphaF(float(std::clamp(row.opacity, .2, 1.)));
        QRectF const swatch_rect(panel.left() + pad, y + 2., swatch, swatch);
        painter.setPen(QPen(QColor(226, 232, 240, 120), 1.));
        painter.setBrush(QBrush(swatch_color));
        painter.drawRect(swatch_rect);
        auto const baseline = y + metrics.ascent() + 1.;
        auto const count_width = row.count.isEmpty() ? 0 : metrics.horizontalAdvance(row.count);
        auto const label_available = int(panel_width - swatch - pad * 2. - 12.) - count_width;
        auto const label = label_available > 8
            ? metrics.elidedText(row.label, Qt::ElideRight, label_available)
            : QString();
        drawShadowText(painter, QPointF(panel.left() + pad + swatch + 6., baseline), label,
                       QColor(226, 232, 240), font);
        if (!row.count.isEmpty())
          drawShadowText(painter, QPointF(panel.right() - pad - count_width, baseline), row.count,
                         QColor(148, 163, 184), font);
        y += row_height;
      }
      if (hidden > 0)
        drawShadowText(painter, QPointF(panel.left() + pad + swatch + 6., y + metrics.ascent() + 1.),
                       QString::fromLatin1("+%1 more").arg(hidden), QColor(148, 163, 184), font);
    }

    // ---------------------------------------------------------------------
    // JSON post-processing
    // ---------------------------------------------------------------------
    QJsonObject itemsWithPixels(QJsonArray const& items, MaskFrame const& frame)
    {
      QJsonArray output;
      for (int i = 0; i < items.size(); ++i)
      {
        auto item = items.at(i).toObject();
        auto const world = item.value(QString::fromLatin1("world")).toArray();
        if (world.size() == 2)
        {
          auto const pixel = frame.pixel(world.at(0).toDouble(), world.at(1).toDouble());
          item[QString::fromLatin1("pixel")] = jsonPoint(pixel[0], pixel[1]);
        }
        auto convertPoint = [&frame](QJsonArray const& point) {
          if (point.size() != 2) return QJsonArray{0., 0.};
          auto const pixel = frame.pixel(point.at(0).toDouble(), point.at(1).toDouble());
          return jsonPoint(pixel[0], pixel[1]);
        };
        if (item.contains(QString::fromLatin1("pivot")))
        {
          auto const pivot = item.value(QString::fromLatin1("pivot")).toArray();
          if (pivot.size() == 2)
          {
            auto const pixel = frame.pixel(pivot.at(0).toDouble(), pivot.at(1).toDouble());
            item[QString::fromLatin1("pivot_pixel")] = jsonPoint(pixel[0], pixel[1]);
          }
        }
        if (item.contains(QString::fromLatin1("hull")))
        {
          QJsonArray hull;
          auto const input = item.value(QString::fromLatin1("hull")).toArray();
          for (int j = 0; j < input.size(); ++j) hull.append(convertPoint(input.at(j).toArray()));
          item[QString::fromLatin1("hull_pixel")] = hull;
        }
        if (item.contains(QString::fromLatin1("aabb")))
        {
          QJsonArray aabb;
          auto const input = item.value(QString::fromLatin1("aabb")).toArray();
          for (int j = 0; j < input.size(); ++j) aabb.append(convertPoint(input.at(j).toArray()));
          item[QString::fromLatin1("aabb_pixel")] = aabb;
        }
        if (item.contains(QString::fromLatin1("bbox")))
        {
          QJsonArray bbox;
          auto const input = item.value(QString::fromLatin1("bbox")).toArray();
          for (int j = 0; j < input.size(); ++j) bbox.append(convertPoint(input.at(j).toArray()));
          item[QString::fromLatin1("bbox_pixel")] = bbox;
        }
        if (item.contains(QString::fromLatin1("polygon")))
        {
          QJsonArray polygon;
          auto const input = item.value(QString::fromLatin1("polygon")).toArray();
          for (int j = 0; j < input.size(); ++j) polygon.append(convertPoint(input.at(j).toArray()));
          item[QString::fromLatin1("polygon_pixel")] = polygon;
        }
        output.append(item);
      }
      return QJsonObject{{QString::fromLatin1("items"), output}};
    }

    QJsonObject buildMaskJson(MaskRaster const& raster, MaskRequest const& request, MaskFrame const& frame,
                              bool include_items)
    {
      QJsonObject mask;
      mask[QString::fromLatin1("kind")] = request.kind;
      mask[QString::fromLatin1("label")] = raster.label;
      mask[QString::fromLatin1("color")] = colorHex(request.color);
      mask[QString::fromLatin1("opacity")] = request.opacity;
      mask[QString::fromLatin1("stats")] = raster.stats;
      if (raster.items_truncated) mask[QString::fromLatin1("items_truncated")] = true;

      bool has_bbox = raster.has_bbox;
      MaskPoint bbox_min = raster.bbox_min;
      MaskPoint bbox_max = raster.bbox_max;
      if (!has_bbox && !raster.items.isEmpty())
      {
        for (int i = 0; i < raster.items.size(); ++i)
        {
          auto const world = raster.items.at(i).toObject().value(QString::fromLatin1("world")).toArray();
          if (world.size() != 2) continue;
          MaskPoint const point{world.at(0).toDouble(), world.at(1).toDouble()};
          if (!has_bbox)
          {
            bbox_min = bbox_max = point;
            has_bbox = true;
          }
          else
          {
            bbox_min[0] = std::min(bbox_min[0], point[0]);
            bbox_min[1] = std::min(bbox_min[1], point[1]);
            bbox_max[0] = std::max(bbox_max[0], point[0]);
            bbox_max[1] = std::max(bbox_max[1], point[1]);
          }
        }
      }
      if (has_bbox)
      {
        auto const top_left = frame.pixel(bbox_min);
        auto const bottom_right = frame.pixel(bbox_max);
        mask[QString::fromLatin1("bbox")] = QJsonArray{top_left[0], top_left[1], bottom_right[0], bottom_right[1]};
        mask[QString::fromLatin1("pixel")] = jsonPoint((top_left[0] + bottom_right[0]) * .5,
                                                       (top_left[1] + bottom_right[1]) * .5);
      }
      if (include_items)
      {
        auto const converted = itemsWithPixels(raster.items, frame);
        mask[QString::fromLatin1("items")] = converted.value(QString::fromLatin1("items"));
      }
      return mask;
    }

    QJsonObject samplingJson(MaskEvalContext const& ctx, MaskFrame const& frame)
    {
      auto const units_x = frame.width > 0 ? (frame.max_x - frame.min_x) / double(frame.width) : 0.;
      auto const units_z = frame.height > 0 ? (frame.max_z - frame.min_z) / double(frame.height) : 0.;
      return QJsonObject{{QString::fromLatin1("mode"), QString::fromLatin1("chunk_cells")},
                         {QString::fromLatin1("cells_per_chunk"), ctx.cells_per_chunk},
                         {QString::fromLatin1("cell_world_size"), ctx.cell_world_size},
                         {QString::fromLatin1("grid"), QJsonArray{ctx.cell_columns, ctx.cell_rows}},
                         {QString::fromLatin1("chunk_columns"), ctx.chunk_columns},
                         {QString::fromLatin1("chunk_rows"), ctx.chunk_rows},
                         {QString::fromLatin1("units_per_pixel"), jsonPoint(units_x, units_z)},
                         {QString::fromLatin1("alpha_texel_world_size"), alphaTexelSize}};
    }

    QString worldToPixelFormula(MaskFrame const& frame)
    {
      return QString::fromLatin1("px = (x - %1) * (%2 / %3); py = (z - %4) * (%5 / %6); "
                                 "x = %1 + px * (%3 / %2); z = %4 + py * (%6 / %5)")
          .arg(frame.min_x, 0, 'g', 12)
          .arg(frame.width)
          .arg(frame.max_x - frame.min_x, 0, 'g', 12)
          .arg(frame.min_z, 0, 'g', 12)
          .arg(frame.height)
          .arg(frame.max_z - frame.min_z, 0, 'g', 12);
    }

    QJsonArray tileList(std::vector<TileEntry> const& tiles, bool loaded)
    {
      QJsonArray result;
      for (auto const& tile : tiles)
        if (tile.loaded == loaded) result.append(QJsonArray{tile.x, tile.z});
      return result;
    }

    QJsonArray warningsJson(QStringList const& warnings)
    {
      QJsonArray result;
      for (auto const& warning : warnings) result.append(warning);
      return result;
    }

    QJsonArray legendJson(std::vector<LegendRow> const& rows, bool& truncated)
    {
      QJsonArray result;
      constexpr int maximum = 64;
      for (auto const& row : rows)
      {
        if (result.size() >= maximum)
        {
          truncated = true;
          break;
        }
        result.append(QJsonObject{{QString::fromLatin1("label"), row.label},
                                  {QString::fromLatin1("color"), colorHex(row.color)},
                                  {QString::fromLatin1("opacity"), row.opacity},
                                  {QString::fromLatin1("count"), row.count}});
      }
      return result;
    }

    // ---------------------------------------------------------------------
    // Commands
    // ---------------------------------------------------------------------
    QJsonObject renderMapOverlay(MapView& view, SideView& assistant, QJsonObject const& args)
    {
      auto* world = view.getWorld();
      if (!world) fail(QString::fromLatin1("The map has no world."));

      auto const base = readString(args, QString::fromLatin1("base"), QString::fromLatin1("scene")).toLower();
      if (base != QString::fromLatin1("scene") && base != QString::fromLatin1("wdl")
          && base != QString::fromLatin1("flat"))
        fail(QString::fromLatin1("base must be scene, wdl or flat."));
      int const max_size = readInteger(args, QString::fromLatin1("max_size"), 768, 128, 1024);
      auto const bounds = readTileBounds(view, args);
      auto const columns = tileColumns(bounds), rows = tileRows(bounds);
      if (base == QString::fromLatin1("scene") && (columns > maxSceneTiles || rows > maxSceneTiles))
        fail(QString::fromLatin1("The scene base covers at most 4 by 4 ADTs. Use the wdl or flat base for larger regions."));
      if (columns > maxRenderTiles || rows > maxRenderTiles)
        fail(QString::fromLatin1("An overlay covers at most 16 by 16 ADTs."));
      auto const requests = readMasks(args, maxRenderMasks);
      auto const grid = readGrid(args);
      bool const legend_enabled = readBoolean(args, QString::fromLatin1("legend"), true);
      auto const markers = readMarkers(args);

      QStringList warnings;
      std::set<QString> seen_warnings;
      if (base != QString::fromLatin1("scene")
          && (args.contains(QString::fromLatin1("visibility")) || args.contains(QString::fromLatin1("hide_uids"))
              || args.contains(QString::fromLatin1("only_uids"))))
        addWarning(warnings, seen_warnings,
                   QString::fromLatin1("visibility, hide_uids and only_uids only apply to the scene base."));

      QImage image;
      QJsonObject base_result;
      if (base == QString::fromLatin1("scene"))
      {
        QJsonObject params{{QString::fromLatin1("mode"), QString::fromLatin1("scene")},
                           {QString::fromLatin1("tiles"), QJsonArray{bounds.min_x, bounds.min_z, bounds.max_x, bounds.max_z}},
                           {QString::fromLatin1("max_size"), max_size}};
        if (args.contains(QString::fromLatin1("visibility"))) params[QString::fromLatin1("visibility")] = args.value(QString::fromLatin1("visibility"));
        if (args.contains(QString::fromLatin1("hide_uids"))) params[QString::fromLatin1("hide_uids")] = args.value(QString::fromLatin1("hide_uids"));
        if (args.contains(QString::fromLatin1("only_uids"))) params[QString::fromLatin1("only_uids")] = args.value(QString::fromLatin1("only_uids"));
        base_result = getMinimap(view, assistant, params);
        image = QImage::fromData(QByteArray::fromBase64(base_result.value(QString::fromLatin1("data")).toString().toLatin1()), "PNG");
        if (image.isNull()) fail(QString::fromLatin1("The scene minimap could not be decoded."));
      }
      else if (base == QString::fromLatin1("wdl"))
      {
        auto const& overview = world->horizon._qt_minimap;
        if (overview.isNull()) fail(QString::fromLatin1("The map has no horizon minimap (WDL) for the wdl base."));
        int const tile_pixels_x = overview.width() / 64;
        int const tile_pixels_z = overview.height() / 64;
        if (tile_pixels_x <= 0 || tile_pixels_z <= 0)
          fail(QString::fromLatin1("The horizon minimap has an unexpected size."));
        image = overview.copy(bounds.min_x * tile_pixels_x, bounds.min_z * tile_pixels_z,
                              columns * tile_pixels_x, rows * tile_pixels_z);
        if (image.isNull()) fail(QString::fromLatin1("Could not crop the horizon minimap."));
        if (std::max(image.width(), image.height()) > max_size)
          image = image.scaled(max_size, max_size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
      }
      else
      {
        constexpr int flat_tile_pixels = 128;
        image = QImage(columns * flat_tile_pixels, rows * flat_tile_pixels, QImage::Format_ARGB32);
        image.fill(colorFromHex("#111827"));
        if (std::max(image.width(), image.height()) > max_size)
          image = image.scaled(max_size, max_size, Qt::KeepAspectRatio, Qt::FastTransformation);
      }
      if (image.format() != QImage::Format_ARGB32) image = image.convertToFormat(QImage::Format_ARGB32);

      auto const frame = makeFrame(bounds, image.width(), image.height());
      if (!frame.valid()) fail(QString::fromLatin1("The overlay bounds are invalid."));
      auto tiles = collectTiles(*world, bounds);

      MaskEvalContext ctx{*world, bounds, tiles, cellsPerChunkFor(bounds, 1024), frame};
      ctx.compute();

      std::vector<MaskRaster> rasters;
      rasters.reserve(requests.size());
      std::vector<LegendRow> legend_rows;
      for (auto const& request : requests)
      {
        auto raster = evaluateMask(ctx, request, EvalOptions{true, 0});
        for (auto const& warning : raster.warnings) addWarning(warnings, seen_warnings, warning);
        for (auto const& row : raster.legend) legend_rows.push_back(row);
        rasters.push_back(std::move(raster));
      }

      QPainter painter(&image);
      painter.setRenderHint(QPainter::Antialiasing, true);
      painter.setRenderHint(QPainter::TextAntialiasing, true);
      for (auto const& raster : rasters)
      {
        if (raster.cells.enabled && !raster.cells.image.isNull())
          painter.drawImage(QRectF(0., 0., double(frame.width), double(frame.height)), raster.cells.image);
        for (auto const& shape : raster.shapes) drawShape(painter, frame, shape);
      }
      drawTileGrid(painter, frame, bounds, grid, warnings, seen_warnings);
      drawMissingTiles(painter, frame, bounds, tiles);
      drawMarkers(painter, frame, markers);
      if (grid.ticks) drawEdgeTicks(painter, frame);
      if (grid.scale_bar) drawScaleBar(painter, frame);
      if (grid.north) drawNorth(painter, frame);
      if (legend_enabled) drawLegend(painter, frame, legend_rows);
      painter.end();

      QByteArray png;
      QBuffer out(&png);
      if (!out.open(QIODevice::WriteOnly) || !image.save(&out, "PNG"))
        fail(QString::fromLatin1("Could not encode the mask overlay."));

      auto const loaded = tileList(tiles, true);
      auto const missing = tileList(tiles, false);
      if (!missing.isEmpty())
        addWarning(warnings, seen_warnings,
                   QString::fromLatin1("%1 of %2 ADT tile(s) are missing and hatched as \"no ADT\".")
                       .arg(missing.size()).arg(tiles.size()));

      int markers_outside = 0;
      for (auto const& marker : markers)
        if (marker.world[0] < frame.min_x || marker.world[0] > frame.max_x
            || marker.world[1] < frame.min_z || marker.world[1] > frame.max_z) ++markers_outside;
      if (markers_outside > 0)
        addWarning(warnings, seen_warnings,
                   QString::fromLatin1("%1 marker(s) lie outside the overlay bounds.").arg(markers_outside));

      bool legend_truncated = false;
      auto const legends = legendJson(legend_rows, legend_truncated);
      if (legend_truncated)
        addWarning(warnings, seen_warnings, QString::fromLatin1("Legend JSON was truncated to 64 entries."));

      QJsonArray masks_json;
      for (std::size_t i = 0; i < rasters.size(); ++i)
        masks_json.append(buildMaskJson(rasters[i], requests[i], frame, false));

      QJsonObject result;
      result[QString::fromLatin1("map")] = QString::fromStdString(world->basename);
      result[QString::fromLatin1("base")] = base;
      result[QString::fromLatin1("source")] = QString::fromLatin1("mask_overlay");
      result[QString::fromLatin1("tile_bounds")] = QJsonArray{bounds.min_x, bounds.min_z, bounds.max_x, bounds.max_z};
      result[QString::fromLatin1("world_bounds")] =
          QJsonArray{frame.min_x, frame.min_z, frame.max_x, frame.max_z};
      result[QString::fromLatin1("width")] = image.width();
      result[QString::fromLatin1("height")] = image.height();
      result[QString::fromLatin1("world_to_pixel")] = worldToPixelFormula(frame);
      result[QString::fromLatin1("sampling")] = samplingJson(ctx, frame);
      result[QString::fromLatin1("loaded_tiles")] = loaded;
      result[QString::fromLatin1("missing_tiles")] = missing;
      result[QString::fromLatin1("masks")] = masks_json;
      result[QString::fromLatin1("legend")] = legends;
      result[QString::fromLatin1("warnings")] = warningsJson(warnings);
      result[QString::fromLatin1("markers")] = int(markers.size());
      if (base_result.contains(QString::fromLatin1("loading")))
        result[QString::fromLatin1("loading")] = base_result.value(QString::fromLatin1("loading"));
      if (base_result.contains(QString::fromLatin1("camera_source")))
        result[QString::fromLatin1("base_camera_source")] = base_result.value(QString::fromLatin1("camera_source"));
      result[QString::fromLatin1("mimeType")] = QString::fromLatin1("image/png");
      result[QString::fromLatin1("data")] = QString::fromLatin1(png.toBase64());
      result.remove(QString::fromLatin1("view_id"));
      return result;
    }

    QJsonObject inspectMapMasks(MapView& view, QJsonObject const& args)
    {
      auto* world = view.getWorld();
      if (!world) fail(QString::fromLatin1("The map has no world."));

      int const max_size = readInteger(args, QString::fromLatin1("max_size"), 768, 128, 1024);
      int const max_items = readInteger(args, QString::fromLatin1("max_items"), 256, 1, 2048);
      auto const bounds = readTileBounds(view, args);
      auto const columns = tileColumns(bounds), rows = tileRows(bounds);
      if (columns > maxRenderTiles || rows > maxRenderTiles)
        fail(QString::fromLatin1("inspect_map_masks covers at most 16 by 16 ADTs."));
      auto const requests = readMasks(args, maxInspectMasks);

      QStringList warnings;
      std::set<QString> seen_warnings;

      auto const canvas = expectedImageSize(bounds, max_size);
      auto const frame = makeFrame(bounds, canvas.width(), canvas.height());
      if (!frame.valid()) fail(QString::fromLatin1("The overlay bounds are invalid."));
      auto tiles = collectTiles(*world, bounds);

      MaskEvalContext ctx{*world, bounds, tiles, cellsPerChunkFor(bounds, 512), frame};
      ctx.compute();

      QJsonArray masks_json;
      std::vector<LegendRow> legend_rows;
      for (auto const& request : requests)
      {
        auto raster = evaluateMask(ctx, request, EvalOptions{false, max_items});
        for (auto const& warning : raster.warnings) addWarning(warnings, seen_warnings, warning);
        for (auto const& row : raster.legend) legend_rows.push_back(row);
        masks_json.append(buildMaskJson(raster, request, frame, true));
      }

      bool legend_truncated = false;
      auto const legends = legendJson(legend_rows, legend_truncated);
      if (legend_truncated)
        addWarning(warnings, seen_warnings, QString::fromLatin1("Legend JSON was truncated to 64 entries."));

      auto const loaded = tileList(tiles, true);
      auto const missing = tileList(tiles, false);
      if (!missing.isEmpty())
        addWarning(warnings, seen_warnings,
                   QString::fromLatin1("%1 of %2 ADT tile(s) are not resident; masks only cover loaded terrain.")
                       .arg(missing.size()).arg(tiles.size()));

      QJsonObject result;
      result[QString::fromLatin1("map")] = QString::fromStdString(world->basename);
      result[QString::fromLatin1("source")] = QString::fromLatin1("mask_inspection");
      result[QString::fromLatin1("tile_bounds")] = QJsonArray{bounds.min_x, bounds.min_z, bounds.max_x, bounds.max_z};
      result[QString::fromLatin1("world_bounds")] =
          QJsonArray{frame.min_x, frame.min_z, frame.max_x, frame.max_z};
      result[QString::fromLatin1("width")] = frame.width;
      result[QString::fromLatin1("height")] = frame.height;
      result[QString::fromLatin1("world_to_pixel")] = worldToPixelFormula(frame);
      result[QString::fromLatin1("sampling")] = samplingJson(ctx, frame);
      result[QString::fromLatin1("loaded_tiles")] = loaded;
      result[QString::fromLatin1("missing_tiles")] = missing;
      result[QString::fromLatin1("max_items")] = max_items;
      result[QString::fromLatin1("masks")] = masks_json;
      result[QString::fromLatin1("legend")] = legends;
      result[QString::fromLatin1("warnings")] = warningsJson(warnings);
      return result;
    }

    // ---------------------------------------------------------------------
    // render_chunk_layer_sheet: read-only contact sheet of every layer
    // ---------------------------------------------------------------------
    struct ChunkLayerSheetCell
    {
      QImage map;
      QString short_name;
      QString fdid_text;
      int slot = 0;
      double coverage = 0.;
      double max_weight = 0.;
      bool hidden = false;
    };

    QJsonObject renderChunkLayerSheet(MapView& view, QJsonObject const& args)
    {
      auto* world = view.getWorld();
      if (!world) fail(QString::fromLatin1("The map has no world."));

      auto const tile_xy = readIntegerPair(args, QString::fromLatin1("tile"), maxMapTile);
      auto const chunk_xy = readIntegerPair(args, QString::fromLatin1("chunk"), chunksPerTile - 1);
      int const cell_size = readInteger(args, QString::fromLatin1("cell_size"), 128, 64, 256);

      auto* tile = world->mapIndex.getTile(TileIndex(std::size_t(tile_xy[0]), std::size_t(tile_xy[1])));
      if (!tile || !tile->finishedLoading() || tile->loading_failed())
        fail(QString::fromLatin1("ADT %1 %2 is not resident; open that tile before rendering a layer sheet.")
                 .arg(tile_xy[0]).arg(tile_xy[1]));
      MapChunk* chunk = tile->getChunk(unsigned(chunk_xy[0]), unsigned(chunk_xy[1]));
      if (!chunk)
        fail(QString::fromLatin1("Chunk %1 %2 is not available.").arg(chunk_xy[0]).arg(chunk_xy[1]));
      if (!chunk->texture_set)
        fail(QString::fromLatin1("Chunk %1 %2 has no texture layers.").arg(chunk_xy[0]).arg(chunk_xy[1]));
      TextureSet& set = *chunk->texture_set;
      auto* textures = set.getTextures();
      if (!textures || textures->size() < set.num())
        fail(QString::fromLatin1("Terrain textures for chunk %1 %2 are unavailable.")
                 .arg(chunk_xy[0]).arg(chunk_xy[1]));
      int const layer_count = int(set.num());
      if (layer_count <= 0)
        fail(QString::fromLatin1("Chunk %1 %2 has no texture layers.").arg(chunk_xy[0]).arg(chunk_xy[1]));
      if (layer_count > MAX_TEXTURE_LAYERS)
        fail(QString::fromLatin1("Chunk %1 %2 reports more layers than the editor supports.")
                 .arg(chunk_xy[0]).arg(chunk_xy[1]));

      // One pass over the 64x64 alpha texels fills every layer heat map at once.
      constexpr double texels = 64. * 64.;
      std::vector<QImage> maps(static_cast<std::size_t>(layer_count));
      std::vector<int> covered(static_cast<std::size_t>(layer_count), 0);
      std::vector<double> weight_sum(static_cast<std::size_t>(layer_count), 0.);
      std::vector<double> max_weight(static_cast<std::size_t>(layer_count), 0.);
      QRgb const empty = qRgb(15, 23, 42);
      for (auto& map : maps)
      {
        map = QImage(64, 64, QImage::Format_ARGB32);
        map.fill(empty);
      }
      try
      {
        for (std::size_t texel = 0; texel < std::size_t(texels); ++texel)
        {
          auto const weights = set.layerWeightsAt(texel);
          int const x = int(texel % 64u);
          int const y = int(texel / 64u);
          for (int i = 0; i < layer_count; ++i)
          {
            auto const slot = std::size_t(i);
            double const weight = std::clamp(double(weights[slot]), 0., 255.);
            if (weight > 0.) ++covered[slot];
            weight_sum[slot] += weight;
            max_weight[slot] = std::max(max_weight[slot], weight);
            auto const color = chunkSheetHeatColor(weight / 255.);
            reinterpret_cast<QRgb*>(maps[slot].scanLine(y))[x] =
                qRgba(int(color[0]), int(color[1]), int(color[2]), int(color[3]));
          }
        }
      }
      catch (std::exception const& e)
      {
        fail(QString::fromLatin1("Could not read the chunk alphamaps: %1").arg(QString::fromUtf8(e.what())));
      }

      QJsonArray layers_json;
      std::vector<ChunkLayerSheetCell> cells;
      cells.reserve(std::size_t(layer_count));
      int hidden_count = 0;
      for (int i = 0; i < layer_count; ++i)
      {
        auto const slot = std::size_t(i);
        auto const& key = (*textures)[slot]->file_key();
        QString const asset = QString::fromStdString(key.hasFilepath() ? key.filepath() : key.stringRepr());
        int const slash = asset.lastIndexOf(QLatin1Char('/'));
        QString const short_name = slash >= 0 ? asset.mid(slash + 1) : asset;
        bool const hidden = chunkLayerHiddenInClient(i);
        if (hidden) ++hidden_count;
        double const coverage = double(covered[slot]) / texels;
        double const mean_weight = weight_sum[slot] / (texels * 255.);
        double const max_raw = max_weight[slot];
        QJsonObject layer{{QString::fromLatin1("slot"), i},
                          {QString::fromLatin1("fdid"),
                           key.hasFileDataID() ? QJsonValue(double(key.fileDataID()))
                                               : QJsonValue(QJsonValue::Null)},
                          {QString::fromLatin1("asset"), asset},
                          {QString::fromLatin1("coverage"), coverage},
                          {QString::fromLatin1("max_weight"), max_raw},
                          {QString::fromLatin1("mean_weight"), mean_weight},
                          {QString::fromLatin1("hidden_in_client"), hidden}};
        layers_json.append(layer);
        cells.push_back({maps[slot].scaled(cell_size, cell_size, Qt::IgnoreAspectRatio,
                                           Qt::FastTransformation),
                         short_name,
                         key.hasFileDataID() ? QString::number(key.fileDataID()) : QString::fromLatin1("-"),
                         i, coverage, max_raw, hidden});
      }

      // Contact sheet geometry: four columns, captions above and below the map.
      int const columns = chunkSheetColumns;
      int const rows = chunkSheetRowCount(layer_count);
      constexpr int outer_pad = 18;
      constexpr int gap = 12;
      constexpr int caption_pad = 8;
      int const cell_width = std::max(cell_size, 176);
      QFont const title_font = scaledFont(16, true);
      QFont const caption_font = scaledFont(std::clamp(cell_size / 9, 9, 16), true);
      QFont const small_font = scaledFont(std::clamp(cell_size / 12, 8, 13));
      QFont const badge_font = scaledFont(std::clamp(cell_size / 9, 9, 15), true);
      QFontMetrics const title_metrics(title_font);
      QFontMetrics const caption_metrics(caption_font);
      QFontMetrics const small_metrics(small_font);
      QFontMetrics const badge_metrics(badge_font);
      int const header_height = caption_metrics.height() + small_metrics.height() + 10;
      int const footer_height = small_metrics.height() + 10;
      int const cell_height = header_height + cell_size + footer_height;
      int const title_height = title_metrics.height() + small_metrics.height() + 20;
      int const sheet_width = outer_pad * 2 + columns * cell_width + (columns - 1) * gap;
      int const sheet_height = outer_pad * 2 + title_height + rows * cell_height + (rows - 1) * gap;

      QImage image(sheet_width, sheet_height, QImage::Format_ARGB32);
      image.fill(colorFromHex("#0f172a"));

      QPainter painter(&image);
      painter.setRenderHint(QPainter::Antialiasing, true);
      painter.setRenderHint(QPainter::TextAntialiasing, true);
      painter.setRenderHint(QPainter::SmoothPixmapTransform, false);

      QColor const text_primary = colorFromHex("#e2e8f0");
      QColor const text_secondary = colorFromHex("#94a3b8");
      QColor const cell_background = colorFromHex("#111827");
      QColor const image_outline = colorFromHex("#334155");
      QColor const hidden_red = colorFromHex("#ef4444");
      QColor const hidden_badge = colorFromHex("#b91c1c");

      QString const map_name = QString::fromStdString(world->basename);
      QString const title = QString::fromLatin1("Chunk layer sheet - %1 - tile (%2, %3) chunk (%4, %5)")
                                .arg(map_name)
                                .arg(tile_xy[0])
                                .arg(tile_xy[1])
                                .arg(chunk_xy[0])
                                .arg(chunk_xy[1]);
      QString const subtitle =
          QString::fromLatin1("%1 layer(s) | %2 hidden in client (slot >= %3) | %4 columns | cell %5 px | "
                              "world origin (%6, %7)")
              .arg(layer_count)
              .arg(hidden_count)
              .arg(maskClientLayerLimit)
              .arg(columns)
              .arg(cell_size)
              .arg(QString::number(double(chunk->xbase), 'f', 1),
                   QString::number(double(chunk->zbase), 'f', 1));

      painter.setFont(title_font);
      painter.setPen(text_primary);
      painter.drawText(QPointF(double(outer_pad), double(outer_pad) + title_metrics.ascent()), title);
      painter.setFont(small_font);
      painter.setPen(text_secondary);
      painter.drawText(QPointF(double(outer_pad),
                               double(outer_pad) + title_metrics.height() + 8. + small_metrics.ascent()),
                       subtitle);

      for (int i = 0; i < layer_count; ++i)
      {
        auto const& cell = cells[std::size_t(i)];
        int const column = i % columns;
        int const row = i / columns;
        int const cell_x = outer_pad + column * (cell_width + gap);
        int const cell_y = outer_pad + title_height + row * (cell_height + gap);
        QRectF const rect(static_cast<double>(cell_x), static_cast<double>(cell_y),
                          static_cast<double>(cell_width), static_cast<double>(cell_height));
        painter.fillRect(rect, cell_background);
        painter.fillRect(QRectF(static_cast<double>(cell_x), static_cast<double>(cell_y),
                                static_cast<double>(cell_width), 3.),
                         layerColor(cell.slot));

        // Header: slot + FDID on the first line, the short asset name below.
        int const text_width = cell_width - caption_pad * 2;
        painter.setFont(caption_font);
        painter.setPen(cell.hidden ? hidden_red : text_primary);
        QString const header = QString::fromLatin1("slot %1 | FDID %2").arg(cell.slot).arg(cell.fdid_text);
        painter.drawText(QRectF(static_cast<double>(cell_x + caption_pad), static_cast<double>(cell_y + 5),
                                static_cast<double>(text_width), static_cast<double>(caption_metrics.height())),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         caption_metrics.elidedText(header, Qt::ElideRight, text_width));
        painter.setFont(small_font);
        painter.setPen(text_secondary);
        painter.drawText(QRectF(static_cast<double>(cell_x + caption_pad),
                                static_cast<double>(cell_y + 5 + caption_metrics.height()),
                                static_cast<double>(text_width), static_cast<double>(small_metrics.height())),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         small_metrics.elidedText(cell.short_name, Qt::ElideMiddle, text_width));

        QRectF const image_rect(static_cast<double>(cell_x + (cell_width - cell_size) / 2),
                                static_cast<double>(cell_y + header_height),
                                static_cast<double>(cell_size), static_cast<double>(cell_size));
        painter.drawImage(image_rect, cell.map);
        painter.setPen(QPen(image_outline, 1.));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(image_rect.adjusted(-.5, -.5, .5, .5));

        // Footer: coverage percentage and the strongest raw weight.
        QRectF const footer(static_cast<double>(cell_x + caption_pad),
                            static_cast<double>(cell_y + header_height + cell_size + 5),
                            static_cast<double>(text_width), static_cast<double>(small_metrics.height()));
        painter.setFont(small_font);
        painter.setPen(text_secondary);
        painter.drawText(footer, Qt::AlignLeft | Qt::AlignVCenter,
                         QString::fromLatin1("cov %1%").arg(cell.coverage * 100., 0, 'f', 1));
        painter.drawText(footer, Qt::AlignRight | Qt::AlignVCenter,
                         QString::fromLatin1("maxW %1").arg(cell.max_weight, 0, 'f', 0));

        if (cell.hidden)
        {
          QPen border(hidden_red);
          border.setWidthF(3.);
          painter.setPen(border);
          painter.setBrush(Qt::NoBrush);
          painter.drawRect(rect.adjusted(1.5, 1.5, -1.5, -1.5));

          QString const badge_text = QString::fromLatin1(">%1 HIDDEN").arg(maskClientLayerLimit);
          QRectF const badge(static_cast<double>(cell_x + 8),
                             static_cast<double>(cell_y + header_height + 8),
                             std::min(static_cast<double>(cell_width - 16),
                                      static_cast<double>(badge_metrics.horizontalAdvance(badge_text) + 16)),
                             static_cast<double>(badge_metrics.height() + 8));
          painter.setPen(Qt::NoPen);
          painter.setBrush(hidden_badge);
          painter.drawRoundedRect(badge, 3., 3.);
          painter.setFont(badge_font);
          painter.setPen(QColor(255, 255, 255));
          painter.drawText(badge, Qt::AlignCenter, badge_text);
        }
      }
      painter.end();

      QByteArray png;
      QBuffer out(&png);
      if (!out.open(QIODevice::WriteOnly) || !image.save(&out, "PNG"))
        fail(QString::fromLatin1("Could not encode the chunk layer sheet."));

      QJsonArray warnings;
      if (hidden_count > 0)
        warnings.append(QString::fromLatin1("%1 of %2 layer(s) sit at or above slot %3 and are hidden in the game client.")
                            .arg(hidden_count)
                            .arg(layer_count)
                            .arg(maskClientLayerLimit));

      QJsonObject result;
      result[QString::fromLatin1("map")] = QString::fromStdString(world->basename);
      result[QString::fromLatin1("source")] = QString::fromLatin1("chunk_layer_sheet");
      result[QString::fromLatin1("tile")] = QJsonArray{tile_xy[0], tile_xy[1]};
      result[QString::fromLatin1("chunk")] = QJsonArray{chunk_xy[0], chunk_xy[1]};
      result[QString::fromLatin1("chunk_world_origin")] =
          QJsonArray{double(chunk->xbase), double(chunk->zbase)};
      result[QString::fromLatin1("layer_count")] = layer_count;
      result[QString::fromLatin1("client_layer_limit")] = maskClientLayerLimit;
      result[QString::fromLatin1("hidden_layer_count")] = hidden_count;
      result[QString::fromLatin1("columns")] = columns;
      result[QString::fromLatin1("rows")] = rows;
      result[QString::fromLatin1("cell_size")] = cell_size;
      result[QString::fromLatin1("width")] = image.width();
      result[QString::fromLatin1("height")] = image.height();
      result[QString::fromLatin1("background")] = colorHex(colorFromHex("#0f172a"));
      result[QString::fromLatin1("alpha_size")] = 64;
      result[QString::fromLatin1("alpha_texel_world_size")] = alphaTexelSize;
      result[QString::fromLatin1("layers")] = layers_json;
      result[QString::fromLatin1("warnings")] = warnings;
      result[QString::fromLatin1("mimeType")] = QString::fromLatin1("image/png");
      result[QString::fromLatin1("data")] = QString::fromLatin1(png.toBase64());
      return result;
    }
  }

  QJsonObject maskCommand(MapView& view, SideView& assistant, QString const& name, QJsonObject const& args)
  {
    if (name == QString::fromLatin1("render_map_overlay")) return renderMapOverlay(view, assistant, args);
    if (name == QString::fromLatin1("inspect_map_masks")) return inspectMapMasks(view, args);
    if (name == QString::fromLatin1("render_chunk_layer_sheet")) return renderChunkLayerSheet(view, args);
    throw std::runtime_error("Unknown mapping mask command: " + name.toStdString());
  }
}
