// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <glm/glm.hpp>
#include <optional>
#include <vector>
#include <cstdint>
#include <cstddef>
#include <string>
#include <string_view>

namespace Noggit::Rendering
{
  inline bool hasDecalBasename(std::string_view path)
  {
    auto const slash = path.find_last_of("/\\");
    std::string name(path.substr(slash == std::string_view::npos ? 0 : slash + 1));
    for (char& c : name)
      if (c >= 'A' && c <= 'Z')
        c += 'a' - 'A';
    return name.find("decal") != std::string::npos && name.find("nodecal") == std::string::npos;
  }

  // Batch projection flags are distinct from M2RenderFlags and alpha blending.
  // Layer-combined materials are kept intact unless the whole asset is a decal.
  inline bool isSurfaceDecal(std::uint8_t batchFlags, std::string_view modelPath,
                             std::size_t textureCount, std::string_view texturePath,
                             bool layeredGeometry = false)
  {
    if (hasDecalBasename(modelPath))
      return true;
    if (layeredGeometry)
      return false;
    return (batchFlags & 0x24u) != 0 || (textureCount == 1 && hasDecalBasename(texturePath));
  }

  // Accept only flat, unlit SKIN surface materials without depth writes.
  // Glows on a prop, billboard meshes and generic transparent models retain their geometry.
  inline bool hasTerrainDecalMaterial(unsigned flags, unsigned shader, unsigned stages, unsigned blend)
  {
    return ((flags & 4u) && shader == 0x10 && stages == 1 && blend == 7)
        || ((flags & 0x80u) && (blend == 2 || blend == 4 || blend == 7)
            && ((shader == 0x4014 && (stages == 2 || stages == 3))
                || (shader == 0x14 && stages == 2)));
  }

  struct DecalVertex
  {
    glm::vec3 position; // XZ relative to the MCNK origin, Y in world space.
    glm::vec2 uv;
    float offset; // Signed distance to the authored plane, in projection half-depths.
    glm::vec2 chunk; // Absolute chunk coordinates. Sent with offset as texcoord2.
  };
  static_assert(offsetof(DecalVertex, chunk) == offsetof(DecalVertex, offset) + sizeof(float));

  struct DecalFootprint
  {
    glm::vec3 origin, u, v;
    glm::mat2 inverseXZ;
    glm::vec2 lower, upper;
    float depth;

    static glm::vec2 xz(glm::vec3 p) { return {p.x, p.z}; }

    static std::optional<DecalFootprint> make(std::array<glm::vec3, 4> const& corners,
                                              glm::mat4 const& transform)
    {
      DecalFootprint out;
      out.origin = transform * glm::vec4(corners[0], 1.f);
      out.u = glm::mat3(transform) * (corners[1] - corners[0]);
      out.v = glm::mat3(transform) * (corners[2] - corners[0]);
      glm::mat2 const axes(xz(out.u), xz(out.v));
      float const area = glm::length(glm::cross(out.u, out.v));
      // Avoid turning a wall, degenerate transform or map-sized plane into a terrain decal.
      float const span = std::max(glm::length(out.u), glm::length(out.v));
      if (!(area > 1e-5f && span <= 128.f && std::abs(glm::determinant(axes)) >= area * 0.5f))
        return std::nullopt;
      out.inverseXZ = glm::inverse(axes);
      glm::vec2 const center = xz(out.origin + 0.5f * (out.u + out.v));
      glm::vec2 const half = 0.5f * (glm::abs(axes[0]) + glm::abs(axes[1]));
      out.lower = center - half;
      out.upper = center + half;
      if (!(std::isfinite(out.origin.y) && std::isfinite(center.x) && std::isfinite(center.y)))
        return std::nullopt;
      // Local volume, bounded even for large stamps. Avoid painting unrelated cliff faces.
      out.depth = std::clamp(span * 0.25f, 4.f, 8.f);
      return out;
    }

    DecalVertex sample(glm::vec3 p) const
    {
      glm::vec2 const uv = inverseXZ * xz(p - origin);
      float const offset = (p.y - origin.y - u.y * uv.x - v.y * uv.y) / depth;
      return {p, uv, offset, glm::vec2(0)};
    }

    // Mirror the MCNK diamond topology (9 corners + 8 centers per row).
    // Only the rasterizer clips triangles at the footprint, keeping shared edges identical.
    void appendChunk(std::vector<DecalVertex>& vertices, glm::ivec2 chunk, float step,
                     glm::vec3 const* heights, std::uint64_t holes) const
    {
      glm::vec2 const base = glm::vec2(chunk / 16) * (128.f * step)
                           + glm::vec2(chunk % 16) * (8.f * step);
      for (int z = 0; z < 8; ++z)
      for (int x = 0; x < 8; ++x)
      {
        if (holes & (std::uint64_t(1) << (z * 8 + x))) continue;
        glm::vec2 const start = base + step * glm::vec2(x, z);
        if (start.x >= upper.x || start.y >= upper.y
            || start.x + step <= lower.x || start.y + step <= lower.y) continue;
        int const k = z * 17 + x;
        auto at = [&](int index, float dx, float dz) {
          // Use the same half-step addition as WorldRender::setupChunkBuffers.
          // Subtracting a rounded world origin loses precision at distant tiles.
          float const localX = dx == .5f ? x * step + step * .5f : (x + dx) * step;
          float const localZ = (z + dz) * step;
          auto vertex = sample({base.x + localX, heights[k + index].y, base.y + localZ});
          vertex.position.x = localX;
          vertex.position.z = localZ;
          vertex.chunk = glm::vec2(chunk);
          return vertex;
        };
        std::array<DecalVertex, 5> const cell{at(0,0,0), at(1,1,0), at(18,1,1),
                                              at(17,0,1), at(9,.5f,.5f)};
        for (int j = 0; j < 4; ++j)
        {
          auto const& a = cell[j];
          auto const& b = cell[(j + 1) % 4];
          auto const& c = cell[4];
          if (std::min({a.offset,b.offset,c.offset}) > 1.f
              || std::max({a.offset,b.offset,c.offset}) < -1.f) continue;
          vertices.insert(vertices.end(), {a,c,b});
        }
      }
    }
  };

  inline int surfaceDecalMode(bool retail, bool exporting, int setting)
  {
    return retail && !exporting && setting >= 0 && setting <= 2 ? setting : 0;
  }
}
