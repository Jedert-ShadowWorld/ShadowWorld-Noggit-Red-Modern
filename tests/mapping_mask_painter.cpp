// This file is part of Noggit3, licensed under GNU General Public License (version 3).
//
// Standalone unit tests for the mask painter shape geometry, blend modes and
// texel-weight helpers. No Qt, OpenGL, editor or client data is required: the
// pure half of MappingMaskPainter.hpp is included with
// NOGGIT_MAPPING_MASK_PAINTER_STANDALONE so the Qt entry-point declaration is
// compiled out.
#define NOGGIT_MAPPING_MASK_PAINTER_STANDALONE
#include <noggit/mapping/MappingMaskPainter.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <limits>
#include <string_view>
#include <vector>

namespace
{
  using namespace Noggit::Mapping;

  int failures = 0;

  void check(bool condition, char const* message)
  {
    if (condition) return;
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }

  bool near(double a, double b, double epsilon = 1e-9)
  {
    return std::abs(a - b) <= epsilon * std::max(1., std::max(std::abs(a), std::abs(b)));
  }

  double coverage(MaskPainterShape const& shape, double x, double z) { return evalShapeMask(shape, x, z); }

  MaskPainterShape circle(double center_x, double center_z, double radius, double hardness = 1.)
  {
    MaskPainterShape shape;
    shape.kind = MaskPainterShapeKind::Circle;
    shape.center_x = center_x;
    shape.center_z = center_z;
    shape.radius = radius;
    shape.hardness = hardness;
    return shape;
  }

  MaskPainterShape ellipse(double center_x, double center_z, double rx, double rz, double angle_deg = 0.,
                           double hardness = 1.)
  {
    MaskPainterShape shape;
    shape.kind = MaskPainterShapeKind::Ellipse;
    shape.center_x = center_x;
    shape.center_z = center_z;
    shape.rx = rx;
    shape.rz = rz;
    shape.angle_deg = angle_deg;
    shape.hardness = hardness;
    return shape;
  }

  MaskPainterShape rect(double min_x, double min_z, double max_x, double max_z, double hardness = 1.)
  {
    MaskPainterShape shape;
    shape.kind = MaskPainterShapeKind::Rect;
    shape.min_x = min_x;
    shape.min_z = min_z;
    shape.max_x = max_x;
    shape.max_z = max_z;
    shape.hardness = hardness;
    return shape;
  }

  MaskPainterShape ring(double center_x, double center_z, double inner_radius, double outer_radius,
                        double hardness = 1.)
  {
    MaskPainterShape shape;
    shape.kind = MaskPainterShapeKind::Ring;
    shape.center_x = center_x;
    shape.center_z = center_z;
    shape.inner_radius = inner_radius;
    shape.outer_radius = outer_radius;
    shape.hardness = hardness;
    return shape;
  }

  MaskPainterShape gradient(double from_x, double from_z, double to_x, double to_z, double width,
                            double hardness = 1.)
  {
    MaskPainterShape shape;
    shape.kind = MaskPainterShapeKind::Gradient;
    shape.from_x = from_x;
    shape.from_z = from_z;
    shape.to_x = to_x;
    shape.to_z = to_z;
    shape.width = width;
    shape.hardness = hardness;
    return shape;
  }

  double weightTotal(MaskPainterWeights const& weights)
  {
    double total = 0.;
    for (double value : weights) total += value;
    return total;
  }

  std::array<double, maskPainterTexelCount> flatWeights(double value)
  {
    std::array<double, maskPainterTexelCount> weights;
    weights.fill(value);
    return weights;
  }
}

int main()
{
  // --- Compile-time invariants shared with the editor's texture model --------
  static_assert(maskPainterAlphaSize == 64);
  static_assert(maskPainterTexelCount == 64 * 64);
  static_assert(maskPainterLayerLimit == MAX_TEXTURE_LAYERS);
  static_assert(maskPainterClientLayerLimit == 8);
  check(maskPainterLayerLimit == 16, "16 authored texture layers");
  check(maskPainterClientLayerLimit == 8, "retail client renders eight layers");

  // --- Shape / blend mode names ---------------------------------------------
  {
    MaskPainterShapeKind kind = MaskPainterShapeKind::Circle;
    check(parseMaskPainterShapeKind("circle", kind) && kind == MaskPainterShapeKind::Circle, "parse circle");
    check(parseMaskPainterShapeKind("ellipse", kind) && kind == MaskPainterShapeKind::Ellipse, "parse ellipse");
    check(parseMaskPainterShapeKind("rect", kind) && kind == MaskPainterShapeKind::Rect, "parse rect");
    check(parseMaskPainterShapeKind("ring", kind) && kind == MaskPainterShapeKind::Ring, "parse ring");
    check(parseMaskPainterShapeKind("gradient", kind) && kind == MaskPainterShapeKind::Gradient,
          "parse gradient");
    check(!parseMaskPainterShapeKind("Circle", kind), "shape kind names are lower case");
    check(!parseMaskPainterShapeKind("", kind), "empty shape kind is rejected");
    check(std::string_view(maskPainterShapeKindName(MaskPainterShapeKind::Circle)) == "circle", "circle name");
    check(std::string_view(maskPainterShapeKindName(MaskPainterShapeKind::Ellipse)) == "ellipse", "ellipse name");
    check(std::string_view(maskPainterShapeKindName(MaskPainterShapeKind::Rect)) == "rect", "rect name");
    check(std::string_view(maskPainterShapeKindName(MaskPainterShapeKind::Ring)) == "ring", "ring name");
    check(std::string_view(maskPainterShapeKindName(MaskPainterShapeKind::Gradient)) == "gradient",
          "gradient name");

    MaskPainterBlendMode mode = MaskPainterBlendMode::Blend;
    check(parseMaskPainterBlendMode("blend", mode) && mode == MaskPainterBlendMode::Blend, "parse blend");
    check(parseMaskPainterBlendMode("add", mode) && mode == MaskPainterBlendMode::Add, "parse add");
    check(parseMaskPainterBlendMode("subtract", mode) && mode == MaskPainterBlendMode::Subtract,
          "parse subtract");
    check(parseMaskPainterBlendMode("set", mode) && mode == MaskPainterBlendMode::Set, "parse set");
    check(parseMaskPainterBlendMode("erase", mode) && mode == MaskPainterBlendMode::Erase, "parse erase");
    check(!parseMaskPainterBlendMode("Blend", mode), "blend mode names are lower case");
    check(!parseMaskPainterBlendMode("multiply", mode), "unknown blend mode is rejected");
    check(std::string_view(maskPainterBlendModeName(MaskPainterBlendMode::Blend)) == "blend", "blend name");
    check(std::string_view(maskPainterBlendModeName(MaskPainterBlendMode::Add)) == "add", "add name");
    check(std::string_view(maskPainterBlendModeName(MaskPainterBlendMode::Subtract)) == "subtract",
          "subtract name");
    check(std::string_view(maskPainterBlendModeName(MaskPainterBlendMode::Set)) == "set", "set name");
    check(std::string_view(maskPainterBlendModeName(MaskPainterBlendMode::Erase)) == "erase", "erase name");
  }

  // --- Falloff: hardness is a crisp-edge / soft-ramp control ----------------
  {
    check(near(maskPainterFalloff(0., 1.), 1.), "falloff center is full");
    check(near(maskPainterFalloff(.5, 1.), 1.), "hard edge is full strictly inside");
    check(near(maskPainterFalloff(1., 1.), 0.), "hard edge is empty exactly on the boundary");
    check(near(maskPainterFalloff(1.5, 1.), 0.), "outside is empty");
    check(near(maskPainterFalloff(.5, 0.), .5), "fully soft falloff is linear");
    check(near(maskPainterFalloff(.25, 0.), .75), "fully soft falloff is linear near the center");
    check(near(maskPainterFalloff(.75, .5), .5), "half hardness halves the ramp");
    check(near(maskPainterFalloff(-1., .5), 1.), "negative distance clamps to full");
    check(near(maskPainterFalloff(2., .5), 0.), "distance above one clamps to zero");
    check(near(maskPainterFalloff(std::numeric_limits<double>::quiet_NaN(), .5), 0.), "NaN falloff is empty");
  }

  // --- circle ---------------------------------------------------------------
  {
    auto const hard = circle(10., 20., 5.);
    check(near(coverage(hard, 10., 20.), 1.), "circle center");
    check(near(coverage(hard, 14.999, 20.), 1.), "circle just inside");
    check(near(coverage(hard, 15., 20.), 0.), "circle boundary");
    check(near(coverage(hard, 15.01, 20.), 0.), "circle outside");
    check(near(coverage(hard, 10., 24.9), 1.), "circle along Z");
    check(near(coverage(hard, 10., 25.), 0.), "circle boundary along Z");
    check(near(coverage(hard, 10., 26.), 0.), "circle well outside");

    auto const soft = circle(0., 0., 10., .3);
    check(near(coverage(soft, 0., 0.), 1.), "soft circle center");
    check(near(coverage(soft, 3., 0.), 1.), "soft circle inner plateau");
    check(near(coverage(soft, 6.5, 0.), .5), "soft circle mid ramp");
    check(near(coverage(soft, 10., 0.), 0.), "soft circle boundary");
    check(near(coverage(soft, 0., -10.), 0.), "soft circle boundary negative Z");

    auto const linear = circle(0., 0., 10., 0.);
    check(near(coverage(linear, 5., 0.), .5), "linear circle mid radius");
    check(near(coverage(linear, 2.5, 0.), .75), "linear circle quarter radius");
    check(near(coverage(circle(0., 0., 0.), 0., 0.), 0.), "zero radius circle is empty");
    check(near(coverage(hard, std::numeric_limits<double>::quiet_NaN(), 0.), 0.), "NaN position is empty");
  }

  // --- ellipse --------------------------------------------------------------
  {
    auto const flat = ellipse(0., 0., 20., 5.); // long axis along X
    check(near(coverage(flat, 0., 0.), 1.), "ellipse center");
    check(near(coverage(flat, 10., 0.), 1.), "ellipse mid long axis");
    check(near(coverage(flat, 20., 0.), 0.), "ellipse long boundary");
    check(near(coverage(flat, 0., 5.), 0.), "ellipse short boundary");
    check(near(coverage(flat, 0., 4.9), 1.), "ellipse just inside short axis");
    check(near(coverage(flat, 19.9, 0.), 1.), "ellipse just inside long axis");

    auto const turned = ellipse(0., 0., 20., 5., 90.); // long axis now along Z
    check(near(coverage(turned, 0., 10.), 1.), "rotated ellipse mid long axis");
    check(near(coverage(turned, 0., 20.), 0.), "rotated ellipse long boundary");
    check(near(coverage(turned, 5., 0.), 0.), "rotated ellipse short boundary");
    check(near(coverage(turned, 4.9, 0.), 1.), "rotated ellipse just inside short axis");
    check(near(coverage(turned, 10., 0.), 0.), "rotated ellipse well outside short axis");

    auto const diagonal = ellipse(0., 0., 20., 5., 45.);
    check(near(coverage(diagonal, 7.0710678118654755, 7.0710678118654755), 1.),
          "45 degree ellipse mid long axis");
    check(near(coverage(diagonal, 15., 15.), 0.), "45 degree ellipse outside long axis");
    check(near(coverage(diagonal, -15., -15.), 0.), "45 degree ellipse outside opposite long axis");
    check(near(coverage(ellipse(0., 0., 20., 5., 0., 0.), 10., 0.), .5), "soft ellipse mid long axis");
    check(near(coverage(ellipse(0., 0., 0., 5.), 0., 0.), 0.), "zero radius ellipse is empty");
  }

  // --- rect -----------------------------------------------------------------
  {
    auto const hard = rect(10., 20., 30., 24.);
    check(near(coverage(hard, 20., 22.), 1.), "rect center");
    check(near(coverage(hard, 20., 23.99), 1.), "rect just inside");
    check(near(coverage(hard, 20., 24.), 0.), "rect max Z boundary");
    check(near(coverage(hard, 20., 20.), 0.), "rect min Z boundary");
    check(near(coverage(hard, 10., 22.), 0.), "rect min X boundary");
    check(near(coverage(hard, 30., 22.), 0.), "rect max X boundary");
    check(near(coverage(hard, 9.9, 22.), 0.), "rect outside X");
    check(near(coverage(rect(30., 24., 10., 20.), 20., 22.), 1.), "swapped rect bounds are normalized");
    check(near(coverage(rect(0., 0., 10., 4., .5), 8.75, 2.), .5), "soft rect mid ramp");
    check(near(coverage(rect(0., 0., 10., 4., .5), 5., 2.), 1.), "soft rect inner plateau");
    check(near(coverage(rect(0., 0., 10., 4., 0.), 7.5, 2.), .5), "linear rect mid ramp");
    check(near(coverage(rect(5., 5., 5., 9.), 5., 5.), 0.), "zero width rect is empty");
  }

  // --- ring -----------------------------------------------------------------
  {
    auto const hard = ring(0., 0., 2., 6.);
    check(near(coverage(hard, 0., 0.), 0.), "ring hole");
    check(near(coverage(hard, 2., 0.), 0.), "ring inner boundary");
    check(near(coverage(hard, 3.999, 0.), 1.), "ring body");
    check(near(coverage(hard, -4., 0.), 1.), "ring body negative X");
    check(near(coverage(hard, 4., 0.), 1.), "ring body at half radius");
    check(near(coverage(hard, 6., 0.), 0.), "ring outer boundary");
    check(near(coverage(hard, 6.001, 0.), 0.), "ring outside");

    auto const soft = ring(0., 0., 2., 6., .5);
    check(near(coverage(soft, 4., 0.), 2. / 3.), "soft ring mid body");
    check(near(coverage(soft, 3., 0.), 1. / 3.), "soft ring inner edge");
    check(near(coverage(soft, 5., 0.), 1. / 3.), "soft ring outer edge");
    check(near(coverage(soft, 2.5, 0.), 1. / 6.), "soft ring inner ramp");
    check(near(coverage(soft, 2., 0.), 0.), "soft ring inner boundary");
    check(near(coverage(soft, 6., 0.), 0.), "soft ring outer boundary");
    check(near(coverage(ring(0., 0., 5., 5.), 0., 0.), 0.), "empty ring thickness is empty");
    check(near(coverage(ring(0., 0., 0., 5.), 2.5, 0.), 1.), "ring from the center is solid");
  }

  // --- gradient -------------------------------------------------------------
  {
    auto const hard = gradient(0., 0., 10., 0., 4.);
    check(near(coverage(hard, 0., 0.), 0.), "gradient starts at zero");
    check(near(coverage(hard, 4., 0.), .4), "gradient ramps along the stroke");
    check(near(coverage(hard, 5., 0.), .5), "gradient midpoint");
    check(near(coverage(hard, 10., 0.), 1.), "gradient ends at one");
    check(near(coverage(hard, 15., 0.), 1.), "gradient clamps past the end");
    check(near(coverage(hard, -1., 0.), 0.), "gradient clamps before the start");
    check(near(coverage(hard, 5., 1.9), .5), "gradient inside the half width");
    check(near(coverage(hard, 5., 2.), 0.), "gradient half width boundary");
    check(near(coverage(hard, 5., -1.9), .5), "gradient negative lateral offset");
    check(near(coverage(hard, 5., 3.), 0.), "gradient outside the band");

    auto const soft = gradient(0., 0., 10., 0., 4., .5);
    check(near(coverage(soft, 5., 1.), .5), "soft gradient lateral plateau");
    check(near(coverage(soft, 5., 1.5), .25), "soft gradient lateral ramp");

    auto const diagonal = gradient(0., 0., 10., 10., 2.);
    check(near(coverage(diagonal, 5., 5.), .5), "diagonal gradient midpoint");
    check(near(coverage(diagonal, 2.5, 2.5), .25), "diagonal gradient quarter");
    check(near(coverage(diagonal, 0., 10.), 0.), "diagonal gradient off axis");
    check(near(coverage(gradient(0., 0., 0., 0., 4.), 0., 0.), 0.), "zero length gradient is empty");
  }

  // --- shape bounds ---------------------------------------------------------
  {
    MaskPainterBounds bounds{};
    check(maskPainterShapeBounds(circle(5., -3., 2.), bounds), "circle bounds are computable");
    check(near(bounds.min_x, 3.) && near(bounds.min_z, -5.) && near(bounds.max_x, 7.) && near(bounds.max_z, -1.),
          "circle bounds");

    check(maskPainterShapeBounds(ellipse(0., 0., 20., 5., 90.), bounds), "rotated ellipse bounds");
    check(near(bounds.min_x, -5.) && near(bounds.max_x, 5.) && near(bounds.min_z, -20.) && near(bounds.max_z, 20.),
          "rotated ellipse swaps its extents");

    check(maskPainterShapeBounds(ellipse(0., 0., 20., 5., 45.), bounds), "45 degree ellipse bounds");
    check(near(bounds.min_x, -14.57737973711325) && near(bounds.max_x, 14.57737973711325)
            && near(bounds.min_z, -14.57737973711325) && near(bounds.max_z, 14.57737973711325),
          "45 degree ellipse extents");

    check(maskPainterShapeBounds(rect(30., 24., 10., 20.), bounds), "swapped rect bounds");
    check(near(bounds.min_x, 10.) && near(bounds.min_z, 20.) && near(bounds.max_x, 30.) && near(bounds.max_z, 24.),
          "rect bounds are normalized");

    check(maskPainterShapeBounds(ring(1., 1., 2., 6.), bounds), "ring bounds");
    check(near(bounds.min_x, -5.) && near(bounds.min_z, -5.) && near(bounds.max_x, 7.) && near(bounds.max_z, 7.),
          "ring uses the outer radius");

    check(maskPainterShapeBounds(gradient(0., 0., 10., 20., 4.), bounds), "gradient bounds");
    check(near(bounds.min_x, -2.) && near(bounds.min_z, -2.) && near(bounds.max_x, 12.) && near(bounds.max_z, 22.),
          "gradient bounds include the half width");

    check(!maskPainterShapeBounds(circle(0., 0., 0.), bounds), "zero radius has no bounds");
    check(!maskPainterShapeBounds(ellipse(0., 0., 0., 5.), bounds), "zero ellipse radius has no bounds");
    check(!maskPainterShapeBounds(rect(5., 5., 5., 9.), bounds), "degenerate rect has no bounds");
    check(!maskPainterShapeBounds(ring(0., 0., 5., 5.), bounds), "empty ring has no bounds");
    check(!maskPainterShapeBounds(gradient(1., 1., 1., 1., 4.), bounds), "zero length gradient has no bounds");

    MaskPainterBounds const box{0., 0., 10., 10.};
    check(maskPainterBoundsIntersect(box, 0., 0., 5., 5.), "bounds overlap");
    check(maskPainterBoundsIntersect(box, 10., 10., 12., 12.), "bounds touching at the corner overlap");
    check(!maskPainterBoundsIntersect(box, 10.1, 0., 12., 5.), "separated bounds do not overlap");
    check(maskPainterShapeIntersects(circle(5., 5., 2.), 0., 0., 4., 4.), "shape intersects a chunk");
    check(!maskPainterShapeIntersects(circle(5., 5., 2.), 8., 8., 10., 10.), "shape misses a chunk");
  }

  // --- blend modes ----------------------------------------------------------
  {
    // Full coverage, full opacity, target 1.0 => target weight 255.
    check(blendMaskWeight(100, 1., MaskPainterBlendMode::Blend, 1., 1.) == 255, "blend full");
    check(blendMaskWeight(100, 1., MaskPainterBlendMode::Add, 1., 1.) == 255, "add full");
    check(blendMaskWeight(100, 1., MaskPainterBlendMode::Subtract, 1., 1.) == 0, "subtract full");
    check(blendMaskWeight(100, 1., MaskPainterBlendMode::Set, 1., 1.) == 255, "set full");
    check(blendMaskWeight(100, 1., MaskPainterBlendMode::Erase, 1., 1.) == 0, "erase full");

    // Coverage .5 * opacity .5 => strength .25; from 100 toward 255.
    check(blendMaskWeight(100, .5, MaskPainterBlendMode::Blend, .5, 1.) == 139, "blend 25 percent");
    check(blendMaskWeight(100, .5, MaskPainterBlendMode::Add, .5, 1.) == 164, "add 25 percent");
    check(blendMaskWeight(100, .5, MaskPainterBlendMode::Subtract, .5, 1.) == 36, "subtract 25 percent");
    check(blendMaskWeight(100, .5, MaskPainterBlendMode::Set, .5, 1.) == 64, "set 25 percent");
    check(blendMaskWeight(100, .5, MaskPainterBlendMode::Erase, .5, 1.) == 75, "erase 25 percent");

    // target_weight .5 => 127.5; rounding is half away from zero.
    check(blendMaskWeight(100, 1., MaskPainterBlendMode::Blend, 1., .5) == 128, "blend target weight half");
    check(blendMaskWeight(100, 1., MaskPainterBlendMode::Set, 1., .5) == 128, "set target weight half");
    check(blendMaskWeight(100, 1., MaskPainterBlendMode::Add, 1., 0.) == 100, "add zero amount");
    check(blendMaskWeight(200, 1., MaskPainterBlendMode::Subtract, 1., 0.) == 200, "subtract zero amount");
    check(blendMaskWeight(100, 1., MaskPainterBlendMode::Blend, 1., 0.) == 0, "blend to zero");

    // Strength gates every mode; clamping keeps the result in 0..255.
    check(blendMaskWeight(77, 0., MaskPainterBlendMode::Blend, 1., 1.) == 77, "zero coverage is a no-op");
    check(blendMaskWeight(77, 1., MaskPainterBlendMode::Erase, 0., 1.) == 77, "zero opacity is a no-op");
    check(blendMaskWeight(250, 1., MaskPainterBlendMode::Blend, 1., 1.) == 255, "blend clamps up");
    check(blendMaskWeight(10, 1., MaskPainterBlendMode::Subtract, 1., 1.) == 0, "subtract clamps down");
    check(blendMaskWeight(300, 1., MaskPainterBlendMode::Blend, 1., 1.) == 255, "current weight is clamped");
    check(blendMaskWeight(-10, 0., MaskPainterBlendMode::Blend, 1., 1.) == 0, "negative current is clamped");
    check(blendMaskWeight(100, 1., MaskPainterBlendMode::Blend, 1., 2.) == 255, "target weight is clamped");
    check(blendMaskWeight(100, 1., MaskPainterBlendMode::Blend, 1.,
                          std::numeric_limits<double>::quiet_NaN()) == 255,
          "NaN target weight falls back to full");
  }

  // --- texel weight renormalization -----------------------------------------
  {
    MaskPainterWeights weights{};
    weights[0] = 255.;
    check(setTexelLayerWeight(weights, 2, 255.), "adding a full new layer changes the texel");
    check(near(weights[2], 255.) && near(weights[0], 0.) && near(weightTotal(weights), 255.),
          "new layer takes the whole texel");

    MaskPainterWeights half{};
    half[0] = 255.;
    check(setTexelLayerWeight(half, 1, 128.), "half layer changes the texel");
    check(near(half[1], 128.) && near(half[0], 127.) && near(weightTotal(half), 255.),
          "half layer leaves 127 in the base");

    MaskPainterWeights multi{};
    multi[0] = 100.;
    multi[1] = 50.;
    multi[2] = 105.;
    check(setTexelLayerWeight(multi, 2, 200.), "multi layer change");
    check(near(multi[2], 200.) && near(weightTotal(multi), 255.), "multi layer total stays 255");
    check(near(multi[1] / multi[0], 50. / 100.), "other layers keep their proportions");

    MaskPainterWeights zero{};
    zero[0] = 100.;
    zero[1] = 155.;
    check(setTexelLayerWeight(zero, 1, 0.), "erase layer weight");
    check(near(zero[1], 0.) && near(zero[0], 255.) && near(weightTotal(zero), 255.),
          "erased weight returns to the base");

    MaskPainterWeights stable{};
    stable[0] = 200.;
    stable[1] = 55.;
    check(!setTexelLayerWeight(stable, 1, 55.), "writing the current weight is not a change");
    check(near(weightTotal(stable), 255.), "unchanged texel keeps its total");

    MaskPainterWeights base{};
    base[0] = 255.;
    MaskPainterWeights const before = base;
    check(!setTexelLayerWeight(base, 0, 100.), "the base layer cannot be painted directly");
    check(base == before, "rejected base write leaves the texel untouched");
    check(!setTexelLayerWeight(base, maskPainterLayerLimit, 100.), "out of range slot is rejected");
    check(!setTexelLayerWeight(base, 1, std::numeric_limits<double>::quiet_NaN()), "NaN target is rejected");

    MaskPainterWeights clampTarget{};
    clampTarget[0] = 255.;
    check(setTexelLayerWeight(clampTarget, 1, 999.), "target above 255 is clamped");
    check(near(clampTarget[1], 255.) && near(weightTotal(clampTarget), 255.), "clamped target total");
  }

  // --- weight summary -------------------------------------------------------
  {
    std::array<double, maskPainterTexelCount> empty{};
    auto stats = summarizeMaskWeights(empty);
    check(stats.coverage_texels == 0, "empty summary coverage");
    check(stats.min_weight == 0 && stats.max_weight == 0, "empty summary min/max");
    check(near(stats.mean_weight, 0.), "empty summary mean");
    check(stats.bbox_texels == std::array<int, 4>{-1, -1, -1, -1}, "empty summary bbox");

    std::array<double, maskPainterTexelCount> single{};
    single[3 * 64 + 2] = 200.;
    stats = summarizeMaskWeights(single);
    check(stats.coverage_texels == 1, "single texel coverage");
    check(stats.min_weight == 0 && stats.max_weight == 200, "single texel min/max");
    check(near(stats.mean_weight, 200. / 4096.), "single texel mean");
    check(stats.bbox_texels == std::array<int, 4>{2, 3, 2, 3}, "single texel bbox");

    std::array<double, maskPainterTexelCount> two{};
    two[1 * 64 + 1] = 100.;
    two[2 * 64 + 3] = 50.;
    stats = summarizeMaskWeights(two);
    check(stats.coverage_texels == 2, "two texel coverage");
    check(stats.max_weight == 100, "two texel max");
    check(near(stats.mean_weight, 150. / 4096.), "two texel mean");
    check(stats.bbox_texels == std::array<int, 4>{1, 1, 3, 2}, "two texel bbox");

    stats = summarizeMaskWeights(flatWeights(255.));
    check(stats.coverage_texels == 4096, "full coverage");
    check(stats.min_weight == 255 && stats.max_weight == 255, "full weights");
    check(near(stats.mean_weight, 255.), "full mean");
    check(stats.bbox_texels == std::array<int, 4>{0, 0, 63, 63}, "full bbox");
  }

  // --- grid downsampling ----------------------------------------------------
  {
    auto grid = downsampleMaskGrid(flatWeights(100.), 8);
    check(grid.size() == 64, "8x8 grid size");
    check(std::all_of(grid.begin(), grid.end(), [](int value) { return value == 100; }), "8x8 grid values");

    grid = downsampleMaskGrid(flatWeights(100.), 16);
    check(grid.size() == 256, "16x16 grid size");
    check(std::all_of(grid.begin(), grid.end(), [](int value) { return value == 100; }), "16x16 grid values");

    check(downsampleMaskGrid(flatWeights(100.), 4).empty(), "4x4 grid is unsupported");
    check(downsampleMaskGrid(flatWeights(100.), 32).empty(), "32x32 grid is unsupported");
    check(downsampleMaskGrid(flatWeights(100.), 0).empty(), "zero grid is unsupported");

    std::array<double, maskPainterTexelCount> half;
    for (int z = 0; z < 64; ++z)
      for (int x = 0; x < 64; ++x)
        half[std::size_t(z * 64 + x)] = x < 32 ? 255. : 0.;

    auto const half8 = downsampleMaskGrid(half, 8);
    check(half8.size() == 64, "half split grid size");
    bool half8_ok = true;
    for (int z = 0; z < 8; ++z)
      for (int x = 0; x < 8; ++x)
        half8_ok = half8_ok && half8[std::size_t(z * 8 + x)] == (x < 4 ? 255 : 0);
    check(half8_ok, "8x8 grid splits on the half");

    auto const half16 = downsampleMaskGrid(half, 16);
    bool half16_ok = half16.size() == 256;
    for (int z = 0; z < 16 && half16_ok; ++z)
      for (int x = 0; x < 16; ++x)
        half16_ok = half16_ok && half16[std::size_t(z * 16 + x)] == (x < 8 ? 255 : 0);
    check(half16_ok, "16x16 grid splits on the half");

    std::array<double, maskPainterTexelCount> rounding;
    rounding.fill(100.);
    for (int z = 0; z < 64; ++z)
      for (int x = 0; x < 64; x += 2)
        rounding[std::size_t(z * 64 + x)] = 101.;
    auto const rounded8 = downsampleMaskGrid(rounding, 8);
    check(std::all_of(rounded8.begin(), rounded8.end(), [](int value) { return value == 101; }),
          "8x8 grid averages 100.5 up");
    auto const rounded16 = downsampleMaskGrid(rounding, 16);
    check(std::all_of(rounded16.begin(), rounded16.end(), [](int value) { return value == 101; }),
          "16x16 grid averages 100.5 up");

    std::array<double, maskPainterTexelCount> non_finite;
    non_finite.fill(0.);
    non_finite[0] = std::numeric_limits<double>::quiet_NaN();
    non_finite[1] = std::numeric_limits<double>::infinity();
    auto const finite_grid = downsampleMaskGrid(non_finite, 8);
    check(!finite_grid.empty() && finite_grid[0] == 0, "non-finite weights are treated as zero");
    check(finite_grid[1] == 0, "grid remains within 0..255 for non-finite input");
  }

  if (failures != 0)
  {
    std::cerr << "mapping_mask_painter: " << failures << " failure(s)\n";
    return 1;
  }
  std::cout << "mapping_mask_painter shape + blend helpers: OK\n";
  return 0;
}
