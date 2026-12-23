// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/ui/VolumeRegion.hpp>
#include <limits>

int main()
{
  using Noggit::Ui::VolumeRegion;
  VolumeRegion region{{32.f, 14.f, 40.f}, 5.f, .5f, 3.f, true, false};
  if (!region.contains({35.f, 13.5f, 44.f}, false)) return 1;
  if (!region.contains({32.f, 17.f, 40.f}, false)) return 2;
  if (region.contains({35.f, 15.f, 44.01f}, false)) return 3;
  if (region.contains({32.f, 13.49f, 40.f}, false)) return 4;
  if (region.contains({32.f, 17.01f, 40.f}, false)) return 5;
  if (region.contains(region.center, true)) return 6;
  region.models = false;
  region.buildings = true;
  if (region.contains(region.center, false) || !region.contains(region.center, true)) return 7;
  if (region.contains({32.f, std::numeric_limits<float>::quiet_NaN(), 40.f}, true)) return 8;
  std::vector<std::uint32_t> ids{91u, 42u, 80u, 42u, 91u};
  VolumeRegion::normalize(ids);
  if (ids != std::vector<std::uint32_t>{42u, 80u, 91u}) return 9;
  // Test across a four-tile junction with a missing tile and duplicate UIDs.
  using Noggit::Ui::VolumeOrigins;
  glm::vec3 const center{32 * TILESIZE, 20.f, 31 * TILESIZE};
  VolumeOrigins index(center);
  auto loaded = [](int x, int z) { return x != 31 || z != 30; };
  struct Example { glm::vec3 pos; std::uint32_t uid; bool building; };
  std::vector<Example> objects;
  for (std::uint32_t i = 0; i < 60000; ++i)
  {
    auto const pos = center + glm::vec3(int(i * 19 % 941) - 470, int(i % 11) - 5, int(i * 13 % 863) - 431);
    objects.push_back({pos, i, i % 3 == 0});
    index.add(pos, i, i % 3 == 0);
    if (i % 7 == 0) index.add(pos, i, i % 3 == 0);
  }
  for (float radius : {12.f, 64.f, VolumeOrigins::maxRadius})
    for (int mask = 1; mask <= 3; ++mask)
    {
      VolumeRegion area{center, radius, 1, 3, bool(mask & 1), bool(mask & 2)};
      std::vector<std::uint32_t> expected;
      for (auto const& object : objects)
        if (area.contains(object.pos, object.building)
            && loaded(int(object.pos.x / TILESIZE), int(object.pos.z / TILESIZE)))
          expected.push_back(object.uid);
      if (index.matches(area, loaded) != expected) return 10;
    }
  index.add(center + glm::vec3(256.f, 0.f, 0.f), 60001, true);
  VolumeRegion edge{center, 256, 0, 0, false, true};
  auto const hits = index.matches(edge, loaded);
  if (hits.empty() || hits.back() != 60001) return 11;
  return 0;
}
