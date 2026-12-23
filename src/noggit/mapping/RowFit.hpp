// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <vector>

namespace Noggit::Mapping::RowFit
{
  using Corners = std::array<glm::vec3, 8>;
  struct Span
  {
    float low = std::numeric_limits<float>::max();
    float high = std::numeric_limits<float>::lowest();
    float length() const { return high - low; }
  };

  // The world-space corners already include pitch, roll, yaw and scale.
  // Project onto the inverse-rotated axis to account for a new heading.
  inline Span project(Corners const& box, glm::vec3 origin, glm::vec2 axis, float yawDelta = 0.f)
  {
    auto const angle = glm::radians(yawDelta);
    auto const c = std::cos(angle), s = std::sin(angle);
    glm::vec2 const local(c * axis.x - s * axis.y, s * axis.x + c * axis.y);
    Span span;
    for (auto const& p : box)
    {
      float d = glm::dot(glm::vec2(p.x - origin.x, p.z - origin.z), local);
      if (!std::isfinite(d)) throw std::runtime_error("Invalid model bounds.");
      span.low = std::min(span.low, d);
      span.high = std::max(span.high, d);
    }
    return span;
  }

  // Keep the remaining distance across polyline vertices (even very short
  // freehand segments). Only the segment containing the pivot owns a copy.
  inline std::vector<float> anchors(std::vector<float> const& distances, std::vector<Span> const& spans, float gap)
  {
    std::vector<float> result;
    double nextEdge = 0;
    for (std::size_t i = 0; i < spans.size(); ++i)
    {
      auto const& span = spans[i];
      if (span.length() < .01f || !std::isfinite(span.length()))
        throw std::runtime_error("Model has no usable length on this axis. Use manual spacing.");
      for (;;)
      {
        float const anchor = std::max(distances[i], float(nextEdge - span.low));
        if (anchor >= distances[i + 1] && i + 1 < spans.size()) break;
        if (anchor > distances.back() || anchor + span.high > distances.back() + .001f) break;
        if (result.size() == 200) throw std::runtime_error("A row can contain at most 200 objects.");
        result.push_back(anchor);
        nextEdge = double(anchor) + span.high + gap;
      }
    }
    if (result.empty()) throw std::runtime_error("No complete model fits. Extend the line or use manual spacing.");
    return result;
  }

  struct Footprint
  {
    glm::vec2 center, along, across, half;
    float low, high;
    float radius(glm::vec2 axis) const
    {
      return half.x * std::abs(glm::dot(along, axis)) + half.y * std::abs(glm::dot(across, axis));
    }
    std::array<glm::vec2, 4> corners() const
    {
      auto const a = half.x * along, b = half.y * across;
      return {center - a - b, center + a - b, center + a + b, center - a + b};
    }
  };

  inline Footprint footprint(Corners const& box, float yaw)
  {
    auto const angle = glm::radians(yaw);
    glm::vec2 const along(std::sin(angle), std::cos(angle)), across(-along.y, along.x);
    auto const a = project(box, box.front(), along), b = project(box, box.front(), across);
    auto const center = glm::vec2(box.front().x, box.front().z)
        + .5f * ((a.low + a.high) * along + (b.low + b.high) * across);
    auto const [low, high] = std::minmax_element(box.begin(), box.end(),
        [](auto const& x, auto const& y) { return x.y < y.y; });
    return {center, along, across, {.5f * a.length(), .5f * b.length()}, low->y, high->y};
  }

  // Conservative for tilted models. Allow for world-coordinate float precision
  // at ADT boundaries so two touching sections are not reported as overlapping.
  inline bool overlaps(Footprint const& a, Footprint const& b)
  {
    if (a.high < b.low || b.high < a.low) return false;
    for (auto axis : {a.along, a.across, b.along, b.across})
      if (std::abs(glm::dot(a.center - b.center, axis)) + .005f >= a.radius(axis) + b.radius(axis))
        return false;
    return true;
  }
}
