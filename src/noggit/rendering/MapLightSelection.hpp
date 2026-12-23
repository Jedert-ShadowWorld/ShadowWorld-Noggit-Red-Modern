#pragma once

#include <noggit/formats/wdt/RetailMapLights.hpp>

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <span>

namespace Noggit::Rendering::MapLightSelection
{
  using PointLight = Formats::RetailMapLights::PointLight;

  inline bool showRadius(std::uint32_t id, bool all,
      std::optional<std::uint32_t> selected, std::optional<std::uint32_t> hovered)
  {
    return all || selected == id || hovered == id;
  }

  // Pick among sources retained for the clicked region of the preview.
  inline std::optional<std::uint32_t> handleAt(std::span<PointLight const> lights,
      glm::mat4 const& viewProjection, glm::vec2 mouse, glm::vec2 viewport,
      std::optional<glm::vec3> terrainHit = {})
  {
    if (!(viewport.x > 0.f && viewport.y > 0.f))
      return {};
    float bestDistance = 9.f * 9.f;
    float bestDepth = 2.f;
    std::optional<std::uint32_t> result;
    auto const terrainClip = terrainHit ? viewProjection * glm::vec4(*terrainHit, 1.f) : glm::vec4(0.f);
    for (auto const& light : lights)
    {
      auto const clip = viewProjection * glm::vec4(light.position, 1.f);
      if (!(clip.w > 0.f))
        continue;
      auto const ndc = glm::vec3(clip) / clip.w;
      if (!std::isfinite(ndc.x) || !std::isfinite(ndc.y) || !std::isfinite(ndc.z)
          || std::abs(ndc.x) > 1.f || std::abs(ndc.y) > 1.f || std::abs(ndc.z) > 1.f
          || (terrainClip.w > 0.f && ndc.z > terrainClip.z / terrainClip.w + 0.0001f))
        continue;
      glm::vec2 const screen{(ndc.x + 1.f) * viewport.x * 0.5f,
                             (1.f - ndc.y) * viewport.y * 0.5f};
      auto const delta = screen - mouse;
      float const distance = glm::dot(delta, delta);
      if (distance < bestDistance || (distance == bestDistance && ndc.z < bestDepth))
      {
        bestDistance = distance;
        bestDepth = ndc.z;
        result = light.id;
      }
    }
    return result;
  }

  inline std::optional<std::uint32_t> contributorAt(std::span<PointLight const> lights,
      glm::vec3 position, glm::vec3 normal = {0.f, 1.f, 0.f})
  {
    float const normalLength = glm::length(normal);
    if (!(normalLength > 0.f) || !std::isfinite(normalLength))
      return {};
    normal /= normalLength;
    float bestContribution = 0.f;
    std::optional<std::uint32_t> result;
    for (auto const& light : lights)
    {
      auto const offset = light.position - position;
      float const distance = glm::length(offset);
      if (!(distance > 0.f && distance < light.attenuationEnd && light.intensity > 0.f
            && light.attenuationStart >= 0.f && light.attenuationStart <= light.attenuationEnd)
          || !std::isfinite(light.attenuationEnd) || !std::isfinite(light.intensity))
        continue;
      float const attenuation = std::clamp((light.attenuationEnd - distance)
          / std::max(light.attenuationEnd - light.attenuationStart, 0.0001f), 0.f, 1.f);
      // Match the terrain shader's attenuation and diffuse term. Peak RGB keeps
      // a saturated purple pool selectable even with little green/luminance.
      float const peak = static_cast<float>(std::max({light.color[0], light.color[1], light.color[2]}))
          * (light.intensity / 255.f) * attenuation;
      float const contribution = peak * peak * std::max(glm::dot(normal, offset) / distance, 0.f);
      if (std::isfinite(contribution) && contribution > bestContribution)
      {
        bestContribution = contribution;
        result = light.id;
      }
    }
    return result;
  }

  inline std::optional<std::uint32_t> volumeAt(std::span<PointLight const> drawn,
      glm::mat4 const& viewProjection, glm::vec2 mouse, glm::vec2 viewport,
      std::optional<glm::vec3> terrainHit)
  {
    if (drawn.empty() || !(viewport.x > 0.f && viewport.y > 0.f)) return {};
    glm::dvec2 const ndc{2. * mouse.x / viewport.x - 1., 1. - 2. * mouse.y / viewport.y};
    glm::dmat4 const matrix(viewProjection);
    auto const inverse = glm::inverse(matrix);
    auto const nearClip = inverse * glm::dvec4(ndc, -1., 1.);
    auto const middleClip = inverse * glm::dvec4(ndc, 0., 1.);
    if (nearClip.w == 0. || middleClip.w == 0.) return {};
    auto const origin = glm::dvec3(nearClip) / nearClip.w;
    auto const direction = glm::normalize(glm::dvec3(middleClip) / middleClip.w - origin);
    double nearest = terrainHit ? glm::dot(glm::dvec3(*terrainHit) - origin, direction)
                                : std::numeric_limits<double>::infinity();
    std::optional<std::uint32_t> result;
    for (auto const& light : drawn)
    {
      double const radius = light.attenuationEnd;
      if (!(radius > 0.) || !std::isfinite(radius)) continue;
      auto const delta = origin - glm::dvec3(light.position);
      double const along = glm::dot(delta, direction);
      double const c = glm::dot(delta, delta) - radius * radius;
      double const discriminant = along * along - c;
      // A volume surrounding the camera has no front shell at the cursor.
      if (c <= 0. || discriminant < 0.) continue;
      double const entry = -along - std::sqrt(discriminant);
      if (!(entry >= 0. && entry < nearest)) continue;
      auto const clip = matrix * glm::dvec4(origin + entry * direction, 1.);
      if (!(clip.w > 0. && clip.z <= clip.w)) continue;
      nearest = entry;
      result = light.id;
    }
    return result;
  }

  inline std::optional<std::uint32_t> pickAt(std::span<PointLight const> preview,
      std::span<PointLight const> drawnHandles, glm::mat4 const& viewProjection,
      glm::vec2 mouse, glm::vec2 viewport, std::optional<glm::vec3> terrainHit,
      glm::vec3 normal = {0.f, 1.f, 0.f}, bool allRadii = true,
      std::optional<std::uint32_t> selected = {})
  {
    if (auto const handle = handleAt(drawnHandles, viewProjection, mouse, viewport, terrainHit))
      return handle;
    if (terrainHit)
      if (auto const contributor = contributorAt(preview, *terrainHit, normal))
        return contributor;
    if (allRadii) return volumeAt(drawnHandles, viewProjection, mouse, viewport, terrainHit);
    for (auto const& light : drawnHandles)
      if (selected == light.id)
        return volumeAt({&light, 1}, viewProjection, mouse, viewport, terrainHit);
    return {};
  }
}
