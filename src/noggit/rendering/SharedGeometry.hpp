// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <opengl/desktop_context.hpp>
#include <noggit/rendering/GpuVisibility.hpp>
#include <QOpenGLBuffer>
#include <QOpenGLVertexArrayObject>
#include <QPointer>
#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <unordered_map>
#include <span>
#include <vector>

namespace Noggit::Rendering
{
  // Static vertices, WMO materials and uint16 indices occupy disjoint ranges
  // of one buffer. VAOs are context local even when Qt shares buffer objects.
  struct GeometryPage
  {
    QPointer<QOpenGLContext> owner = QOpenGLContext::currentContext();
    QOpenGLBuffer storage;
    QOpenGLVertexArrayObject vao;
    std::map<unsigned, unsigned> free;
    static constexpr unsigned size = 16u << 20;

    bool create(QOpenGLFunctions_4_5_Core& api)
    {
      if (!storage.create() || !vao.create()) return false;
      GLint previous = 0;
      api.glGetIntegerv(GL_COPY_WRITE_BUFFER_BINDING, &previous);
      api.glBindBuffer(GL_COPY_WRITE_BUFFER, storage.bufferId());
      api.glBufferData(GL_COPY_WRITE_BUFFER, size, nullptr, GL_STATIC_DRAW);
      GLint bytes = 0;
      api.glGetBufferParameteriv(GL_COPY_WRITE_BUFFER, GL_BUFFER_SIZE, &bytes);
      api.glBindBuffer(GL_COPY_WRITE_BUFFER, previous);
      if (bytes != size) return false;
      // Qt may only reserve a VAO name until its first bind.
      api.glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previous);
      api.glBindVertexArray(vao.objectId());
      api.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, storage.bufferId());
      api.glBindVertexArray(previous);
      free.emplace(0, size);
      return true;
    }

    void release(unsigned start, unsigned bytes)
    {
      auto next = free.lower_bound(start);
      if (next != free.end() && start + bytes == next->first)
      {
        bytes += next->second;
        next = free.erase(next);
      }
      if (next != free.begin())
      {
        auto prev = std::prev(next);
        if (prev->first + prev->second == start)
        {
          prev->second += bytes;
          return;
        }
      }
      free.emplace_hint(next, start, bytes);
    }
  };

  struct SharedMesh
  {
    std::shared_ptr<GeometryPage> page;
    unsigned start, bytes, firstIndex;
    ~SharedMesh() { page->release(start, bytes); }

    static std::shared_ptr<SharedMesh> upload(std::span<std::byte const> vertices,
        std::span<std::uint16_t const> indices, std::span<std::byte const> materials = {})
    {
      auto* ctx = QOpenGLContext::currentContext();
      auto* api = OpenGL::modernFunctions(ctx);
      auto const total = vertices.size() + materials.size() + indices.size_bytes();
      if (!api || vertices.empty() || indices.empty() || total > GeometryPage::size) return {};
      unsigned const bytes = (static_cast<unsigned>(total) + 15u) & ~15u;
      static thread_local std::vector<std::weak_ptr<GeometryPage>> pages;
      std::erase_if(pages, [](auto const& p){ return p.expired(); });
      auto allocate = [&](std::shared_ptr<GeometryPage> const& page) -> std::shared_ptr<SharedMesh>
      {
        if (!page || page->owner != ctx) return {};
        auto it = std::find_if(page->free.begin(), page->free.end(),
            [bytes](auto const& range){ return range.second >= bytes; });
        if (it == page->free.end()) return {};
        auto const [start, available] = *it;
        page->free.erase(it);
        if (bytes < available) page->free.emplace(start + bytes, available - bytes);
        GLuint buffer = page->storage.bufferId();
        auto const end = start + vertices.size();
        api->glNamedBufferSubData(buffer, start, static_cast<GLsizei>(vertices.size()), vertices.data());
        if (!materials.empty())
          api->glNamedBufferSubData(buffer, end, static_cast<GLsizei>(materials.size()), materials.data());
        auto const offset = end + materials.size();
        api->glNamedBufferSubData(buffer, offset, static_cast<GLsizei>(indices.size_bytes()), indices.data());
        return std::shared_ptr<SharedMesh>(new SharedMesh{page, start, bytes, static_cast<unsigned>(offset / 2)});
      };
      for (auto& weak : pages)
        if (auto mesh = allocate(weak.lock())) return mesh;
      auto page = std::make_shared<GeometryPage>();
      if (!page->create(*api)) return {};
      pages.push_back(page);
      return allocate(page);
    }
  };

  class GeometryPass
  {
    inline static thread_local GeometryPass* active = nullptr;
    GeometryPass* previous = active;
    QOpenGLFunctions_4_5_Core* api = nullptr;
    GLint generic = 0, indexed[2]{};
    GLint64 offset[2]{}, length[2]{};
    GLuint bound = 0;
    GLuint matrices = 0;
    std::unordered_map<void const*, GLuint> instanceOffsets;

  public:
    enum { M2 = 1, WMO = 2 };
    static int requested()
    {
      static int const mask = qEnvironmentVariableIsSet("NOGGIT_GL_SSBO")
        ? qEnvironmentVariableIntValue("NOGGIT_GL_SSBO") : (GpuVisibility::enabled() ? 3 : 0);
      return mask >= 1 && mask <= 3 ? mask : 0;
    }
    static bool enabled(int kind)
    {
      if (!(requested() & kind)) return false;
      auto* ctx = QOpenGLContext::currentContext();
      return ctx && ctx->format().version() >= qMakePair(4, 6)
          && QSurfaceFormat::defaultFormat().version() >= qMakePair(4, 6)
          && OpenGL::modernFunctions(ctx);
    }

    GeometryPass()
    {
      active = this;
      if (!enabled(M2 | WMO)) return;
      api = OpenGL::modernFunctions(QOpenGLContext::currentContext());
      api->glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING, &generic);
      for (unsigned i = 0; i < 2; ++i)
      {
        api->glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, i, &indexed[i]);
        api->glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_START, i, &offset[i]);
        api->glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_SIZE, i, &length[i]);
      }
    }
    GeometryPass(GeometryPass const&) = delete;
    GeometryPass& operator=(GeometryPass const&) = delete;

    ~GeometryPass()
    {
      active = previous;
      if (previous) previous->bound = 0;
      if (!api) return;
      for (unsigned i = 0; i < 2; ++i)
      {
        if (indexed[i] && length[i])
          api->glBindBufferRange(GL_SHADER_STORAGE_BUFFER, i, indexed[i], offset[i], length[i]);
        else api->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, indexed[i]);
      }
      api->glBindBuffer(GL_SHADER_STORAGE_BUFFER, generic);
      if (matrices) api->glDeleteBuffers(1, &matrices);
    }

    static bool uses(int kind) { return active && active->api && (requested() & kind); }

    // WorldRender owns the vectors until the end of the model loop. Index by
    // their data pointers so filters and empty groups cannot shift offsets.
    template<class Groups>
    void uploadInstances(Groups const& groups)
    {
      if (!uses(M2) || matrices || groups.empty()) return;
      using Matrix = typename Groups::mapped_type::value_type;
      static_assert(sizeof(Matrix) == 64);
      std::size_t count = 0;
      for (auto const& group : groups) count += group.second.size();
      if (!count || count > GeometryPage::size / sizeof(Matrix)) return;
      std::vector<Matrix> data;
      data.reserve(count);
      instanceOffsets.reserve(groups.size());
      for (auto const& group : groups)
      {
        auto const& instances = group.second;
        if (instances.empty()) continue;
        instanceOffsets.emplace(instances.data(), static_cast<GLuint>(data.size()));
        data.insert(data.end(), instances.begin(), instances.end());
      }
      api->glGenBuffers(1, &matrices);
      api->glBindBuffer(GL_SHADER_STORAGE_BUFFER, matrices);
      auto const bytes = static_cast<GLsizei>(data.size() * sizeof(Matrix));
      api->glBufferData(GL_SHADER_STORAGE_BUFFER, bytes, data.data(), GL_STREAM_DRAW);
      GLint allocated = 0;
      api->glGetBufferParameteriv(GL_SHADER_STORAGE_BUFFER, GL_BUFFER_SIZE, &allocated);
      if (allocated != bytes)
      {
        instanceOffsets.clear();
        return;
      }
      api->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, matrices);
    }

    static std::optional<GLuint> instanceBase(void const* data)
    {
      if (!active) return {};
      auto it = active->instanceOffsets.find(data);
      if (it == active->instanceOffsets.end()) return {};
      return it->second;
    }

    static void drawInstances(GLsizei count, void const* first, GLsizei instances, GLuint base)
    {
      active->api->glDrawElementsInstancedBaseInstance(GL_TRIANGLES, count, GL_UNSIGNED_SHORT,
                                                      first, instances, base);
    }

    static bool bind(SharedMesh const* mesh)
    {
      if (!mesh || !active || !active->api || mesh->page->owner != QOpenGLContext::currentContext()) return false;
      auto id = mesh->page->storage.bufferId();
      if (active->bound != id)
      {
        active->api->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, id);
        active->bound = id;
      }
      return true;
    }
  };
}
