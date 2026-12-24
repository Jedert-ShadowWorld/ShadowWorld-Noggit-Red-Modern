// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/rendering/HorizonCoverage.hpp>
#include <glm/gtc/matrix_transform.hpp>
using Noggit::Rendering::HorizonCoverage;

int main()
{
  constexpr float tile = 1600.f / 3.f;
  auto const west = HorizonCoverage::axis(1.f, 2.f * tile, tile);
  auto const east = HorizonCoverage::axis(63.25f * tile, 2.f * tile, tile);
  if (west.first != 0 || west.last != 3 || east.first != 61 || east.last != 64) return 1;
  // Elrendar, summit (41,24) visible from (42,19).
  auto const cols = HorizonCoverage::axis(22466.07f, 2754.25f, tile);
  auto const rows = HorizonCoverage::axis(10350.88f, 2754.25f, tile);
  if (cols.first > 41 || cols.last <= 41 || rows.first > 24 || rows.last <= 24) return 2;
  if (!HorizonCoverage::useProxy(1500.f, 2000.f, 2000.f, true, false) ||
       HorizonCoverage::useProxy(1500.f, 2000.f, 2000.f, true, true) ||
       HorizonCoverage::useProxy(2500.f, 2000.f, 2000.f, true, false) ||
       HorizonCoverage::useProxy(1500.f, 2000.f, 1750.f, false, false) ||
      !HorizonCoverage::useProxy(1800.f, 2000.f, 1750.f, false, false)) return 3;

  // G13-01/06. The same peak is seen from different yaw angles. Its tile
  // must be a candidate before testing either camera's frustum.
  constexpr glm::vec3 eye(21626.299f, 69.505f, 7405.263f);
  float const reach = HorizonCoverage::terrainReach(2754.25f, tile);
  auto const x = HorizonCoverage::axis(eye.x, reach, tile);
  auto const z = HorizonCoverage::axis(eye.z, reach, tile);
  if (HorizonCoverage::terrainReach(10000.f, tile) < 10000.f) return 4;
  for (auto const summit : {glm::vec3(28800.f, 967.f, 9900.f), glm::vec3(22366.7f, 1140.f, 12966.7f)})
  {
    if (summit.x < x.first * tile || summit.x >= x.last * tile ||
        summit.z < z.first * tile || summit.z >= z.last * tile) return 5;
    for (float nearZ : {0.1f, 1.f})
    {
      auto const editor = glm::perspective(glm::radians(54.f), 2560.f / 1009.f, nearZ, 2001.f);
      auto const backdrop = HorizonCoverage::projection(editor, reach);
      glm::vec4 const view(120.f, 350.f, -glm::distance(summit, eye), 1.f);
      auto const close = editor * view;
      auto const farClip = backdrop * view;
      if (close.z <= close.w || farClip.z >= farClip.w || close.x != farClip.x ||
          close.y != farClip.y || close.w != farClip.w) return 6;
      auto const island = backdrop * glm::vec4(0.f, 0.f, -3000.f, 1.f);
      if (island.z / island.w >= farClip.z / farClip.w) return 7;
    }
  }
  auto const ortho = glm::ortho(-10.f, 10.f, -10.f, 10.f, 0.f, 2000.f);
  if (HorizonCoverage::projection(ortho, reach) != ortho) return 8;

  glm::vec3 const low(1000.f, 0.f, 0.f);
  glm::vec3 const high(1000.f + tile, 50.f, tile);
  if (!HorizonCoverage::coveredByAdt(glm::vec3(0.f), low, high, 2000.f) ||
       HorizonCoverage::coveredByAdt(glm::vec3(0.f), low, high, 1300.f) ||
       HorizonCoverage::coveredByAdt(glm::vec3(0.f, 1800.f, 0.f), low, high, 2000.f)) return 9;

  // The sign bit of an MAHO row masks the last column. A fully masked
  // block must not leave stale triangles when sharing the static EBO.
  std::int16_t holes[16]{};
  std::vector<std::uint16_t> indices;
  HorizonCoverage::appendIndices(indices, holes);
  if (indices.size() != 3072 || *std::max_element(indices.begin(), indices.end()) != 544 ||
      indices[0] != 289 || indices[1] != 0 || indices[2] != 17 || indices.back() != 270) return 10;
  holes[0] = 1;
  holes[15] = -32768;
  indices.clear();
  HorizonCoverage::appendIndices(indices, holes);
  if (indices.size() != 3048 || indices[0] != 290 ||
      *std::max_element(indices.begin(), indices.end()) != 543) return 11;
  std::fill_n(holes, 16, -1);
  HorizonCoverage::appendIndices(indices, holes);
  if (indices.size() != 3048) return 12;
}
