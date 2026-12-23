// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace Noggit::Format
{
  struct ParticleExtension
  {
    float zSource = 0, color = 1, alpha = 1;
    bool present = false;
  };

  // EXP2 stores the three EXPT scalars followed by a 16-byte lifetime track.
  // Offsets are relative to the chunk, not the inner MD20 payload.
  inline std::vector<ParticleExtension> particleExtensions(std::span<char const> bytes, bool exp2)
  {
    std::size_t offset = 0, count = bytes.size() / 12;
    std::size_t const stride = exp2 ? 28 : 12;
    if (exp2)
    {
      if (bytes.size() < 8) return {};
      std::uint32_t header[2];
      std::memcpy(header, bytes.data(), 8);
      count = header[0];
      offset = header[1];
      if (offset < 8 || offset > bytes.size() || count > (bytes.size() - offset) / stride)
        return {};
    }
    else if (bytes.size() % stride) return {};
    std::vector<ParticleExtension> result(count);
    for (auto& value : result)
    {
      float f[3];
      std::memcpy(f, bytes.data() + offset, sizeof(f));
      if (std::isfinite(f[0]) && std::isfinite(f[1]) && std::isfinite(f[2]))
        value = {f[0], f[1], f[2], true};
      offset += stride;
    }
    return result;
  }
}
