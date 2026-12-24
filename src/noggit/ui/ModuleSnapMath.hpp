// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <glm/gtx/euler_angles.hpp>
#include <array>
#include <cmath>
#include <stdexcept>

namespace Noggit::Ui::Joints
{
  struct Module
  {
    unsigned uid;
    glm::vec3 origin, angles;
    float scale;
    glm::vec3 low, high; // Unscaled bounds in editor local coordinates.

    bool operator==(Module const&) const = default;
  };

  struct Joint
  {
    Module fixed, moving, result;
    glm::vec3 start, end;
  };

  inline glm::mat3 basis(Module const& module)
  {
    // Match SceneObject::updateTransformMatrix. A yaw change rotates the
    // complete local frame around world Y, preserving pitch and roll.
    return glm::mat3(glm::eulerAngleYZX(glm::radians(module.angles.y - 90.f),
                                        glm::radians(-module.angles.x), glm::radians(module.angles.z)));
  }

  inline std::array<glm::vec3, 8> corners(Module const& m)
  {
    auto transform = basis(m) * m.scale;
    std::array<glm::vec3, 8> points;
    for (int i = 0; i < 8; ++i)
      points[i] = m.origin + transform * glm::vec3(i & 1 ? m.high.x : m.low.x,
                                                   i & 2 ? m.high.y : m.low.y,
                                                   i & 4 ? m.high.z : m.low.z);
    return points;
  }

  inline glm::vec3 normal(int face)
  {
    constexpr glm::vec3 axes[] = {{1,0,0}, {-1,0,0}, {0,0,1}, {0,0,-1}};
    if (face < 0 || face >= 4) throw std::invalid_argument("Invalid module face.");
    return axes[face];
  }

  inline glm::vec3 contact(Module const& m, int face)
  {
    glm::vec3 local = (m.low + m.high + normal(face) * (m.high - m.low)) * .5f;
    return m.origin + basis(m) * (local * m.scale);
  }

  inline glm::vec3 outward(Module const& m, int face)
  {
    auto axis = normal(face);
    auto dir = basis(m) * axis;
    dir.y = 0;
    if (!(glm::length(dir) > .0001f && glm::length(axis * (m.high - m.low)) > .0001f && m.scale > 0))
      throw std::invalid_argument("Choose a non-vertical axis with a valid length.");
    return glm::normalize(dir);
  }

  inline Joint join(Module const& a, int faceA, Module const& b, int faceB,
                    float gap, float extraYaw, float lift)
  {
    if (a.uid == b.uid) throw std::invalid_argument("Select two different objects.");
    auto dir = outward(a, faceA);
    auto src = outward(b, faceB);
    auto turn = std::atan2(glm::cross(src, -dir).y, glm::dot(src, -dir));
    auto result = b;
    result.angles.y = std::remainder(b.angles.y + glm::degrees(turn) + extraYaw, 360.f);
    auto start = contact(a, faceA);
    auto end = start + gap * dir + glm::vec3(0, lift, 0);
    result.origin = glm::vec3(0);
    result.origin = end - contact(result, faceB);
    return {a, b, result, start, end};
  }
}
