#pragma once

#include <opengl/desktop_context.hpp>
#include <algorithm>
#include <cstdint>
#include <vector>

namespace Noggit::Rendering
{
  // Mirrors DrawElementsIndirectCommand. firstIndex counts indices, not bytes.
  struct IndexedCommand
  {
    std::uint32_t count, instances, firstIndex;
    std::int32_t baseVertex = 0;
    std::uint32_t baseInstance = 0;
  };
  static_assert(sizeof(IndexedCommand) == 20);

  // One stream per world pass. Do not retain a buffer or function table across
  // widget contexts. Restore the caller's indirect binding even in nested views.
  class IndirectFrame
  {
    inline static thread_local IndirectFrame* current = nullptr;
    IndirectFrame* previous = current;
    QOpenGLFunctions_4_5_Core* api = nullptr;
    GLuint buffer = 0;
    GLint saved = 0;
    int mask = 0;
    GLsizeiptr capacity = 0, cursor = 0;

  public:
    enum { Models = 1, WorldObjects = 2 };
    std::vector<IndexedCommand> commands;

    IndirectFrame()
    {
      current = this;
      static int const requested = qEnvironmentVariableIntValue("NOGGIT_GL_MDI");
      mask = requested >= 1 && requested <= 3 ? requested : 0;
      if (mask && QSurfaceFormat::defaultFormat().version() >= qMakePair(4, 6))
        api = OpenGL::modernFunctions(QOpenGLContext::currentContext());
    }

    IndirectFrame(IndirectFrame const&) = delete;
    IndirectFrame& operator=(IndirectFrame const&) = delete;

    ~IndirectFrame()
    {
      if (buffer)
      {
        api->glBindBuffer(GL_DRAW_INDIRECT_BUFFER, saved);
        api->glDeleteBuffers(1, &buffer);
      }
      current = previous;
    }

    static IndirectFrame* get(int kind)
    {
      if (!current || !current->api || !(current->mask & kind)) return nullptr;
      current->commands.clear();
      return current;
    }

    bool submit()
    {
      if (commands.size() < 2) return false;
      if (!buffer)
      {
        api->glGetIntegerv(GL_DRAW_INDIRECT_BUFFER_BINDING, &saved);
        api->glGenBuffers(1, &buffer);
        if (!buffer) return false;
      }
      api->glBindBuffer(GL_DRAW_INDIRECT_BUFFER, buffer);
      GLsizeiptr const bytes = commands.size() * sizeof(IndexedCommand);
      if (cursor + bytes > capacity)
      {
        capacity = std::max<GLsizeiptr>(65536, bytes);
        api->glBufferData(GL_DRAW_INDIRECT_BUFFER, capacity, nullptr, GL_STREAM_DRAW);
        cursor = 0;
      }
      api->glBufferSubData(GL_DRAW_INDIRECT_BUFFER, cursor, bytes, commands.data());
      api->glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT,
          reinterpret_cast<void const*>(cursor), static_cast<GLsizei>(commands.size()), 0);
      cursor += bytes;
      return true;
    }
  };
}
