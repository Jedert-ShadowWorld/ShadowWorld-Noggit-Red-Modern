// This file is part of Noggit3, licensed under GNU General Public License (version 3).
//
// P1 mapping diagnostics: visual masks and map overlay engine.
//
// The header intentionally exposes the pure helpers (world <-> image transform,
// 2D convex hull, nice axis ticks, mask threshold semantics and layer contact
// sheet layout/heat-map math) without pulling in Qt, QtWidgets, QtGui, OpenGL or
// the Noggit scene graph. tests/mapping_masks.cpp unit-tests those helpers, while
// MappingMasks.cpp owns the Qt/QImage rendering and the scene inspection. Only
// forward declarations are used for the Qt value types of the entry points so the
// tests stay dependency free.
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
  class SideView;

  // Axis aligned world rectangle mapped onto an image of `width` x `height`.
  // World X grows east and world Z grows south, exactly like the editor grid and
  // the `world_bounds` returned by get_minimap: [min_x, min_z, max_x, max_z].
  // The pixel transform matches renderRoadDraft():
  //   px = (x - min_x) * width  / (max_x - min_x)
  //   py = (z - min_z) * height / (max_z - min_z)
  struct MaskFrame
  {
    double min_x = 0.;
    double min_z = 0.;
    double max_x = 0.;
    double max_z = 0.;
    int width = 0;
    int height = 0;

    [[nodiscard]] bool valid() const noexcept
    {
      return width > 0 && height > 0 && std::isfinite(min_x) && std::isfinite(min_z)
          && std::isfinite(max_x) && std::isfinite(max_z) && max_x > min_x && max_z > min_z;
    }

    [[nodiscard]] double scale_x() const noexcept
    {
      return width > 0 && max_x > min_x ? double(width) / (max_x - min_x) : 0.;
    }

    [[nodiscard]] double scale_z() const noexcept
    {
      return height > 0 && max_z > min_z ? double(height) / (max_z - min_z) : 0.;
    }

    [[nodiscard]] std::array<double, 2> pixel(double world_x, double world_z) const noexcept
    {
      return {(world_x - min_x) * scale_x(), (world_z - min_z) * scale_z()};
    }

    [[nodiscard]] std::array<double, 2> pixel(std::array<double, 2> const& world) const noexcept
    {
      return pixel(world[0], world[1]);
    }

    // Inverse transform; only meaningful for a valid() frame.
    [[nodiscard]] std::array<double, 2> world(double pixel_x, double pixel_z) const noexcept
    {
      auto const sx = scale_x(), sz = scale_z();
      return {sx > 0. ? min_x + pixel_x / sx : min_x, sz > 0. ? min_z + pixel_z / sz : min_z};
    }
  };

  // The short name used by the unit tests and the mask command documentation.
  using Frame = MaskFrame;

  using MaskPoint = std::array<double, 2>;

  inline double cross2D(MaskPoint const& origin, MaskPoint const& a, MaskPoint const& b) noexcept
  {
    return (a[0] - origin[0]) * (b[1] - origin[1]) - (a[1] - origin[1]) * (b[0] - origin[0]);
  }

  // Andrew monotone chain. Returns the counter-clockwise hull without duplicate
  // or collinear boundary points. Degenerate input (0, 1 or 2 distinct points)
  // is returned as-is after sorting/deduplicating.
  inline std::vector<MaskPoint> convexHull2D(std::vector<MaskPoint> points)
  {
    std::sort(points.begin(), points.end(), [](MaskPoint const& a, MaskPoint const& b) {
      return a[0] == b[0] ? a[1] < b[1] : a[0] < b[0];
    });
    points.erase(std::unique(points.begin(), points.end(), [](MaskPoint const& a, MaskPoint const& b) {
      return a[0] == b[0] && a[1] == b[1];
    }), points.end());
    if (points.size() <= 2) return points;

    std::vector<MaskPoint> hull;
    hull.reserve(points.size() * 2);
    for (auto const& point : points)
    {
      while (hull.size() >= 2 && cross2D(hull[hull.size() - 2], hull.back(), point) <= 0.)
        hull.pop_back();
      hull.push_back(point);
    }
    auto const lower = hull.size();
    for (std::size_t i = points.size() - 1; i-- > 0;)
    {
      while (hull.size() > lower && cross2D(hull[hull.size() - 2], hull.back(), points[i]) <= 0.)
        hull.pop_back();
      hull.push_back(points[i]);
    }
    if (!hull.empty()) hull.pop_back();
    return hull;
  }

  // Absolute area of a simple polygon; zero for fewer than three points.
  inline double polygonArea2D(std::vector<MaskPoint> const& polygon) noexcept
  {
    if (polygon.size() < 3) return 0.;
    double twice = 0.;
    for (std::size_t i = 0; i < polygon.size(); ++i)
    {
      auto const& a = polygon[i];
      auto const& b = polygon[(i + 1) % polygon.size()];
      twice += a[0] * b[1] - b[0] * a[1];
    }
    return std::abs(twice) * .5;
  }

  inline bool pointInPolygon2D(std::vector<MaskPoint> const& polygon, MaskPoint point) noexcept
  {
    if (polygon.size() < 3) return false;
    bool inside = false;
    for (std::size_t i = 0, j = polygon.size() - 1; i < polygon.size(); j = i++)
    {
      auto const& a = polygon[i];
      auto const& b = polygon[j];
      if (((a[1] > point[1]) != (b[1] > point[1]))
          && point[0] < (b[0] - a[0]) * (point[1] - a[1]) / (b[1] - a[1]) + a[0])
        inside = !inside;
    }
    return inside;
  }

  // Smallest "nice" step (1, 2 or 5 times a power of ten) that is at least
  // span / target_ticks. Degenerate spans and non-positive tick targets return 1.
  inline double niceTickStep(double span, int target_ticks)
  {
    if (!(span > 0.) || !std::isfinite(span)) return 1.;
    auto const ticks = target_ticks > 0 ? target_ticks : 1;
    double const raw = span / double(ticks);
    if (!(raw > 0.) || !std::isfinite(raw)) return 1.;
    double const magnitude = std::pow(10., std::floor(std::log10(raw)));
    double const normalized = raw / magnitude;
    // The epsilon absorbs floating point noise such as 2.0000000000000004.
    double const nice = normalized <= 1. + 1e-9 ? 1.
                      : normalized <= 2. + 1e-9 ? 2.
                      : normalized <= 5. + 1e-9 ? 5.
                      : 10.;
    return nice * magnitude;
  }

  // Values in [min, max] that are multiples of step, clamped to `limit` items.
  inline std::vector<double> tickValues(double min, double max, double step, std::size_t limit = 256)
  {
    std::vector<double> ticks;
    if (!(step > 0.) || !std::isfinite(step) || !std::isfinite(min) || !std::isfinite(max)
        || !(max >= min) || limit == 0)
      return ticks;
    double const start = std::ceil(min / step) * step;
    double const count = std::floor((max - start) / step) + 1.;
    if (!(count >= 1.)) return ticks;
    auto const total = std::min<std::size_t>(limit, static_cast<std::size_t>(count));
    ticks.reserve(total);
    for (std::size_t i = 0; i < total; ++i)
    {
      double value = start + double(i) * step;
      if (std::abs(value) < step * 1e-6) value = 0.;
      ticks.push_back(value);
    }
    return ticks;
  }

  // ---------------------------------------------------------------------------
  // Mask semantics and layer-contact-sheet helpers (pure, unit-tested)
  // ---------------------------------------------------------------------------

  // The Retail client draws at most eight terrain texture layers per chunk;
  // layers from slot 8 on are stored in the ADT but hidden in game. MappingMasks.cpp
  // static_asserts that this matches RETAIL_CLIENT_TEXTURE_LAYERS.
  inline constexpr int maskClientLayerLimit = 8;

  // `layer_count` masks flag chunks that carry STRICTLY MORE than `threshold`
  // layers: threshold 8 highlights 9+ layer chunks, never exactly-8 ones.
  constexpr bool layerCountExceedsThreshold(int layers, int threshold) noexcept
  {
    return layers > threshold;
  }

  constexpr bool chunkLayerHiddenInClient(int slot) noexcept
  {
    return slot >= maskClientLayerLimit;
  }

  constexpr int chunkLayerHiddenCount(int layer_count) noexcept
  {
    return layer_count > maskClientLayerLimit ? layer_count - maskClientLayerLimit : 0;
  }

  // `render_chunk_layer_sheet` contact sheet: four columns, one row per four
  // texture layers, so a full 16-layer chunk is a 4x4 grid of weight maps.
  inline constexpr int chunkSheetColumns = 4;

  constexpr int chunkSheetRowCount(int layer_count) noexcept
  {
    return layer_count > 0 ? (layer_count + chunkSheetColumns - 1) / chunkSheetColumns : 0;
  }

  // Heat map for one normalized (0..1) layer weight: dark navy at zero so empty
  // texels melt into the #0f172a sheet background, then indigo, violet, pink and
  // warm yellow for increasingly strong weights. RGB order, alpha always 255.
  inline std::array<std::uint8_t, 4> chunkSheetHeatColor(double weight)
  {
    struct Stop
    {
      double t;
      std::uint8_t r;
      std::uint8_t g;
      std::uint8_t b;
    };
    constexpr std::array<Stop, 5> stops{{
      {0.00, 15, 23, 42},    // #0f172a: sheet background
      {0.25, 49, 46, 129},   // #312e81 indigo
      {0.50, 124, 58, 237},  // #7c3aed violet
      {0.75, 244, 114, 182}, // #f472b6 pink
      {1.00, 253, 224, 71},  // #fde047 yellow
    }};
    double const t = std::clamp(weight, 0., 1.);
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

  // `render_map_overlay`, `inspect_map_masks` and `render_chunk_layer_sheet`
  // entry point. All commands are read-only. Unknown names throw
  // std::runtime_error like the other mapping commands; the endpoint converts
  // it into a JSON-RPC error.
  QJsonObject maskCommand(MapView& view, SideView& assistant, QString const& name, QJsonObject const& args);
}
