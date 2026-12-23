// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <glm/glm.hpp>
#include <array>
#include <cstdint>

// LightData and the editor clock use half-minutes from midnight.
constexpr int DAY_DURATION = 2880;

constexpr int skyTime(int time)
{
  return (time % DAY_DURATION + DAY_DURATION) % DAY_DURATION;
}

constexpr int skyAnimationTime(int time, unsigned length)
{
  return static_cast<int>(std::uint64_t(skyTime(time)) * length / DAY_DURATION);
}

struct OutdoorLightStats
{
  float nightIntensity;
  glm::vec3 dayDir;
};

class OutdoorLighting
{
public:
  OutdoorLightStats getLightStats(int time) const
  {
    static constexpr std::array<float, 24> night = {
        1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1};
    static constexpr std::array<float, 4> phi = {2.2165682f, 1.9198623f, 2.2165682f, 1.9198623f};
    constexpr float theta = 3.926991f;
    int const tick = skyTime(time);
    auto sample = [tick](auto const& keys) {
      int const span = DAY_DURATION / static_cast<int>(keys.size());
      int const i = tick / span;
      return glm::mix(keys[i], keys[(i + 1) % keys.size()], float(tick % span) / float(span));
    };

    // Both tracks span a day. The interpolation fractions are local to
    // different intervals (one hour for stars, six hours for the main light).
    float const angle = sample(phi);
    return {sample(night), {glm::sin(angle) * glm::cos(theta),
                            glm::sin(angle) * glm::sin(theta), glm::cos(angle)}};
  }
};
