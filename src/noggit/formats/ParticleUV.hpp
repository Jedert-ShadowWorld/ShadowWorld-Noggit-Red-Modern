// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <glm/vec2.hpp>
#include <glm/vec4.hpp>
#include <cstdint>
#include <span>

namespace Noggit::Format
{
  // Cataclysm M2Particle: two scalar scales in the old type/head bytes,
  // followed (after the base record) by two UV vectors each for mid and range.
  struct ParticleUV
  {
    static constexpr std::size_t extensionSize = 16;
    // On older records keep the original mirrored second detail layer.
    glm::vec2 scale{1.f, -1.f};
    glm::vec4 mid{0.f};
    glm::vec4 range{0.f};
    bool animated = false;

    glm::vec4 offset(float age, glm::vec4 const& variation) const
    {
      return (mid + range * variation) * age;
    }
  };

  inline ParticleUV particleUV(std::uint32_t flags, std::uint8_t scale1, std::uint8_t scale2,
                               std::span<char const> extension)
  {
    if (!(flags & 0x10000000u) || extension.size() != ParticleUV::extensionSize)
      return {};

    // 2.5 and 6.9 use a separate sign bit. In particular 0x800c is -12/512.
    auto scale = [](std::uint8_t v) { return (v & 0x7fu) * ((v & 0x80u) ? -1.f/32.f : 1.f/32.f); };
    auto scroll = [extension](std::size_t i)
    {
      auto const lo = static_cast<std::uint8_t>(extension[i]);
      auto const hi = static_cast<std::uint8_t>(extension[i + 1]);
      return (lo | ((hi & 0x7fu) << 8)) * ((hi & 0x80u) ? -1.f/512.f : 1.f/512.f);
    };
    return {{scale(scale1), scale(scale2)},
            {scroll(0), scroll(2), scroll(4), scroll(6)},
            {scroll(8), scroll(10), scroll(12), scroll(14)}, true};
  }
}
