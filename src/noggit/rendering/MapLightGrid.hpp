// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace Noggit::Rendering::MapLightGrid
{
  // Keep the full std140 lighting block within the 16 KiB OpenGL minimum.
  inline constexpr int Columns = 7, Rows = 4, Guaranteed = 16, Capacity = 32;
  inline constexpr int Cells = Columns * Rows, Slots = Cells * Guaranteed;

  inline glm::ivec2 cellForUV(glm::vec2 uv)
  {
    auto const scaled = glm::clamp(uv, glm::vec2(0.f), glm::vec2(1.f)) * glm::vec2(Columns, Rows);
    return glm::min(glm::ivec2(scaled), glm::ivec2(Columns - 1, Rows - 1));
  }

  inline glm::ivec2 mouseCell(glm::vec2 mouse, glm::vec2 logicalSize, glm::vec2 framebufferSize)
  {
    // Use the center of the same physical pixel as gl_FragCoord. A top-left
    // logical mouse coordinate exactly on a cell edge otherwise picks the
    // neighboring row at 100% and fractional Windows display scales.
    auto uv = (glm::floor(mouse * framebufferSize / logicalSize) + .5f) / framebufferSize;
    return cellForUV({uv.x, 1.f - uv.y});
  }

  struct Bounds { glm::ivec2 first, last; };

  // Conservative screen bounds of a world-space sphere, also valid for an
  // orthographic camera. A sphere crossing the eye plane can cover any cell.
  class Projection
  {
  public:
    explicit Projection(glm::mat4 const& mvp) : _mvp(mvp)
    {
      for (int row = 0; row < 4; ++row)
        _rowLengths[row] = glm::length(glm::vec3(mvp[0][row], mvp[1][row], mvp[2][row]));
    }

    std::optional<Bounds> bounds(glm::vec3 center, float radius) const
    {
      auto const clip = _mvp * glm::vec4(center, 1.f);
      auto const extent = _rowLengths * radius;
      float nearW = clip.w - extent.w, farW = clip.w + extent.w;
      if (!(farW > 0.f)) return {};
      if (nearW <= 0.f) return Bounds{{0, 0}, {Columns - 1, Rows - 1}};

      glm::vec2 lower = glm::vec2(clip - extent), upper = glm::vec2(clip + extent);
      lower = glm::min(lower / nearW, lower / farW);
      upper = glm::max(upper / nearW, upper / farW);
      if (lower.x > 1.f || lower.y > 1.f || upper.x < -1.f || upper.y < -1.f) return {};
      return Bounds{cellForUV(lower * .5f + .5f), cellForUV(upper * .5f + .5f)};
    }

  private:
    glm::mat4 _mvp;
    glm::vec4 _rowLengths;
  };

  struct Candidate
  {
    std::size_t index;
    std::uint32_t id;
    float score;
  };

  struct Bucket
  {
    std::array<Candidate, Capacity> points;
    int count = 0;
    // The heap root is the weakest source. ID breaks ties independently of
    // camera motion or file order.
    static bool stronger(Candidate const& a, Candidate const& b)
    {
      return a.score == b.score ? a.id < b.id : a.score > b.score;
    }
    void offer(Candidate candidate)
    {
      if (count == Capacity)
      {
        if (!stronger(candidate, points.front())) return;
        std::pop_heap(points.begin(), points.end(), stronger);
        --count;
      }
      points[count++] = candidate;
      std::push_heap(points.begin(), points.begin() + count, stronger);
    }
  };

  // Each occupied cell first reserves an equal share. Dense cells can then
  // borrow the slots left unused by sky and sparsely lit parts of the frame.
  inline std::array<int, Cells> counts(std::array<Bucket, Cells> const& buckets)
  {
    std::array<int, Cells> kept{};
    int remaining = Slots;
    for (int cell = 0; cell < Cells; ++cell)
    {
      kept[cell] = std::min(buckets[cell].count, Guaranteed);
      remaining -= kept[cell];
    }
    for (int level = Guaranteed; level < Capacity && remaining > 0; ++level)
      for (int cell = 0; cell < Cells && remaining > 0; ++cell)
        if (buckets[cell].count > level)
        {
          ++kept[cell];
          --remaining;
        }
    return kept;
  }
}
