// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/mapping/RowFit.hpp>

#include <cmath>
#include <stdexcept>

namespace Fit = Noggit::Mapping::RowFit;

int main()
{
  // Pivot is off center. Model bounds represent a 2x scaled unit section.
  glm::vec3 origin(100.f, 4.f, 300.f);
  Fit::Corners box;
  int i = 0;
  for (float x : {-.25f, .75f})
    for (float y : {0.f, 1.f})
      for (float z : {-.125f, .125f})
        box[i++] = origin + glm::vec3(x, y, z) * 2.f;

  auto const forward = Fit::project(box, origin, {1, 0});
  auto const rotated = Fit::project(box, origin, {0, 1}, -90.f);
  auto const narrow = Fit::project(box, origin, {1, 0}, 90.f);
  auto const diagonal = Fit::project(box, origin, {1, 0}, 45.f);
  if (forward.low != -.5f || forward.high != 1.5f || std::abs(rotated.length() - 2.f) > .00001f) return 1;
  if (std::abs(narrow.length() - .5f) > .00001f || std::abs(diagonal.length() - 2.5f / std::sqrt(2.f)) > .00001f) return 2;

  auto const row = Fit::anchors({0, .1f, 4.f, 6.5f}, {forward, forward, forward}, .25f);
  if (row != std::vector<float>{.5f, 2.75f, 5.f}) return 3;
  auto const bend = Fit::anchors({0, 2.f, 3.5f}, {forward, narrow}, .25f);
  if (bend.size() != 3 || std::abs(bend[1] - 2.5f) > .00001f) return 4;

  auto const first = Fit::footprint(box, 90.f);
  auto other = first;
  other.center.x += 2.f;
  if (Fit::overlaps(first, other)) return 5;
  other.center.x -= .1f;
  if (!Fit::overlaps(first, other)) return 6;
  other.low = first.high + .1f;
  if (Fit::overlaps(first, other)) return 7;
  auto turn = Fit::footprint(box, 0.f);
  turn.center = first.center;
  if (!Fit::overlaps(first, turn)) return 8;
  try { Fit::anchors({0, 1}, {forward}, 0); return 9; }
  catch (std::runtime_error const&) {}
  try { Fit::anchors({0, 402}, {forward}, 0); return 10; }
  catch (std::runtime_error const&) {}
  return 0;
}
