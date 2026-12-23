// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace Noggit::Formats::ADT
{
  using PredominantFactors = std::array<std::uint8_t, 16>;
  using RetailPredominantEdits = std::array<std::optional<PredominantFactors>, 256>;

  struct PredominantMap
  {
    std::array<std::uint16_t, 8> base{};
    PredominantFactors factors{};
    enum class Layout : std::uint8_t { Legacy, Retail, Opaque };
    Layout layout = Layout::Legacy;
    // Slot edits already remap authored choices. Re-evaluate only cells
    // whose former material was removed or moved outside the visible range.
    std::optional<std::uint64_t> refreshCells;

    template<class Remap>
    void remapSlots(Remap remap)
    {
      if (layout != Layout::Retail) return;
      if (!refreshCells) refreshCells = 0;
      for (unsigned y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 8; ++x)
        {
          unsigned const target = remap(at(x, y));
          if (target >= 8)
            *refreshCells |= std::uint64_t{1} << (8 * y + x);
          else
            set(x, y, target);
        }
    }

    // Factors 2/3 are ambiguous in imported 16-layer data.
    static bool validPlane(std::span<std::uint8_t const> plane)
    {
      return plane.size() == 16 && std::none_of(plane.begin(), plane.end(),
        [](std::uint8_t v) { return (v & 0xAAu) != 0; });
    }

    bool load(bool verified, unsigned count, std::span<std::uint8_t const> plane)
    {
      factors.fill(0);
      if (count && (!verified || count != 1 || !validPlane(plane)))
      {
        layout = Layout::Opaque;
        return false;
      }
      layout = verified ? Layout::Retail : Layout::Legacy;
      if (count) std::copy(plane.begin(), plane.end(), factors.begin());
      return true;
    }

    std::uint8_t at(unsigned x, unsigned y) const
    {
      if (x >= 8 || y >= 8) return 0;
      unsigned const low = (base[y] >> (2 * x)) & 3u;
      unsigned const high = (factors[y * 2 + x / 4] >> (2 * (x % 4))) & 1u;
      return static_cast<std::uint8_t>(low | (high << 2));
    }

    void set(unsigned x, unsigned y, unsigned slot)
    {
      if (x >= 8 || y >= 8 || layout == Layout::Opaque || slot >= (layout == Layout::Retail ? 8u : 4u))
        return;
      unsigned const shift = 2 * x;
      base[y] = static_cast<std::uint16_t>((base[y] & ~(3u << shift)) | ((slot & 3u) << shift));
      unsigned const bit = shift % 8;
      auto& high = factors[y * 2 + x / 4];
      high = static_cast<std::uint8_t>((high & ~(3u << bit)) | ((slot >> 2) << bit));
    }
  };
}
