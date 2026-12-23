// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <glm/vec3.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace Noggit::Ui
{
  struct VolumeRegion
  {
    glm::vec3 center;
    float radius;
    float below;
    float above;
    bool models;
    bool buildings;

    // Test placement origins. Mesh bounds can span several floors.
    bool contains(glm::vec3 const& position, bool wmo) const
    {
      if (!(wmo ? buildings : models)) return false;
      auto const delta = position - center;
      return delta.y >= -below && delta.y <= above
          && delta.x * delta.x + delta.z * delta.z <= radius * radius;
    }

    // Storage order can change as neighboring tiles are loaded.
    static void normalize(std::vector<std::uint32_t>& ids)
    {
      std::sort(ids.begin(), ids.end());
      ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    }
  };
}
