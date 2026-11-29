// This file is part of Noggit3, licensed under GNU General Public License (version 3).
//
// Artist mask painter for the mapping MCP:
//
//   inspect_chunk_mask   read-only 64x64 weight inspection of one chunk layer
//   paint_chunk_mask     two-phase shape mask painting (preview -> apply)
//
// The shape/blend math at the top of this header is deliberately free of Qt,
// OpenGL and the Noggit scene graph so tests/mapping_mask_painter.cpp can
// include it with NOGGIT_MAPPING_MASK_PAINTER_STANDALONE defined and unit-test
// all five shapes, the five blend modes, texel weight renormalization and grid
// downsampling. MappingMaskPainter.cpp owns the JSON parsing, the resident
// chunk scope and the TextureSet mutation.
#pragma once

#include <noggit/Alphamap.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace Noggit::Mapping
{
  // ---------------------------------------------------------------------------
  // Constants shared by the pure helpers and the command implementation.
  // ---------------------------------------------------------------------------
  inline constexpr int maskPainterAlphaSize = 64;
  inline constexpr int maskPainterTexelCount = maskPainterAlphaSize * maskPainterAlphaSize;
  // 16 authored layers; slot 0 is the implicit base layer without an alphamap.
  inline constexpr int maskPainterLayerLimit = MAX_TEXTURE_LAYERS;
  // The Retail client renders only the first eight layers of a chunk.
  inline constexpr int maskPainterClientLayerLimit = RETAIL_CLIENT_TEXTURE_LAYERS;

  // One texel's layer weights in the editor's raw 0..255 units. Slot 0 is the
  // base layer; the weights of a healthy texel sum to 255.
  using MaskPainterWeights = std::array<double, maskPainterLayerLimit>;

  // ---------------------------------------------------------------------------
  // Shape semantics (pure)
  // ---------------------------------------------------------------------------

  enum class MaskPainterShapeKind
  {
    Circle,
    Ellipse,
    Rect,
    Ring,
    Gradient
  };

  inline bool parseMaskPainterShapeKind(std::string_view name, MaskPainterShapeKind& out) noexcept
  {
    if (name == "circle") { out = MaskPainterShapeKind::Circle; return true; }
    if (name == "ellipse") { out = MaskPainterShapeKind::Ellipse; return true; }
    if (name == "rect") { out = MaskPainterShapeKind::Rect; return true; }
    if (name == "ring") { out = MaskPainterShapeKind::Ring; return true; }
    if (name == "gradient") { out = MaskPainterShapeKind::Gradient; return true; }
    return false;
  }

  inline char const* maskPainterShapeKindName(MaskPainterShapeKind kind) noexcept
  {
    switch (kind)
    {
      case MaskPainterShapeKind::Circle: return "circle";
      case MaskPainterShapeKind::Ellipse: return "ellipse";
      case MaskPainterShapeKind::Rect: return "rect";
      case MaskPainterShapeKind::Ring: return "ring";
      case MaskPainterShapeKind::Gradient: return "gradient";
    }
    return "circle";
  }

  // One shape request in world coordinates. `hardness` is 0 for a fully soft
  // ramp and 1 for a crisp geometric edge.
  struct MaskPainterShape
  {
    MaskPainterShapeKind kind = MaskPainterShapeKind::Circle;
    double hardness = 0.3;

    // circle / ellipse / ring
    double center_x = 0.;
    double center_z = 0.;

    // circle
    double radius = 0.;

    // ellipse: radii and clockwise rotation in degrees around the center
    double rx = 0.;
    double rz = 0.;
    double angle_deg = 0.;

    // rect: axis aligned world bounds; min/max are normalized on evaluation
    double min_x = 0.;
    double min_z = 0.;
    double max_x = 0.;
    double max_z = 0.;

    // ring
    double inner_radius = 0.;
    double outer_radius = 0.;

    // gradient: capsule from -> to; the weight ramps 0 at `from` to 1 at `to`
    // and fades laterally inside `width` (full width, world units).
    double from_x = 0.;
    double from_z = 0.;
    double to_x = 0.;
    double to_z = 0.;
    double width = 0.;
  };

  // Radial falloff shared by the shapes. `normalized_distance` is 0 at the
  // shape center and 1 exactly on the geometric edge. Hardness 1 keeps a crisp
  // edge (strictly inside = 1, the edge itself = 0); hardness 0 ramps linearly
  // from the center to the edge.
  inline double maskPainterFalloff(double normalized_distance, double hardness) noexcept
  {
    if (!std::isfinite(normalized_distance) || !std::isfinite(hardness)) return 0.;
    if (!(normalized_distance > 0.)) return 1.;
    if (normalized_distance >= 1.) return 0.;
    double const h = std::clamp(hardness, 0., 1.);
    if (h >= 1.) return 1.;
    // Both the shape interior and the soft band live in [0,1] normalized units.
    return std::clamp((1. - normalized_distance) / (1. - h), 0., 1.);
  }

  // Normalized shape coverage in [0,1] at one world (x,z) position. This is the
  // single source of truth for the painted mask footprint; hardness shapes the
  // soft edge, blend mode / opacity / target_weight are applied afterwards.
  inline double evalShapeMask(MaskPainterShape const& shape, double x, double z) noexcept
  {
    if (!std::isfinite(x) || !std::isfinite(z)) return 0.;

    switch (shape.kind)
    {
      case MaskPainterShapeKind::Circle:
      {
        if (!(shape.radius > 0.) || !std::isfinite(shape.radius)) return 0.;
        double const dx = x - shape.center_x;
        double const dz = z - shape.center_z;
        return maskPainterFalloff(std::hypot(dx, dz) / shape.radius, shape.hardness);
      }
      case MaskPainterShapeKind::Ellipse:
      {
        if (!(shape.rx > 0.) || !(shape.rz > 0.) || !std::isfinite(shape.rx) || !std::isfinite(shape.rz))
          return 0.;
        constexpr double degrees_to_radians = 0.017453292519943295769236907684886;
        double const angle = shape.angle_deg * degrees_to_radians;
        double const cosine = std::cos(angle);
        double const sine = std::sin(angle);
        double const dx = x - shape.center_x;
        double const dz = z - shape.center_z;
        // Rotate into ellipse-local axes; the long axis follows angle_deg.
        double const u = (dx * cosine + dz * sine) / shape.rx;
        double const v = (-dx * sine + dz * cosine) / shape.rz;
        return maskPainterFalloff(std::sqrt(u * u + v * v), shape.hardness);
      }
      case MaskPainterShapeKind::Rect:
      {
        double const min_x = std::min(shape.min_x, shape.max_x);
        double const max_x = std::max(shape.min_x, shape.max_x);
        double const min_z = std::min(shape.min_z, shape.max_z);
        double const max_z = std::max(shape.min_z, shape.max_z);
        double const half_x = (max_x - min_x) * .5;
        double const half_z = (max_z - min_z) * .5;
        if (!(half_x > 0.) || !(half_z > 0.) || !std::isfinite(half_x) || !std::isfinite(half_z)) return 0.;
        double const center_x = min_x + half_x;
        double const center_z = min_z + half_z;
        double const normalized = std::max(std::abs(x - center_x) / half_x,
                                           std::abs(z - center_z) / half_z);
        return maskPainterFalloff(normalized, shape.hardness);
      }
      case MaskPainterShapeKind::Ring:
      {
        double const inner = std::max(0., shape.inner_radius);
        double const outer = shape.outer_radius;
        if (!(outer > 0.) || !(inner < outer) || !std::isfinite(outer) || !std::isfinite(inner))
          return 0.;
        double const distance = std::hypot(x - shape.center_x, z - shape.center_z);
        double const h = std::clamp(shape.hardness, 0., 1.);
        double const band = outer * (1. - h);
        // `.> 0` (not `>= 0`) keeps both ring boundaries at zero coverage, the
        // same convention as the circular and rectangular edges.
        auto const ramp = [band](double value) {
          if (!(value > 0.)) return 0.;
          if (band <= 1e-9) return 1.;
          return std::clamp(value / band, 0., 1.);
        };
        return std::min(ramp(outer - distance), ramp(distance - inner));
      }
      case MaskPainterShapeKind::Gradient:
      {
        double const dx = shape.to_x - shape.from_x;
        double const dz = shape.to_z - shape.from_z;
        double const length = std::hypot(dx, dz);
        if (!(length > 0.) || !(shape.width > 0.) || !std::isfinite(length) || !std::isfinite(shape.width))
          return 0.;
        double const px = x - shape.from_x;
        double const pz = z - shape.from_z;
        double const along = std::clamp((px * dx + pz * dz) / (length * length), 0., 1.);
        if (!(along > 0.)) return 0.;
        double const half_width = shape.width * .5;
        double const lateral = std::abs(px * dz - pz * dx) / length;
        if (lateral >= half_width) return 0.;
        double const h = std::clamp(shape.hardness, 0., 1.);
        double const band = half_width * (1. - h);
        double const lateral_coverage = band <= 1e-9 ? 1. : std::clamp((half_width - lateral) / band, 0., 1.);
        return along * lateral_coverage;
      }
    }
    return 0.;
  }

  struct MaskPainterBounds
  {
    double min_x = 0.;
    double min_z = 0.;
    double max_x = 0.;
    double max_z = 0.;
  };

  // Conservative world-space footprint of a shape. Returns false for a
  // degenerate shape that cannot paint anything.
  inline bool maskPainterShapeBounds(MaskPainterShape const& shape, MaskPainterBounds& out) noexcept
  {
    auto const expand = [&out](double center_x, double center_z, double extent_x, double extent_z) {
      if (!(extent_x >= 0.) || !(extent_z >= 0.) || !std::isfinite(center_x) || !std::isfinite(center_z)
          || !std::isfinite(extent_x) || !std::isfinite(extent_z))
        return false;
      out = {center_x - extent_x, center_z - extent_z, center_x + extent_x, center_z + extent_z};
      return true;
    };

    switch (shape.kind)
    {
      case MaskPainterShapeKind::Circle:
        if (!(shape.radius > 0.)) return false;
        return expand(shape.center_x, shape.center_z, shape.radius, shape.radius);
      case MaskPainterShapeKind::Ellipse:
      {
        if (!(shape.rx > 0.) || !(shape.rz > 0.)) return false;
        constexpr double degrees_to_radians = 0.017453292519943295769236907684886;
        double const angle = shape.angle_deg * degrees_to_radians;
        double const cosine = std::cos(angle);
        double const sine = std::sin(angle);
        // Exact AABB of a rotated ellipse: extents along the world axes.
        double const extent_x = std::hypot(shape.rx * cosine, shape.rz * sine);
        double const extent_z = std::hypot(shape.rx * sine, shape.rz * cosine);
        return expand(shape.center_x, shape.center_z, extent_x, extent_z);
      }
      case MaskPainterShapeKind::Rect:
      {
        double const min_x = std::min(shape.min_x, shape.max_x);
        double const max_x = std::max(shape.min_x, shape.max_x);
        double const min_z = std::min(shape.min_z, shape.max_z);
        double const max_z = std::max(shape.min_z, shape.max_z);
        if (!(max_x > min_x) || !(max_z > min_z) || !std::isfinite(min_x) || !std::isfinite(max_x)
            || !std::isfinite(min_z) || !std::isfinite(max_z))
          return false;
        out = {min_x, min_z, max_x, max_z};
        return true;
      }
      case MaskPainterShapeKind::Ring:
        if (!(shape.outer_radius > 0.) || !(shape.inner_radius < shape.outer_radius)) return false;
        return expand(shape.center_x, shape.center_z, shape.outer_radius, shape.outer_radius);
      case MaskPainterShapeKind::Gradient:
      {
        if (!(shape.width > 0.)) return false;
        if (!(std::hypot(shape.to_x - shape.from_x, shape.to_z - shape.from_z) > 0.)) return false;
        double const half_width = shape.width * .5;
        double const center_x = (shape.from_x + shape.to_x) * .5;
        double const center_z = (shape.from_z + shape.to_z) * .5;
        double const extent_x = std::abs(shape.to_x - shape.from_x) * .5 + half_width;
        double const extent_z = std::abs(shape.to_z - shape.from_z) * .5 + half_width;
        if (!(extent_x > 0.) || !(extent_z > 0.)) return false;
        return expand(center_x, center_z, extent_x, extent_z);
      }
    }
    return false;
  }

  inline bool maskPainterBoundsIntersect(MaskPainterBounds const& bounds,
                                         double min_x, double min_z, double max_x, double max_z) noexcept
  {
    return bounds.min_x <= max_x && bounds.max_x >= min_x && bounds.min_z <= max_z && bounds.max_z >= min_z;
  }

  inline bool maskPainterShapeIntersects(MaskPainterShape const& shape,
                                         double min_x, double min_z, double max_x, double max_z) noexcept
  {
    MaskPainterBounds bounds;
    return maskPainterShapeBounds(shape, bounds) && maskPainterBoundsIntersect(bounds, min_x, min_z, max_x, max_z);
  }

  // ---------------------------------------------------------------------------
  // Blend modes (pure)
  // ---------------------------------------------------------------------------

  enum class MaskPainterBlendMode
  {
    Blend,
    Add,
    Subtract,
    Set,
    Erase
  };

  inline bool parseMaskPainterBlendMode(std::string_view name, MaskPainterBlendMode& out) noexcept
  {
    if (name == "blend") { out = MaskPainterBlendMode::Blend; return true; }
    if (name == "add") { out = MaskPainterBlendMode::Add; return true; }
    if (name == "subtract") { out = MaskPainterBlendMode::Subtract; return true; }
    if (name == "set") { out = MaskPainterBlendMode::Set; return true; }
    if (name == "erase") { out = MaskPainterBlendMode::Erase; return true; }
    return false;
  }

  inline char const* maskPainterBlendModeName(MaskPainterBlendMode mode) noexcept
  {
    switch (mode)
    {
      case MaskPainterBlendMode::Blend: return "blend";
      case MaskPainterBlendMode::Add: return "add";
      case MaskPainterBlendMode::Subtract: return "subtract";
      case MaskPainterBlendMode::Set: return "set";
      case MaskPainterBlendMode::Erase: return "erase";
    }
    return "blend";
  }

  // New raw 0..255 weight for one texel. `coverage` is evalShapeMask's 0..1
  // coverage, `opacity` scales the whole stroke, `target_weight` is the desired
  // final weight for blend/set and the per-pass amount for add/subtract.
  //   blend    linear blend from the current weight toward target_weight
  //   add      current + target_weight (clamped)
  //   subtract current - target_weight (clamped)
  //   set      replace with target_weight scaled by the stroke strength
  //   erase    blend from the current weight toward 0
  inline int blendMaskWeight(int current, double coverage, MaskPainterBlendMode mode,
                             double opacity, double target_weight) noexcept
  {
    current = std::clamp(current, 0, 255);
    double const strength = std::clamp(std::isfinite(coverage) ? coverage : 0., 0., 1.)
                          * std::clamp(std::isfinite(opacity) ? opacity : 0., 0., 1.);
    if (!(strength > 0.)) return current;
    double const target = std::clamp(std::isfinite(target_weight) ? target_weight : 1., 0., 1.) * 255.;

    double value = double(current);
    switch (mode)
    {
      case MaskPainterBlendMode::Blend: value = double(current) + (target - double(current)) * strength; break;
      case MaskPainterBlendMode::Add: value = double(current) + target * strength; break;
      case MaskPainterBlendMode::Subtract: value = double(current) - target * strength; break;
      case MaskPainterBlendMode::Set: value = target * strength; break;
      case MaskPainterBlendMode::Erase: value = double(current) * (1. - strength); break;
    }
    return std::clamp(int(std::lround(std::clamp(value, 0., 255.))), 0, 255);
  }

  // Writes one layer's raw weight and rescales every other layer so the 16-slot
  // texel total stays at 255 (the invariant the terrain shader and
  // TextureSet::apply_alpha_changes assume). Slot 0 is the implicit base layer
  // and cannot be written directly; this returns false for it.
  inline bool setTexelLayerWeight(MaskPainterWeights& weights, std::size_t slot, double target) noexcept
  {
    if (slot == 0 || slot >= maskPainterLayerLimit || !std::isfinite(target)) return false;
    target = std::clamp(target, 0., 255.);

    auto const sanitized = [](double value) {
      return std::isfinite(value) && value > 0. ? value : 0.;
    };
    double others_total = 0.;
    for (std::size_t i = 0; i < weights.size(); ++i)
      if (i != slot) others_total += sanitized(weights[i]);

    bool changed = std::abs(weights[slot] - target) > 1e-6;
    weights[slot] = target;
    double const remainder = 255. - target;
    if (others_total > 1e-9)
    {
      double const scale = remainder / others_total;
      for (std::size_t i = 0; i < weights.size(); ++i)
      {
        if (i == slot) continue;
        double const next = sanitized(weights[i]) * scale;
        changed = changed || std::abs(next - weights[i]) > 1e-6;
        weights[i] = next;
      }
    }
    else
    {
      changed = changed || std::abs(weights[0] - remainder) > 1e-6;
      weights[0] = remainder;
    }
    return changed;
  }

  // ---------------------------------------------------------------------------
  // Read-only inspection helpers (pure)
  // ---------------------------------------------------------------------------

  struct MaskPainterStats
  {
    int coverage_texels = 0;                    // texels with a nonzero weight
    int min_weight = 0;                         // smallest raw weight over all 64x64 texels
    int max_weight = 0;                         // largest raw weight over all 64x64 texels
    double mean_weight = 0.;                    // mean raw weight over all 64x64 texels
    std::array<int, 4> bbox_texels{-1, -1, -1, -1}; // [x0,z0,x1,z1], inclusive; -1s when empty
  };

  inline MaskPainterStats summarizeMaskWeights(std::array<double, maskPainterTexelCount> const& weights) noexcept
  {
    MaskPainterStats stats;
    bool any = false;
    int min_weight = 255;
    int max_weight = 0;
    double sum = 0.;
    for (int texel = 0; texel < maskPainterTexelCount; ++texel)
    {
      double const raw = std::isfinite(weights[std::size_t(texel)])
        ? std::clamp(weights[std::size_t(texel)], 0., 255.)
        : 0.;
      int const value = std::clamp(int(std::lround(raw)), 0, 255);
      sum += raw;
      min_weight = std::min(min_weight, value);
      max_weight = std::max(max_weight, value);
      if (value <= 0) continue;
      ++stats.coverage_texels;
      int const x = texel % maskPainterAlphaSize;
      int const z = texel / maskPainterAlphaSize;
      if (!any)
      {
        stats.bbox_texels = {x, z, x, z};
        any = true;
      }
      else
      {
        stats.bbox_texels[0] = std::min(stats.bbox_texels[0], x);
        stats.bbox_texels[1] = std::min(stats.bbox_texels[1], z);
        stats.bbox_texels[2] = std::max(stats.bbox_texels[2], x);
        stats.bbox_texels[3] = std::max(stats.bbox_texels[3], z);
      }
    }
    stats.min_weight = min_weight;
    stats.max_weight = max_weight;
    stats.mean_weight = sum / double(maskPainterTexelCount);
    return stats;
  }

  // Averages each 64/grid_size square texel block into one 0..255 cell. Only the
  // documented 8x8 and 16x16 grids are supported; any other size returns an
  // empty vector. Rows are Z-major and columns are X-major.
  inline std::vector<int> downsampleMaskGrid(std::array<double, maskPainterTexelCount> const& weights,
                                             int grid_size)
  {
    if (grid_size != 8 && grid_size != maskPainterAlphaSize / 4) return {};
    int const block = maskPainterAlphaSize / grid_size;
    std::vector<int> grid(std::size_t(grid_size) * std::size_t(grid_size), 0);
    for (int cell_z = 0; cell_z < grid_size; ++cell_z)
      for (int cell_x = 0; cell_x < grid_size; ++cell_x)
      {
        double sum = 0.;
        for (int z = 0; z < block; ++z)
          for (int x = 0; x < block; ++x)
          {
            std::size_t const texel = std::size_t((cell_z * block + z) * maskPainterAlphaSize
                                                  + cell_x * block + x);
            double const value = weights[texel];
            sum += std::isfinite(value) ? std::clamp(value, 0., 255.) : 0.;
          }
        double const mean = sum / double(block * block);
        grid[std::size_t(cell_z) * std::size_t(grid_size) + std::size_t(cell_x)]
          = std::clamp(int(std::lround(mean)), 0, 255);
      }
    return grid;
  }
}

#ifndef NOGGIT_MAPPING_MASK_PAINTER_STANDALONE
#include <QJsonObject>

class MapView;

namespace Noggit::Mapping
{
  // Dispatches the two artist mask tools. inspect_chunk_mask is read-only;
  // paint_chunk_mask previews unless args["preview"] is false. The MCP endpoint
  // owns the preview -> operation_id handshake.
  QJsonObject maskPainterCommand(MapView& view, QString const& name, QJsonObject const& args);
}
#endif
