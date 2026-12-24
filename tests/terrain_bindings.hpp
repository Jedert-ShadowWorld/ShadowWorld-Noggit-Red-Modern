#pragma once

#include <noggit/rendering/TerrainSamplers.hpp>
#include <chrono>
#include <iostream>

namespace
{
  using Slots = std::array<int, 13>;

  bool verifyTerrainBindings(QOpenGLFunctions_4_1_Core& f, QOpenGLFunctions_4_5_Core* modern,
                             GLuint diffuse, GLuint height)
  {
    Noggit::Rendering::TerrainBindings state{modern};
    GLuint other = 0;
    f.glGenTextures(1, &other);
    f.glActiveTexture(GL_TEXTURE0 + 8);
    f.glBindTexture(GL_TEXTURE_2D, other);
    Slots slotsToBind;
    slotsToBind.fill(static_cast<int>(diffuse));
    slotsToBind[1] = static_cast<int>(height);
    for (auto mask : {0u, 0x1558u, 0x1fffu, 0u, 0u})
    {
      if (state.known && mask == 0 && state.previous[0] > 0)
      {
        // Simulate an upload overwriting a cached slot between two tiles.
        f.glActiveTexture(GL_TEXTURE0 + 5);
        f.glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        state.known = false;
      }
      auto requested = slotsToBind;
      for (int i = 0; i < 13; ++i)
        if (mask & (1u << i))
          requested[i] = -1;
      Noggit::Rendering::bindTerrainSamplers(::gl, requested, &state);
      GLint active = 0;
      f.glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
      if (active != GL_TEXTURE0 + 17) return false;
      for (int i = 0; i < 13; ++i)
      {
        f.glActiveTexture(GL_TEXTURE0 + 5 + i);
        GLint bound = 0;
        f.glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &bound);
        if (bound != std::max(0, requested[i])) return false;
        if (i == 3)
        {
          f.glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
          if (GLuint(bound) != other) return false;
        }
      }
    }
    f.glDeleteTextures(1, &other);
    return f.glGetError() == GL_NO_ERROR;
  }

  // Optional synchronized batches, never run in the interactive renderer.
  bool measureTerrain(QOpenGLFunctions_4_1_Core& f, QOpenGLFunctions_4_5_Core* modern,
                      GLuint diffuse, GLuint height)
  {
    using Clock = std::chrono::steady_clock;

    GLuint timer = 0;
    f.glGenQueries(1, &timer);
    for (int size : {32, 256})
    {
      QOpenGLFramebufferObject target(size, size);
      if (!target.bind()) return false;
      f.glViewport(0, 0, size, size);
      int const draws = size == 32 ? 2048 : 128;
      for (int used : {4, 13})
      {
        std::array<Slots, 2> sets;
        for (int j = 0; j < 2; ++j)
        {
          sets[j].fill(-1);
          sets[j][0] = diffuse;
          sets[j][1] = height;
          for (int i = 2; i < used; ++i)
            sets[j][i] = (i+j)%2 ? height : diffuse;
        }
        // Warm the driver and shader caches before collecting steady-state samples.
        auto const ready = Clock::now() + std::chrono::milliseconds(1500);
        int warmup = 32;
        for (int run = 0; run < 12;)
        {
          Noggit::Rendering::TerrainBindings state{modern};
          f.glFinish();
          auto const begin = Clock::now();
          f.glBeginQuery(GL_TIME_ELAPSED, timer);
          for (int i = 0; i < draws; ++i)
          {
            Noggit::Rendering::bindTerrainSamplers(::gl, sets[i%2], &state);
            f.glDrawArrays(GL_TRIANGLES, 0, 3);
          }
          f.glEndQuery(GL_TIME_ELAPSED);
          auto const submit = Clock::now();
          f.glFinish();
          auto const done = Clock::now();
          GLuint64 elapsed = 0;
          f.glGetQueryObjectui64v(timer, GL_QUERY_RESULT, &elapsed);
          std::array<float, 4> pixel{};
          f.glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, pixel.data());
          if (f.glGetError() != GL_NO_ERROR || !(std::abs(pixel[0]-0.75f)<0.01f)
              || !(std::abs(pixel[1]-0.25f)<0.01f)) return false;
          if (warmup-- > 0 || done < ready) continue;
          std::cout << "BENCH " << size << ' ' << used << ' ' << draws << ' ' << run++ << ' '
                    << std::chrono::duration<double,std::milli>(submit-begin).count() << ' '
                    << std::chrono::duration<double,std::milli>(done-begin).count() << ' '
                    << elapsed/1e6 << '\n';
        }
      }
    }
    f.glDeleteQueries(1, &timer);
    return true;
  }
}
