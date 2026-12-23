// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>

class World;
struct WorldRenderParams;
class QOpenGLFunctions_4_1_Core;
namespace OpenGL { struct program; namespace Scoped { struct use_program; } }

namespace Noggit::Rendering
{
  // Only for depth-only GL_TRIANGLES with the same mesh, placement and pose.
  // Opaque passes ignore UVs. Flush before changing state or drawing a cutout.
  struct OpaqueShadowRun
  {
    std::size_t first = 0, count = 0;

    template<class Draw>
    void flush(Draw const& draw)
    {
      if (count) draw(first, static_cast<int>(count));
      count = 0;
    }

    template<class Draw>
    void append(std::size_t start, std::size_t length, Draw const& draw)
    {
      // Ignore incomplete trailing triangles exactly as individual draws do.
      length -= length % 3;
      if (!length) return;
      if (count && start >= first && start <= first + count && (start - first) % 3 == 0)
      {
        auto const end = start - first + length;
        if (end <= (std::numeric_limits<int>::max)())
        {
          if (end > count) count = end;
          return;
        }
      }
      flush(draw);
      first = start;
      count = length;
    }
  };

  namespace ShadowProjection
  {
    inline constexpr int resolution = 3072;
    inline constexpr float width = 320.f;
    inline constexpr float depthRange = 768.f;
    inline constexpr float texel = width / resolution;

    // The light sees objects outside the camera frustum. Snap the projection
    // in the fixed solar basis so a sub-texel camera motion cannot move a shadow.
    inline glm::mat4 lightMatrix(glm::vec3 const& camera, glm::vec3 const& sun)
    {
      auto const up = std::abs(sun.y) > .98f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
      auto view = glm::lookAt(glm::vec3(0.f), -sun, up);
      auto const center = view * glm::vec4(camera, 1.f);
      view[3] = glm::vec4(-std::round(center.x / texel) * texel,
                          -std::round(center.y / texel) * texel, -center.z - depthRange / 2.f, 1.f);
      constexpr float r = width / 2.f;
      return glm::ortho(-r, r, -r, r, 0.f, depthRange) * view;
    }

    inline bool intersects(glm::mat4 const& matrix, glm::vec3 const& lo, glm::vec3 const& hi)
    {
      auto const mid = glm::vec3(matrix * glm::vec4((lo + hi) * .5f, 1.f));
      auto const e = glm::abs(hi - lo) * .5f;
      auto const extent = glm::abs(glm::vec3(matrix[0])) * e.x
                        + glm::abs(glm::vec3(matrix[1])) * e.y
                        + glm::abs(glm::vec3(matrix[2])) * e.z;
      return glm::all(glm::lessThanEqual(glm::abs(mid), glm::vec3(1.f) + extent));
    }
  }

  class DynamicShadows final
  {
  public:
    DynamicShadows();
    ~DynamicShadows();

    // Keep unit 18 reserved until all receivers in this view have finished.
    class Frame final
    {
      friend class DynamicShadows;
      Frame() = default;
      Frame(QOpenGLFunctions_4_1_Core& gl, unsigned texture);
      QOpenGLFunctions_4_1_Core* _gl = nullptr;
      int _texture = 0, _sampler = 0;
    public:
      Frame(Frame const&) = delete;
      Frame& operator=(Frame const&) = delete;
      ~Frame();
    };

    [[nodiscard]] Frame render(World& world, WorldRenderParams const& settings,
                               glm::vec3 const& camera, glm::vec3 const& towardsSun);
    void bind(OpenGL::Scoped::use_program& receiver) const;
    void unload();

  private:
    bool prepare(QOpenGLFunctions_4_1_Core& gl);
    void drawCasters(QOpenGLFunctions_4_1_Core& gl, World& world, WorldRenderParams const& settings);
    std::unique_ptr<OpenGL::program> _program;
    unsigned _fbo = 0, _depth = 0, _transforms = 0;
    glm::mat4 _matrix{1.f};
    bool _ready = false;
  };
}
