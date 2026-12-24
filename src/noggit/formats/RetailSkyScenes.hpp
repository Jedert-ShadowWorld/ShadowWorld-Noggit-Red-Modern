// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/formats/RetailWorldTables.hpp>
#include <glm/vec3.hpp>
#include <bit>

namespace Noggit::Formats
{
  struct RetailSkyScene
  {
    struct Condition { unsigned type, value; };
    struct Object
    {
      unsigned id, fileId;
      glm::vec3 position, rotation;
      float scale, fadeStart, fadeEnd;

      float opacity(float distance) const
      {
        return fadeEnd > fadeStart ? std::clamp((fadeEnd - distance) / (fadeEnd - fadeStart), 0.f, 1.f) : 1.f;
      }
    };
    unsigned id;
    bool requiresPlayer;
    std::vector<Condition> conditions;
    std::vector<Object> objects;
  };

  // MSSN ranges index the other WDL chunks, not FileDataIDs. Ignore
  // scheduled objects until the editor has the matching world-event state.
  inline std::vector<RetailSkyScene> readSkyScenes(RetailWorldTables::Bytes const& bytes)
  {
    using namespace RetailWorldTables;
    auto const list = chunks(bytes);
    auto table = [&](char const* name, unsigned stride) {
      auto const it = std::find_if(list.begin(), list.end(), [name](auto const& c) { return c.tag == name; });
      if (it == list.end()) return Chunk{};
      if (it->size % stride) throw std::runtime_error(std::string("Invalid WDL ") + name);
      return *it;
    };
    auto const scenes = table("MSSN", 32);
    if (!scenes.size) return {};
    auto const conditions = table("MSSC", 28), objects = table("MSSO", 48);
    auto const fades = table("MSSF", 8), schedules = table("MSLI", 4);
    if (schedules.size && schedules.size / 4 != objects.size / 48)
      throw std::runtime_error("Mismatched WDL object schedules");
    auto number = [&](std::size_t offset) {
      auto const value = std::bit_cast<float>(read(bytes, offset));
      if (!std::isfinite(value)) throw std::runtime_error("Invalid WDL sky object transform");
      return value;
    };
    auto vector = [&](std::size_t offset) {
      return glm::vec3(number(offset), number(offset + 4), number(offset + 8));
    };
    std::vector<RetailSkyScene> result;
    for (auto p = scenes.payload; p < scenes.payload + scenes.size; p += 32)
    {
      RetailSkyScene scene{read(bytes, p), read(bytes, p + 4) != 0};
      auto const c = read(bytes, p + 8), o = read(bytes, p + 12);
      auto const first = o & 0xffff, count = o >> 16;
      auto const start = c & 0xffff, n = c >> 16;
      if ((n && start + n > conditions.size / 28) || first + count > objects.size / 48)
        throw std::runtime_error("Sky scene range exceeds WDL data");
      for (unsigned i = start; i < start + n; ++i)
      {
        auto const q = conditions.payload + 28 * i;
        scene.conditions.push_back({read(bytes, q + 8), read(bytes, q + 24)});
      }
      for (unsigned i = first; i < first + count; ++i)
      {
        if (schedules.size && read(bytes, schedules.payload + 4 * i) != 0xffffffffu) continue;
        auto const q = objects.payload + 48 * i;
        RetailSkyScene::Object object{read(bytes, q), read(bytes, q + 8), vector(q + 12),
                                     vector(q + 24), number(q + 36), 0.f, 0.f};
        if (!object.fileId || !(object.scale > 0.f)) continue;
        if (read(bytes, q + 4) & 1u)
        {
          auto const index = read(bytes, q + 40);
          if (index >= fades.size / 8) throw std::runtime_error("Sky object references missing MSSF");
          object.fadeStart = number(fades.payload + index * 8);
          object.fadeEnd = number(fades.payload + index * 8 + 4);
        }
        scene.objects.push_back(object);
      }
      if (!scene.objects.empty()) result.push_back(std::move(scene));
    }
    return result;
  }
}
