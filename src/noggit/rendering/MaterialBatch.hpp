#pragma once

#include <noggit/rendering/SharedGeometry.hpp>
#include <noggit/rendering/IndirectFrame.hpp>
#include <opengl/scoped.hpp>
#include <opengl/shader.hpp>
#include <glm/glm.hpp>
#include <noggit/rendering/MaterialStream.hpp>
#include <opengl/types.hpp>

namespace Noggit::Rendering
{
  // Commands stay in scene order. Only consecutive opaque / alpha-key draws
  // with compatible fixed-function state can share a submission.
  class MaterialBatch
  {
  public:
    using Record = MaterialRecord;

    static int streamLevel()
    {
      static int const level = qEnvironmentVariableIsSet("NOGGIT_GL_STREAM")
        ? qEnvironmentVariableIntValue("NOGGIT_GL_STREAM") : 3;
      return level >= 1 && level <= 3 ? level : 0;
    }

    static bool enabled(int kind)
    {
      static int const mask = qEnvironmentVariableIsSet("NOGGIT_GL_BATCH")
        ? qEnvironmentVariableIntValue("NOGGIT_GL_BATCH") : (GpuVisibility::enabled() ? 3 : 0);
      return mask > 0 && mask <= 3 && (mask & kind) && GeometryPass::enabled(kind);
    }

    MaterialBatch(OpenGL::Scoped::use_program& program, int type,
                  OpenGL::M2RenderState const* state = nullptr)
      : shader(program), kind(type), modelState(state)
    {
      active = nullptr;
      if (!enabled(kind)) return;
      api = OpenGL::modernFunctions(QOpenGLContext::currentContext());
      api->glGetIntegerv(GL_DRAW_INDIRECT_BUFFER_BINDING, &indirect);
      api->glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING, &generic);
      api->glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 2, &indexed);
      api->glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_START, 2, &start);
      api->glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_SIZE, 2, &length);
      level = streamLevel();
      if (level) stream = MaterialStream::acquire(*api, kind);
      if (stream)
      {
        api->glBindBuffer(GL_DRAW_INDIRECT_BUFFER, stream->id());
        api->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, stream->id());
        active = this;
        return;
      }
      api->glGenBuffers(1, &buffer);
      api->glBindBuffer(GL_DRAW_INDIRECT_BUFFER, buffer);
      allocate();
      GLint bytes = 0;
      api->glGetBufferParameteriv(GL_DRAW_INDIRECT_BUFFER, GL_BUFFER_SIZE, &bytes);
      if (bytes != capacity * (sizeof(Record) + sizeof(IndexedCommand))) return;
      api->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, buffer);
      active = this;
    }

    MaterialBatch(MaterialBatch const&) = delete;
    ~MaterialBatch()
    {
      flush();
      active = previous;
      if (!api) return;
      if (indexed && length)
        api->glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 2, indexed, start, length);
      else api->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, indexed);
      api->glBindBuffer(GL_SHADER_STORAGE_BUFFER, generic);
      api->glBindBuffer(GL_DRAW_INDIRECT_BUFFER, indirect);
      if (stream) stream->finish(*api);
      if (buffer) api->glDeleteBuffers(1, &buffer);
    }

    static MaterialBatch* get(int type) { return active && active->kind == type ? active : nullptr; }

    Record object;

    void groupBounds(glm::vec3 lo, glm::vec3 hi)
    {
      boundsMin = lo;
      boundsMax = hi;
    }

    bool cachedState() const { return stream && level >= 2; }

    void beginOpaqueGroup() { stream->beginOpaqueGroup(*api); }

    bool fits(std::size_t n = 1) const
    {
      return !stream || stream->used + stream->pending.size() + n <= capacity;
    }

    void append(SharedMesh const& mesh, bool cull, IndexedCommand cmd, Record data,
                std::span<int const> textures)
    {
      if (stream)
      {
        data.info.x = int(mesh.start / 16);
        cmd.firstIndex += mesh.firstIndex;
        visibility.append(kind == GeometryPass::M2, cmd, boundsMin, boundsMax);
        auto& input = stream->pending.emplace_back(MaterialInput{data, cmd,
          mesh.page->storage.bufferId(), mesh.page->vao.objectId(), unsigned(cull), unsigned(textures.size())});
        std::copy(textures.begin(), textures.end(), input.textures.begin());
        return;
      }
      if (page != mesh.page || culling != cull || cursor + commands.size() == capacity)
        flush();
      if (cursor == capacity) allocate();
      // M2 and WMO share the texture units already assigned to their shaders.
      unsigned const limit = kind == GeometryPass::M2 ? 3 : 15;
      if (!arrays.map(textures, limit, data.remap))
      {
        flush();
        arrays.map(textures, limit, data.remap);
      }
      page = mesh.page;
      culling = cull;
      data.info.x = int(mesh.start / 16);
      cmd.firstIndex += mesh.firstIndex;
      visibility.append(kind == GeometryPass::M2, cmd, boundsMin, boundsMax);
      records.push_back(data);
      commands.push_back(cmd);
    }

    void flush()
    {
      if (stream ? stream->pending.empty() : commands.empty()) return;
      // One indirect batch can mix opaque and alpha-key primitives. The M2
      // shader outputs full coverage for opaque records in the same submission.
      std::optional<OpenGL::Scoped::bool_setter<GL_SAMPLE_ALPHA_TO_COVERAGE, GL_TRUE>> coverage;
      if (modelState && modelState->alpha_to_coverage && kind == GeometryPass::M2)
        coverage.emplace();
      if (stream)
      {
        bool reused;
        auto const& run = stream->prepare(level >= 3, reused);
        unsigned const first = run.packets.front().first;
        auto const offset = MaterialStream::commandStart + first * sizeof(IndexedCommand);
        bool const culled = bindVisible(offset, first);
        if (cachedState()) submit(run.packets, first, culled);
        else for (auto const& packet : run.packets) submit({&packet, 1}, first, culled);
        if (culled) restoreSource(stream->id());
        return;
      }
      auto const count = GLsizei(commands.size());
      auto const offset = capacity * sizeof(Record) + cursor * sizeof(IndexedCommand);
      api->glNamedBufferSubData(buffer, cursor * sizeof(Record), count * sizeof(Record), records.data());
      api->glNamedBufferSubData(buffer, offset, count * sizeof(IndexedCommand), commands.data());
      bool const culled = bindVisible(offset, cursor);
      GLint storage = 0;
      api->glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 0, &storage);
      api->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, page->storage.bufferId());
      OpenGL::Scoped::vao_binder vao(page->vao.objectId());
      auto const blend = api->glIsEnabled(GL_BLEND);
      auto const cull = api->glIsEnabled(GL_CULL_FACE);
      GLboolean depth;
      api->glGetBooleanv(GL_DEPTH_WRITEMASK, &depth);
      if (blend) api->glDisable(GL_BLEND);
      if (!depth) api->glDepthMask(GL_TRUE);
      if (culling != bool(cull)) setCull(culling);
      api->glBindTextures(1, GLsizei(arrays.count), arrays.names.data());
      shader.uniform("recordBase", GLint(cursor));
      api->glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT,
          reinterpret_cast<void const*>(culled ? 0 : offset), count, 0);
      if (culled) restoreSource(buffer);
      shader.uniform("recordBase", -1);
      if (culling != bool(cull)) setCull(cull);
      if (!depth) api->glDepthMask(GL_FALSE);
      if (blend) api->glEnable(GL_BLEND);
      api->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, storage);
      cursor += count;
      commands.clear();
      records.clear();
      arrays.count = 0;
    }

  private:
    bool bindVisible(std::size_t offset, unsigned first)
    {
      auto const result = visibility.dispatch(kind == GeometryPass::M2, offset, first);
      if (!result) return false;
      api->glBindBuffer(GL_DRAW_INDIRECT_BUFFER, result);
      if (kind == GeometryPass::M2) shader.uniform("useVisibleIds", true);
      return true;
    }

    void restoreSource(GLuint source)
    {
      if (kind == GeometryPass::M2) shader.uniform("useVisibleIds", false);
      api->glBindBuffer(GL_DRAW_INDIRECT_BUFFER, source);
    }

    // State is private only until the next direct draw. Snapshot once at
    // this boundary, then apply deltas between packets. Restore the bindings
    // expected by GeometryPass and by the caller's VAO guard.
    void submit(std::span<MaterialPacket const> packets, unsigned first, bool culled)
    {
      GLint storage, vao;
      api->glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 0, &storage);
      api->glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
      GLboolean blend, cull, depth;
      if (cachedState() && modelState)
      {
        blend = modelState->blend > 1;
        cull = modelState->backface_cull;
        depth = !modelState->z_buffered;
      }
      else
      {
        blend = api->glIsEnabled(GL_BLEND);
        cull = api->glIsEnabled(GL_CULL_FACE);
        api->glGetBooleanv(GL_DEPTH_WRITEMASK, &depth);
      }
      if (blend) api->glDisable(GL_BLEND);
      if (!depth) api->glDepthMask(GL_TRUE);
      GLuint boundPage = storage, boundVao = vao;
      bool boundCull = cull;
      MaterialTable const* boundTextures = nullptr;
      for (auto const& packet : packets)
      {
        if (boundPage != packet.page)
          api->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, boundPage = packet.page);
        if (boundVao != packet.vao)
          api->glBindVertexArray(boundVao = packet.vao);
        if (boundCull != bool(packet.cull)) setCull(boundCull = bool(packet.cull));
        auto const& table = packet.arrays;
        if (!boundTextures || boundTextures->count != table.count || boundTextures->names != table.names)
          api->glBindTextures(1, GLsizei(table.count), table.names.data());
        boundTextures = &table;
        shader.uniform("recordBase", GLint(packet.first));
        auto const offset = culled ? (packet.first - first) * sizeof(IndexedCommand)
                                   : MaterialStream::commandStart + packet.first * sizeof(IndexedCommand);
        api->glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT,
          reinterpret_cast<void const*>(offset), GLsizei(packet.count), 0);
      }
      shader.uniform("recordBase", -1);
      if (boundCull != bool(cull)) setCull(cull);
      if (!depth) api->glDepthMask(GL_FALSE);
      if (blend) api->glEnable(GL_BLEND);
      if (boundVao != GLuint(vao)) api->glBindVertexArray(vao);
      if (boundPage != GLuint(storage)) api->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, storage);
    }

    void allocate()
    {
      api->glBufferData(GL_DRAW_INDIRECT_BUFFER, capacity * (sizeof(Record) + sizeof(IndexedCommand)),
                        nullptr, GL_STREAM_DRAW);
      cursor = 0;
    }
    void setCull(bool on)
    {
      if (on) api->glEnable(GL_CULL_FACE);
      else api->glDisable(GL_CULL_FACE);
    }

    inline static thread_local MaterialBatch* active = nullptr;
    MaterialBatch* previous = active;
    OpenGL::Scoped::use_program& shader;
    int kind;
    OpenGL::M2RenderState const* modelState;
    int level = 0;
    MaterialStream* stream = nullptr;
    QOpenGLFunctions_4_5_Core* api = nullptr;
    GLuint buffer = 0;
    GLint generic = 0, indirect = 0, indexed = 0;
    GLint64 start = 0, length = 0;
    static constexpr unsigned capacity = MaterialStream::capacity;
    unsigned cursor = 0;
    bool culling = false;
    std::shared_ptr<GeometryPage> page;
    MaterialTable arrays;
    GpuVisibility::Run visibility;
    glm::vec3 boundsMin{1.f}, boundsMax{-1.f};
    std::vector<Record> records;
    std::vector<IndexedCommand> commands;
  };
}
