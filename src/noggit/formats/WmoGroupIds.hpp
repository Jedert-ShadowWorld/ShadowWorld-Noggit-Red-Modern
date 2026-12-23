// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <vector>

namespace Noggit::Format
{
  inline void validateRetailWmoGroup(std::span<char const> group)
  {
    if (group.size() < 88 || std::memcmp(group.data(), "REVM", 4) != 0
        || std::memcmp(group.data() + 12, "PGOM", 4) != 0)
      throw std::runtime_error("Invalid Retail WMO group MVER/MOGP header.");
    std::uint32_t versionSize, version, groupSize;
    std::memcpy(&versionSize, group.data() + 4, 4);
    std::memcpy(&version, group.data() + 8, 4);
    std::memcpy(&groupSize, group.data() + 16, 4);
    if (versionSize != 4 || version != 17 || groupSize < 68 || groupSize > group.size() - 20)
      throw std::runtime_error("Invalid Retail WMO group version or MOGP size.");
  }

  // GFID rows use the full MOHD group stride, including zero entries. The
  // primary mesh remains authoritative for editing, picking and tile references.
  struct WmoGroupIds
  {
    std::array<std::uint32_t, 4> files{};

    [[nodiscard]] unsigned level(unsigned requested) const
    {
      auto lod = std::min(requested, 3u);
      while (lod && !files[lod]) --lod;
      return lod;
    }
  };

  inline std::vector<WmoGroupIds> readWmoGroupIds(std::span<char const> root)
  {
    auto read32 = [&](std::size_t at) {
      if (at > root.size() || root.size() - at < 4)
        throw std::runtime_error("Truncated Retail WMO header.");
      std::uint32_t value;
      std::memcpy(&value, root.data() + at, 4);
      return value;
    };
    if (root.size() < 84 || std::memcmp(root.data(), "REVM", 4) != 0
        || read32(4) != 4 || read32(8) != 17
        || std::memcmp(root.data() + 12, "DHOM", 4) != 0 || read32(16) < 64)
      throw std::runtime_error("Invalid Retail WMO MVER/MOHD header.");
    auto const count = read32(24);
    std::size_t gfid = 0, mgi2 = 0;
    unsigned rows = 0;
    bool invalidCaps = false;
    for (std::size_t at = 0; at < root.size();)
    {
      if (root.size() - at < 8)
        throw std::runtime_error("Truncated Retail WMO chunk header.");
      auto size = read32(at + 4);
      auto payload = at + 8;
      if (size > root.size() - payload)
        throw std::runtime_error("Truncated Retail WMO chunk payload.");
      if (std::memcmp(root.data() + at, "DIFG", 4) == 0)
      {
        if (gfid || size % 4 || (count == 0 ? size != 0 : size / 4 < count || (size / 4) % count != 0))
          throw std::runtime_error("Invalid Retail WMO GFID group count.");
        gfid = payload;
        rows = count ? size / 4 / count : 0;
      }
      if (std::memcmp(root.data() + at, "2IGM", 4) == 0)
      {
        invalidCaps |= mgi2 != 0 || size != std::uint64_t(count) * 8;
        mgi2 = payload;
      }
      at = payload + size;
    }
    if (!gfid || !count) return {};
    auto const declared = read32(80) >> 16; // MOHD + 62, including LOD0 when nonzero.
    unsigned const levels = invalidCaps ? 1u : std::min({rows, declared ? declared : rows, 4u});
    std::vector<WmoGroupIds> result(count);
    for (std::size_t i = 0; i < count; ++i)
    {
      // Retail 12.x MGI2 has an eight-byte stride. The word at +6 is
      // independent metadata; it is not the upper half of the LOD cap.
      auto const cap = mgi2 && !invalidCaps ? read32(mgi2 + 8*i + 4) & 0xffffu : 3u;
      for (unsigned lod = 0; lod < levels && lod <= cap; ++lod)
        result[i].files[lod] = read32(gfid + 4 * (std::size_t(lod) * count + i));
      if (!result[i].files[0]) throw std::runtime_error("Retail WMO GFID has a zero primary group FileDataID.");
    }
    return result;
  }

  inline std::vector<std::uint32_t> primaryWmoGroupIds(std::span<char const> root)
  {
    auto const groups = readWmoGroupIds(root);
    std::vector<std::uint32_t> ids;
    ids.reserve(groups.size());
    for (auto const& group : groups) ids.push_back(group.files[0]);
    return ids;
  }
}
