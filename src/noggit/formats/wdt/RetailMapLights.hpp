#pragma once

#include <glm/vec3.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Noggit::Formats::RetailMapLights
{
  using Bytes = std::vector<char>;

  struct PointLight
  {
    std::uint32_t id = 0;
    glm::vec3 position{0.f}; // Editor coordinates
    std::array<std::uint8_t, 4> color{255, 255, 255, 0}; // RGBA
    float attenuationStart = 0.f;
    float attenuationEnd = 0.f;
    float intensity = 1.f;
    std::uint16_t tileX = 0;
    std::uint16_t tileY = 0;
    std::uint16_t flags = 0;
  };

  struct PointChanges
  {
    std::size_t added = 0;
    std::size_t updated = 0;
    std::size_t removed = 0;

    bool empty() const { return !added && !updated && !removed; }
  };

  std::vector<PointLight> parse(Bytes const& bytes);
  PointChanges changes(Bytes const& original, std::vector<PointLight> const& points);
  Bytes update(Bytes const& original, std::vector<PointLight> const& points);
  std::size_t spotCount(Bytes const& bytes);
  std::uint32_t nextPointId(Bytes const& bytes);
}
