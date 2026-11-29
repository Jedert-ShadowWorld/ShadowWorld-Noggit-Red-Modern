// This file is part of Noggit3, licensed under GNU General Public License (version 3).
//
// Unit tests for the pure mask geometry, mask-semantics and layer-contact-sheet
// helpers. MappingMasks.hpp only forward declares the Qt types used by
// maskCommand(), so this test needs neither QtWidgets/QtGui nor OpenGL and can
// run in the plain regression suite.
#include <noggit/mapping/MappingMasks.hpp>

#include <array>
#include <cmath>
#include <iostream>
#include <vector>

namespace
{
  bool near(double a, double b, double epsilon = 1e-9)
  {
    return std::abs(a - b) <= epsilon * std::max(1., std::max(std::abs(a), std::abs(b)));
  }

  bool samePoint(Noggit::Mapping::MaskPoint const& point, double x, double z)
  {
    return near(point[0], x) && near(point[1], z);
  }
}

int main()
{
  using Noggit::Mapping::Frame;
  using Noggit::Mapping::MaskPoint;
  using Noggit::Mapping::chunkLayerHiddenCount;
  using Noggit::Mapping::chunkLayerHiddenInClient;
  using Noggit::Mapping::chunkSheetColumns;
  using Noggit::Mapping::chunkSheetHeatColor;
  using Noggit::Mapping::chunkSheetRowCount;
  using Noggit::Mapping::convexHull2D;
  using Noggit::Mapping::layerCountExceedsThreshold;
  using Noggit::Mapping::maskClientLayerLimit;
  using Noggit::Mapping::niceTickStep;
  using Noggit::Mapping::pointInPolygon2D;
  using Noggit::Mapping::polygonArea2D;
  using Noggit::Mapping::tickValues;

  // --- Frame: exact world_bounds -> image pixel transform -------------------
  Frame frame;
  frame.min_x = 1000.;
  frame.min_z = 2000.;
  frame.max_x = 3000.;
  frame.max_z = 2400.;
  frame.width = 400;
  frame.height = 200;
  if (!frame.valid()) return 1;
  if (!near(frame.scale_x(), 0.2) || !near(frame.scale_z(), 0.5)) return 2;

  auto const top_left = frame.pixel(1000., 2000.);
  if (!near(top_left[0], 0.) || !near(top_left[1], 0.)) return 3;
  auto const bottom_right = frame.pixel(3000., 2400.);
  if (!near(bottom_right[0], 400.) || !near(bottom_right[1], 200.)) return 4;
  auto const middle = frame.pixel(MaskPoint{2000., 2200.});
  if (!near(middle[0], 200.) || !near(middle[1], 100.)) return 5;

  auto const round_trip = frame.world(200., 100.);
  if (!near(round_trip[0], 2000.) || !near(round_trip[1], 2200.)) return 6;

  // North (-Z) is up: a smaller Z maps to a smaller pixel Y.
  if (!(frame.pixel(1500., 2100.)[1] < frame.pixel(1500., 2300.)[1])) return 7;

  Frame invalid;
  if (invalid.valid()) return 8;
  invalid.min_x = 10.;
  invalid.max_x = 5.;
  invalid.width = 10;
  invalid.height = 10;
  if (invalid.valid()) return 9;

  // --- Convex hull: square with collinear edge points and interiors --------
  std::vector<MaskPoint> square{{10., 0.}, {0., 0.}, {10., 10.}, {0., 10.}, {5., 0.}, {5., 5.}, {10., 5.}, {0., 5.}};
  auto const hull = convexHull2D(square);
  if (hull.size() != 4) return 10;
  if (!samePoint(hull[0], 0., 0.)) return 11;
  if (!samePoint(hull[1], 10., 0.)) return 12;
  if (!samePoint(hull[2], 10., 10.)) return 13;
  if (!samePoint(hull[3], 0., 10.)) return 14;
  if (!near(polygonArea2D(hull), 100.)) return 15;
  for (auto const& point : hull)
    if (samePoint(point, 5., 0.) || samePoint(point, 5., 5.) || samePoint(point, 10., 5.) || samePoint(point, 0., 5.))
      return 16;

  // Degenerate inputs are returned sorted and deduplicated.
  if (!convexHull2D({}).empty()) return 17;
  if (convexHull2D({{3., 4.}}).size() != 1) return 18;
  if (convexHull2D({{3., 4.}, {3., 4.}}).size() != 1) return 19;
  if (convexHull2D({{1., 1.}, {2., 2.}}).size() != 2) return 20;
  if (convexHull2D({{1., 1.}, {2., 2.}, {3., 3.}, {4., 4.}}).size() != 2) return 21;
  if (!near(polygonArea2D({{0., 0.}, {1., 1.}}), 0.)) return 22;

  // --- Point in polygon ----------------------------------------------------
  std::vector<MaskPoint> const diamond{{0., -5.}, {5., 0.}, {0., 5.}, {-5., 0.}};
  if (!pointInPolygon2D(diamond, {0., 0.})) return 23;
  if (pointInPolygon2D(diamond, {4., 4.})) return 24;
  if (pointInPolygon2D(diamond, {0., 0.}) == pointInPolygon2D(std::vector<MaskPoint>{}, {0., 0.})) return 25;

  // --- Nice tick step: 1 / 2 / 5 * 10^n -----------------------------------
  if (!near(niceTickStep(1000., 10), 100.)) return 26;
  if (!near(niceTickStep(533., 8), 100.)) return 27;
  if (!near(niceTickStep(1., 5), 0.2, 1e-12)) return 28;
  if (!near(niceTickStep(1234., 4), 500.)) return 29;
  if (!near(niceTickStep(100., 1), 100.)) return 30;
  if (!near(niceTickStep(2., 3), 1.)) return 31;
  if (!near(niceTickStep(0., 5), 1.)) return 32;
  if (!near(niceTickStep(-5., 3), 1.)) return 33;
  if (!near(niceTickStep(1000., 0), 1000.)) return 34;
  if (!near(niceTickStep(1000., 100), 10.)) return 35;

  // --- Tick values ---------------------------------------------------------
  auto const big = tickValues(0., 1000., 250.);
  if (big.size() != 5) return 36;
  if (!near(big.front(), 0.) || !near(big.back(), 1000.)) return 37;
  for (std::size_t i = 1; i < big.size(); ++i)
    if (!near(big[i] - big[i - 1], 250.)) return 38;

  auto const signed_ticks = tickValues(-100., 100., 100.);
  if (signed_ticks.size() != 3) return 39;
  if (!near(signed_ticks[0], -100.) || !near(signed_ticks[1], 0.) || !near(signed_ticks[2], 100.)) return 40;

  if (tickValues(0., 1000., 250., 3).size() != 3) return 41;
  if (!tickValues(0., 1000., 0.).empty()) return 42;
  if (!tickValues(10., 5., 1.).empty()) return 43;
  auto const partial = tickValues(10., 20., 7.);
  if (partial.size() != 1 || !near(partial[0], 14.)) return 44;

  // --- layer_count mask semantics: strictly greater than the threshold ------
  // threshold: 8 must flag 9+ layer chunks and never exactly-8 layer chunks.
  if (layerCountExceedsThreshold(8, 8)) return 45;
  if (!layerCountExceedsThreshold(9, 8)) return 46;
  if (layerCountExceedsThreshold(7, 8)) return 47;
  if (!layerCountExceedsThreshold(16, 8)) return 48;
  if (layerCountExceedsThreshold(1, 1)) return 49;
  if (!layerCountExceedsThreshold(2, 1)) return 50;
  if (layerCountExceedsThreshold(0, 1)) return 51;

  // --- Contact-sheet layout: 4 columns, one row per four layers -------------
  if (chunkSheetColumns != 4) return 52;
  if (chunkSheetRowCount(0) != 0 || chunkSheetRowCount(1) != 1) return 53;
  if (chunkSheetRowCount(4) != 1 || chunkSheetRowCount(5) != 2) return 54;
  if (chunkSheetRowCount(8) != 2 || chunkSheetRowCount(9) != 3) return 55;
  if (chunkSheetRowCount(16) != 4) return 56;

  // --- Client-hidden slots: slots 8..15 are stored but not rendered ---------
  if (maskClientLayerLimit != 8) return 57;
  if (chunkLayerHiddenInClient(0) || chunkLayerHiddenInClient(7)) return 58;
  if (!chunkLayerHiddenInClient(8) || !chunkLayerHiddenInClient(15)) return 59;
  if (chunkLayerHiddenCount(3) != 0 || chunkLayerHiddenCount(8) != 0) return 60;
  if (chunkLayerHiddenCount(9) != 1 || chunkLayerHiddenCount(16) != 8) return 61;

  // --- Heat map: dark navy at 0, violet at 128, warm yellow at 255 ----------
  auto const heat_zero = chunkSheetHeatColor(0.);
  if (heat_zero[0] != 15 || heat_zero[1] != 23 || heat_zero[2] != 42 || heat_zero[3] != 255) return 62;
  auto const heat_full = chunkSheetHeatColor(1.);
  if (heat_full[0] != 253 || heat_full[1] != 224 || heat_full[2] != 71 || heat_full[3] != 255) return 63;
  auto const heat_mid = chunkSheetHeatColor(.5);
  if (heat_mid[0] != 124 || heat_mid[1] != 58 || heat_mid[2] != 237 || heat_mid[3] != 255) return 64;
  auto const heat_low = chunkSheetHeatColor(.25);
  if (heat_low[0] != 49 || heat_low[1] != 46 || heat_low[2] != 129) return 65;
  if (chunkSheetHeatColor(-2.) != heat_zero) return 66;
  if (chunkSheetHeatColor(1.5) != heat_full) return 67;
  if (!(chunkSheetHeatColor(.1)[0] <= chunkSheetHeatColor(.4)[0]
        && chunkSheetHeatColor(.4)[0] <= chunkSheetHeatColor(.9)[0])) return 68;

  std::cout << "mapping_masks geometry + layer sheet helpers: OK\n";
  return 0;
}
