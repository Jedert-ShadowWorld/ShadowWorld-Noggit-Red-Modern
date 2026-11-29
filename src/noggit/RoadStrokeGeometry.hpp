// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/MapHeaders.h>
#include <glm/geometric.hpp>
#include <glm/vec2.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace Noggit::Road
{
  struct Vertex
  {
    glm::vec3 position;
    // Zero uses the stroke width. All widths are full widths in world units.
    float width = 0.f;
  };

  struct Branch
  {
    std::vector<Vertex> vertices;
  };

  inline glm::vec2 horizontal(glm::vec3 p) { return {p.x, p.z}; }

  inline float project(glm::vec2 p, glm::vec2 a, glm::vec2 b)
  {
    glm::vec2 d = b - a;
    float const squaredLength = glm::dot(d, d);
    return squaredLength > 0.f ? std::clamp(glm::dot(p - a, d) / squaredLength, 0.f, 1.f) : 0.f;
  }

  inline float ease(float t)
  {
    t = std::clamp(t, 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
  }

  struct Segment
  {
    Vertex start;
    Vertex end;
  };

  struct Coverage
  {
    float surface = 0.f;
    float footprint = 0.f;
    float grade = 0.f;
    float height = 0.f;
  };

  inline Coverage coverage(glm::vec2 p, std::vector<Segment> const& segments, float leftShoulder, float rightShoulder)
  {
    Coverage result;
    float nearest = std::numeric_limits<float>::max();
    for (auto const& segment : segments)
    {
      glm::vec2 a = horizontal(segment.start.position), b = horizontal(segment.end.position);
      float const t = project(p, a, b);
      glm::vec2 const d = p - (a + t * (b - a));
      float const offset = glm::length(d);
      float const originSide = (b.x - a.x) * d.y - (b.y - a.y) * d.x;
      float const shoulder = originSide <= 0.f ? leftShoulder : rightShoulder;
      float const halfWidth = std::lerp(segment.start.width, segment.end.width, t) * .5f;
      float const edge = offset - halfWidth;
      float const feather = std::min(TEXDETAILSIZE, halfWidth * .5f);
      float const surface = 1.f - ease((edge + feather) / (2.f * feather));
      float const footprint = shoulder <= feather ? surface : 1.f - ease(std::max(0.f, edge) / shoulder);
      result.surface = std::max(result.surface, surface);
      result.footprint = std::max(result.footprint, footprint);
      if (footprint > 0.f && offset < nearest)
      {
        nearest = offset;
        result.grade = footprint;
        result.height = std::lerp(segment.start.position.y, segment.end.position.y, t);
      }
    }
    return result;
  }
}
