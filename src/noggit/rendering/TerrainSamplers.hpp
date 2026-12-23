#pragma once

#include <opengl/context.inl>
#include <opengl/desktop_context.hpp>
#include <array>

namespace Noggit::Rendering
{
  // Local to one terrain pass. Invalidate before uploads or any external
  // code that can overwrite the array bindings on these texture units.
  struct TerrainBindings
  {
    QOpenGLFunctions_4_5_Core* modern = nullptr;
    std::array<int, 13> previous{};
    bool known = false;
  };

  // Units 5..17 are array samplers. Unit 4 belongs to the stamp brush.
  inline void bindTerrainSamplers(OpenGL::context& api, std::array<int, 13> const& samplers,
                                  TerrainBindings* state)
  {
    auto* modern = state ? state->modern : nullptr;
    if (!modern)
    {
      for (std::size_t i = 0; i < samplers.size(); ++i)
      {
        api.activeTexture(GL_TEXTURE0 + 5 + i);
        api.bindTexture(GL_TEXTURE_2D_ARRAY, samplers[i] < 0 ? 0 : samplers[i]);
      }
      return;
    }

#ifndef NOGGIT_DO_NOT_CHECK_FOR_OPENGL_ERRORS
    verify_context_and_check_for_gl_errors const check(api.getCurrentContext(), NOGGIT_CURRENT_FUNCTION);
#endif
    // A zero in glBindTextures unbinds ALL targets, including unrelated 2D
    // textures. Clear only the array target in gaps, just like the 4.1 path.
    std::array<GLuint, 13> ids;
    std::size_t i = 0;
    while (i < samplers.size())
    {
      if (state->known && state->previous[i] == samplers[i])
      {
        ++i;
        continue;
      }
      if (samplers[i] <= 0)
      {
        modern->glActiveTexture(GL_TEXTURE0 + 5 + i);
        modern->glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        ++i;
        continue;
      }
      auto const first = i;
      do
      {
        ids[i] = static_cast<GLuint>(samplers[i]);
        ++i;
      } while (i < samplers.size() && samplers[i] > 0
               && (!state->known || state->previous[i] != samplers[i]));
      if (i - first == 1)
        modern->glBindTextureUnit(static_cast<GLuint>(5 + first), ids[first]);
      else
        modern->glBindTextures(static_cast<GLuint>(5 + first), static_cast<GLsizei>(i - first), ids.data() + first);
    }
    // glBindTextures leaves the active unit unchanged.
    modern->glActiveTexture(GL_TEXTURE0 + 5 + samplers.size() - 1);
    state->previous = samplers;
    state->known = true;
  }
}
