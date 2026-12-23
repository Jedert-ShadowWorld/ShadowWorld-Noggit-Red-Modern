// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/MapHeaders.h>
#include <glm/vec3.hpp>
#include <map>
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

  // The tile update queue can still be moving references after an edit.
  // Partition a snapshot of actual placement origins, not mesh bounds or
  // raw references owned by tiles that can unload between UI events.
  class VolumeOrigins
  {
    struct Origin
    {
      glm::vec3 position;
      std::uint32_t uid;
      bool building;
    };
    std::map<int, std::vector<Origin>> _tiles;
    glm::vec3 _center;

  public:
    static constexpr float maxRadius = 256.f;
    explicit VolumeOrigins(glm::vec3 center) : _center(center) {}

    void add(glm::vec3 const& p, std::uint32_t uid, bool building)
    {
      if (!(p.x >= 0.f && p.z >= 0.f && p.x < 64 * TILESIZE && p.z < 64 * TILESIZE)) return;
      if (std::abs(p.x - _center.x) > maxRadius || std::abs(p.z - _center.z) > maxRadius) return;
      int const x = int(p.x / TILESIZE), z = int(p.z / TILESIZE);
      if (x < 64 && z < 64) _tiles[z * 64 + x].push_back({p, uid, building});
    }

    template<class Loaded>
    std::vector<std::uint32_t> matches(VolumeRegion const& region, Loaded loaded) const
    {
      std::vector<std::uint32_t> ids;
      for (auto const& [index, origins] : _tiles)
      {
        if (!loaded(index % 64, index / 64)) continue;
        for (auto const& object : origins)
          if (region.contains(object.position, object.building)) ids.push_back(object.uid);
      }
      VolumeRegion::normalize(ids);
      return ids;
    }
  };
}
