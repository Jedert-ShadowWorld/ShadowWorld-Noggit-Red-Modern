// This file is part of Noggit3, licensed under GNU General Public License (version 3).
//
// MCCV vertex-color artist shading tools for the mapping MCP:
//   inspect_vertex_colors  read-only MCCV coverage and per-tile RGB statistics
//   edit_vertex_colors     two-phase paint_circle / set_chunks / reset_white edits
//
// MCCV is the per-vertex multiplier the client uses to tint terrain. Noggit keeps
// it as glm::vec3 in the shader's 0..2 range where every ADT byte maps to
// value / 127.0: 0 is black, 127 is neutral white and 255 is a 2x brighten. The
// tools speak 0..255 artist RGB and normalize with byte / 127.0, which round-trips
// the saved bytes exactly (a 255 channel loads as 255 / 127 and saves back to 255).
//
// edit_vertex_colors follows the mapping endpoint's preview -> operation_id
// handshake: it previews unless args["preview"] is false, never mutates during a
// preview, and applies the collected per-chunk plans in exactly one
// ActionFlags::eCHUNKS_VERTEX_COLOR undo step. Chunks without MCCV are planned
// against the neutral 1.0 baseline (init_empty chunks do not initialize mccv) and
// only get initMCCV() when a vertex actually changes.
//
// The undo action snapshots the mccv floats only, which is what eCHUNKS_VERTEX_COLOR
// supports in the editor; the has_mccv header flag set by initMCCV is not reverted.
// reset_white therefore never initializes MCCV on already-neutral chunks.

#include "MappingVertexColors.hpp"

#include <noggit/ActionManager.hpp>
#include <noggit/MapChunk.h>
#include <noggit/MapHeaders.h>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/TileIndex.hpp>
#include <noggit/World.h>

#include <glm/vec3.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

namespace Noggit::Mapping
{
  namespace
  {
    constexpr int chunks_per_tile = 16;
    constexpr int chunks_per_scope_tile = chunks_per_tile * chunks_per_tile; // 256
    constexpr int max_scanned_tiles = 16;
    constexpr int max_chunk_scope = 512;
    constexpr int max_map_tile = 63;
    constexpr int max_detail_entries = 256;
    constexpr float mccv_scale = 127.f;
    // Largest representable ADT byte (255) as a shader multiplier. Clamping to
    // 255 / 127 instead of 2.0 keeps byte 255 round-tripping.
    constexpr float mccv_upper = 255.f / mccv_scale;
    constexpr double tile_size = double(TILESIZE);
    constexpr double map_size = tile_size * 64.0;
    constexpr double max_paint_radius = 2048.0;

    [[noreturn]] void fail(QString const& message) { throw std::runtime_error(message.toStdString()); }

    double numberValue(QJsonValue const& value, QString const& field, double low, double high)
    {
      double const parsed = value.toDouble(std::numeric_limits<double>::quiet_NaN());
      if (!value.isDouble() || !std::isfinite(parsed) || parsed < low || parsed > high)
        fail(QString::fromLatin1("%1 must be a finite number between %2 and %3.")
               .arg(field).arg(low).arg(high));
      return parsed;
    }

    int integerValue(QJsonValue const& value, QString const& field, int low, int high)
    {
      double const parsed = value.toDouble(std::numeric_limits<double>::quiet_NaN());
      if (!value.isDouble() || !std::isfinite(parsed) || parsed != std::floor(parsed)
          || parsed < double(low) || parsed > double(high))
        fail(QString::fromLatin1("%1 must be an integer between %2 and %3.")
               .arg(field).arg(low).arg(high));
      return int(parsed);
    }

    bool booleanField(QJsonObject const& args, QString const& field, bool fallback)
    {
      if (!args.contains(field)) return fallback;
      if (!args.value(field).isBool()) fail(field + QString::fromLatin1(" must be a boolean."));
      return args.value(field).toBool();
    }

    bool previewRequested(QJsonObject const& args)
    {
      return booleanField(args, QString::fromLatin1("preview"), true);
    }

    QString stringValue(QJsonObject const& args, QString const& field)
    {
      if (!args.contains(field) || !args.value(field).isString())
        fail(field + QString::fromLatin1(" must be a string."));
      return args.value(field).toString();
    }

    // Reads a required [x, z] pair of integers in [0, high].
    std::pair<int, int> integerPair(QJsonValue const& value, QString const& field, int high)
    {
      auto const array = value.toArray();
      if (!value.isArray() || array.size() != 2) fail(field + QString::fromLatin1(" must be [x, z]."));
      return {integerValue(array.at(0), field, 0, high), integerValue(array.at(1), field, 0, high)};
    }

    // ---------------------------------------------------------------------
    // MCCV conversion and blending (0..255 artist RGB <-> 0..2 multiplier)
    // ---------------------------------------------------------------------
    float normalizeChannel(double channel)
    {
      return std::clamp(float(channel) / mccv_scale, 0.f, mccv_upper);
    }

    std::array<int, 3> mccvBytes(glm::vec3 const& value)
    {
      auto channel = [](float component) {
        return std::clamp(int(std::lround(double(component) * double(mccv_scale))), 0, 255);
      };
      return {channel(value.x), channel(value.y), channel(value.z)};
    }

    glm::vec3 neutralMccv() { return {1.f, 1.f, 1.f}; }

    glm::vec3 blendTowards(glm::vec3 const& current, glm::vec3 const& target, float factor)
    {
      if (factor >= 1.f) return target;
      auto channel = [factor](float from, float to) {
        return std::clamp(from + (to - from) * factor, 0.f, mccv_upper);
      };
      return {channel(current.x, target.x), channel(current.y, target.y), channel(current.z, target.z)};
    }

    struct RequestedColor
    {
      std::array<int, 3> bytes{255, 255, 255};
      glm::vec3 mccv{mccv_upper, mccv_upper, mccv_upper};
    };

    // Artist RGB 0..255, default [255, 255, 255] (a full 2x brighten).
    RequestedColor readColor(QJsonObject const& args)
    {
      RequestedColor color;
      if (!args.contains(QString::fromLatin1("color"))) return color;
      auto const value = args.value(QString::fromLatin1("color"));
      if (!value.isArray() || value.toArray().size() != 3)
        fail(QString::fromLatin1("color must be an [r, g, b] array with values between 0 and 255."));
      auto const array = value.toArray();
      std::array<double, 3> channels{};
      for (int i = 0; i < 3; ++i)
      {
        channels[std::size_t(i)] = numberValue(array.at(i), QString::fromLatin1("color"), 0., 255.);
        color.bytes[std::size_t(i)] = std::clamp(int(std::lround(channels[std::size_t(i)])), 0, 255);
      }
      color.mccv = {normalizeChannel(channels[0]), normalizeChannel(channels[1]),
                    normalizeChannel(channels[2])};
      return color;
    }

    // ---------------------------------------------------------------------
    // RGB statistics (byte scale 0..255)
    // ---------------------------------------------------------------------
    struct RgbStats
    {
      int vertices = 0;
      std::array<int, 3> min{255, 255, 255};
      std::array<int, 3> max{0, 0, 0};
      std::array<double, 3> sum{0., 0., 0.};

      void add(std::array<int, 3> const& rgb)
      {
        ++vertices;
        for (std::size_t channel = 0; channel < 3; ++channel)
        {
          min[channel] = std::min(min[channel], rgb[channel]);
          max[channel] = std::max(max[channel], rgb[channel]);
          sum[channel] += double(rgb[channel]);
        }
      }

      void merge(RgbStats const& other)
      {
        if (other.vertices == 0) return;
        vertices += other.vertices;
        for (std::size_t channel = 0; channel < 3; ++channel)
        {
          min[channel] = std::min(min[channel], other.min[channel]);
          max[channel] = std::max(max[channel], other.max[channel]);
          sum[channel] += other.sum[channel];
        }
      }
    };

    QJsonArray intRgb(std::array<int, 3> const& rgb)
    {
      return QJsonArray{rgb[0], rgb[1], rgb[2]};
    }

    double meanChannel(RgbStats const& stats, std::size_t channel)
    {
      if (stats.vertices == 0) return 0.;
      double const mean = stats.sum[channel] / double(stats.vertices);
      return std::round(mean * 100.) / 100.;
    }

    // Adds mccv_vertices and min/max/mean RGB to a result object. Statistics are
    // null for tiles without MCCV chunks, because those chunks render neutral and
    // carry no saved RGB.
    void insertStats(QJsonObject& target, RgbStats const& stats)
    {
      target[QString::fromLatin1("mccv_vertices")] = stats.vertices;
      if (stats.vertices == 0)
      {
        target[QString::fromLatin1("min_rgb")] = QJsonValue(QJsonValue::Null);
        target[QString::fromLatin1("max_rgb")] = QJsonValue(QJsonValue::Null);
        target[QString::fromLatin1("mean_rgb")] = QJsonValue(QJsonValue::Null);
        return;
      }
      target[QString::fromLatin1("min_rgb")] = intRgb(stats.min);
      target[QString::fromLatin1("max_rgb")] = intRgb(stats.max);
      target[QString::fromLatin1("mean_rgb")] =
          QJsonArray{meanChannel(stats, 0), meanChannel(stats, 1), meanChannel(stats, 2)};
    }

    // ---------------------------------------------------------------------
    // Resident tile and chunk resolution
    // ---------------------------------------------------------------------
    std::vector<MapTile*> residentTiles(World& world)
    {
      std::vector<MapTile*> tiles;
      for (auto* tile : world.mapIndex.loaded_tiles())
      {
        if (!tile || !tile->finishedLoading() || tile->loading_failed()) continue;
        tiles.push_back(tile);
      }
      std::sort(tiles.begin(), tiles.end(), [](MapTile const* left, MapTile const* right) {
        if (left->index.z != right->index.z) return left->index.z < right->index.z;
        return left->index.x < right->index.x;
      });
      return tiles;
    }

    MapTile* residentTile(World& world, int x, int z)
    {
      if (x < 0 || z < 0 || x > max_map_tile || z > max_map_tile) return nullptr;
      auto* tile = world.mapIndex.getTile(TileIndex(std::size_t(x), std::size_t(z)));
      if (!tile || !tile->finishedLoading() || tile->loading_failed()) return nullptr;
      return tile;
    }

    struct TileSelection
    {
      std::vector<MapTile*> tiles;
      int resident_tiles = 0;
      bool truncated = false;
    };

    // inspect_vertex_colors `tiles`: absent = all resident tiles (first 16),
    // [min_x, min_z, max_x, max_z] bounds, or an explicit list of 1..16 [x, z].
    TileSelection selectInspectTiles(World& world, QJsonObject const& args)
    {
      auto const resident = residentTiles(world);
      if (resident.empty()) fail(QString::fromLatin1("No terrain tiles are resident in the editor."));

      TileSelection selection;
      selection.resident_tiles = int(resident.size());

      if (!args.contains(QString::fromLatin1("tiles")))
      {
        auto const count = std::min<std::size_t>(resident.size(), std::size_t(max_scanned_tiles));
        selection.tiles.assign(resident.begin(), resident.begin() + std::ptrdiff_t(count));
        selection.truncated = resident.size() > std::size_t(max_scanned_tiles);
        return selection;
      }

      auto const value = args.value(QString::fromLatin1("tiles"));
      if (!value.isArray())
        fail(QString::fromLatin1("tiles must be a tile list or [min_x, min_z, max_x, max_z] bounds."));
      auto const array = value.toArray();
      if (array.isEmpty()) fail(QString::fromLatin1("tiles must contain at least one tile."));

      if (array.at(0).isArray())
      {
        if (array.size() > max_scanned_tiles)
          fail(QString::fromLatin1("Inspect at most %1 resident tiles at once.").arg(max_scanned_tiles));
        std::set<std::pair<int, int>> seen;
        for (auto const& entry : array)
        {
          auto const index = integerPair(entry, QString::fromLatin1("tile"), max_map_tile);
          if (!seen.emplace(index).second) continue;
          auto* tile = residentTile(world, index.first, index.second);
          if (!tile)
            fail(QString::fromLatin1("Tile [%1,%2] is not resident.").arg(index.first).arg(index.second));
          selection.tiles.push_back(tile);
        }
        return selection;
      }

      if (array.size() != 4)
        fail(QString::fromLatin1("tiles bounds must be [min_x, min_z, max_x, max_z]."));
      std::array<int, 4> bounds{};
      for (int i = 0; i < 4; ++i)
        bounds[std::size_t(i)] = integerValue(array.at(i), QString::fromLatin1("tiles"), 0, max_map_tile);
      if (bounds[2] < bounds[0] || bounds[3] < bounds[1])
        fail(QString::fromLatin1("Tile bounds are reversed."));
      for (int z = bounds[1]; z <= bounds[3]; ++z)
        for (int x = bounds[0]; x <= bounds[2]; ++x)
          if (auto* tile = residentTile(world, x, z)) selection.tiles.push_back(tile);
      if (selection.tiles.empty())
        fail(QString::fromLatin1("No resident terrain tile lies inside the requested bounds."));
      if (int(selection.tiles.size()) > max_scanned_tiles)
        fail(QString::fromLatin1("The bounds contain %1 resident tiles; inspect at most %2.")
               .arg(int(selection.tiles.size())).arg(max_scanned_tiles));
      return selection;
    }

    struct ChunkRef
    {
      MapTile* tile = nullptr;
      MapChunk* chunk = nullptr;
    };

    // set_chunks / reset_white scope: `chunks` records (1..512) or whole `tiles`
    // (1..2 aligned tiles, i.e. at most 512 chunks).
    std::vector<ChunkRef> resolveChunkScope(World& world, QJsonObject const& args)
    {
      std::vector<ChunkRef> result;
      std::set<std::tuple<int, int, int, int>> seen;
      auto add = [&](MapTile& tile, int chunk_x, int chunk_z) {
        auto* chunk = tile.getChunk(unsigned(chunk_x), unsigned(chunk_z));
        if (!chunk)
          fail(QString::fromLatin1("Tile [%1,%2] has no chunk [%3,%4].")
                 .arg(int(tile.index.x)).arg(int(tile.index.z)).arg(chunk_x).arg(chunk_z));
        if (!seen.emplace(int(tile.index.x), int(tile.index.z), chunk_x, chunk_z).second) return;
        result.push_back({&tile, chunk});
      };

      if (args.contains(QString::fromLatin1("chunks")))
      {
        auto const value = args.value(QString::fromLatin1("chunks"));
        auto const values = value.toArray();
        if (!value.isArray() || values.isEmpty() || values.size() > max_chunk_scope)
          fail(QString::fromLatin1("chunks must be an array of 1 to %1 {tile, chunk} records.")
                 .arg(max_chunk_scope));
        for (auto const& entry : values)
        {
          if (!entry.isObject()) fail(QString::fromLatin1("Each chunk record must be an object."));
          auto const record = entry.toObject();
          if (!record.contains(QString::fromLatin1("tile")) || !record.contains(QString::fromLatin1("chunk")))
            fail(QString::fromLatin1("Each chunk record needs tile and chunk [x, z] indices."));
          auto const tile_index = integerPair(record.value(QString::fromLatin1("tile")),
                                              QString::fromLatin1("tile"), max_map_tile);
          auto const chunk_index = integerPair(record.value(QString::fromLatin1("chunk")),
                                               QString::fromLatin1("chunk"), chunks_per_tile - 1);
          auto* tile = residentTile(world, tile_index.first, tile_index.second);
          if (!tile)
            fail(QString::fromLatin1("Tile [%1,%2] is not resident.")
                   .arg(tile_index.first).arg(tile_index.second));
          add(*tile, chunk_index.first, chunk_index.second);
        }
      }
      else if (args.contains(QString::fromLatin1("tiles")))
      {
        auto const value = args.value(QString::fromLatin1("tiles"));
        auto const array = value.toArray();
        if (!value.isArray() || array.isEmpty() || array.size() > max_scanned_tiles)
          fail(QString::fromLatin1("tiles must be an array of 1 to %1 resident [x, z] tiles.")
                 .arg(max_scanned_tiles));
        if (std::size_t(array.size()) * std::size_t(chunks_per_scope_tile) > std::size_t(max_chunk_scope))
          fail(QString::fromLatin1("A whole-tile scope is limited to 2 tiles (512 chunks). "
                                   "Pass chunks for larger regions."));
        for (auto const& entry : array)
        {
          auto const index = integerPair(entry, QString::fromLatin1("tile"), max_map_tile);
          auto* tile = residentTile(world, index.first, index.second);
          if (!tile)
            fail(QString::fromLatin1("Tile [%1,%2] is not resident.").arg(index.first).arg(index.second));
          for (int cz = 0; cz < chunks_per_tile; ++cz)
            for (int cx = 0; cx < chunks_per_tile; ++cx)
              add(*tile, cx, cz);
        }
      }
      else
      {
        fail(QString::fromLatin1("Provide tiles or chunks for the edit scope."));
      }

      if (result.empty()) fail(QString::fromLatin1("The edit scope is empty."));
      if (int(result.size()) > max_chunk_scope)
        fail(QString::fromLatin1("The edit scope exceeds %1 chunks.").arg(max_chunk_scope));
      return result;
    }

    // ---------------------------------------------------------------------
    // Edit model
    // ---------------------------------------------------------------------
    enum class EditMode
    {
      PaintCircle,
      SetChunks,
      ResetWhite
    };

    struct EditSpec
    {
      EditMode mode = EditMode::SetChunks;
      glm::vec3 target{1.f, 1.f, 1.f};
      float opacity = 1.f;
      double center_x = 0.;
      double center_z = 0.;
      double radius = 0.;
      double hardness = .5;
    };

    // Same falloff as Brush::getValue(): full strength inside hardness * radius,
    // linear to zero at radius.
    float falloff(double distance, double radius, double hardness)
    {
      if (!(radius > 0.) || distance > radius) return 0.f;
      double const inner = std::clamp(hardness, 0., 1.) * radius;
      if (distance <= inner || radius <= inner) return 1.f;
      return float(1. - (distance - inner) / (radius - inner));
    }

    float vertexFactor(EditSpec const& spec, glm::vec3 const& vertex)
    {
      switch (spec.mode)
      {
        case EditMode::PaintCircle:
        {
          double const dx = double(vertex.x) - spec.center_x;
          double const dz = double(vertex.z) - spec.center_z;
          return spec.opacity * falloff(std::hypot(dx, dz), spec.radius, spec.hardness);
        }
        case EditMode::SetChunks: return spec.opacity;
        case EditMode::ResetWhite: return 1.f;
      }
      return 0.f;
    }

    // Blends every vertex whose 0..255 bytes actually change. `has_mccv` is false
    // for chunks without saved MCCV: their shader value is the neutral 1.0
    // regardless of the (uninitialized for init_empty chunks) mccv storage.
    // Returns the number of changed vertices.
    int blendChunk(EditSpec const& spec, MapChunk& chunk, bool has_mccv, bool apply)
    {
      int changed = 0;
      for (int vertex = 0; vertex < mapbufsize; ++vertex)
      {
        float const factor = vertexFactor(spec, chunk.mVertices[vertex]);
        if (!(factor > 0.f)) continue;
        glm::vec3 const current = has_mccv ? chunk.mccv[vertex] : neutralMccv();
        glm::vec3 const next = blendTowards(current, spec.target, factor);
        if (mccvBytes(current) == mccvBytes(next)) continue;
        ++changed;
        if (apply) chunk.mccv[vertex] = next;
      }
      return changed;
    }

    struct ChunkPlan
    {
      MapTile* tile = nullptr;
      MapChunk* chunk = nullptr;
      bool needs_init = false;
      int changed_vertices = 0;
    };

    struct Edit
    {
      Edit(MapView& view, int flags)
      {
        if (NOGGIT_CUR_ACTION)
          fail(QString::fromLatin1("Finish the active editor action before editing the map."));
        NOGGIT_ACTION_MGR->beginAction(&view, flags);
      }
      ~Edit() { NOGGIT_ACTION_MGR->endAction(); }
      Edit(Edit const&) = delete;
      Edit& operator=(Edit const&) = delete;
    };

    QJsonArray tilesJson(std::set<std::pair<int, int>> const& tiles)
    {
      QJsonArray result;
      for (auto const& [x, z] : tiles) result.append(QJsonArray{x, z});
      return result;
    }

    // Resident chunks whose chunk square intersects the paint circle, plus the
    // tile span bookkeeping used for the response.
    std::vector<ChunkRef> paintCircleScope(World& world, EditSpec const& spec,
                                           std::set<std::pair<int, int>>& scope_tiles, int& unloaded_tiles)
    {
      std::vector<ChunkRef> result;
      unloaded_tiles = 0;
      int const first_x = std::clamp(int(std::floor((spec.center_x - spec.radius) / tile_size)),
                                     0, max_map_tile);
      int const last_x = std::clamp(int(std::floor((spec.center_x + spec.radius) / tile_size)),
                                    0, max_map_tile);
      int const first_z = std::clamp(int(std::floor((spec.center_z - spec.radius) / tile_size)),
                                     0, max_map_tile);
      int const last_z = std::clamp(int(std::floor((spec.center_z + spec.radius) / tile_size)),
                                    0, max_map_tile);
      for (int tile_z = first_z; tile_z <= last_z; ++tile_z)
      {
        for (int tile_x = first_x; tile_x <= last_x; ++tile_x)
        {
          auto* tile = residentTile(world, tile_x, tile_z);
          if (!tile)
          {
            ++unloaded_tiles;
            continue;
          }
          for (int chunk_z = 0; chunk_z < chunks_per_tile; ++chunk_z)
          {
            for (int chunk_x = 0; chunk_x < chunks_per_tile; ++chunk_x)
            {
              auto* chunk = tile->getChunk(unsigned(chunk_x), unsigned(chunk_z));
              if (!chunk) continue;
              // Reject chunks whose square is entirely outside the brush circle.
              double const left = double(chunk->xbase);
              double const top = double(chunk->zbase);
              double const nearest_x = std::clamp(spec.center_x, left, left + double(CHUNKSIZE));
              double const nearest_z = std::clamp(spec.center_z, top, top + double(CHUNKSIZE));
              if (std::hypot(spec.center_x - nearest_x, spec.center_z - nearest_z)
                  > spec.radius + 1e-3)
                continue;
              scope_tiles.emplace(tile_x, tile_z);
              result.push_back({tile, chunk});
            }
          }
        }
      }
      return result;
    }

    // ---------------------------------------------------------------------
    // Commands
    // ---------------------------------------------------------------------
    QJsonObject inspectVertexColors(World& world, QJsonObject const& args)
    {
      auto const selection = selectInspectTiles(world, args);

      QJsonArray tile_entries;
      RgbStats total;
      int total_chunks = 0, total_with_mccv = 0, total_without_mccv = 0;
      for (auto* tile : selection.tiles)
      {
        int chunks = 0, with_mccv = 0, without_mccv = 0;
        RgbStats stats;
        for (int chunk_z = 0; chunk_z < chunks_per_tile; ++chunk_z)
        {
          for (int chunk_x = 0; chunk_x < chunks_per_tile; ++chunk_x)
          {
            ++chunks;
            MapChunk* chunk = tile->getChunk(unsigned(chunk_x), unsigned(chunk_z));
            if (!chunk || !chunk->hasColors())
            {
              ++without_mccv;
              continue;
            }
            ++with_mccv;
            for (int vertex = 0; vertex < mapbufsize; ++vertex)
              stats.add(mccvBytes(chunk->mccv[vertex]));
          }
        }

        QJsonObject entry{
            {QString::fromLatin1("tile"), QJsonArray{int(tile->index.x), int(tile->index.z)}},
            {QString::fromLatin1("chunks"), chunks},
            {QString::fromLatin1("chunks_with_mccv"), with_mccv},
            {QString::fromLatin1("chunks_without_mccv"), without_mccv}};
        insertStats(entry, stats);
        tile_entries.append(entry);

        total_chunks += chunks;
        total_with_mccv += with_mccv;
        total_without_mccv += without_mccv;
        total.merge(stats);
      }

      QJsonObject result{
          {QString::fromLatin1("tiles"), tile_entries},
          {QString::fromLatin1("tiles_scanned"), int(selection.tiles.size())},
          {QString::fromLatin1("resident_tiles"), selection.resident_tiles},
          {QString::fromLatin1("tiles_truncated"), selection.truncated},
          {QString::fromLatin1("chunks"), total_chunks},
          {QString::fromLatin1("chunks_with_mccv"), total_with_mccv},
          {QString::fromLatin1("chunks_without_mccv"), total_without_mccv}};
      insertStats(result, total);
      return result;
    }

    QJsonObject editVertexColors(MapView& view, World& world, QJsonObject const& args)
    {
      bool const preview = previewRequested(args);
      auto const mode_name = stringValue(args, QString::fromLatin1("mode"));

      EditSpec spec;
      RequestedColor color;
      bool has_color = false;
      if (mode_name == QString::fromLatin1("paint_circle"))
      {
        spec.mode = EditMode::PaintCircle;
        if (!args.contains(QString::fromLatin1("center")))
          fail(QString::fromLatin1("paint_circle requires center [x, z] world coordinates."));
        auto const center = args.value(QString::fromLatin1("center"));
        if (!center.isArray() || center.toArray().size() != 2)
          fail(QString::fromLatin1("center must be [x, z] world coordinates."));
        auto const center_array = center.toArray();
        spec.center_x = numberValue(center_array.at(0), QString::fromLatin1("center"), 0., map_size);
        spec.center_z = numberValue(center_array.at(1), QString::fromLatin1("center"), 0., map_size);
        if (!args.contains(QString::fromLatin1("radius")))
          fail(QString::fromLatin1("paint_circle requires radius in world units."));
        spec.radius = numberValue(args.value(QString::fromLatin1("radius")),
                                  QString::fromLatin1("radius"), .1, max_paint_radius);
        spec.hardness = args.contains(QString::fromLatin1("hardness"))
            ? numberValue(args.value(QString::fromLatin1("hardness")),
                          QString::fromLatin1("hardness"), 0., 1.)
            : .5;
        spec.opacity = args.contains(QString::fromLatin1("opacity"))
            ? float(numberValue(args.value(QString::fromLatin1("opacity")),
                               QString::fromLatin1("opacity"), 0., 1.))
            : 1.f;
        color = readColor(args);
        has_color = true;
        spec.target = color.mccv;
      }
      else if (mode_name == QString::fromLatin1("set_chunks"))
      {
        spec.mode = EditMode::SetChunks;
        spec.opacity = args.contains(QString::fromLatin1("opacity"))
            ? float(numberValue(args.value(QString::fromLatin1("opacity")),
                               QString::fromLatin1("opacity"), 0., 1.))
            : 1.f;
        color = readColor(args);
        has_color = true;
        spec.target = color.mccv;
      }
      else if (mode_name == QString::fromLatin1("reset_white"))
      {
        spec.mode = EditMode::ResetWhite;
        if (args.contains(QString::fromLatin1("color")))
          fail(QString::fromLatin1("reset_white restores the neutral white; do not pass color."));
        spec.target = neutralMccv();
        spec.opacity = 1.f;
      }
      else
      {
        fail(QString::fromLatin1("mode must be paint_circle, set_chunks or reset_white."));
      }

      std::set<std::pair<int, int>> scope_tiles;
      int unloaded_tiles = 0;
      std::vector<ChunkRef> scope;
      if (spec.mode == EditMode::PaintCircle)
        scope = paintCircleScope(world, spec, scope_tiles, unloaded_tiles);
      else
      {
        scope = resolveChunkScope(world, args);
        for (auto const& entry : scope)
          scope_tiles.emplace(int(entry.tile->index.x), int(entry.tile->index.z));
      }
      if (scope.empty())
        fail(QString::fromLatin1("No resident chunk matched the edit scope."));

      std::vector<ChunkPlan> plans;
      std::set<std::pair<int, int>> affected_tiles;
      int changed_vertices = 0, initialized_chunks = 0, neutral_chunks = 0;
      for (auto const& entry : scope)
      {
        bool const needs_init = !entry.chunk->hasColors();
        if (spec.mode == EditMode::ResetWhite && needs_init)
        {
          // Without MCCV the chunk already renders neutral; never add an MCCV
          // block just to reset it, because the undo action cannot remove it.
          ++neutral_chunks;
          continue;
        }
        int const changed = blendChunk(spec, *entry.chunk, !needs_init, false);
        if (changed == 0) continue;
        plans.push_back({entry.tile, entry.chunk, needs_init, changed});
        changed_vertices += changed;
        if (needs_init) ++initialized_chunks;
        affected_tiles.emplace(int(entry.tile->index.x), int(entry.tile->index.z));
      }

      bool const applied = !preview && !plans.empty();
      if (applied)
      {
        Edit action(view, Noggit::ActionFlags::eCHUNKS_VERTEX_COLOR);
        for (auto& plan : plans)
        {
          // Snapshot the pre-edit MCCV first: registerChunkVertexColorChange()
          // captures the current values exactly once per chunk.
          NOGGIT_CUR_ACTION->registerChunkVertexColorChange(plan.chunk);
          if (plan.needs_init) plan.chunk->initMCCV();
          blendChunk(spec, *plan.chunk, true, true);
          plan.chunk->registerChunkUpdate(ChunkUpdateFlags::MCCV);
          if (plan.chunk->mt) plan.chunk->mt->changed = true;
        }
        view.update();
      }

      QJsonArray detail;
      bool detail_truncated = false;
      for (auto const& plan : plans)
      {
        if (detail.size() >= max_detail_entries)
        {
          detail_truncated = true;
          break;
        }
        detail.append(QJsonObject{
            {QString::fromLatin1("tile"),
             QJsonArray{int(plan.tile->index.x), int(plan.tile->index.z)}},
            {QString::fromLatin1("chunk"), QJsonArray{plan.chunk->px, plan.chunk->py}},
            {QString::fromLatin1("changed_vertices"), plan.changed_vertices},
            {QString::fromLatin1("initialized"), plan.needs_init}});
      }

      QJsonObject result{
          {QString::fromLatin1("mode"), mode_name},
          {QString::fromLatin1("preview"), preview},
          {QString::fromLatin1("applied"), applied},
          {QString::fromLatin1("tiles"), tilesJson(affected_tiles)},
          {QString::fromLatin1("scope_tiles"), tilesJson(scope_tiles)},
          {QString::fromLatin1("chunks"), int(scope.size())},
          {QString::fromLatin1("chunks_changed"), int(plans.size())},
          {QString::fromLatin1("chunks_initialized"), initialized_chunks},
          {QString::fromLatin1("vertices_changed"), changed_vertices},
          {QString::fromLatin1("detail"), detail},
          {QString::fromLatin1("detail_truncated"), detail_truncated}};
      if (has_color)
      {
        result[QString::fromLatin1("color")] = intRgb(color.bytes);
        result[QString::fromLatin1("opacity")] = double(spec.opacity);
      }
      if (spec.mode == EditMode::PaintCircle)
      {
        result[QString::fromLatin1("center")] = QJsonArray{spec.center_x, spec.center_z};
        result[QString::fromLatin1("radius")] = spec.radius;
        result[QString::fromLatin1("hardness")] = spec.hardness;
        result[QString::fromLatin1("tiles_unloaded")] = unloaded_tiles;
      }
      if (spec.mode == EditMode::ResetWhite)
      {
        result[QString::fromLatin1("mccv_value")] = 1.;
        result[QString::fromLatin1("chunks_already_neutral")] = neutral_chunks;
      }
      return result;
    }
  }

  QJsonObject vertexColorsCommand(MapView& view, QString const& name, QJsonObject const& args)
  {
    auto* world = view.getWorld();
    if (!world) fail(QString::fromLatin1("No map is open in the editor."));
    if (name == QString::fromLatin1("inspect_vertex_colors"))
      return inspectVertexColors(*world, args);
    if (name == QString::fromLatin1("edit_vertex_colors")) return editVertexColors(view, *world, args);
    fail(QString::fromLatin1("Unknown vertex color mapping tool: ") + name);
  }
}
