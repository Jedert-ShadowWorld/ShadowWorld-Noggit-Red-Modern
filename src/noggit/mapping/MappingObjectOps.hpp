// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <QJsonObject>

#include <cmath>
#include <cstdint>
#include <numbers>
#include <numeric>
#include <random>
#include <utility>
#include <vector>

class MapView;

namespace Noggit::Mapping
{
  // Object operation tools for the mapping MCP endpoint. Both tools are
  // two-phase: they preview unless args["preview"] is false, and the MCP
  // endpoint owns the operation_id handshake and re-dispatches the stored
  // preview arguments with preview=false for the apply step.
  //
  //   replace_models  swap 1-128 loaded instances to one client .m2/.wmo asset
  //                   at their exact placement transforms in a single undo step
  //                   (eOBJECTS_ADDED | eOBJECTS_REMOVED).
  //   scatter_models  deterministic rejection scatter of one .m2 (asset)
  //                   or an ordered palette (assets, 1..32 distinct .m2 paths)
  //                   over resident terrain, snapped to the ground and filtered
  //                   by max slope, holes and water, in a single undo step
  //                   (eOBJECTS_ADDED).
  //
  // Both tools return the planned/affected tiles and per-object placements so
  // the caller can inspect the preview before applying it.
  QJsonObject objectOpsCommand(MapView& view, QString const& name, QJsonObject const& args);

  // The local brush uses the same command directly, without operation_id.
  // Pass the preview's placements array as expected_placements on commit to
  // reject a stale preview before allocating UIDs or opening an undo action.
  namespace Scatter
  {
    constexpr int maxAssets = 32;

    // Keep material choice on its own stream. Switching palettes should not
    // shift a layout, and old single-asset scripts must keep their exact RNG.
    class Sampler
    {
      std::mt19937 geometry;
      std::mt19937 variants;
      std::vector<int> remaining;
      int paletteSize = 0;

      double unit()
      {
        return double(geometry()) / (double(std::mt19937::max()) + 1.0);
      }

    public:
      explicit Sampler(std::uint32_t seed) : geometry(seed), variants(seed ^ 0x9e3779b9u) {}

      std::pair<float, float> offset(float radius)
      {
        float const distance = radius * float(std::sqrt(unit()));
        double const angle = 2.0 * std::numbers::pi * unit();
        return {distance * float(std::cos(angle)), distance * float(std::sin(angle))};
      }

      float yaw(bool randomize) { return randomize ? float(360.0 * unit()) : 0.f; }
      float scale(float low, float high) { return low + (high - low) * float(unit()); }
      int variant(int size)
      {
        if (size == 1) return 0;
        // Draw without replacement within each cycle. Even a small stamp
        // should show the palette instead of repeating just one model.
        if (size != paletteSize || remaining.empty())
        {
          paletteSize = size;
          remaining.resize(size);
          std::iota(remaining.begin(), remaining.end(), 0);
        }
        auto const pick = (std::uint64_t(variants()) * remaining.size()) >> 32;
        auto const result = remaining[pick];
        remaining[pick] = remaining.back();
        remaining.pop_back();
        return result;
      }
    };

    class Spacing
    {
      float const limitSquared;
      std::vector<std::pair<float, float>> occupied;

    public:
      explicit Spacing(float distance) : limitSquared(distance * distance) {}
      void add(float x, float z)
      {
        if (limitSquared > 0.f)
          occupied.emplace_back(x, z);
      }

      bool blocked(float x, float z) const
      {
        for (auto const& [px, pz] : occupied)
        {
          float const dx = px - x;
          float const dz = pz - z;
          if (dx * dx + dz * dz < limitSquared)
            return true;
        }
        return false;
      }
    };
  }
}
