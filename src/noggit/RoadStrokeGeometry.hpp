// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/MapHeaders.h>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/vec2.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace Noggit::Road
{
  struct Vertex
  {
    bool operator==(Vertex const&) const = default;
    glm::vec3 position;
    // Zero uses the stroke width. All widths are full widths in world units.
    float width = 0.f;
    float rounding = -1.f; // negative inherits the tool setting, zero keeps a sharp corner
  };

  struct Branch
  {
    std::vector<Vertex> vertices;
    bool closed = false;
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

  // Sample the curve separately from editable nodes. The incoming edge index
  // lets Alt+click insert a real node even on a rounded part of the guide.
  inline Branch rounded(std::vector<Branch> const& branches, std::size_t index, float width, float reach,
                        std::vector<std::size_t>* incoming = nullptr)
  {
    auto const& branch = branches[index];
    auto const& nodes = branch.vertices;
    bool const loop = branch.closed && nodes.size() >= 3;
    Branch curve;
    if (incoming) incoming->clear();
    auto append = [&](Vertex const& p, std::size_t edge) {
      curve.vertices.push_back(p);
      if (incoming) incoming->push_back(edge);
    };
    auto shared = [&](Vertex const& p) {
      for (auto const& other : branches)
        if (&other != &branch)
          for (auto const& v : other.vertices)
            if (glm::length(horizontal(v.position - p.position)) < .01f) return true;
      return false;
    };
    auto mix = [width](Vertex const& a, Vertex const& b, float t) {
      return Vertex{glm::mix(a.position,b.position,t),
                    std::lerp(a.width ? a.width : width,b.width ? b.width : width,t)};
    };
    for (std::size_t i = 0; i < nodes.size(); ++i)
    {
      auto const& p = nodes[i];
      auto const edge = loop && !i ? nodes.size() : i;
      float amount = p.rounding < 0.f ? reach : p.rounding;
      if ((!loop && (i == 0 || i + 1 == nodes.size())) || amount <= 0.f || shared(p))
      {
        append(p,edge);
        continue;
      }
      auto const& a = nodes[i ? i - 1 : nodes.size() - 1];
      auto const& b = nodes[(i + 1) % nodes.size()];
      auto const left = horizontal(a.position - p.position), right = horizontal(b.position - p.position);
      float la = glm::length(left), lb = glm::length(right);
      // Leave space for the next bend. Straight sections need no extra samples.
      float cut = std::min({amount, .49f * la, .49f * lb});
      if (cut < .03f || std::abs(glm::dot(left,right)) > .9999f * la * lb)
      {
        append(p,edge);
        continue;
      }
      auto first = mix(p,a,cut/la), last = mix(p,b,cut/lb);
      int steps = 2 * std::clamp(int(std::ceil(std::sqrt(cut))), 2, 8);
      for (int j = 0; j <= steps; ++j)
      {
        float t = float(j) / steps;
        append(mix(mix(first,p,t),mix(p,last,t),t), j <= steps/2 ? edge : i+1);
      }
    }
    if (loop) append(curve.vertices.front(),nodes.size());
    return curve;
  }

  struct Spray
  {
    float amount = 0.f;
    float spread = 1.5f;
    float patchSize = 3.f;
    std::uint32_t seed = 1;
    bool operator==(Spray const&) const = default;
  };

  // Stable world-space patches, independent of tile, branch and sample order.
  inline float noise(glm::vec2 p, std::uint32_t seed)
  {
    auto const cell = glm::floor(p);
    auto sample = [seed](int x, int z) {
      auto h = seed ^ (std::uint32_t(x) * 0x9e3779b9u) ^ (std::uint32_t(z) * 0x85ebca6bu);
      h ^= h >> 16;
      h *= 0x7feb352du;
      h ^= h >> 15;
      h *= 0x846ca68bu;
      h ^= h >> 16;
      return float(h >> 8) / 16777215.f;
    };
    int x = int(cell.x), z = int(cell.y);
    float tx = ease(p.x - cell.x), tz = ease(p.y - cell.y);
    return std::lerp(std::lerp(sample(x,z),sample(x+1,z),tx),
                     std::lerp(sample(x,z+1),sample(x+1,z+1),tx),tz);
  }

  struct Segment
  {
    Vertex start;
    Vertex end;
    bool operator==(Segment const&) const = default;
  };

  // Each segment already has its effective endpoint widths and sampled bends.
  // Exact equality avoids a lossy hash or tolerance hiding a small edit.
  struct PaintFootprint
  {
    float left, right, opacity;
    Spray spray;
    std::uint64_t holes;
    std::uint32_t stamp;
    std::vector<Segment> segments;
    bool operator==(PaintFootprint const&) const = default;
  };

  struct Coverage
  {
    float surface = 0.f;
    float footprint = 0.f;
    float grade = 0.f;
    float height = 0.f;
  };

  inline Coverage coverage(glm::vec2 p, std::vector<Segment> const& segments, float leftShoulder, float rightShoulder,
                           Spray const& spray = {})
  {
    Coverage result;
    float irregularity = 0.f, wear = 0.f;
    if (spray.amount > 0.f)
    {
      auto const uv = p / spray.patchSize;
      auto const patches = noise(uv,spray.seed);
      auto const grain = noise(p / TEXDETAILSIZE,spray.seed + 11u);
      irregularity = spray.spread * spray.amount * (1.35f * (patches - .5f) + .65f * (grain - .5f));
      wear = spray.amount * (.65f * grain + .35f * noise(uv * 2.7f,spray.seed + 37u));
    }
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
      if (edge > std::max(shoulder, TEXDETAILSIZE) + 1.55f * spray.amount * spray.spread)
        continue;
      float const feather = std::min(TEXDETAILSIZE, halfWidth * .5f);
      float const surface = 1.f - ease((edge + feather) / (2.f * feather));
      float const footprint = shoulder <= feather ? surface : 1.f - ease(std::max(0.f, edge) / shoulder);
      if (spray.amount > 0.f)
      {
        // Keep a connected core. Break up both the paving/shoulder transition
        // and the fade into existing terrain, leaving the height profile alone.
        float const fade = ease((offset / halfWidth - .32f) / .86f);
        float const rim = edge - irregularity * fade;
        float const blend = feather + spray.amount * std::min(spray.spread,halfWidth) * .55f;
        float const paving = 1.f - ease((rim + blend) / (2.f * blend));
        float const outside = std::max(shoulder,feather) + spray.amount * spray.spread * .45f;
        float const paint = shoulder <= feather ? paving : std::max(paving,1.f - ease(rim / outside));
        result.surface = std::max(result.surface,paving * (1.f - wear * (.12f + .86f * fade)));
        result.footprint = std::max(result.footprint,paint * (1.f - wear * (.06f + .9f * fade)));
      }
      else
      {
        result.surface = std::max(result.surface, surface);
        result.footprint = std::max(result.footprint, footprint);
      }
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
