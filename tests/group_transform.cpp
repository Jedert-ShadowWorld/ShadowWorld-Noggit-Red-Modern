#include <noggit/ui/tools/ViewportGizmo/GroupTransform.hpp>
#include <cmath>

int main()
{
  using Noggit::Ui::Tools::ViewportGizmo::rotateGroupMember;
  auto const basis = [](glm::vec3 angles) {
    return glm::mat3(glm::eulerAngleYZX(glm::radians(angles.y - 90.f),
                                       glm::radians(-angles.x), glm::radians(angles.z)));
  };
  glm::vec3 const pivot{20.f, 4.f, -8.f};
  glm::vec3 const initial{23.f, 6.f, -8.f};
  glm::mat3 const turn = glm::eulerAngleY(glm::radians(90.f));
  glm::vec3 point = initial, angles{12.f, -41.f, 27.f};
  auto const original = basis(angles);
  rotateGroupMember(point, angles, pivot, turn);
  if (!(glm::distance(point, glm::vec3(20.f, 6.f, -11.f)) < 0.0001f)) return 1;
  for (int i = 0; i < 3; ++i)
    if (!(glm::distance(basis(angles)[i], (turn * original)[i]) < 0.0001f)) return 2;
  for (int i = 0; i < 3; ++i) rotateGroupMember(point, angles, pivot, turn);
  if (!(glm::distance(point, initial) < 0.0001f)) return 3;
  auto anchor = pivot;
  for (int i = 0; i < 60; ++i)
  {
    auto delta = glm::mat3(glm::eulerAngleYZX(.08f, -.03f, .05f));
    auto before = basis(angles);
    rotateGroupMember(anchor, angles, pivot, delta);
    if (anchor != pivot) return 4;
    for (int j = 0; j < 3; ++j)
      if (!(glm::distance(basis(angles)[j], (delta * before)[j]) < 0.0001f)) return 5;
  }
}
