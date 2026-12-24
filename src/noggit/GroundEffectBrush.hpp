// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/formats/adt/PredominantMap.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>

class MapChunk;

namespace Noggit::GroundEffectBrush
{
  enum class Mode { Exclude, Restore, Source };

  struct Cell
  {
    MapChunk* chunk;
    unsigned x, z;
  };

  // Slot numbers belong to a single MCNK. Across chunks, carry the material
  // and its existing MCLY assignment, even when two slots share a diffuse.
  struct Source
  {
    std::string texture;
    std::uint32_t effectID = 0;
    std::uint32_t fileDataID = 0;

    bool valid() const
    {
      return effectID && effectID != 0xFFFFFFFFu && (fileDataID || !texture.empty());
    }

    bool operator==(Source const& other) const
    {
      return effectID == other.effectID && (fileDataID && other.fileDataID
          ? fileDataID == other.fileDataID : !texture.empty() && texture == other.texture);
    }
  };

  struct State
  {
    Formats::ADT::PredominantMap mapping;
    std::array<std::uint8_t, 8> stencil{};
  };

  struct Result
  {
    unsigned changed = 0, unchanged = 0, blocked = 0, missing = 0;
    unsigned ambiguous = 0, unsupported = 0, uncovered = 0;
    unsigned unloaded = 0; // tiles, all other counters are cells

    Result& operator+=(Result const& other)
    {
      changed += other.changed;
      unchanged += other.unchanged;
      blocked += other.blocked;
      missing += other.missing;
      ambiguous += other.ambiguous;
      unsupported += other.unsupported;
      uncovered += other.uncovered;
      unloaded += other.unloaded;
      return *this;
    }
  };

  inline std::uint64_t brushMask(float xbase, float zbase, float x, float z, float radius, float unitSize)
  {
    if (!std::isfinite(x) || !std::isfinite(z) || !std::isfinite(radius) || radius < 0.f || !(unitSize > 0.f))
      return 0;
    std::uint64_t mask = 0;
    for (unsigned row = 0; row < 8; ++row)
    {
      float const top = zbase + row * unitSize, bottom = zbase + (row + 1) * unitSize;
      float const dz = z - std::clamp(z, top, bottom);
      for (unsigned col = 0; col < 8; ++col)
      {
        float const left = xbase + col * unitSize, right = xbase + (col + 1) * unitSize;
        float const dx = x - std::clamp(x, left, right);
        // A single click on a grid line belongs to exactly one cell.
        if (radius == 0.f ? x >= left && x < right && z >= top && z < bottom
                          : dx * dx + dz * dz <= radius * radius)
          mask |= std::uint64_t{1} << (8 * row + col);
      }
    }
    return mask;
  }

  inline Result paintCell(State& state, unsigned x, unsigned z, Mode mode, Source const& source,
                          std::span<Source const> layers, std::span<float const> weights)
  {
    Result result;
    if (x >= 8 || z >= 8)
    {
      ++result.unsupported;
      return result;
    }
    auto const bit = static_cast<std::uint8_t>(1u << x);
    bool const excluded = (state.stencil[z] & bit) != 0;
    if (mode != Mode::Source)
    {
      if (excluded == (mode == Mode::Exclude)) ++result.unchanged;
      else
      {
        state.stencil[z] ^= bit;
        ++result.changed;
      }
      return result;
    }
    using Layout = Formats::ADT::PredominantMap::Layout;
    if (excluded)
    {
      ++result.blocked;
      return result;
    }
    if (state.mapping.layout == Layout::Opaque || weights.size() < layers.size())
    {
      ++result.unsupported;
      return result;
    }

    bool matched = false;
    unsigned slot = 0;
    unsigned count = 0;
    for (unsigned i = 0; i < layers.size(); ++i)
    {
      if (!source.valid() || !(layers[i] == source)) continue;
      matched = true;
      if (std::isfinite(weights[i]) && weights[i] > 0.f)
      {
        ++count;
        slot = i;
      }
    }
    if (!matched) ++result.missing;
    else if (!count) ++result.uncovered;
    else if (count > 1) ++result.ambiguous;
    else if (slot >= (state.mapping.layout == Layout::Retail ? 8u : 4u)) ++result.unsupported;
    else if (state.mapping.at(x, z) == slot) ++result.unchanged;
    else
    {
      state.mapping.set(x, z, slot);
      ++result.changed;
    }
    return result;
  }
}
