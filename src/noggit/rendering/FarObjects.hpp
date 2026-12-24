// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/ContextObject.hpp>
#include <glm/glm.hpp>
#include <memory>

class World;
struct WorldRenderParams;
namespace OpenGL { struct program; }
namespace math { class frustum; }

namespace Noggit::Rendering
{
  class FarObjects
  {
  public:
    FarObjects();
    ~FarObjects();
    void unload();
    void draw(World& world, NoggitRenderContext context, WorldRenderParams const& settings,
              glm::mat4 const& view, glm::mat4 const& projection, glm::vec3 const& camera,
              float cullDistance, OpenGL::program& models, OpenGL::program& wmos,
              bool hasSkies, float sidn, math::frustum const& mainFrustum);
  private:
    struct State;
    std::unique_ptr<State> _state;
  };
}
