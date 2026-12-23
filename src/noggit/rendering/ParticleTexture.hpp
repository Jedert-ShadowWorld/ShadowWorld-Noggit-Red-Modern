// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <glm/vec3.hpp>

namespace Noggit::Rendering
{
  struct ParticleTextures
  {
    std::array<unsigned, 3> ids;
    unsigned count;
  };

  constexpr ParticleTextures particleTextures(std::uint32_t flags, unsigned texture)
  {
    if (flags & 0x10000000u)
      return {{texture & 31u, (texture >> 5) & 31u, (texture >> 10) & 31u}, 3};
    return {{texture, 0, 0}, 1};
  }

  // Layered BlendAdd can carry the full fade in RGB. A black key at
  // each end of the ramp lets emission and absorption vary separately.
  // Constant tints (including sparks) still need the opacity envelope.
  inline bool independentParticleEmission(std::span<glm::vec3 const> colors)
  {
    return colors.size() >= 3 && colors.front() == glm::vec3(0.f)
                              && colors.back() == glm::vec3(0.f);
  }

  // Some additive Retail atlases store a red mask in BC3 with both
  // green/blue endpoints pinned to white in every block. Ordinary RGBA
  // fire and smoke must retain their authored tint and alpha.
  inline bool redMaskBC3(std::span<std::uint8_t const> mip)
  {
    if (mip.empty() || mip.size() % 16) return false;
    bool black = false, bright = false;
    for (std::size_t i = 0; i < mip.size(); i += 16)
      for (auto k : {i + 8, i + 10})
      {
        if (mip[k] != 255 || (mip[k + 1] & 7) != 7) return false;
        black |= mip[k + 1] < 8;
        bright |= mip[k + 1] >= 128;
      }
    return black && bright;
  }
}
