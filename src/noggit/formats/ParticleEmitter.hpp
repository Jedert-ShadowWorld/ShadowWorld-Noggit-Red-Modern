// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
#include <glm/vec3.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace Noggit::Format
{
  // M2 flag 0x00800000 changes the four bytes of every gravity key from
  // a float to two signed direction components and a signed magnitude.
  // Decode before interpolation: e.g. 0xffbf0000 is a valid downward force.
  inline glm::vec3 packedParticleGravity(float key)
  {
    struct Components { std::int8_t x, y; std::int16_t magnitude; };
    auto const v = std::bit_cast<Components>(key);
    float const x = v.x / 128.f, y = v.y / 128.f;
    float const vertical = std::sqrt(std::max(0.f, 1.f - x*x - y*y));
    float const magnitude = v.magnitude * 0.04238648f;
    // Model (x, y, z) -> world (x, z, -y). The sign only controls z.
    return {x * std::abs(magnitude), vertical * magnitude, -y * std::abs(magnitude)};
  }

  inline glm::vec3 sphereParticleDirection(float elevation, float azimuth)
  {
    // At zero azimuth a vertical sweep traces the portal in the model YZ plane.
    float const horizontal = std::cos(elevation);
    return {horizontal * std::sin(azimuth), std::sin(elevation), -horizontal * std::cos(azimuth)};
  }
}
