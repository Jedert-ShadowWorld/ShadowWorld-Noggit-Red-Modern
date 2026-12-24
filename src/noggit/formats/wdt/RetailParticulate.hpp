// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/formats/RetailWorldTables.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <bit>
#include <unordered_map>

namespace Noggit::Formats::RetailParticulate
{
  namespace Tables = RetailWorldTables;
  using Conditions = std::unordered_map<std::uint32_t, std::uint32_t>;
  constexpr std::size_t maxPlanes = 64; // particulate_vert.glsl

  struct Layer
  {
    std::uint32_t count, texture, blend, columns, rows, frames;
    float strength, size, edgeFade, nearFade, fps;
    glm::vec3 velocity, variation, wander, rotation;
    glm::vec4 dimensions; // width, height and their variation
    glm::vec4 color;
  };

  struct Volume
  {
    std::uint32_t id, condition;
    glm::vec3 low, high; // Retail world coordinates (Z up)
    std::vector<glm::vec4> planes;
    std::vector<Layer> layers;

    // Test the whole moving particle group. Its edge can still be visible
    // just outside the authored volume. Individual positions clip on the GPU.
    bool intersects(glm::vec3 const& eye, float halfSize, std::uint32_t preview) const
    {
      if (condition && condition != preview) return false;
      for (int i = 0; i < 3; ++i)
        if (eye[i] + halfSize < low[i] || eye[i] - halfSize > high[i]) return false;
      for (auto const& p : planes)
      {
        float const radius = halfSize * (std::abs(p.x) + std::abs(p.y) + std::abs(p.z));
        if (p.x * eye.x + p.y * eye.y + p.z * eye.z + p.w < -radius) return false;
      }
      return true;
    }
  };

  // _mpv.wdt v3 has repeated PVMI records. Each stores up to five inline
  // particle systems, followed by bounds and a Particulate.db2 key. PVPD
  // holds inward-facing planes, PVBD is an optional spatial acceleration tree.
  inline std::vector<Volume> parse(Tables::Bytes const& data, Conditions const& conditions)
  {
    auto const chunks = Tables::chunks(data);
    auto const version = Tables::required(chunks, "MVER", 4);
    if (Tables::read(data, version.payload) != 3)
      throw std::runtime_error("Unsupported particulate volume version");

    auto number = [&](std::size_t pos)
    {
      float const f = std::bit_cast<float>(Tables::read(data, pos));
      if (!std::isfinite(f)) throw std::runtime_error("Invalid particulate value");
      return f;
    };
    auto xyz = [&](std::size_t pos) { return glm::vec3(number(pos), number(pos + 4), number(pos + 8)); };
    auto xyzw = [&](std::size_t pos) { return glm::vec4(xyz(pos), number(pos + 12)); };

    std::vector<Volume> volumes;
    for (std::size_t i = 0; i < chunks.size(); ++i)
    {
      auto const& info = chunks[i];
      if (info.tag != "PVMI") continue;
      if (info.size != 4312) throw std::runtime_error("Unsupported PVMI layout");
      auto const base = info.payload;
      auto const count = Tables::read(data, base + 4268);
      auto const id = Tables::read(data, base + 4296);
      auto const planeCount = Tables::read(data, base + 4300);
      if (count > 5 || planeCount > maxPlanes)
        throw std::runtime_error("Invalid PVMI layer or plane count");
      if (planeCount && (i + 1 == chunks.size() || chunks[i + 1].tag != "PVPD"
                         || chunks[i + 1].size != planeCount * 16))
        throw std::runtime_error("Missing or incomplete PVPD");

      // Do not turn an unknown or mismatched phase into an unconditional effect.
      auto const record = conditions.find(id);
      if (record == conditions.end()) continue;
      Volume volume{id, record->second, xyz(base + 4272), xyz(base + 4284), {}, {}};
      for (int axis = 0; axis < 3; ++axis)
        if (volume.high[axis] < volume.low[axis]) throw std::runtime_error("Invalid PVMI bounds");
      for (std::uint32_t j = 0; j < planeCount; ++j)
        volume.planes.push_back(xyzw(chunks[i + 1].payload + 16 * j));

      for (std::uint32_t j = 0; j < count; ++j)
      {
        auto const p = base + 48 + j * 844;
        auto field = [&](std::size_t offset) { return Tables::read(data, p + offset); };
        Layer layer{
          field(4), field(820), field(824), field(828), field(832), field(836),
          number(p + 12), number(p + 736), number(p + 676), number(p + 680), number(p + 840),
          xyz(p + 688), xyz(p + 700), xyz(p + 712),
          {number(p + 756), number(p + 760), (field(0) & 8u) ? 1.f : 0.f},
          xyzw(p + 740), xyzw(p + 800)
        };
        if (!layer.count || !layer.texture || (layer.blend != 2 && layer.blend != 3)) continue;
        if (layer.count > 262144 || layer.size <= 0.f || !layer.columns || !layer.rows
            || layer.columns > 256 || layer.rows > 256 || !layer.frames || layer.frames > layer.columns * layer.rows)
          throw std::runtime_error("Invalid particulate group or texture atlas");
        volume.layers.push_back(layer);
      }
      if (!volume.layers.empty()) volumes.push_back(std::move(volume));
    }
    return volumes;
  }
}
