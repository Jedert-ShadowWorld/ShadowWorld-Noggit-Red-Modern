// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace Noggit::DetailDoodads
{
  // Extra fields in the in-memory Retail projection only. The first 3/11
  // columns are the editor's existing DBC view and remain its write contract.
  enum DoodadColumns : unsigned { SizeMin = 3, SizeMax, RotationMin, RotationMax, DoodadFields };
  enum EffectColumns : unsigned { SplatDensity = 11, EffectFields = SplatDensity + 4 };

  // Match TileRender's GL_LINEAR, CLAMP_TO_EDGE shadow lookup at the root of
  // the placement. The terrain UVs span 0..8 across one 64x64 MCSH layer.
  inline std::uint8_t sampleShadow(std::uint8_t const (&map)[64 * 64], float u, float v)
  {
    float const x = std::clamp(u * 8.f - 0.5f, 0.f, 63.f);
    float const y = std::clamp(v * 8.f - 0.5f, 0.f, 63.f);
    int const x0 = static_cast<int>(x), y0 = static_cast<int>(y);
    int const x1 = std::min(x0 + 1, 63), y1 = std::min(y0 + 1, 63);
    auto row = [&](int j) {
      float const a = map[j * 64 + x0];
      return a + (map[j * 64 + x1] - a) * (x - x0);
    };
    float const a = row(y0);
    return static_cast<std::uint8_t>(a + (row(y1) - a) * (y - y0) + 0.5f);
  }

  struct Variation
  {
    float size_min = 0.67f, size_max = 1.33f;
    float rotation_min = 0.f, rotation_max = 360.f;

    static Variation fromRow(float s0, float s1, float r0, float r1)
    {
      Variation result;
      if (s0 > 0.f && s1 >= s0 && std::isfinite(s1))
      {
        result.size_min = s0;
        result.size_max = s1;
      }
      if (std::isfinite(r0) && std::isfinite(r1) && r0 <= r1 && (s1 > 0.f || r0 != 0.f || r1 != 0.f))
      {
        result.rotation_min = r0;
        result.rotation_max = r1;
      }
      return result;
    }

    float scale(float sample) const
    {
      if (size_min == 0.67f && size_max == 1.33f) return sample * 0.33f + 1.f;
      return size_min + (size_max - size_min) * ((sample + 1.f) * 0.5f);
    }
    float angle(float sample) const
    {
      constexpr float pi = 3.1415927f;
      if (rotation_min == 0.f && rotation_max == 360.f) return (sample + 1.f) * pi;
      return (rotation_min + (rotation_max - rotation_min) * ((sample + 1.f) * 0.5f)) * (pi / 180.f);
    }
  };

  struct DoodadChoices
  {
    std::array<int, 4> ids{};
    std::vector<std::uint8_t> cycle;

    void build(std::array<int, 4> weights, bool retail)
    {
      // Retail uses byte weights, often totalling 100. Writing them modulo
      // 16 erases the first variants. Retain the legacy scatter for a sum
      // of 16, and use the whole authored cycle for other Retail totals.
      unsigned total = 0;
      for (int& weight : weights)
      {
        weight = retail ? std::clamp(weight, 0, 255) : std::max(weight, 0);
        total += weight;
      }
      unsigned const size = retail && total ? total : 16;
      unsigned const stride = size % 13 ? 13 : 1;
      cycle.resize(size);
      std::uint64_t cursor = 0;
      for (unsigned k = 0; k < weights.size(); ++k)
      {
        // Earlier full turns of a single variant are overwritten.
        if (weights[k] > static_cast<int>(size)) cursor += weights[k] - size;
        for (int n = 0; n < std::min(weights[k], static_cast<int>(size)); ++n)
          cycle[(cursor++ * stride) % size] = static_cast<std::uint8_t>(k);
      }
      for (; cursor < size; ++cursor)
        cycle[(cursor * stride) % size] = static_cast<std::uint8_t>(cursor & 3);
    }

    unsigned slot(unsigned pick, unsigned attempt, unsigned attemptsPerPick) const
    {
      // On a 100-weight row, 16 picks of 7 attempts would only ever sample
      // the first 22 entries with the short legacy sliding window.
      auto const offset = cycle.size() > 16 ? std::uint64_t{pick} * attemptsPerPick : pick;
      return cycle[(offset + attempt) % cycle.size()];
    }
  };

  // Model indices have already gone through the skin lookup. A submesh's
  // vstart/vcount instead refer to that lookup, not to the M2 vertex array.
  struct VertexSpan
  {
    std::uint32_t start = 0;
    std::uint32_t count = 0;
  };
  inline VertexSpan vertexSpan(std::vector<std::uint16_t> const& indices, std::size_t vertexCount,
                               std::size_t first, std::size_t count)
  {
    if (!count || count % 3 || first > indices.size() || count > indices.size() - first)
      return {};
    auto const [lo, hi] = std::minmax_element(indices.begin() + first, indices.begin() + first + count);
    if (*hi >= vertexCount) return {};
    return {*lo, static_cast<std::uint32_t>(*hi - *lo + 1)};
  }

  struct DrawGroup
  {
    void const* texture;
    std::uint16_t blend = 1;
    std::uint32_t vertices = 0, indices = 0;
    std::vector<std::uint32_t> members;
  };

  // Keep the 12340 limit in the old renderer. Retail can submit additional
  // groups from the same merged 32-bit index buffer without dropping models.
  struct DrawGroups
  {
    bool retail;
    unsigned budget;
    std::vector<DrawGroup> groups;
    std::size_t vertexCount = 0, indexCount = 0;

    bool add(void const* texture, std::uint32_t placement, unsigned vertices, unsigned indices,
             std::uint16_t blend = 1)
    {
      // Only Retail Alpha and Add cards bypass the traditional alpha key.
      if (!retail || (blend != 2 && blend != 4)) blend = 1;
      auto group = std::find_if(groups.begin(), groups.end(), [&](DrawGroup const& g) {
        return g.texture == texture && g.blend == blend
            && g.vertices + vertices < budget && g.indices + indices < budget;
      });
      if (group == groups.end())
      {
        if (!retail && groups.size() == 4) return false;
        groups.push_back({texture, blend});
        group = groups.end() - 1;
      }
      group->members.push_back(placement);
      group->vertices += vertices;
      group->indices += indices;
      vertexCount += vertices;
      indexCount += indices;
      return true;
    }

    void orderMaterials()
    {
      // Establish cutout depth first, then translucent surfaces, then additive flecks.
      auto const earlier = [](DrawGroup const& a, DrawGroup const& b) { return a.blend < b.blend; };
      if (!std::is_sorted(groups.begin(), groups.end(), earlier))
        std::stable_sort(groups.begin(), groups.end(), earlier);
    }
  };
}
