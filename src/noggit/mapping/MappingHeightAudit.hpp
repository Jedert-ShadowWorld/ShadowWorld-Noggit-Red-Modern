// This file is part of Noggit3, licensed under GNU General Public License (version 3).
//
// Read-only terrain heightmap diagnostics: elevation audit and rendered elevation
// overlay.
//
// The header deliberately exposes the pure vertex-layout, height-statistics,
// hypsometric ramp, seam-delta, spike and image-size helpers without pulling in
// Qt, QtGui, OpenGL or the Noggit scene graph. tests/mapping_height_audit.cpp
// unit-tests those helpers, while MappingHeightAudit.cpp owns the Qt/QImage
// rendering and the MapChunk inspection. Only forward declarations are used for
// the Qt value types of the entry point so the test stays dependency free.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

class MapView;
class QJsonObject;
class QString;

namespace Noggit::Mapping
{
  // -------------------------------------------------------------------------
  // ADT terrain layout
  // -------------------------------------------------------------------------
  // A modern MapChunk stores 145 vertices: a 9x9 outer grid plus an 8x8 inner
  // grid. Rows are interleaved: one 9-vertex outer row is followed by one
  // 8-vertex inner row, so a row pair spans 17 slots. This matches
  // MapChunk::mVertices[mapbufsize], MapChunk::indexNoLoD() and
  // MapChunk::indexLoD().
  inline constexpr int heightAuditChunksPerTile = 16;
  inline constexpr int heightAuditOuterGrid = 9;
  inline constexpr int heightAuditInnerGrid = 8;
  inline constexpr int heightAuditVerticesPerRow = 17;
  inline constexpr int heightAuditVertexCount =
      heightAuditOuterGrid * heightAuditOuterGrid + heightAuditInnerGrid * heightAuditInnerGrid;
  static_assert(heightAuditVertexCount == 145, "A MapChunk stores 9*9 + 8*8 = 145 vertices.");

  // A square ADT covers 533.333... world units (TILESIZE). MapHeaders.h owns the
  // float constant; MappingHeightAudit.cpp static_asserts that both agree.
  inline constexpr double heightAuditTileWorldSize = 1600.0 / 3.0;
  inline constexpr double heightAuditChunkWorldSize = heightAuditTileWorldSize / heightAuditChunksPerTile;
  inline constexpr double heightAuditCellWorldSize = heightAuditChunkWorldSize / heightAuditInnerGrid;
  inline constexpr int heightAuditMaxMapTile = 63;
  inline constexpr int heightAuditMaxInspectTiles = 4;
  inline constexpr int heightAuditMaxOverlayTiles = 4;

  // Index of the outer (9x9) vertex at [row, column] inside one chunk. The world
  // Z axis grows with the row and the world X axis grows with the column.
  [[nodiscard]] constexpr int outerHeightVertexIndex(int row, int column) noexcept
  {
    return row * heightAuditVerticesPerRow + column;
  }

  // Index of the inner (8x8) vertex at [row, column] inside one chunk.
  [[nodiscard]] constexpr int innerHeightVertexIndex(int row, int column) noexcept
  {
    return row * heightAuditVerticesPerRow + heightAuditOuterGrid + column;
  }

  enum class ChunkEdge
  {
    north = 0,
    east = 1,
    south = 2,
    west = 3
  };

  // Outer edge vertices ordered north -> south (east/west) or west -> east
  // (north/south), which is always increasing pixel/world coordinate order.
  [[nodiscard]] constexpr std::array<int, heightAuditOuterGrid> heightAuditEdgeVertices(ChunkEdge edge) noexcept
  {
    std::array<int, heightAuditOuterGrid> indices{};
    for (int along = 0; along < heightAuditOuterGrid; ++along)
    {
      switch (edge)
      {
        case ChunkEdge::north: indices[std::size_t(along)] = outerHeightVertexIndex(0, along); break;
        case ChunkEdge::east: indices[std::size_t(along)] = outerHeightVertexIndex(along, heightAuditOuterGrid - 1); break;
        case ChunkEdge::south: indices[std::size_t(along)] = outerHeightVertexIndex(heightAuditOuterGrid - 1, along); break;
        case ChunkEdge::west: indices[std::size_t(along)] = outerHeightVertexIndex(along, 0); break;
      }
    }
    return indices;
  }

  // -------------------------------------------------------------------------
  // Height statistics
  // -------------------------------------------------------------------------
  struct HeightStats
  {
    double min = 0.;
    double max = 0.;
    double mean = 0.;
    std::size_t samples = 0;

    [[nodiscard]] bool valid() const noexcept { return samples > 0; }
    [[nodiscard]] double span() const noexcept { return valid() ? max - min : 0.; }
  };

  // Non-finite samples are skipped so a partially loaded chunk cannot poison the
  // statistics; an empty range returns valid() == false.
  inline HeightStats heightStats(double const* heights, std::size_t count)
  {
    HeightStats stats;
    double sum = 0.;
    for (std::size_t i = 0; i < count; ++i)
    {
      double const height = heights[i];
      if (!std::isfinite(height)) continue;
      if (stats.samples == 0)
        stats.min = stats.max = height;
      else
      {
        stats.min = std::min(stats.min, height);
        stats.max = std::max(stats.max, height);
      }
      sum += height;
      ++stats.samples;
    }
    if (stats.samples > 0) stats.mean = sum / static_cast<double>(stats.samples);
    return stats;
  }

  inline HeightStats heightStats(std::vector<double> const& heights)
  {
    return heightStats(heights.data(), heights.size());
  }

  template <std::size_t N>
  inline HeightStats heightStats(std::array<double, N> const& heights)
  {
    return heightStats(heights.data(), N);
  }

  // -------------------------------------------------------------------------
  // Hypsometric elevation ramp
  // -------------------------------------------------------------------------
  // Deep navy water basins, blue then teal slopes, green midlands, yellow
  // highlands, ochre and brown rock, snow at the highest elevations. RGB order,
  // alpha always 255. The output is deterministic so the rendered image can be
  // reproduced from the reported min/max heights.
  inline std::array<std::uint8_t, 4> heightRampColor(double normalized)
  {
    struct Stop
    {
      double t;
      std::uint8_t r;
      std::uint8_t g;
      std::uint8_t b;
    };
    constexpr std::array<Stop, 8> stops{{
      {0.00, 12, 35, 64},    // #0c2340 deep water
      {0.12, 21, 82, 121},   // #155279 deep blue
      {0.28, 31, 124, 107},  // #1f7c6b teal slope
      {0.45, 84, 158, 72},   // #549e48 green midland
      {0.60, 197, 194, 89},  // #c5c259 yellow highland
      {0.74, 188, 129, 63},  // #bc813f ochre
      {0.88, 116, 76, 51},   // #744c33 brown rock
      {1.00, 246, 246, 248}, // #f6f6f8 snow
    }};
    double const t = std::clamp(normalized, 0., 1.);
    for (std::size_t i = 0; i + 1 < stops.size(); ++i)
    {
      if (t > stops[i + 1].t) continue;
      double const span = stops[i + 1].t - stops[i].t;
      double const local = span > 0. ? (t - stops[i].t) / span : 0.;
      auto channel = [local](std::uint8_t a, std::uint8_t b) {
        return std::uint8_t(std::lround(double(a) + (double(b) - double(a)) * local));
      };
      return {channel(stops[i].r, stops[i + 1].r), channel(stops[i].g, stops[i + 1].g),
              channel(stops[i].b, stops[i + 1].b), std::uint8_t(255)};
    }
    return {stops.back().r, stops.back().g, stops.back().b, std::uint8_t(255)};
  }

  // Map a world height onto the 0..1 ramp. A flat span maps to the middle of the
  // ramp instead of dividing by zero.
  inline double normalizedHeight(double height, double min_height, double max_height) noexcept
  {
    if (!std::isfinite(height) || !std::isfinite(min_height) || !std::isfinite(max_height)
        || !(max_height > min_height))
      return .5;
    return std::clamp((height - min_height) / (max_height - min_height), 0., 1.);
  }

  // -------------------------------------------------------------------------
  // Seam detection
  // -------------------------------------------------------------------------
  // Absolute difference between two neighbouring edge heights. Missing
  // (non-finite) samples never count as a seam.
  inline double seamVertexDelta(double a, double b) noexcept
  {
    if (!std::isfinite(a) || !std::isfinite(b)) return 0.;
    return std::abs(a - b);
  }

  // Largest per-vertex difference between two chunk edges that face each other.
  // Both arrays hold the nine outer edge heights in increasing along-edge order.
  inline double seamMaxDelta(std::array<double, heightAuditOuterGrid> const& a,
                             std::array<double, heightAuditOuterGrid> const& b) noexcept
  {
    double delta = 0.;
    for (std::size_t i = 0; i < a.size(); ++i) delta = std::max(delta, seamVertexDelta(a[i], b[i]));
    return delta;
  }

  // A pair of edge vertices is a seam when it differs by STRICTLY more than the
  // threshold; an exact threshold match is not flagged.
  inline bool isHeightSeam(double max_delta, double threshold) noexcept
  {
    return std::isfinite(max_delta) && std::isfinite(threshold) && max_delta > threshold;
  }

  // -------------------------------------------------------------------------
  // Spike detection
  // -------------------------------------------------------------------------
  // Mean of the finite neighbour heights; 0 when no neighbour is available.
  inline double neighbourMean(double const* neighbours, std::size_t count) noexcept
  {
    double sum = 0.;
    std::size_t used = 0;
    for (std::size_t i = 0; i < count; ++i)
    {
      if (!std::isfinite(neighbours[i])) continue;
      sum += neighbours[i];
      ++used;
    }
    return used > 0 ? sum / static_cast<double>(used) : 0.;
  }

  // Distance of one vertex from the mean of its neighbours. A value that is
  // isolated by more than the spike threshold is a terrain spike.
  inline double spikeDeviation(double center, double const* neighbours, std::size_t count) noexcept
  {
    if (!std::isfinite(center) || count == 0) return 0.;
    bool has_neighbour = false;
    double const mean = neighbourMean(neighbours, count);
    for (std::size_t i = 0; i < count; ++i)
      if (std::isfinite(neighbours[i])) has_neighbour = true;
    if (!has_neighbour) return 0.;
    return std::abs(center - mean);
  }

  inline bool isHeightSpike(double center, double const* neighbours, std::size_t count,
                            double threshold) noexcept
  {
    return std::isfinite(threshold) && spikeDeviation(center, neighbours, count) > threshold;
  }

  // -------------------------------------------------------------------------
  // World geometry and image layout
  // -------------------------------------------------------------------------
  [[nodiscard]] constexpr double heightAuditTileOrigin(int tile) noexcept
  {
    return double(tile) * heightAuditTileWorldSize;
  }

  [[nodiscard]] constexpr double heightAuditChunkOrigin(int tile, int chunk) noexcept
  {
    return double(tile) * heightAuditTileWorldSize + double(chunk) * heightAuditChunkWorldSize;
  }

  struct ImageSize
  {
    int width = 0;
    int height = 0;

    [[nodiscard]] bool valid() const noexcept { return width > 0 && height > 0; }
  };

  // Fits an axis-aligned world rectangle into a square pixel budget while
  // preserving its aspect ratio. The largest side becomes max_size (rounded);
  // both sides stay at least one pixel.
  inline ImageSize heightAuditImageSize(double world_width, double world_height, int max_size)
  {
    if (!(world_width > 0.) || !(world_height > 0.) || max_size <= 0
        || !std::isfinite(world_width) || !std::isfinite(world_height))
      return {};
    double const scale = double(max_size) / std::max(world_width, world_height);
    int const width = std::max(1, int(std::lround(world_width * scale)));
    int const height = std::max(1, int(std::lround(world_height * scale)));
    return {width, height};
  }

  // `inspect_heightmap` and `render_heightmap_overlay` entry point. Both commands
  // are strictly read-only. Unknown names throw std::runtime_error like the other
  // mapping commands; the endpoint converts it into a JSON-RPC error.
  QJsonObject heightAuditCommand(MapView& view, QString const& name, QJsonObject const& args);
}
