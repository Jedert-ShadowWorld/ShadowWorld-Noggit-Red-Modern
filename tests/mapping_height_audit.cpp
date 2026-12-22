// This file is part of Noggit3, licensed under GNU General Public License (version 3).
//
// Unit tests for the pure heightmap-audit helpers: MapChunk vertex layout, chunk
// edge ordering, height statistics, the hypsometric elevation ramp, seam deltas,
// terrain spike deviation and the overlay image-size fit.
//
// MappingHeightAudit.hpp only forward declares the Qt types used by
// heightAuditCommand(), so this test needs neither QtCore/QtGui/QtWidgets nor
// OpenGL and runs in the plain regression suite. exit code 0 means OK; every
// failing check returns a distinct non-zero code.
#include <noggit/mapping/MappingHeightAudit.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <vector>

namespace
{
  bool near(double a, double b, double epsilon = 1e-9)
  {
    return std::abs(a - b) <= epsilon * std::max(1., std::max(std::abs(a), std::abs(b)));
  }
}

int main()
{
  using Noggit::Mapping::ChunkEdge;
  using Noggit::Mapping::heightAuditChunkOrigin;
  using Noggit::Mapping::heightAuditChunkWorldSize;
  using Noggit::Mapping::heightAuditChunksPerTile;
  using Noggit::Mapping::heightAuditEdgeVertices;
  using Noggit::Mapping::heightAuditImageSize;
  using Noggit::Mapping::heightAuditInnerGrid;
  using Noggit::Mapping::heightAuditOuterGrid;
  using Noggit::Mapping::heightAuditTileOrigin;
  using Noggit::Mapping::heightAuditTileWorldSize;
  using Noggit::Mapping::heightAuditVertexCount;
  using Noggit::Mapping::heightAuditVerticesPerRow;
  using Noggit::Mapping::heightRampColor;
  using Noggit::Mapping::heightStats;
  using Noggit::Mapping::HeightStats;
  using Noggit::Mapping::innerHeightVertexIndex;
  using Noggit::Mapping::isHeightSeam;
  using Noggit::Mapping::isHeightSpike;
  using Noggit::Mapping::neighbourMean;
  using Noggit::Mapping::normalizedHeight;
  using Noggit::Mapping::outerHeightVertexIndex;
  using Noggit::Mapping::seamMaxDelta;
  using Noggit::Mapping::seamVertexDelta;
  using Noggit::Mapping::spikeDeviation;

  // --- Vertex layout: 9x9 outer + 8x8 inner, no overlapping slots ----------
  if (heightAuditVertexCount != 145) return 1;
  if (heightAuditChunksPerTile != 16) return 2;
  if (heightAuditOuterGrid != 9 || heightAuditInnerGrid != 8) return 3;
  if (heightAuditVerticesPerRow != 17) return 4;
  if (outerHeightVertexIndex(0, 0) != 0) return 5;
  if (outerHeightVertexIndex(0, 8) != 8) return 6;
  if (outerHeightVertexIndex(8, 0) != 136) return 7;
  if (outerHeightVertexIndex(8, 8) != 144) return 8;
  if (innerHeightVertexIndex(0, 0) != 9) return 9;
  if (innerHeightVertexIndex(7, 7) != 135) return 10;
  if (innerHeightVertexIndex(1, 0) != 26) return 11;

  std::array<bool, heightAuditVertexCount> occupied{};
  for (int row = 0; row < heightAuditOuterGrid; ++row)
    for (int column = 0; column < heightAuditOuterGrid; ++column)
    {
      int const index = outerHeightVertexIndex(row, column);
      if (index < 0 || index >= heightAuditVertexCount || occupied[std::size_t(index)]) return 12;
      occupied[std::size_t(index)] = true;
    }
  for (int row = 0; row < heightAuditInnerGrid; ++row)
    for (int column = 0; column < heightAuditInnerGrid; ++column)
    {
      int const index = innerHeightVertexIndex(row, column);
      if (index < 0 || index >= heightAuditVertexCount || occupied[std::size_t(index)]) return 13;
      occupied[std::size_t(index)] = true;
    }
  for (bool used : occupied)
    if (!used) return 14;

  // --- Chunk edge ordering -------------------------------------------------
  auto const north = heightAuditEdgeVertices(ChunkEdge::north);
  auto const east = heightAuditEdgeVertices(ChunkEdge::east);
  auto const south = heightAuditEdgeVertices(ChunkEdge::south);
  auto const west = heightAuditEdgeVertices(ChunkEdge::west);
  if (north.size() != std::size_t(heightAuditOuterGrid)) return 15;
  for (int i = 0; i < heightAuditOuterGrid; ++i)
  {
    if (north[std::size_t(i)] != i) return 16;
    if (south[std::size_t(i)] != 136 + i) return 17;
    if (west[std::size_t(i)] != i * 17) return 18;
    if (east[std::size_t(i)] != i * 17 + 8) return 19;
  }
  if (north.front() == south.front() || west.front() == east.front()) return 20;

  // --- Height statistics ---------------------------------------------------
  std::vector<double> const samples{4., -2., 10., 8.};
  HeightStats const stats = heightStats(samples);
  if (!stats.valid() || stats.samples != 4) return 21;
  if (!near(stats.min, -2.) || !near(stats.max, 10.)) return 22;
  if (!near(stats.mean, 5.)) return 23;
  if (!near(stats.span(), 12.)) return 24;

  if (heightStats(std::vector<double>{}).valid()) return 25;
  std::vector<double> const with_nan{3., std::nan(""), 7.};
  auto const nan_stats = heightStats(with_nan);
  if (!nan_stats.valid() || nan_stats.samples != 2) return 26;
  if (!near(nan_stats.min, 3.) || !near(nan_stats.max, 7.) || !near(nan_stats.mean, 5.)) return 27;

  std::array<double, 3> const array_samples{1., 2., 3.};
  if (!near(heightStats(array_samples).mean, 2.)) return 28;
  std::array<double, 1> const single{42.};
  auto const single_stats = heightStats(single);
  if (!near(single_stats.min, 42.) || !near(single_stats.max, 42.) || !near(single_stats.mean, 42.)) return 29;

  // --- Normalized height clamps -------------------------------------------
  if (!near(normalizedHeight(0., 0., 100.), 0.)) return 30;
  if (!near(normalizedHeight(50., 0., 100.), .5)) return 31;
  if (!near(normalizedHeight(100., 0., 100.), 1.)) return 32;
  if (!near(normalizedHeight(-20., 0., 100.), 0.)) return 33;
  if (!near(normalizedHeight(120., 0., 100.), 1.)) return 34;
  if (!near(normalizedHeight(5., 5., 5.), .5)) return 35;
  if (!near(normalizedHeight(std::nan(""), 0., 100.), .5)) return 36;

  // --- Hypsometric ramp ----------------------------------------------------
  auto const ramp_min = heightRampColor(0.);
  if (ramp_min[0] != 12 || ramp_min[1] != 35 || ramp_min[2] != 64 || ramp_min[3] != 255) return 37;
  auto const ramp_max = heightRampColor(1.);
  if (ramp_max[0] != 246 || ramp_max[1] != 246 || ramp_max[2] != 248 || ramp_max[3] != 255) return 38;
  if (heightRampColor(-3.) != ramp_min) return 39;
  if (heightRampColor(2.) != ramp_max) return 40;
  // Midland green has a green-dominant channel at half height.
  auto const ramp_mid = heightRampColor(.5);
  if (!(ramp_mid[1] > ramp_mid[0] && ramp_mid[3] == 255)) return 41;
  // Deep water is blue-dominant, snow is bright.
  if (!(ramp_min[2] > ramp_min[0])) return 42;
  if (ramp_max[0] < 240 || ramp_max[1] < 240 || ramp_max[2] < 240) return 43;
  // Interpolation between the 0.60 yellow and 0.74 ochre stops is channel-wise.
  auto const ramp_067 = heightRampColor(.67);
  if (!(ramp_067[0] < 197 && ramp_067[0] > 188 && ramp_067[1] < 194 && ramp_067[1] > 129)) return 44;
  // Monotone brightness trend from water to highland.
  if (!(heightRampColor(.3)[0] < heightRampColor(.55)[0])) return 45;

  // --- Seam deltas and the strict threshold --------------------------------
  std::array<double, heightAuditOuterGrid> const flat{};
  std::array<double, heightAuditOuterGrid> const step{0., 0., 0., 0., 2.5, 2.5, 2.5, 2.5, 2.5};
  if (!near(seamMaxDelta(flat, step), 2.5)) return 46;
  if (!near(seamMaxDelta(step, step), 0.)) return 47;
  std::array<double, heightAuditOuterGrid> const reversed{2.5, 2.5, 2.5, 2.5, 2.5, 0., 0., 0., 0.};
  if (!near(seamMaxDelta(flat, reversed), 2.5)) return 48;
  std::array<double, heightAuditOuterGrid> const with_nan_edge{std::nan("")};
  if (!near(seamMaxDelta(with_nan_edge, step), 2.5)) return 49;
  if (!near(seamVertexDelta(3., 3.75), .75)) return 50;
  if (!near(seamVertexDelta(std::nan(""), 9.), 0.)) return 51;
  if (isHeightSeam(0.25, 0.25)) return 52;
  if (!isHeightSeam(0.2500001, 0.25)) return 53;
  if (isHeightSeam(1., 2.)) return 54;
  if (isHeightSeam(std::nan(""), 1.)) return 55;

  // A simulated chunk/tile border: the east edge of chunk A against the west
  // edge of chunk B. Only the shared nine edge vertices participate.
  std::array<double, heightAuditOuterGrid> east_edge{};
  std::array<double, heightAuditOuterGrid> west_edge{};
  for (int i = 0; i < heightAuditOuterGrid; ++i)
  {
    east_edge[std::size_t(i)] = 10.;
    west_edge[std::size_t(i)] = 10. + (i == 4 ? 3. : .1);
  }
  double const border_delta = seamMaxDelta(east_edge, west_edge);
  if (!near(border_delta, 3.)) return 56;
  if (!isHeightSeam(border_delta, .25)) return 57;

  // --- Terrain spikes ------------------------------------------------------
  std::array<double, 4> const spike_neighbours{10., 10., 10., 10.};
  if (!near(neighbourMean(spike_neighbours.data(), spike_neighbours.size()), 10.)) return 58;
  if (!near(spikeDeviation(40., spike_neighbours.data(), spike_neighbours.size()), 30.)) return 59;
  if (isHeightSpike(20., spike_neighbours.data(), spike_neighbours.size(), 15.)) return 60;
  if (!isHeightSpike(30., spike_neighbours.data(), spike_neighbours.size(), 15.)) return 61;
  // An exact threshold match is not a spike; anything above it is.
  if (isHeightSpike(25., spike_neighbours.data(), spike_neighbours.size(), 15.)) return 62;
  if (!isHeightSpike(25.000001, spike_neighbours.data(), spike_neighbours.size(), 15.)) return 63;
  if (!isHeightSpike(26., spike_neighbours.data(), spike_neighbours.size(), 15.)) return 64;
  std::array<double, 2> const partial{10., std::nan("")};
  if (!near(neighbourMean(partial.data(), partial.size()), 10.)) return 64;
  if (!near(spikeDeviation(13., partial.data(), partial.size()), 3.)) return 65;
  if (!near(spikeDeviation(13., nullptr, 0), 0.)) return 66;
  if (!near(spikeDeviation(std::nan(""), spike_neighbours.data(), spike_neighbours.size()), 0.)) return 67;
  std::array<double, 1> const no_neighbours{std::nan("")};
  if (!near(spikeDeviation(9., no_neighbours.data(), no_neighbours.size()), 0.)) return 68;
  if (isHeightSpike(9., no_neighbours.data(), no_neighbours.size(), 0.)) return 69;

  // --- Overlay image size preserves aspect ratio ---------------------------
  auto const square = heightAuditImageSize(1600., 1600., 768);
  if (square.width != 768 || square.height != 768 || !square.valid()) return 70;
  auto const wide = heightAuditImageSize(1600., 800., 768);
  if (wide.width != 768 || wide.height != 384) return 71;
  auto const tall = heightAuditImageSize(800., 1600., 768);
  if (tall.width != 384 || tall.height != 768) return 72;
  auto const small = heightAuditImageSize(1., 1., 128);
  if (small.width != 128 || small.height != 128) return 73;
  auto const one_tile = heightAuditImageSize(heightAuditTileWorldSize, heightAuditTileWorldSize, 768);
  if (one_tile.width != 768 || one_tile.height != 768) return 74;
  auto const three_to_one = heightAuditImageSize(3. * heightAuditTileWorldSize, heightAuditTileWorldSize, 768);
  if (three_to_one.width != 768 || three_to_one.height != 256) return 75;
  if (heightAuditImageSize(0., 100., 768).valid()) return 76;
  if (heightAuditImageSize(100., -1., 768).valid()) return 77;
  if (heightAuditImageSize(100., 100., 0).valid()) return 78;
  if (heightAuditImageSize(std::nan(""), 100., 768).valid()) return 79;

  // --- World origins and cell size ----------------------------------------
  if (!near(heightAuditTileOrigin(0), 0.)) return 80;
  if (!near(heightAuditTileOrigin(1), 1600. / 3.)) return 81;
  if (!near(heightAuditTileOrigin(63), 63. * 1600. / 3.)) return 82;
  if (!near(heightAuditChunkWorldSize, 1600. / 3. / 16.)) return 83;
  if (!near(heightAuditChunkOrigin(0, 0), 0.)) return 84;
  if (!near(heightAuditChunkOrigin(0, 16), 1600. / 3.)) return 85;
  if (!near(heightAuditChunkOrigin(1, 0), 1600. / 3.)) return 86;
  if (!near(heightAuditChunkOrigin(1, 16), 2. * 1600. / 3.)) return 87;
  if (!near(heightAuditChunkWorldSize * 16., heightAuditTileWorldSize)) return 88;

  std::cout << "mapping_height_audit layout + ramp + seam + spike helpers: OK\n";
  return 0;
}
