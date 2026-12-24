// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <glm/gtx/euler_angles.hpp>

namespace Noggit::Ui::Tools::ViewportGizmo
{
  // SceneObject::updateTransformMatrix uses YZX and a 90 degree model offset.
  // Rotate both the displacement and the orientation in the same world frame.
  inline glm::mat4 objectOrientation(glm::vec3 direction)
  {
    return glm::eulerAngleYZX(glm::radians(direction.y - 90.f),
                              glm::radians(-direction.x), glm::radians(direction.z));
  }

  inline void rotateGroupMember(glm::vec3& position, glm::vec3& direction,
                                glm::vec3 const& pivot, glm::mat3 const& delta)
  {
    auto const basis = objectOrientation(direction);
    float y, z, x;
    glm::extractEulerAngleYZX(glm::mat4(delta) * basis, y, z, x);
    position = pivot + delta * (position - pivot);
    direction = glm::degrees(glm::vec3(-z, y, x));
    direction.y += 90.f;
  }
}
