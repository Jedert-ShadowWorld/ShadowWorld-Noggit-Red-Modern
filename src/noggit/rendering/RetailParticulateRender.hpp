// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/ContextObject.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <cstdint>
#include <memory>

class World;

namespace Noggit::Rendering
{
  class RetailParticulateRender
  {
  public:
    RetailParticulateRender();
    ~RetailParticulateRender();
    void draw(World const& world, NoggitRenderContext context, glm::mat4 const& view,
              glm::mat4 const& mvp, glm::vec3 const& camera, std::uint32_t condition, int timeMs);
    void unload();

  private:
    struct State;
    std::unique_ptr<State> _state;
  };
}
