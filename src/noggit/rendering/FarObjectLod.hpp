// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/formats/adt/RetailObjectTables.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtx/euler_angles.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <unordered_set>
#include <vector>

namespace Noggit::Rendering::FarObjectLod
{
  // Process candidates in decreasing screen size. Repeated trees reuse the
  // same mesh. A new landmark must be able to displace an old, smaller mesh
  // even when both sets remain visible and the cache is full.
  struct MeshBudget
  {
    std::unordered_set<std::uint32_t> selected;
    bool admit(std::uint32_t id, unsigned limit)
    {
      if (selected.size() >= limit) return selected.contains(id);
      selected.insert(id);
      return true;
    }
  };

  // Keep the viewport's OBJ1 records separate from editable OBJ0 placements.
  struct Placement
  {
    std::uint32_t fileId, uid;
    glm::vec3 position, angles;
    glm::vec3 low, high;
    float scale, size;
    bool wmo;

    glm::mat4 transform() const
    {
      auto matrix = glm::translate(glm::mat4(1.f), position);
      matrix *= glm::eulerAngleYZX(glm::radians(angles.y - 90.f),
                                   glm::radians(-angles.x), glm::radians(angles.z));
      return glm::scale(matrix, glm::vec3(scale));
    }

    // Approximate height as a fraction of the viewport, independent of resolution.
    // Use the bounds centre: a tower's pivot can be well below its silhouette.
    float priority(glm::vec3 const& eye, float projectionY, float reach, bool retained) const
    {
      float const distance = glm::distance(eye, (low + high) * .5f);
      if (distance > reach + size || distance < 1.f) return 0.f;
      float const fraction = size * .5f * std::abs(projectionY) / distance;
      float const threshold = wmo ? .035f : .024f;
      return fraction >= threshold * (retained ? .8f : 1.f) ? fraction : 0.f;
    }
  };

  inline std::vector<Placement> read(Formats::ADT::RetailObjectTables::Bytes const& bytes)
  {
    namespace Tables = Formats::ADT::RetailObjectTables;
    auto const chunks = Tables::chunks(bytes);
    std::vector<Placement> result;
    // MLFD is optional (e.g. Eastern Kingdoms 39_11). MLDD and MLMD are
    // parallel to MLDX and MLMX even for files without level ranges.
    for (bool wmo : {false, true})
    {
      auto const* records = wmo ? "DMLM" : "DDLM";
      auto const* bounds = wmo ? "XMLM" : "XDLM";
      std::size_t const stride = wmo ? 40 : 36;
      auto const count = Tables::count(chunks, records, stride);
      if (count != Tables::count(chunks, bounds, 28))
        throw std::runtime_error("Mismatched OBJ1 placement and bounds tables");
      for (std::size_t i = 0; i < count; ++i)
      {
        std::size_t const at = chunks.at(records).offset + stride * i;
        std::array<float, 6> placement;
        std::array<float, 7> box;
        std::memcpy(placement.data(), bytes.data() + at + 8, 24);
        std::memcpy(box.data(), bytes.data() + chunks.at(bounds).offset + 28 * i, 28);
        auto finite = [](float n) { return std::isfinite(n); };
        if (!std::all_of(placement.begin(), placement.end(), finite) ||
            !std::all_of(box.begin(), box.end(), finite)) continue;
        // The placement is in ADT coordinates, the bounds are in server
        // coordinates (X and Y inverted about the centre, Z up).
        constexpr float midpoint = 32.f * (1600.f / 3.f);
        glm::vec3 const low(midpoint - box[4], box[2], midpoint - box[3]);
        glm::vec3 const high(midpoint - box[1], box[5], midpoint - box[0]);
        auto const span = high - low;
        float const size = std::max({span.x, span.y, span.z});
        if (glm::any(glm::lessThan(span, glm::vec3(0.f))) || size < 12.f || !finite(size)) continue;
        auto const id = Tables::word(bytes, at);
        auto const uid = Tables::word(bytes, at + 4);
        auto const tail = Tables::word(bytes, at + stride - 4);
        auto scale = wmo ? tail >> 16 : tail & 0xffffu;
        if (wmo && !scale) scale = 1024;
        if (!id || !uid || !scale) continue;
        result.push_back({id, uid, {placement[0], placement[1], placement[2]},
                          {placement[3], placement[4], placement[5]}, low, high,
                          scale / 1024.f, size, wmo});
      }
    }
    return result;
  }
}
