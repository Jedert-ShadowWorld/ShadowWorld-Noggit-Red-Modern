// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>
#include <glm/glm.hpp>

namespace Noggit::Rendering
{
  struct HorizonCoverage
  {
    int first, last;

    // The WDL is already resident. Keep a sixteen-tile backdrop even when
    // the editor's detailed geometry stops a few tiles away.
    static float terrainReach(float cullDistance, float tile)
    {
      return std::max(cullDistance, 16.f * tile);
    }

    // Retain the original field of view, aspect ratio and lens shift. Only
    // the perspective depth mapping changes for the shared WDL/OBJ1 pass.
    static glm::mat4 projection(glm::mat4 camera, float reach)
    {
      constexpr float nearPlane = 1.f;
      if (camera[2][3] == -1.f && reach > nearPlane)
      {
        camera[2][2] = -(reach + nearPlane) / (reach - nearPlane);
        camera[3][2] = -(2.f * reach * nearPlane) / (reach - nearPlane);
      }
      return camera;
    }

    // If any part of a resident ADT crosses the editor's far plane, leave
    // the coarse tile beneath it. Include height for steep views from above.
    static bool coveredByAdt(glm::vec3 const& eye, glm::vec3 const& lo,
                             glm::vec3 const& hi, float farPlane)
    {
      auto const delta = glm::max(glm::abs(lo - eye), glm::abs(hi - eye));
      return farPlane > 0.f && glm::dot(delta, delta) < farPlane * farPlane;
    }

    // Indices are local to each 545-vertex MARE. Tiles without holes can
    // share one index range with different base vertices.
    static void appendIndices(std::vector<std::uint16_t>& indices, const std::int16_t (&holes)[16])
    {
      for (int row = 0; row < 16; ++row)
      {
        for (int col = 0; col < 16; ++col)
        {
          if (holes[row] & (1u << col)) continue;
          auto const centre = static_cast<std::uint16_t>(17 * 17 + row * 16 + col);
          int const corner = row * 17 + col;
          constexpr int ring[] = {0, 17, 18, 1, 0};
          for (int edge = 0; edge < 4; ++edge)
          {
            indices.push_back(centre);
            indices.push_back(static_cast<std::uint16_t>(corner + ring[edge]));
            indices.push_back(static_cast<std::uint16_t>(corner + ring[edge + 1]));
          }
        }
      }
    }

    // Use signed limits even for cameras at the north and west map edges.
    static HorizonCoverage axis(float world, float distance, float tile)
    {
      auto edge = [=](float at) {
        return static_cast<int>(std::clamp(std::floor(at / tile), 0.f, 64.f));
      };
      return {edge(world - distance), std::min(64, edge(world + distance) + 1)};
    }

    static bool useProxy(float distance, float limit, float nearLimit, bool retail, bool fullModel)
    {
      return distance <= limit && (retail ? !fullModel : distance >= nearLimit);
    }
  };
}
