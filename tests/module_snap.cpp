// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/ui/ModuleSnapMath.hpp>

int main()
{
  using namespace Noggit::Ui::Joints;
  Module a{1, {12,3,7}, {0,90,0}, 2, {-1,-1,-2}, {3,1,2}};
  Module b{2, {1,8,7}, {0,40,0}, .5f, {-2,-2,-1}, {2,2,1}};
  auto plan = join(a, 0, b, 1, .25f, 0, 0);
  if (glm::distance(plan.result.origin, glm::vec3(19.25f,3,7)) > .0001f) return 1;
  if (plan.result.uid != b.uid || plan.result.scale != b.scale || plan.fixed != a || plan.moving != b) return 2;
  if (glm::distance(contact(plan.result, 1), plan.end) > .0001f) return 3;
  a.angles = {5,132,-7};
  b.angles = {3,-62,15};
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j)
    {
      auto turn = join(a, i, b, j, .5f, 0, -.75f);
      if (glm::length(outward(turn.result,j) + outward(a,i)) > .0001f) return 4;
      auto expected = contact(a,i) + .5f * outward(a,i) + glm::vec3(0,-.75f,0);
      if (glm::distance(contact(turn.result,j), expected) > .0001f) return 5;
      auto elbow = join(a, i, b, j, .5f, 90, -.75f);
      if (std::abs(glm::dot(outward(elbow.result,j), outward(a,i))) > .0001f) return 6;
      if (glm::distance(contact(elbow.result,j), expected) > .0001f) return 7;
      if (elbow.result.angles.x != b.angles.x || elbow.result.angles.z != b.angles.z) return 8;
    }
  try { join(a, 0, a, 1, 0, 0, 0); return 9; }
  catch (std::invalid_argument const&) {}
  b.high.x = b.low.x;
  try { join(a, 0, b, 1, 0, 0, 0); return 10; }
  catch (std::invalid_argument const&) {}
  return 0;
}
