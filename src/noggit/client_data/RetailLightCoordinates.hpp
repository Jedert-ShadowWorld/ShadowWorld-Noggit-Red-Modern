#pragma once

#include <noggit/MapHeaders.h>
#include <glm/vec3.hpp>

namespace Noggit::ClientData
{
  // Retail GameCoords are world X/Y/Z; the editor uses offset X/Z and Y up.
  // The all-zero record denotes the map's global light, not a world position.
  inline glm::vec3 retailLightToEditor(glm::vec3 const& world)
  {
    return world == glm::vec3(0.f) ? world
        : glm::vec3(ZEROPOINT - world.y, world.z, ZEROPOINT - world.x);
  }

  inline glm::vec3 editorLightToRetail(glm::vec3 const& editor)
  {
    return editor == glm::vec3(0.f) ? editor
        : glm::vec3(ZEROPOINT - editor.z, ZEROPOINT - editor.x, editor.y);
  }
}
