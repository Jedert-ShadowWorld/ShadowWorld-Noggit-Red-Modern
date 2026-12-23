// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/MapHeaders.h>
#include <glm/glm.hpp>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace Noggit::Format
{
  // MOHD bit 2 selects direct LiquidType IDs. In older groups type 15
  // delegates the choice to each visible MLIQ tile.
  constexpr unsigned wmoLiquidId(unsigned group, bool direct, bool ocean, unsigned tile)
  {
    if (direct && group >= LIQUID_FIRST_NONBASIC_LIQUID_TYPE) return group;
    if (!direct && group >= LIQUID_END_BASIC_LIQUIDS) return group + 1;
    unsigned const basic = direct ? group - 1 : group == LIQUID_Green_Lava ? tile : group;
    switch (basic & liquid_basic_types_MASK)
    {
      case liquid_basic_types_ocean: return LIQUID_WMO_Ocean;
      case liquid_basic_types_magma: return LIQUID_WMO_Magma;
      case liquid_basic_types_slime: return LIQUID_WMO_Slime;
      default: return ocean ? LIQUID_WMO_Ocean : LIQUID_WMO_Water;
    }
  }

  struct WmoLiquidMesh
  {
    struct Range { unsigned id, first, count; };
    std::vector<Range> ranges;
    std::vector<glm::vec3> positions;
    std::vector<glm::vec2> texcoords;
    std::vector<float> depths;
    std::vector<std::uint16_t> indices;
    glm::vec3 lower{}, upper{};
  };

  // Payload immediately following the 30-byte MLIQ header. The first
  // vertex is not necessarily aligned for a native float load.
  inline WmoLiquidMesh readWmoLiquidMesh(std::span<char const> data, unsigned width, unsigned height,
      glm::vec3 origin, unsigned group, bool direct, bool ocean)
  {
    WmoLiquidMesh result;
    if (!width || !height || width > 512 || height > 512 || width * height > 16384) return result;
    unsigned const stride = width + 1;
    unsigned const tileOffset = stride * (height + 1) * 8;
    if (data.size() < tileOffset + width * height || !std::isfinite(origin.x) || !std::isfinite(origin.y))
      return result;

    for (unsigned row = 0; row < height; ++row)
      for (unsigned col = 0; col < width; ++col)
      {
        unsigned const tile = static_cast<unsigned char>(data[tileOffset + row * width + col]);
        if (tile & 8u) continue;
        auto const id = wmoLiquidId(group, direct, ocean, tile);
        auto const first = static_cast<unsigned>(result.positions.size());
        unsigned const p = row * stride + col;
        for (auto v : {p, p + 1, p + stride + 1, p + stride})
        {
          auto const* vertex = data.data() + v * 8;
          float y;
          std::memcpy(&y, vertex + 4, sizeof(y));
          if (!std::isfinite(y)) return {};
          unsigned const x = v % stride, z = v / stride;
          glm::vec3 const pos(origin.x + x * UNITSIZE, y, -origin.y - z * UNITSIZE);
          if (result.positions.empty()) result.lower = result.upper = pos;
          result.lower = glm::min(result.lower, pos);
          result.upper = glm::max(result.upper, pos);
          result.positions.push_back(pos);
          if (tile & 2u)
          {
            std::int16_t uv[2];
            std::memcpy(uv, vertex, sizeof(uv));
            result.texcoords.emplace_back(uv[0] / 255.f, uv[1] / 255.f);
            result.depths.push_back(1.f);
          }
          else
          {
            result.texcoords.emplace_back(x, z);
            result.depths.push_back(static_cast<unsigned char>(*vertex) / 255.f);
          }
        }
        if (result.ranges.empty() || result.ranges.back().id != id)
          result.ranges.push_back({id, static_cast<unsigned>(result.indices.size()), 0});
        for (unsigned i : {0u, 1u, 2u, 2u, 3u, 0u})
          result.indices.push_back(static_cast<std::uint16_t>(first + i));
        result.ranges.back().count += 6;
      }
    return result;
  }
}
