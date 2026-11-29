// This file is part of Noggit3, licensed under GNU General Public License (version 3).
//
// Read-only terrain heightmap diagnostics.
//
// `inspect_heightmap` audits 1-4 resident ADTs: per-chunk and per-tile elevation
// statistics, chunk/tile border height seams, high-resolution holes, impassable
// chunks, chunks without texture layers and single-vertex terrain spikes.
//
// `render_heightmap_overlay` rasterises a 4x4-ADT region into a crisp CPU
// elevation map: hypsometric colour ramp, optional contour lines, hatched holes
// and impassable chunks, bright red seam markers, the ADT/chunk grid and an
// elevation legend. Neither command edits the map.
#include "MappingHeightAudit.hpp"
#include "MappingMasks.hpp"

#include <noggit/MapChunk.h>
#include <noggit/MapHeaders.h>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/World.h>
#include <noggit/texture_set.hpp>

#include <QBuffer>
#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QLinearGradient>
#include <QPainter>
#include <QPen>
#include <QPointF>
#include <QRectF>
#include <QStringList>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Noggit::Mapping
{
  namespace
  {
    // MappingHeightAudit.hpp owns the testable layout constants; these mirror the
    // production constants so a drift breaks the build instead of the diagnostics.
    static_assert(heightAuditTileWorldSize > double(TILESIZE) - 1e-4
                      && heightAuditTileWorldSize < double(TILESIZE) + 1e-4,
                  "heightAuditTileWorldSize must match TILESIZE.");
    static_assert(heightAuditChunksPerTile == 16, "An ADT stores 16x16 chunks.");
    static_assert(heightAuditVertexCount == mapbufsize, "heightAuditVertexCount must match mapbufsize.");

    constexpr std::size_t maxSpikeRecords = 512;
    constexpr std::size_t maxSpikeJsonRecords = 512;
    constexpr std::size_t maxSeamJsonRecords = 4096;
    constexpr std::size_t maxHoleListRecords = 256;
    constexpr std::size_t maxWarnings = 32;
    constexpr std::size_t cellsPerChunk = 8;
    constexpr int defaultMaxSize = 768;
    constexpr double defaultSeamThreshold = 0.25;
    constexpr double defaultSpikeThreshold = 15.0;
    constexpr double maxHeightBound = 100000.0;
    constexpr int contourTargetTicks = 12;
    constexpr int legendTargetTicks = 7;

    using Edge = ChunkEdge;

    constexpr std::array<Edge, 4> allEdges{Edge::north, Edge::east, Edge::south, Edge::west};

    [[noreturn]] void fail(QString const& message) { throw std::runtime_error(message.toStdString()); }
    [[noreturn]] void fail(char const* message) { throw std::runtime_error(message); }

    QColor colorFromHex(char const* value) { return QColor(QString::fromLatin1(value)); }

    QFont scaledFont(int pixel_size, bool bold = false)
    {
      QFont font(QString::fromLatin1("Segoe UI"));
      font.setPixelSize(std::max(pixel_size, 5));
      font.setBold(bold);
      return font;
    }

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

    QJsonArray pairJson(int first, int second) { return QJsonArray{first, second}; }

    QJsonArray worldJson(std::array<double, 3> const& world)
    {
      return QJsonArray{world[0], world[1], world[2]};
    }

    int tileCoordinate(QJsonValue const& value, char const* field)
    {
      double coordinate = 0.;
      if (!readDouble(value, coordinate) || coordinate != std::floor(coordinate)
          || coordinate < 0. || coordinate > double(heightAuditMaxMapTile))
        fail(QString::fromLatin1("%1 must be an integer between 0 and %2.")
                 .arg(QString::fromLatin1(field)).arg(heightAuditMaxMapTile));
      return int(coordinate);
    }

    struct TileCoord
    {
      int x = 0;
      int z = 0;
    };

    QString tileLabel(TileCoord const& tile) { return QString::fromLatin1("(%1, %2)").arg(tile.x).arg(tile.z); }

    MapTile& residentTile(World& world, TileCoord const& coordinate)
    {
      auto* tile = world.mapIndex.getTile(TileIndex(std::size_t(coordinate.x), std::size_t(coordinate.z)));
      if (!tile || !tile->finishedLoading() || tile->loading_failed())
        fail(QString::fromLatin1("ADT %1 is not resident; open that tile before inspecting heights.")
                 .arg(tileLabel(coordinate)));
      return *tile;
    }

    // -----------------------------------------------------------------------
    // Heightmap scan
    // -----------------------------------------------------------------------
    struct ChunkHeights
    {
      MapChunk* chunk = nullptr;
      int x = 0;
      int z = 0;
      HeightStats stats;
      // Outer edge heights in heightAuditEdgeVertices() order, indexed by
      // static_cast<int>(ChunkEdge).
      std::array<std::array<double, heightAuditOuterGrid>, 4> edges{};
      int holes = 0;
      bool impass = false;
      bool empty_layers = false;
      int spike_count = 0;
    };

    struct TileScan
    {
      TileCoord coordinate;
      MapTile* tile = nullptr;
      HeightStats stats;
      std::array<ChunkHeights, heightAuditChunksPerTile * heightAuditChunksPerTile> chunks{};
      int hole_chunks = 0;
      int impass_chunks = 0;
      int empty_layer_chunks = 0;
    };

    struct SeamRecord
    {
      TileCoord tile_a;
      TileCoord tile_b;
      int chunk_a_x = 0;
      int chunk_a_z = 0;
      int chunk_b_x = 0;
      int chunk_b_z = 0;
      Edge edge = Edge::east;
      double max_delta = 0.;
      int first_along = 0;
      int last_along = 0;
      int worst_along = 0;
      int vertices_over_threshold = 0;
      std::array<double, 3> world_pos{};
      std::array<double, 3> world_from{};
      std::array<double, 3> world_to{};
    };

    struct SpikeRecord
    {
      TileCoord tile;
      int chunk_x = 0;
      int chunk_z = 0;
      bool inner = false;
      int row = 0;
      int column = 0;
      double height = 0.;
      double neighbour_mean = 0.;
      double delta = 0.;
      std::array<double, 3> world_pos{};
    };

    struct ScanResult
    {
      std::vector<TileScan> tiles;
      std::vector<SeamRecord> seams;
      std::vector<SpikeRecord> spikes;
      int spike_count = 0;
      bool spikes_truncated = false;
      QStringList warnings;
    };

    QString edgeName(Edge edge)
    {
      switch (edge)
      {
        case Edge::north: return QString::fromLatin1("north");
        case Edge::east: return QString::fromLatin1("east");
        case Edge::south: return QString::fromLatin1("south");
        case Edge::west: return QString::fromLatin1("west");
      }
      return QString::fromLatin1("east");
    }

    constexpr Edge oppositeEdge(Edge edge) noexcept
    {
      switch (edge)
      {
        case Edge::north: return Edge::south;
        case Edge::east: return Edge::west;
        case Edge::south: return Edge::north;
        case Edge::west: return Edge::east;
      }
      return Edge::west;
    }

    void readChunkHeights(ChunkHeights& out, MapChunk& chunk, int chunk_x, int chunk_z)
    {
      out.chunk = &chunk;
      out.x = chunk_x;
      out.z = chunk_z;
      std::array<double, heightAuditVertexCount> heights{};
      for (int vertex = 0; vertex < heightAuditVertexCount; ++vertex)
        heights[std::size_t(vertex)] = double(chunk.mVertices[vertex].y);
      out.stats = heightStats(heights);
      for (auto edge : allEdges)
      {
        auto const indices = heightAuditEdgeVertices(edge);
        auto& edge_heights = out.edges[std::size_t(static_cast<int>(edge))];
        for (std::size_t i = 0; i < indices.size(); ++i)
          edge_heights[i] = heights[std::size_t(indices[i])];
      }
      out.holes = int(std::popcount(chunk.getHighResHoleMask()));
      out.impass = chunk.header_flags.flags.impass != 0;
      out.empty_layers = !chunk.texture_set || chunk.texture_set->num() == 0;
      out.spike_count = 0;
    }

    void finishTileScan(TileScan& scan)
    {
      double min_height = std::numeric_limits<double>::infinity();
      double max_height = -std::numeric_limits<double>::infinity();
      double sum = 0.;
      std::size_t samples = 0;
      scan.hole_chunks = 0;
      scan.impass_chunks = 0;
      scan.empty_layer_chunks = 0;
      for (auto const& chunk : scan.chunks)
      {
        if (!chunk.chunk || !chunk.stats.valid()) continue;
        min_height = std::min(min_height, chunk.stats.min);
        max_height = std::max(max_height, chunk.stats.max);
        sum += chunk.stats.mean * double(chunk.stats.samples);
        samples += chunk.stats.samples;
        if (chunk.holes > 0) ++scan.hole_chunks;
        if (chunk.impass) ++scan.impass_chunks;
        if (chunk.empty_layers) ++scan.empty_layer_chunks;
      }
      scan.stats = samples > 0 ? HeightStats{min_height, max_height, sum / double(samples), samples} : HeightStats{};
    }

    struct HeightExtremes
    {
      double min_height = std::numeric_limits<double>::infinity();
      double max_height = -std::numeric_limits<double>::infinity();
      double sum = 0.;
      std::size_t samples = 0;
      std::array<double, 3> min_position{};
      std::array<double, 3> max_position{};

      [[nodiscard]] bool valid() const noexcept { return samples > 0; }
      [[nodiscard]] double mean() const noexcept { return samples > 0 ? sum / double(samples) : 0.; }
      [[nodiscard]] double span() const noexcept { return valid() ? max_height - min_height : 0.; }
    };

    HeightExtremes overallExtremes(ScanResult const& scan)
    {
      HeightExtremes extremes;
      for (auto const& tile : scan.tiles)
      {
        for (auto const& chunk : tile.chunks)
        {
          if (!chunk.chunk) continue;
          for (int vertex = 0; vertex < heightAuditVertexCount; ++vertex)
          {
            auto const& position = chunk.chunk->mVertices[vertex];
            double const height = double(position.y);
            if (!std::isfinite(height)) continue;
            if (height < extremes.min_height)
            {
              extremes.min_height = height;
              extremes.min_position = {double(position.x), height, double(position.z)};
            }
            if (height > extremes.max_height)
            {
              extremes.max_height = height;
              extremes.max_position = {double(position.x), height, double(position.z)};
            }
            extremes.sum += height;
            ++extremes.samples;
          }
        }
      }
      if (!extremes.valid())
      {
        extremes.min_height = 0.;
        extremes.max_height = 0.;
      }
      return extremes;
    }

    std::array<double, 3> vertexWorld(MapChunk const& chunk, int index)
    {
      auto const& position = chunk.mVertices[index];
      return {double(position.x), double(position.y), double(position.z)};
    }

    void collectChunkSpikes(TileScan& tile, ChunkHeights& chunk, double threshold, ScanResult& scan)
    {
      auto* map_chunk = chunk.chunk;
      if (!map_chunk) return;
      // Outer 9x9 grid: orthogonal neighbours inside the same chunk.
      for (int row = 0; row < heightAuditOuterGrid; ++row)
      {
        for (int column = 0; column < heightAuditOuterGrid; ++column)
        {
          std::array<double, 4> neighbours{};
          int count = 0;
          auto push = [&](int r, int c) {
            if (r < 0 || c < 0 || r >= heightAuditOuterGrid || c >= heightAuditOuterGrid) return;
            neighbours[std::size_t(count++)] = double(map_chunk->mVertices[outerHeightVertexIndex(r, c)].y);
          };
          push(row - 1, column);
          push(row + 1, column);
          push(row, column - 1);
          push(row, column + 1);
          int const index = outerHeightVertexIndex(row, column);
          double const height = double(map_chunk->mVertices[index].y);
          if (!isHeightSpike(height, neighbours.data(), std::size_t(count), threshold)) continue;
          ++chunk.spike_count;
          ++scan.spike_count;
          if (scan.spikes.size() >= maxSpikeRecords)
          {
            scan.spikes_truncated = true;
            continue;
          }
          scan.spikes.push_back(SpikeRecord{tile.coordinate, chunk.x, chunk.z, false, row, column, height,
                                            neighbourMean(neighbours.data(), std::size_t(count)),
                                            spikeDeviation(height, neighbours.data(), std::size_t(count)),
                                            vertexWorld(*map_chunk, index)});
        }
      }
      // Inner 8x8 grid: each inner vertex sits between four outer corners.
      for (int row = 0; row < heightAuditInnerGrid; ++row)
      {
        for (int column = 0; column < heightAuditInnerGrid; ++column)
        {
          std::array<double, 4> neighbours{
              double(map_chunk->mVertices[outerHeightVertexIndex(row, column)].y),
              double(map_chunk->mVertices[outerHeightVertexIndex(row, column + 1)].y),
              double(map_chunk->mVertices[outerHeightVertexIndex(row + 1, column)].y),
              double(map_chunk->mVertices[outerHeightVertexIndex(row + 1, column + 1)].y)};
          int const index = innerHeightVertexIndex(row, column);
          double const height = double(map_chunk->mVertices[index].y);
          if (!isHeightSpike(height, neighbours.data(), neighbours.size(), threshold)) continue;
          ++chunk.spike_count;
          ++scan.spike_count;
          if (scan.spikes.size() >= maxSpikeRecords)
          {
            scan.spikes_truncated = true;
            continue;
          }
          scan.spikes.push_back(SpikeRecord{tile.coordinate, chunk.x, chunk.z, true, row, column, height,
                                            neighbourMean(neighbours.data(), neighbours.size()),
                                            spikeDeviation(height, neighbours.data(), neighbours.size()),
                                            vertexWorld(*map_chunk, index)});
        }
      }
    }

    void collectSeam(ScanResult& scan, TileScan& tile_a, ChunkHeights& chunk_a, int neighbour_tile_x,
                     int neighbour_tile_z, int chunk_b_x, int chunk_b_z, Edge edge, double threshold)
    {
      TileScan* tile_b = nullptr;
      for (auto& candidate : scan.tiles)
      {
        if (candidate.coordinate.x == neighbour_tile_x && candidate.coordinate.z == neighbour_tile_z)
        {
          tile_b = &candidate;
          break;
        }
      }
      if (!tile_b) return;
      auto& chunk_b = tile_b->chunks[std::size_t(chunk_b_z * heightAuditChunksPerTile + chunk_b_x)];
      if (!chunk_b.chunk) return;

      auto const& edge_a = chunk_a.edges[std::size_t(static_cast<int>(edge))];
      auto const& edge_b = chunk_b.edges[std::size_t(static_cast<int>(oppositeEdge(edge)))];
      double const max_delta = seamMaxDelta(edge_a, edge_b);
      if (!isHeightSeam(max_delta, threshold)) return;

      SeamRecord record;
      record.tile_a = tile_a.coordinate;
      record.tile_b = tile_b->coordinate;
      record.chunk_a_x = chunk_a.x;
      record.chunk_a_z = chunk_a.z;
      record.chunk_b_x = chunk_b_x;
      record.chunk_b_z = chunk_b_z;
      record.edge = edge;
      record.max_delta = max_delta;

      auto const edge_indices = heightAuditEdgeVertices(edge);
      int first = heightAuditOuterGrid;
      int last = -1;
      int worst = 0;
      double worst_delta = -1.;
      for (int along = 0; along < heightAuditOuterGrid; ++along)
      {
        double const delta = seamVertexDelta(edge_a[std::size_t(along)], edge_b[std::size_t(along)]);
        if (delta > threshold)
        {
          first = std::min(first, along);
          last = std::max(last, along);
          ++record.vertices_over_threshold;
        }
        if (delta > worst_delta)
        {
          worst_delta = delta;
          worst = along;
        }
      }
      if (last < first)
      {
        first = last = worst;
        record.vertices_over_threshold = 1;
      }
      record.first_along = first;
      record.last_along = last;
      record.worst_along = worst;

      auto const& vertex_a = chunk_a.chunk->mVertices[edge_indices[std::size_t(worst)]];
      auto const& vertex_b = chunk_b.chunk->mVertices[heightAuditEdgeVertices(oppositeEdge(edge))[std::size_t(worst)]];
      record.world_pos = {(double(vertex_a.x) + double(vertex_b.x)) * .5,
                          (double(vertex_a.y) + double(vertex_b.y)) * .5,
                          (double(vertex_a.z) + double(vertex_b.z)) * .5};
      auto const& from = chunk_a.chunk->mVertices[edge_indices[std::size_t(first)]];
      auto const& to = chunk_a.chunk->mVertices[edge_indices[std::size_t(last)]];
      record.world_from = {double(from.x), double(from.y), double(from.z)};
      record.world_to = {double(to.x), double(to.y), double(to.z)};
      scan.seams.push_back(record);
    }

    std::vector<TileCoord> readInspectTiles(QJsonObject const& args)
    {
      auto const value = args.value(QString::fromLatin1("tiles"));
      if (!value.isArray()) fail(QString::fromLatin1("tiles must be an array of 1 to 4 [x,z] tile indices."));
      auto const list = value.toArray();
      if (list.isEmpty() || list.size() > heightAuditMaxInspectTiles)
        fail(QString::fromLatin1("tiles must contain 1 to 4 [x,z] tile indices."));
      std::vector<TileCoord> tiles;
      std::set<std::pair<int, int>> seen;
      for (auto const& entry : list)
      {
        auto const pair = entry.toArray();
        if (pair.size() != 2) fail(QString::fromLatin1("Each tiles entry must be an [x,z] tile index."));
        TileCoord coordinate{tileCoordinate(pair.at(0), "tile x"), tileCoordinate(pair.at(1), "tile z")};
        if (!seen.emplace(coordinate.x, coordinate.z).second)
          fail(QString::fromLatin1("Tile %1 is listed twice.").arg(tileLabel(coordinate)));
        tiles.push_back(coordinate);
      }
      return tiles;
    }

    std::vector<TileCoord> readOverlayTiles(QJsonObject const& args)
    {
      auto const value = args.value(QString::fromLatin1("tiles"));
      if (!value.isArray()) fail(QString::fromLatin1("tiles must be [min_x,min_z,max_x,max_z], inclusive."));
      auto const bounds = value.toArray();
      if (bounds.size() != 4) fail(QString::fromLatin1("tiles must be [min_x,min_z,max_x,max_z], inclusive."));
      int const min_x = tileCoordinate(bounds.at(0), "min tile x");
      int const min_z = tileCoordinate(bounds.at(1), "min tile z");
      int const max_x = tileCoordinate(bounds.at(2), "max tile x");
      int const max_z = tileCoordinate(bounds.at(3), "max tile z");
      if (max_x < min_x || max_z < min_z) fail(QString::fromLatin1("Tile bounds are reversed."));
      int const columns = max_x - min_x + 1;
      int const rows = max_z - min_z + 1;
      if (columns > heightAuditMaxOverlayTiles || rows > heightAuditMaxOverlayTiles)
        fail(QString::fromLatin1("A height overlay covers at most 4 by 4 resident ADTs."));
      std::vector<TileCoord> tiles;
      tiles.reserve(std::size_t(columns) * std::size_t(rows));
      for (int z = min_z; z <= max_z; ++z)
        for (int x = min_x; x <= max_x; ++x)
          tiles.push_back(TileCoord{x, z});
      return tiles;
    }

    ScanResult scanTiles(World& world, std::vector<TileCoord> const& tiles, double seam_threshold,
                         double spike_threshold, bool collect_spikes)
    {
      ScanResult scan;
      scan.tiles.reserve(tiles.size());
      for (auto const& coordinate : tiles)
      {
        TileScan tile;
        tile.coordinate = coordinate;
        tile.tile = &residentTile(world, coordinate);
        for (int chunk_z = 0; chunk_z < heightAuditChunksPerTile; ++chunk_z)
        {
          for (int chunk_x = 0; chunk_x < heightAuditChunksPerTile; ++chunk_x)
          {
            auto* chunk = tile.tile->getChunk(unsigned(chunk_x), unsigned(chunk_z));
            if (!chunk)
              fail(QString::fromLatin1("Chunk (%1, %2) of ADT %3 is unavailable.")
                       .arg(chunk_x).arg(chunk_z).arg(tileLabel(coordinate)));
            readChunkHeights(tile.chunks[std::size_t(chunk_z * heightAuditChunksPerTile + chunk_x)], *chunk,
                             chunk_x, chunk_z);
          }
        }
        finishTileScan(tile);
        scan.tiles.push_back(std::move(tile));
      }

      // Height seams: compare every east and south chunk edge with the facing
      // edge of the next chunk, including the first chunk of the next requested
      // ADT, so both chunk and tile borders are covered exactly once.
      for (auto& tile : scan.tiles)
      {
        for (int chunk_z = 0; chunk_z < heightAuditChunksPerTile; ++chunk_z)
        {
          for (int chunk_x = 0; chunk_x < heightAuditChunksPerTile; ++chunk_x)
          {
            auto& chunk = tile.chunks[std::size_t(chunk_z * heightAuditChunksPerTile + chunk_x)];
            if (!chunk.chunk) continue;
            if (chunk_x + 1 < heightAuditChunksPerTile)
              collectSeam(scan, tile, chunk, tile.coordinate.x, tile.coordinate.z, chunk_x + 1, chunk_z,
                          Edge::east, seam_threshold);
            else
              collectSeam(scan, tile, chunk, tile.coordinate.x + 1, tile.coordinate.z, 0, chunk_z,
                          Edge::east, seam_threshold);
            if (chunk_z + 1 < heightAuditChunksPerTile)
              collectSeam(scan, tile, chunk, tile.coordinate.x, tile.coordinate.z, chunk_x, chunk_z + 1,
                          Edge::south, seam_threshold);
            else
              collectSeam(scan, tile, chunk, tile.coordinate.x, tile.coordinate.z + 1, chunk_x, 0,
                          Edge::south, seam_threshold);
          }
        }
      }

      if (collect_spikes)
      {
        for (auto& tile : scan.tiles)
          for (auto& chunk : tile.chunks)
            if (chunk.chunk) collectChunkSpikes(tile, chunk, spike_threshold, scan);
      }
      return scan;
    }

    struct Summary
    {
      int hole_chunks = 0;
      int impass_chunks = 0;
      int empty_layer_chunks = 0;
    };

    Summary summarize(ScanResult const& scan)
    {
      Summary summary;
      for (auto const& tile : scan.tiles)
      {
        summary.hole_chunks += tile.hole_chunks;
        summary.impass_chunks += tile.impass_chunks;
        summary.empty_layer_chunks += tile.empty_layer_chunks;
      }
      return summary;
    }

    void addWarning(QStringList& warnings, QString const& message)
    {
      if (warnings.size() >= int(maxWarnings)) return;
      if (!warnings.contains(message)) warnings.append(message);
    }

    QJsonArray warningsJson(QStringList const& warnings)
    {
      QJsonArray result;
      for (auto const& warning : warnings) result.append(warning);
      return result;
    }

    QJsonObject chunkJson(ChunkHeights const& chunk)
    {
      QJsonObject result{{QString::fromLatin1("chunk"), pairJson(chunk.x, chunk.z)},
                         {QString::fromLatin1("world_origin"),
                          QJsonArray{double(chunk.chunk->xbase), double(chunk.chunk->zbase)}},
                         {QString::fromLatin1("min_height"), chunk.stats.min},
                         {QString::fromLatin1("max_height"), chunk.stats.max},
                         {QString::fromLatin1("mean_height"), chunk.stats.mean},
                         {QString::fromLatin1("holes"), chunk.holes},
                         {QString::fromLatin1("impass"), chunk.impass},
                         {QString::fromLatin1("empty_layers"), chunk.empty_layers},
                         {QString::fromLatin1("spike_count"), chunk.spike_count}};
      return result;
    }

    QJsonObject tileJson(TileScan const& tile)
    {
      QJsonArray chunks;
      for (auto const& chunk : tile.chunks)
        if (chunk.chunk) chunks.append(chunkJson(chunk));
      QJsonObject result{{QString::fromLatin1("tile"), pairJson(tile.coordinate.x, tile.coordinate.z)},
                         {QString::fromLatin1("world_origin"),
                          QJsonArray{double(tile.tile->xbase), double(tile.tile->zbase)}},
                         {QString::fromLatin1("min_height"), tile.stats.min},
                         {QString::fromLatin1("max_height"), tile.stats.max},
                         {QString::fromLatin1("mean_height"), tile.stats.mean},
                         {QString::fromLatin1("chunk_count"), int(chunks.size())},
                         {QString::fromLatin1("hole_chunks"), tile.hole_chunks},
                         {QString::fromLatin1("impass_chunks"), tile.impass_chunks},
                         {QString::fromLatin1("empty_layer_chunks"), tile.empty_layer_chunks},
                         {QString::fromLatin1("chunks"), chunks}};
      return result;
    }

    QJsonObject seamJson(SeamRecord const& seam)
    {
      QJsonObject result{{QString::fromLatin1("tile_a"), pairJson(seam.tile_a.x, seam.tile_a.z)},
                         {QString::fromLatin1("chunk_a"), pairJson(seam.chunk_a_x, seam.chunk_a_z)},
                         {QString::fromLatin1("tile_b"), pairJson(seam.tile_b.x, seam.tile_b.z)},
                         {QString::fromLatin1("chunk_b"), pairJson(seam.chunk_b_x, seam.chunk_b_z)},
                         {QString::fromLatin1("edge"), edgeName(seam.edge)},
                         {QString::fromLatin1("max_delta"), seam.max_delta},
                         {QString::fromLatin1("vertices_over_threshold"), seam.vertices_over_threshold},
                         {QString::fromLatin1("world_pos"), worldJson(seam.world_pos)}};
      return result;
    }

    QJsonObject spikeJson(SpikeRecord const& spike)
    {
      return {{QString::fromLatin1("tile"), pairJson(spike.tile.x, spike.tile.z)},
              {QString::fromLatin1("chunk"), pairJson(spike.chunk_x, spike.chunk_z)},
              {QString::fromLatin1("grid"), pairJson(spike.row, spike.column)},
              {QString::fromLatin1("inner"), spike.inner},
              {QString::fromLatin1("height"), spike.height},
              {QString::fromLatin1("neighbour_mean"), spike.neighbour_mean},
              {QString::fromLatin1("delta"), spike.delta},
              {QString::fromLatin1("world_pos"), worldJson(spike.world_pos)}};
    }

    QJsonArray holeChunkList(ScanResult const& scan)
    {
      QJsonArray result;
      for (auto const& tile : scan.tiles)
      {
        for (auto const& chunk : tile.chunks)
        {
          if (!chunk.chunk || chunk.holes <= 0) continue;
          if (result.size() >= int(maxHoleListRecords)) return result;
          result.append(QJsonObject{{QString::fromLatin1("tile"), pairJson(tile.coordinate.x, tile.coordinate.z)},
                                    {QString::fromLatin1("chunk"), pairJson(chunk.x, chunk.z)},
                                    {QString::fromLatin1("holes"), chunk.holes},
                                    {QString::fromLatin1("impass"), chunk.impass}});
        }
      }
      return result;
    }

    // -----------------------------------------------------------------------
    // Commands
    // -----------------------------------------------------------------------
    QJsonObject inspectHeightmap(MapView& view, QJsonObject const& args)
    {
      auto* world = view.getWorld();
      if (!world) fail(QString::fromLatin1("The map has no world."));
      auto const tiles = readInspectTiles(args);
      double const seam_threshold =
          readNumber(args, QString::fromLatin1("seam_threshold"), defaultSeamThreshold, 0., maxHeightBound);
      double const spike_threshold =
          readNumber(args, QString::fromLatin1("spike_threshold"), defaultSpikeThreshold, 0., maxHeightBound);

      auto scan = scanTiles(*world, tiles, seam_threshold, spike_threshold, true);
      auto const extremes = overallExtremes(scan);
      auto const summary = summarize(scan);

      QJsonArray tile_json;
      for (auto const& tile : scan.tiles) tile_json.append(tileJson(tile));
      QJsonArray seam_json;
      for (auto const& seam : scan.seams)
      {
        if (seam_json.size() >= int(maxSeamJsonRecords)) break;
        seam_json.append(seamJson(seam));
      }
      QJsonArray spike_json;
      for (auto const& spike : scan.spikes)
      {
        if (spike_json.size() >= int(maxSpikeJsonRecords)) break;
        spike_json.append(spikeJson(spike));
      }

      int min_tile_x = tiles.front().x, max_tile_x = tiles.front().x;
      int min_tile_z = tiles.front().z, max_tile_z = tiles.front().z;
      for (auto const& tile : tiles)
      {
        min_tile_x = std::min(min_tile_x, tile.x);
        max_tile_x = std::max(max_tile_x, tile.x);
        min_tile_z = std::min(min_tile_z, tile.z);
        max_tile_z = std::max(max_tile_z, tile.z);
      }

      if (scan.spikes_truncated)
        addWarning(scan.warnings,
                   QString::fromLatin1("spikes is truncated to %1 entries; spike_count reports every spike.")
                       .arg(maxSpikeJsonRecords));
      if (scan.seams.size() > maxSeamJsonRecords)
        addWarning(scan.warnings,
                   QString::fromLatin1("seam_gaps is truncated to %1 entries; seam_count reports every seam.")
                       .arg(maxSeamJsonRecords));
      if (summary.empty_layer_chunks > 0)
        addWarning(scan.warnings,
                   QString::fromLatin1("%1 chunk(s) have no texture layers; their heightmap is still audited.")
                       .arg(summary.empty_layer_chunks));

      QJsonObject result;
      result[QString::fromLatin1("map")] = QString::fromStdString(world->basename);
      result[QString::fromLatin1("source")] = QString::fromLatin1("heightmap_inspection");
      result[QString::fromLatin1("tile_bounds")] =
          QJsonArray{min_tile_x, min_tile_z, max_tile_x, max_tile_z};
      result[QString::fromLatin1("world_bounds")] =
          QJsonArray{heightAuditTileOrigin(min_tile_x), heightAuditTileOrigin(min_tile_z),
                     heightAuditTileOrigin(max_tile_x + 1), heightAuditTileOrigin(max_tile_z + 1)};
      result[QString::fromLatin1("seam_threshold")] = seam_threshold;
      result[QString::fromLatin1("spike_threshold")] = spike_threshold;
      result[QString::fromLatin1("min_height")] = extremes.min_height;
      result[QString::fromLatin1("max_height")] = extremes.max_height;
      result[QString::fromLatin1("mean_height")] = extremes.mean();
      result[QString::fromLatin1("height_span")] = extremes.span();
      result[QString::fromLatin1("seam_count")] = int(scan.seams.size());
      result[QString::fromLatin1("seam_scope")] = QString::fromLatin1("requested_tiles");
      result[QString::fromLatin1("spike_count")] = scan.spike_count;
      result[QString::fromLatin1("hole_chunks")] = summary.hole_chunks;
      result[QString::fromLatin1("impass_chunks")] = summary.impass_chunks;
      result[QString::fromLatin1("empty_layer_chunks")] = summary.empty_layer_chunks;
      result[QString::fromLatin1("tile_count")] = int(scan.tiles.size());
      result[QString::fromLatin1("tiles")] = tile_json;
      result[QString::fromLatin1("seam_gaps")] = seam_json;
      result[QString::fromLatin1("spikes")] = spike_json;
      result[QString::fromLatin1("hole_chunk_list")] = holeChunkList(scan);
      result[QString::fromLatin1("warnings")] = warningsJson(scan.warnings);
      return result;
    }

    // -----------------------------------------------------------------------
    // Overlay renderer
    // -----------------------------------------------------------------------
    struct RenderChunk
    {
      MapChunk* chunk = nullptr;
      std::array<bool, cellsPerChunk * cellsPerChunk> hole_cells{};
      bool impass = false;
    };

    struct OverlayGrid
    {
      int min_tile_x = 0;
      int min_tile_z = 0;
      int columns = 0;
      int rows = 0;
      int chunk_columns = 0;
      int chunk_rows = 0;
      std::vector<RenderChunk> chunks;
    };

    OverlayGrid buildOverlayGrid(World& world, std::vector<TileCoord> const& tiles)
    {
      OverlayGrid grid;
      grid.min_tile_x = tiles.front().x;
      grid.min_tile_z = tiles.front().z;
      int max_tile_x = tiles.front().x;
      int max_tile_z = tiles.front().z;
      for (auto const& tile : tiles)
      {
        grid.min_tile_x = std::min(grid.min_tile_x, tile.x);
        grid.min_tile_z = std::min(grid.min_tile_z, tile.z);
        max_tile_x = std::max(max_tile_x, tile.x);
        max_tile_z = std::max(max_tile_z, tile.z);
      }
      grid.columns = max_tile_x - grid.min_tile_x + 1;
      grid.rows = max_tile_z - grid.min_tile_z + 1;
      grid.chunk_columns = grid.columns * heightAuditChunksPerTile;
      grid.chunk_rows = grid.rows * heightAuditChunksPerTile;
      grid.chunks.resize(std::size_t(grid.chunk_columns) * std::size_t(grid.chunk_rows));
      for (int tile_z = 0; tile_z < grid.rows; ++tile_z)
      {
        for (int tile_x = 0; tile_x < grid.columns; ++tile_x)
        {
          TileCoord coordinate{grid.min_tile_x + tile_x, grid.min_tile_z + tile_z};
          auto& tile = residentTile(world, coordinate);
          for (int chunk_z = 0; chunk_z < heightAuditChunksPerTile; ++chunk_z)
          {
            for (int chunk_x = 0; chunk_x < heightAuditChunksPerTile; ++chunk_x)
            {
              auto* chunk = tile.getChunk(unsigned(chunk_x), unsigned(chunk_z));
              if (!chunk)
                fail(QString::fromLatin1("Chunk (%1, %2) of ADT %3 is unavailable.")
                         .arg(chunk_x).arg(chunk_z).arg(tileLabel(coordinate)));
              RenderChunk render_chunk;
              render_chunk.chunk = chunk;
              auto const holes = chunk->getHighResHoleMask();
              for (int cell = 0; cell < int(cellsPerChunk * cellsPerChunk); ++cell)
                render_chunk.hole_cells[std::size_t(cell)] = ((holes >> cell) & 1) != 0;
              render_chunk.impass = chunk->header_flags.flags.impass != 0;
              int const chunk_column = tile_x * heightAuditChunksPerTile + chunk_x;
              int const chunk_row = tile_z * heightAuditChunksPerTile + chunk_z;
              grid.chunks[std::size_t(chunk_row * grid.chunk_columns + chunk_column)] = render_chunk;
            }
          }
        }
      }
      return grid;
    }

    QRgb qrgb(std::array<std::uint8_t, 4> const& color)
    {
      return qRgba(int(color[0]), int(color[1]), int(color[2]), int(color[3]));
    }

    QRgb darken(QRgb color, double factor)
    {
      return qRgba(int(std::lround(double(qRed(color)) * factor)),
                   int(std::lround(double(qGreen(color)) * factor)),
                   int(std::lround(double(qBlue(color)) * factor)), qAlpha(color));
    }

    QRgb blend(QRgb base, QRgb overlay, double amount)
    {
      double const t = std::clamp(amount, 0., 1.);
      auto mix = [t](int a, int b) { return int(std::lround(double(a) * (1. - t) + double(b) * t)); };
      return qRgba(mix(qRed(base), qRed(overlay)), mix(qGreen(base), qGreen(overlay)),
                   mix(qBlue(base), qBlue(overlay)), 255);
    }

    double luminance(QRgb color)
    {
      return .2126 * double(qRed(color)) + .7152 * double(qGreen(color)) + .0722 * double(qBlue(color));
    }

    struct OverlayFrame
    {
      double min_world_x = 0.;
      double min_world_z = 0.;
      double world_width = 0.;
      double world_height = 0.;
      int width = 0;
      int height = 0;

      [[nodiscard]] double pixelX(double world_x) const
      {
        return (world_x - min_world_x) / world_width * double(width);
      }

      [[nodiscard]] double pixelZ(double world_z) const
      {
        return (world_z - min_world_z) / world_height * double(height);
      }
    };

    void drawChunkGrid(QPainter& painter, OverlayFrame const& frame, OverlayGrid const& grid, QFont const& label_font)
    {
      QColor const chunk_color = colorFromHex("#0f172a");
      QPen chunk_pen(chunk_color);
      chunk_pen.setWidthF(1.);
      chunk_pen.setCosmetic(true);
      painter.setPen(chunk_pen);
      for (int column = 1; column < grid.chunk_columns; ++column)
      {
        double const x = frame.pixelX(heightAuditChunkOrigin(grid.min_tile_x, column));
        painter.drawLine(QPointF(x, 0.), QPointF(x, double(frame.height)));
      }
      for (int row = 1; row < grid.chunk_rows; ++row)
      {
        double const z = frame.pixelZ(heightAuditChunkOrigin(grid.min_tile_z, row));
        painter.drawLine(QPointF(0., z), QPointF(double(frame.width), z));
      }

      // ADT borders get a dark shadow plus a light core so they stay visible on
      // both dark water and bright snow.
      QPen shadow_pen(colorFromHex("#0f172a"));
      shadow_pen.setWidthF(3.);
      QPen core_pen(colorFromHex("#f8fafc"));
      core_pen.setWidthF(1.3);
      for (int column = 0; column <= grid.columns; ++column)
      {
        double const x = frame.pixelX(heightAuditTileOrigin(grid.min_tile_x + column));
        painter.setPen(shadow_pen);
        painter.drawLine(QPointF(x, 0.), QPointF(x, double(frame.height)));
        painter.setPen(core_pen);
        painter.drawLine(QPointF(x, 0.), QPointF(x, double(frame.height)));
      }
      for (int row = 0; row <= grid.rows; ++row)
      {
        double const z = frame.pixelZ(heightAuditTileOrigin(grid.min_tile_z + row));
        painter.setPen(shadow_pen);
        painter.drawLine(QPointF(0., z), QPointF(double(frame.width), z));
        painter.setPen(core_pen);
        painter.drawLine(QPointF(0., z), QPointF(double(frame.width), z));
      }

      // Tile indices in the top-right corner of every ADT, when they fit. The
      // top-left corner is reserved for the elevation badge.
      QFontMetrics const metrics(label_font);
      painter.setFont(label_font);
      for (int row = 0; row < grid.rows; ++row)
      {
        for (int column = 0; column < grid.columns; ++column)
        {
          double const left = frame.pixelX(heightAuditTileOrigin(grid.min_tile_x + column));
          double const top = frame.pixelZ(heightAuditTileOrigin(grid.min_tile_z + row));
          double const right = frame.pixelX(heightAuditTileOrigin(grid.min_tile_x + column + 1));
          if (right - left < 70. || frame.height < 60) continue;
          QString const label = QString::fromLatin1("ADT %1,%2")
                                    .arg(grid.min_tile_x + column)
                                    .arg(grid.min_tile_z + row);
          double const width = double(metrics.horizontalAdvance(label) + 8.);
          QRectF const backdrop(right - 4. - width, top + 4., width,
                                double(metrics.height() + 4.));
          painter.fillRect(backdrop, QColor(15, 23, 42, 170));
          painter.setPen(QColor(226, 232, 240, 235));
          painter.drawText(QPointF(backdrop.left() + 4., backdrop.top() + double(metrics.ascent()) + 2.), label);
        }
      }
    }

    void drawSeams(QPainter& painter, OverlayFrame const& frame, std::vector<SeamRecord> const& seams)
    {
      if (seams.empty()) return;
      painter.setRenderHint(QPainter::Antialiasing, true);
      QPen seam_pen(QColor(255, 43, 43, 235));
      seam_pen.setWidthF(2.4);
      seam_pen.setCapStyle(Qt::RoundCap);
      painter.setPen(seam_pen);
      for (auto const& seam : seams)
      {
        QPointF const from(frame.pixelX(seam.world_from[0]), frame.pixelZ(seam.world_from[2]));
        QPointF const to(frame.pixelX(seam.world_to[0]), frame.pixelZ(seam.world_to[2]));
        if (std::abs(from.x() - to.x()) + std::abs(from.y() - to.y()) < 1.)
        {
          painter.setBrush(QColor(255, 43, 43, 235));
          painter.drawEllipse(from, 2.6, 2.6);
          painter.setBrush(Qt::NoBrush);
        }
        else
          painter.drawLine(from, to);
      }
      painter.setRenderHint(QPainter::Antialiasing, false);
    }

    void drawLegend(QPainter& painter, OverlayFrame const& frame, HeightExtremes const& extremes,
                    bool contours, double contour_step, bool highlight_holes, bool highlight_seams,
                    int seam_count, Summary const& summary, int font_px)
    {
      QFont const title_font = scaledFont(font_px, true);
      QFont const text_font = scaledFont(font_px);
      QFontMetrics const title_metrics(title_font);
      QFontMetrics const text_metrics(text_font);

      double const span = extremes.span();
      QString const subtitle =
          contours && span > 0. ? QString::fromLatin1("contours %1").arg(contour_step, 0, 'g', 6) : QString();
      int const subtitle_height = subtitle.isEmpty() ? 0 : text_metrics.height() + 2;
      int const min_side = std::min(frame.width, frame.height);
      int const pad = std::max(5, min_side / 80);
      int const bar_height = std::clamp(int(double(min_side) * .42), 56, 240);
      int const bar_width = std::max(9, font_px);
      int const gap = std::max(5, font_px / 2);
      int const tick_column = std::max(text_metrics.horizontalAdvance(QString::fromLatin1("-00000.0")),
                                       text_metrics.horizontalAdvance(QString::fromLatin1("00000.0")))
                            + gap;
      int const swatch_height = text_metrics.height() + 2;
      int const swatch_rows = (highlight_holes ? 2 : 0) + (highlight_seams ? 1 : 0);
      int legend_width = pad * 2 + bar_width + gap + tick_column;
      int legend_height = pad * 2 + title_metrics.height() + subtitle_height + 4 + bar_height
                        + (swatch_rows > 0 ? 6 + swatch_rows * swatch_height : 0);
      legend_width = std::min(legend_width, frame.width - 2 * pad);
      legend_height = std::min(legend_height, frame.height - 2 * pad);
      if (legend_width < bar_width + gap + 12 || legend_height < bar_height + title_metrics.height() + pad)
        return;

      QRectF const box(double(frame.width - pad - legend_width), double(frame.height - pad - legend_height),
                       double(legend_width), double(legend_height));
      painter.setPen(QPen(QColor(148, 163, 184, 170), 1.));
      painter.setBrush(QColor(15, 23, 42, 205));
      painter.drawRoundedRect(box, 4., 4.);
      painter.setBrush(Qt::NoBrush);

      painter.setFont(title_font);
      painter.setPen(QColor(226, 232, 240));
      painter.drawText(QPointF(box.left() + pad, box.top() + pad + double(title_metrics.ascent())),
                       QString::fromLatin1("ELEVATION"));
      if (!subtitle.isEmpty())
      {
        painter.setFont(text_font);
        painter.setPen(QColor(148, 163, 184));
        painter.drawText(QPointF(box.left() + pad,
                                 box.top() + pad + double(title_metrics.height()) + 2.
                                     + double(text_metrics.ascent())),
                         subtitle);
      }

      double const bar_left = box.left() + pad;
      double const bar_top = box.top() + pad + title_metrics.height() + subtitle_height + 4.;
      double const bar_bottom = bar_top + bar_height;
      QRectF const bar_rect(bar_left, bar_top, double(bar_width), double(bar_height));
      QLinearGradient gradient(bar_rect.topLeft(), bar_rect.bottomLeft());
      for (int step = 0; step <= 16; ++step)
      {
        double const t = double(step) / 16.;
        auto const color = heightRampColor(t);
        gradient.setColorAt(t, QColor(int(color[0]), int(color[1]), int(color[2])));
      }
      painter.fillRect(bar_rect, gradient);
      painter.setPen(QPen(QColor(226, 232, 240, 200), 1.));
      painter.drawRect(bar_rect);

      painter.setFont(text_font);
      QColor const tick_color(226, 232, 240, 220);
      painter.setPen(tick_color);
      double const step = span > 0. ? niceTickStep(span, legendTargetTicks) : 0.;
      double const tick_x = bar_rect.right() + gap;
      if (step > 0.)
      {
        auto const ticks = tickValues(extremes.min_height, extremes.max_height, step);
        for (double value : ticks)
        {
          double const normalized = (value - extremes.min_height) / span;
          double const y = bar_bottom - normalized * double(bar_height);
          // The explicit max/min labels occupy the bar ends.
          if (y < bar_top + double(text_metrics.height())
              || y > bar_bottom - double(text_metrics.height()))
            continue;
          painter.drawLine(QPointF(bar_rect.right(), y), QPointF(bar_rect.right() + gap * .5, y));
          painter.drawText(QPointF(tick_x, y + double(text_metrics.ascent()) * .5),
                           QString::number(value, 'f', 1));
        }
      }
      painter.setPen(QColor(226, 232, 240));
      painter.drawText(QPointF(tick_x, bar_top + double(text_metrics.ascent())),
                       QString::fromLatin1("max %1").arg(extremes.max_height, 0, 'f', 1));
      painter.drawText(QPointF(tick_x, bar_bottom),
                       QString::fromLatin1("min %1").arg(extremes.min_height, 0, 'f', 1));

      double swatch_top = bar_bottom + 6.;
      if (swatch_top + double(swatch_rows * swatch_height) > box.bottom() - pad) return;
      auto draw_swatch = [&](QColor fill, QString const& label) {
        QRectF const swatch(box.left() + pad, swatch_top, double(bar_width), double(swatch_height - 2));
        painter.fillRect(swatch, fill);
        painter.setPen(tick_color);
        painter.drawText(QPointF(swatch.right() + gap, swatch_top + double(text_metrics.ascent())), label);
        swatch_top += double(swatch_height);
      };
      if (highlight_holes)
      {
        draw_swatch(colorFromHex("#000000"),
                    QString::fromLatin1("holes %1").arg(summary.hole_chunks));
        draw_swatch(colorFromHex("#ff00ff"),
                    QString::fromLatin1("impassable %1").arg(summary.impass_chunks));
      }
      if (highlight_seams)
      {
        QRectF const swatch(box.left() + pad, swatch_top, double(bar_width), double(swatch_height - 2));
        QPen pen(colorFromHex("#ff2b2b"));
        pen.setWidthF(2.);
        painter.setPen(pen);
        painter.drawLine(swatch.left(), swatch.center().y(), swatch.right(), swatch.center().y());
        painter.setPen(tick_color);
        painter.drawText(QPointF(swatch.right() + gap, swatch_top + double(text_metrics.ascent())),
                         QString::fromLatin1("seams %1").arg(seam_count));
      }
    }

    QImage renderOverlayImage(OverlayGrid const& grid, OverlayFrame const& frame, HeightExtremes const& extremes,
                              std::vector<SeamRecord> const& seams, Summary const& summary, bool contours,
                              bool highlight_holes, bool highlight_seams, double contour_step)
    {
      QImage image(frame.width, frame.height, QImage::Format_ARGB32);
      if (image.isNull()) fail(QString::fromLatin1("Could not allocate the height overlay image."));
      image.fill(QColor(15, 23, 42));

      bool const want_contours = contours && extremes.span() > 0. && contour_step > 0.;
      std::vector<float> heights;
      if (want_contours) heights.resize(std::size_t(frame.width) * std::size_t(frame.height), 0.f);

      int const chunk_columns = grid.chunk_columns;
      int const chunk_rows = grid.chunk_rows;
      double const min_world_x = frame.min_world_x;
      double const min_world_z = frame.min_world_z;

      for (int py = 0; py < frame.height; ++py)
      {
        auto* line = reinterpret_cast<QRgb*>(image.scanLine(py));
        double const world_z = min_world_z + (double(py) + .5) * frame.world_height / double(frame.height);
        int const chunk_row = std::clamp(int((world_z - min_world_z) / heightAuditChunkWorldSize), 0, chunk_rows - 1);
        double const chunk_row_origin = min_world_z + double(chunk_row) * heightAuditChunkWorldSize;
        double const v = (world_z - chunk_row_origin) / heightAuditCellWorldSize;
        int const cell_row = std::clamp(int(v), 0, heightAuditInnerGrid - 1);
        double const fz = std::clamp(v - double(cell_row), 0., 1.);
        for (int px = 0; px < frame.width; ++px)
        {
          double const world_x = min_world_x + (double(px) + .5) * frame.world_width / double(frame.width);
          int const chunk_column =
              std::clamp(int((world_x - min_world_x) / heightAuditChunkWorldSize), 0, chunk_columns - 1);
          auto const& render_chunk = grid.chunks[std::size_t(chunk_row * chunk_columns + chunk_column)];
          if (!render_chunk.chunk)
          {
            line[px] = qRgb(15, 23, 42);
            continue;
          }
          double const chunk_column_origin = min_world_x + double(chunk_column) * heightAuditChunkWorldSize;
          double const u = (world_x - chunk_column_origin) / heightAuditCellWorldSize;
          int const cell_column = std::clamp(int(u), 0, heightAuditInnerGrid - 1);
          double const fx = std::clamp(u - double(cell_column), 0., 1.);

          auto const& vertices = render_chunk.chunk->mVertices;
          double const h00 = double(vertices[outerHeightVertexIndex(cell_row, cell_column)].y);
          double const h01 = double(vertices[outerHeightVertexIndex(cell_row, cell_column + 1)].y);
          double const h10 = double(vertices[outerHeightVertexIndex(cell_row + 1, cell_column)].y);
          double const h11 = double(vertices[outerHeightVertexIndex(cell_row + 1, cell_column + 1)].y);
          double const height = h00 * (1. - fx) * (1. - fz) + h01 * fx * (1. - fz)
                              + h10 * (1. - fx) * fz + h11 * fx * fz;
          if (want_contours) heights[std::size_t(py) * std::size_t(frame.width) + std::size_t(px)] = float(height);

          QRgb color = qrgb(heightRampColor(normalizedHeight(height, extremes.min_height, extremes.max_height)));
          if (highlight_holes)
          {
            std::size_t const cell = std::size_t(cell_row * heightAuditInnerGrid + cell_column);
            bool const hole = render_chunk.hole_cells[cell];
            if (hole)
            {
              if (((px + py) & 7) < 2)
                color = qRgb(0, 0, 0);
              else
                color = darken(color, .55);
            }
            if (render_chunk.impass)
            {
              int const diagonal = ((px - py) % 8 + 8) % 8;
              if (diagonal < 2) color = blend(color, qRgb(255, 0, 255), .78);
            }
          }
          line[px] = color;
        }
      }

      if (want_contours)
      {
        float const step = float(contour_step);
        for (int py = 0; py + 1 < frame.height; ++py)
        {
          auto* line = reinterpret_cast<QRgb*>(image.scanLine(py));
          auto const* row = heights.data() + std::size_t(py) * std::size_t(frame.width);
          auto const* next_row = row + frame.width;
          for (int px = 0; px + 1 < frame.width; ++px)
          {
            float const h = row[px];
            bool const contour = std::floor(h / step) != std::floor(row[px + 1] / step)
                              || std::floor(h / step) != std::floor(next_row[px] / step);
            if (!contour) continue;
            QRgb const base = line[px];
            line[px] = luminance(base) > 140. ? qRgb(15, 23, 42) : qRgb(226, 232, 240);
          }
        }
      }

      QPainter painter(&image);
      painter.setRenderHint(QPainter::Antialiasing, false);
      painter.setRenderHint(QPainter::TextAntialiasing, true);
      int const font_px = std::clamp(std::min(frame.width, frame.height) / 44, 8, 15);
      drawChunkGrid(painter, frame, grid, scaledFont(std::max(7, font_px - 1)));

      if (highlight_seams) drawSeams(painter, frame, seams);

      // Title badge: map-independent elevation range for quick interpreting.
      QFont const title_font = scaledFont(font_px, true);
      QFont const text_font = scaledFont(font_px);
      QFontMetrics const title_metrics(title_font);
      QFontMetrics const text_metrics(text_font);
      QString const title = QString::fromLatin1("Height overlay");
      QString const subtitle = QString::fromLatin1("min %1   max %2   span %3")
                                   .arg(extremes.min_height, 0, 'f', 1)
                                   .arg(extremes.max_height, 0, 'f', 1)
                                   .arg(extremes.span(), 0, 'f', 1);
      int const badge_width = std::max(title_metrics.horizontalAdvance(title),
                                       text_metrics.horizontalAdvance(subtitle)) + 16;
      int const badge_height = title_metrics.height() + text_metrics.height() + 14;
      if (badge_width < frame.width / 2 && badge_height < frame.height / 2)
      {
        QRectF const badge(8., 8., double(badge_width), double(badge_height));
        painter.setPen(QPen(QColor(148, 163, 184, 150), 1.));
        painter.setBrush(QColor(15, 23, 42, 190));
        painter.drawRoundedRect(badge, 4., 4.);
        painter.setBrush(Qt::NoBrush);
        painter.setFont(title_font);
        painter.setPen(QColor(226, 232, 240));
        painter.drawText(QPointF(badge.left() + 8., badge.top() + 6. + double(title_metrics.ascent())), title);
        painter.setFont(text_font);
        painter.setPen(QColor(148, 163, 184));
        painter.drawText(QPointF(badge.left() + 8.,
                                 badge.top() + 10. + double(title_metrics.height()) + double(text_metrics.ascent())),
                         subtitle);
      }

      drawLegend(painter, frame, extremes, contours, contour_step, highlight_holes, highlight_seams,
                 int(seams.size()), summary, font_px);
      painter.end();
      return image;
    }

    QJsonObject renderHeightmapOverlay(MapView& view, QJsonObject const& args)
    {
      auto* world = view.getWorld();
      if (!world) fail(QString::fromLatin1("The map has no world."));
      auto const tiles = readOverlayTiles(args);
      int const max_size = readInteger(args, QString::fromLatin1("max_size"), defaultMaxSize, 128, 1024);
      bool const contours = readBoolean(args, QString::fromLatin1("contours"), true);
      bool const highlight_holes = readBoolean(args, QString::fromLatin1("highlight_holes"), true);
      bool const highlight_seams = readBoolean(args, QString::fromLatin1("highlight_seams"), true);
      double const seam_threshold =
          readNumber(args, QString::fromLatin1("seam_threshold"), defaultSeamThreshold, 0., maxHeightBound);

      auto scan = scanTiles(*world, tiles, seam_threshold, defaultSpikeThreshold, false);
      auto const extremes = overallExtremes(scan);
      auto const summary = summarize(scan);

      auto const grid = buildOverlayGrid(*world, tiles);
      OverlayFrame frame;
      frame.min_world_x = heightAuditTileOrigin(grid.min_tile_x);
      frame.min_world_z = heightAuditTileOrigin(grid.min_tile_z);
      frame.world_width = double(grid.columns) * heightAuditTileWorldSize;
      frame.world_height = double(grid.rows) * heightAuditTileWorldSize;
      auto const size = heightAuditImageSize(frame.world_width, frame.world_height, max_size);
      if (!size.valid()) fail(QString::fromLatin1("The overlay bounds are invalid."));
      frame.width = size.width;
      frame.height = size.height;

      double const contour_step = contours && extremes.span() > 0. ? niceTickStep(extremes.span(), contourTargetTicks) : 0.;
      auto const image = renderOverlayImage(grid, frame, extremes, scan.seams, summary, contours, highlight_holes,
                                            highlight_seams, contour_step);

      QByteArray png;
      QBuffer out(&png);
      if (!out.open(QIODevice::WriteOnly) || !image.save(&out, "PNG"))
        fail(QString::fromLatin1("Could not encode the height overlay image."));

      if (summary.empty_layer_chunks > 0)
        addWarning(scan.warnings,
                   QString::fromLatin1("%1 chunk(s) have no texture layers; heights are rendered as stored.")
                       .arg(summary.empty_layer_chunks));

      QJsonObject result;
      result[QString::fromLatin1("map")] = QString::fromStdString(world->basename);
      result[QString::fromLatin1("source")] = QString::fromLatin1("heightmap_overlay");
      result[QString::fromLatin1("tile_bounds")] =
          QJsonArray{grid.min_tile_x, grid.min_tile_z, grid.min_tile_x + grid.columns - 1,
                     grid.min_tile_z + grid.rows - 1};
      result[QString::fromLatin1("world_bounds")] =
          QJsonArray{frame.min_world_x, frame.min_world_z, frame.min_world_x + frame.world_width,
                     frame.min_world_z + frame.world_height};
      result[QString::fromLatin1("width")] = image.width();
      result[QString::fromLatin1("height")] = image.height();
      result[QString::fromLatin1("max_size")] = max_size;
      result[QString::fromLatin1("min_height")] = extremes.min_height;
      result[QString::fromLatin1("max_height")] = extremes.max_height;
      result[QString::fromLatin1("mean_height")] = extremes.mean();
      result[QString::fromLatin1("height_span")] = extremes.span();
      result[QString::fromLatin1("min_height_position")] = worldJson(extremes.min_position);
      result[QString::fromLatin1("max_height_position")] = worldJson(extremes.max_position);
      result[QString::fromLatin1("seam_threshold")] = seam_threshold;
      result[QString::fromLatin1("seam_count")] = int(scan.seams.size());
      result[QString::fromLatin1("hole_chunks")] = summary.hole_chunks;
      result[QString::fromLatin1("impass_chunks")] = summary.impass_chunks;
      result[QString::fromLatin1("empty_layer_chunks")] = summary.empty_layer_chunks;
      result[QString::fromLatin1("contours")] = contours;
      result[QString::fromLatin1("contour_step")] = contour_step;
      result[QString::fromLatin1("highlight_holes")] = highlight_holes;
      result[QString::fromLatin1("highlight_seams")] = highlight_seams;
      result[QString::fromLatin1("legend")] =
          QJsonObject{{QString::fromLatin1("ramp"), QString::fromLatin1("hypsometric")},
                      {QString::fromLatin1("min_height"), extremes.min_height},
                      {QString::fromLatin1("max_height"), extremes.max_height},
                      {QString::fromLatin1("contour_step"), contour_step}};
      result[QString::fromLatin1("warnings")] = warningsJson(scan.warnings);
      result[QString::fromLatin1("mimeType")] = QString::fromLatin1("image/png");
      result[QString::fromLatin1("data")] = QString::fromLatin1(png.toBase64());
      return result;
    }
  }

  QJsonObject heightAuditCommand(MapView& view, QString const& name, QJsonObject const& args)
  {
    if (name == QString::fromLatin1("inspect_heightmap")) return inspectHeightmap(view, args);
    if (name == QString::fromLatin1("render_heightmap_overlay")) return renderHeightmapOverlay(view, args);
    throw std::runtime_error("Unknown height audit command: " + name.toStdString());
  }
}
