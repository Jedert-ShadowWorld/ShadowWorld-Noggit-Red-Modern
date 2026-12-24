// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace Noggit::Rendering::MapLightGrid
{
  // Keep the full std140 lighting block within the 16 KiB OpenGL minimum.
  inline constexpr int Columns = 7, Rows = 4, Guaranteed = 16;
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

  // sqrt(clip.w) gives finer bins near the camera. Clamp the tail so
  // distant emitters and orthographic views cannot fall out of the grid.
  inline constexpr int Slices = 192;
  inline int slice(float w)
  {
    return int(std::min(std::sqrt(std::max(0.f, w)) * 3.f, float(Slices - 1)));
  }

  struct Bounds
  {
    glm::ivec2 first, last;
    int nearSlice = 0, farSlice = Slices - 1;
  };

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
      // Allow for separate projection/view products in the vertex shaders.
      int const first = slice(nearW - .05f), last = slice(farW + .05f);
      if (nearW <= 0.f) return Bounds{{0, 0}, {Columns - 1, Rows - 1}, first, last};

      glm::vec2 lower = glm::vec2(clip - extent), upper = glm::vec2(clip + extent);
      lower = glm::min(lower / nearW, lower / farW);
      upper = glm::max(upper / nearW, upper / farW);
      if (lower.x > 1.f || lower.y > 1.f || upper.x < -1.f || upper.y < -1.f) return {};
      return Bounds{cellForUV(lower * .5f + .5f), cellForUV(upper * .5f + .5f), first, last};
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
    Bounds bounds;
    bool fromWmo = false;
    bool shaped = false;
  };

  // Keep the CPU lists for picking. Entries refer to the same unique source
  // across every intersected cell, including the bounded OpenGL 4.1 path.
  struct Layout
  {
    std::vector<Candidate> sources;
    std::array<std::vector<int>, Cells> cells;

    void clear()
    {
      sources.clear();
      for (auto& cell : cells) cell.clear();
    }

    // Append only the links for the depth intervals intersecting each
    // sphere. Every cell retains the original source order for blending.
    void appendClusters(std::vector<glm::vec4>& data) const
    {
      std::array<int, Slices> cursor;
      for (int c = 0; c < Cells; ++c)
      {
        cursor.fill(0);
        for (int i : cells[c])
        {
          auto const& b = sources[i].bounds;
          for (int z = b.nearSlice; z <= b.farSlice; ++z) ++cursor[z];
        }
        int end = int(data.size() * 4);
        for (int z = 0; z < Slices; ++z)
        {
          int const count = cursor[z];
          data[c * Slices + z] = {float(end), float(count), 0.f, 0.f};
          cursor[z] = end;
          end += count;
        }
        data.resize((end + 3) / 4);
        for (int i : cells[c])
        {
          auto const& b = sources[i].bounds;
          for (int z = b.nearSlice; z <= b.farSlice; ++z)
          {
            int const link = cursor[z]++;
            data[link / 4][link % 4] = float(Cells * Slices + 2 * i);
          }
        }
      }
    }

    void build(bool bounded)
    {
      if (bounded)
      {
        std::sort(sources.begin(), sources.end(), [](auto const& a, auto const& b) {
          return a.score == b.score ? a.id < b.id : a.score > b.score;
        });
      }
      int remaining = Slots;
      int count = 0;
      for (auto const& source : sources)
      {
        auto const lo = source.bounds.first, hi = source.bounds.last;
        if (bounded)
        {
          // Cone and gradient data occupy two extra slot pairs once per emitter.
          int const cost = (hi.x - lo.x + 1) * (hi.y - lo.y + 1) + (source.shaped ? 2 : 0);
          if (cost > remaining) continue;
          remaining -= cost;
        }
        for (int y = lo.y; y <= hi.y; ++y)
          for (int x = lo.x; x <= hi.x; ++x)
            cells[y * Columns + x].push_back(count);
        sources[count++] = source;
      }
      sources.resize(count);
    }
  };
}
