// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/formats/wdt/RetailMapLights.hpp>
#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace Noggit::Format
{
  // The combined MODD ambient/direct override uses alpha as an index
  // into MOLT. The separate 0x02 path only supplies a direction.
  constexpr bool usesWmoDoodadLight(std::uint8_t flags)
  {
    return (flags & 0x4eu) == 0x0cu;
  }

  inline glm::vec3 wmoDoodadDirect(glm::vec3 ambient, glm::vec3 lamp)
  {
    auto const peak = [](glm::vec3 c) { return std::max({c.r, c.g, c.b}); };
    float const lampPeak = peak(lamp);
    if (lampPeak > 1.f && std::isfinite(lampPeak))
      return glm::clamp(lamp / lampPeak, glm::vec3(0.f), glm::vec3(1.f));
    // Raise value while preserving the authored MODD hue.
    float const value = peak(ambient);
    return value > 0.f ? ambient * std::max(1.f, (112.f / 255.f) / value) : glm::vec3(0.f);
  }

  // Approximate grayscale light cookies by three radial samples from the
  // 4x4 BC1 mip. Projectors share the normal light grid and require no
  // extra texture units. Unsupported textures leave the cone unmasked.
  inline glm::vec3 wmoCookieProfile(std::span<char const> blp)
  {
    auto field = [&](std::size_t offset)
    {
      std::uint32_t value;
      std::memcpy(&value, blp.data() + offset, 4);
      return value;
    };
    if (blp.size() < 148 || std::memcmp(blp.data(), "BLP2", 4) ||
        blp[8] != 2 || blp[10] != 0 || field(12) != field(16)) return glm::vec3(1.f);
    auto width = field(12);
    for (unsigned level = 0; level < 16 && width >= 4; ++level, width /= 2)
    {
      if (width != 4) continue;
      auto const offset = field(20 + 4 * level);
      if (field(84 + 4 * level) != 8 || offset < 148 || offset > blp.size()-8) break;
      auto const packed = field(offset), indices = field(offset + 4);
      auto const a = packed & 65535u, b = packed >> 16;
      // The green channel has the best precision in grayscale RGB565.
      float const x = float((a >> 5) & 63u) / 63.f, y = float((b >> 5) & 63u) / 63.f;
      float const palette[] = {x, y, a > b ? (2*x+y)/3 : (x+y)/2, a > b ? (x+2*y)/3 : 0.f};
      glm::vec3 sum(0.f);
      for (unsigned i = 0; i < 16; ++i)
      {
        int const ring = int(i%4 == 0 || i%4 == 3) + int(i < 4 || i >= 12);
        sum[ring] += palette[(indices >> (2*i)) & 3u];
      }
      return sum / glm::vec3(4,8,4);
    }
    return glm::vec3(1.f);
  }

  // MNLD is a root table. MNLR lists in adjacent groups can refer to the
  // same emitter, so a placement contributes each active record only once.
  struct WmoLight
  {
    Formats::RetailMapLights::PointLight point;
    std::uint32_t doodadSet{}, cookieId{};
    glm::vec3 cookie{1.f};
    glm::vec3 direction{0.f};
    glm::vec3 outerColor{0.f};
    float innerCos = -1.f, outerCos = -1.f;
    float blendStart{}, blendEnd{}, falloff{};

    bool active(std::span<std::uint16_t const> sets) const
    {
      return doodadSet == 0 || std::find(sets.begin(), sets.end(), doodadSet) != sets.end();
    }

    bool shaped() const { return innerCos > outerCos || blendEnd > blendStart; }

    // Drop the zero-energy tail from the screen grid. Keep the original
    // attenuation radius in the shader, independent of the colour ramp.
    float radius() const
    {
      return blendEnd > blendStart && outerColor == glm::vec3(0.f)
          ? std::min(point.attenuationEnd, blendEnd) : point.attenuationEnd;
    }

    WmoLight placed(glm::mat4 const& transform, float scale) const
    {
      auto copy = *this;
      copy.point.position = transform * glm::vec4(point.position, 1.f);
      copy.point.attenuationStart *= scale;
      copy.point.attenuationEnd *= scale;
      copy.blendStart *= scale;
      copy.blendEnd *= scale;
      if (innerCos > outerCos)
        copy.direction = glm::normalize(glm::mat3(transform) * direction);
      return copy;
    }

    std::array<glm::vec4, 3> shape() const
    {
      // When no distance ramp is present, its RGB slots carry the mask.
      if (cookieId && blendEnd == 0.f)
        return {glm::vec4(direction, outerCos), glm::vec4(cookie, innerCos),
                glm::vec4(point.attenuationStart, -1.f, 0.f, falloff)};
      return {glm::vec4(direction, outerCos), glm::vec4(outerColor * point.intensity, innerCos),
              glm::vec4(point.attenuationStart, blendStart, blendEnd, falloff)};
    }
  };

  inline std::vector<WmoLight> readWmoLights(std::span<char const> bytes)
  {
    constexpr std::size_t stride = 0xb8;
    std::vector<WmoLight> result;
    if (bytes.size() % stride) return result;
    result.reserve(bytes.size() / stride);
    for (std::size_t offset = 0; offset < bytes.size(); offset += stride)
    {
      auto read = [&](std::size_t field, auto& value)
      {
        std::memcpy(&value, bytes.data() + offset + field, sizeof(value));
      };
      auto color = [&](std::size_t field)
      {
        auto const* c = reinterpret_cast<std::uint8_t const*>(bytes.data() + offset + field);
        return std::array<std::uint8_t, 4>{c[2], c[1], c[0], c[3]};
      };
      WmoLight light;
      auto& point = light.point;
      std::uint32_t type, flags;
      read(0, type);
      read(4, point.id);
      read(8, flags);
      read(12, light.doodadSet);
      point.color = color(16);
      read(20, point.position.x);
      read(24, point.position.z);
      read(28, point.position.y);
      point.position.z = -point.position.z;
      read(44, point.attenuationStart);
      read(48, point.attenuationEnd);
      read(52, point.intensity);
      if (type > 1 || !std::isfinite(glm::dot(point.position, point.position)) ||
          !(point.attenuationStart >= 0.f && point.attenuationEnd >= point.attenuationStart &&
            point.attenuationEnd > 0.f && point.intensity > 0.f) ||
          !std::isfinite(point.attenuationEnd) || !std::isfinite(point.intensity)) continue;
      if (flags & 1u)
      {
        auto const outer = color(56);
        light.outerColor = glm::vec3(outer[0], outer[1], outer[2]) / 255.f;
        read(60, light.blendStart);
        read(64, light.blendEnd);
        if (!(light.blendStart >= 0.f && light.blendEnd > light.blendStart &&
              std::isfinite(light.blendEnd))) continue;
      }
      if (type == 1)
      {
        float x, y, z, inner, outer;
        read(32, x); read(36, y); read(40, z);
        if (!(flags & 1u)) read(100, light.cookieId);
        read(124, light.falloff);
        read(128, inner); read(132, outer);
        if (!(inner >= 0.f && outer >= inner && outer > 0.f && outer <= 6.283186f) ||
            !std::isfinite(x + y + z) || !std::isfinite(light.falloff)) continue;
        // Local +Z rotated by Rz * Ry * Rx, then converted to editor axes.
        auto const u = std::sin(y) * std::cos(x);
        auto const v = -std::sin(x);
        light.direction = {std::cos(z) * u - std::sin(z) * v, std::cos(y) * std::cos(x),
                           -std::sin(z) * u - std::cos(z) * v};
        light.outerCos = std::cos(outer * .5f);
        light.innerCos = std::max(light.outerCos + .00001f, std::cos(inner * .5f));
      }
      result.push_back(light);
    }
    return result;
  }
}
