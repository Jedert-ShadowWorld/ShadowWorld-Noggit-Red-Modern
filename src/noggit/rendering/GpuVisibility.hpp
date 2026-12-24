// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/rendering/GpuVisibilityShader.hpp>
#include <noggit/rendering/IndirectFrame.hpp>
#include <QOpenGLBuffer>
#include <QOpenGLShaderProgram>
#include <QPointer>
#include <glm/glm.hpp>
#include <array>

namespace Noggit::Rendering
{
  // A pass owns bindings 3..6. The geometry and material passes keep their
  // original inputs in 1 and 2, including the immutable cached command bytes.
  class GpuVisibility final : public QObject
  {
  public:
    struct Stats
    {
      unsigned frustum = 0, hiz = 0, instances = 0, triangles = 0;
    };
    static_assert(sizeof(Stats) == 16);

    static bool enabled()
    {
      static auto const mode = qgetenv("NOGGIT_GL_CULL");
      return mode == "frustum" || mode == "hiz";
    }

    static bool active() { return current && current->parent() == QOpenGLContext::currentContext(); }

    static bool begin(glm::mat4 const& mvp, GLuint hizTexture)
    {
      auto* ctx = QOpenGLContext::currentContext();
      if (!enabled() || current || !ctx || ctx->format().version() < qMakePair(4, 6)
          || QSurfaceFormat::defaultFormat().version() < qMakePair(4, 6)) return false;
      auto* api = OpenGL::modernFunctions(ctx);
      if (!api) return false;
      std::erase_if(contexts, [](auto const& p){ return !p; });
      auto it = std::find_if(contexts.begin(), contexts.end(),
                            [ctx](auto const& p){ return p->parent() == ctx; });
      if (it == contexts.end())
      {
        contexts.emplace_back(new GpuVisibility(ctx, *api));
        it = contexts.end() - 1;
      }
      if (!(*it)->ready) return false;
      current = *it;
      current->start(mvp, hizTexture);
      return true;
    }

    static void end()
    {
      if (!active()) return;
      current->finish();
      current = nullptr;
    }

    static void unload()
    {
      for (auto& item : contexts)
        if (item && item != current && item->parent() == QOpenGLContext::currentContext())
          delete item.data();
    }

    // Benchmark-only. Report the latest completed pass for each geometry kind.
    static Stats stats()
    {
      for (auto& item : contexts)
        if (item && item->parent() == QOpenGLContext::currentContext())
        {
          auto const& a = item->completed[0];
          auto const& b = item->completed[1];
          return {a.frustum + b.frustum, a.hiz + b.hiz, a.instances + b.instances,
                  a.triangles + b.triangles};
        }
      return {};
    }

    struct Job
    {
      glm::vec4 lo, hi;
      glm::uvec4 range;
    };
    static_assert(sizeof(Job) == 48);

    // Accumulate exactly one contiguous MaterialBatch run. Bounds are frame
    // inputs, deliberately excluded from MaterialStream's cache key.
    struct Run
    {
      std::vector<Job> jobs;
      unsigned draws = 0, ids = 0;

      void append(bool model, IndexedCommand const& command, glm::vec3 lo, glm::vec3 hi)
      {
        if (!active()) return;
        if (model && !jobs.empty() && jobs.back().range.w == command.baseInstance
            && ids - jobs.back().range.z == command.instances)
          ++jobs.back().range.y;
        else
        {
          jobs.push_back({glm::vec4(lo, 0), glm::vec4(hi, 0), {draws, 1, ids, command.baseInstance}});
          if (model) ids += command.instances;
        }
        ++draws;
      }

      // The returned indirect buffer starts at byte zero. A zero handle selects
      // the original draw commands without changing the shader's addressing.
      GLuint dispatch(bool model, std::size_t commandOffset, unsigned firstRecord)
      {
        if (jobs.empty()) return 0;
        GLuint result = active() ? current->compute(*this, model, commandOffset, firstRecord) : 0;
        jobs.clear();
        draws = ids = 0;
        return result;
      }
    };

  private:
    using Api = QOpenGLFunctions_4_5_Core;
    inline static thread_local std::vector<QPointer<GpuVisibility>> contexts;
    inline static thread_local QPointer<GpuVisibility> current;
    Api& gl;
    QOpenGLShaderProgram program;
    QOpenGLBuffer remap, work, output;
    bool ready = false;
    struct Binding { GLint id; GLint64 start, size; };
    std::array<Binding, 4> saved{};
    GLint generic = 0, texture = 0, sampler = 0;
    bool depth = false;

    struct Sample
    {
      QOpenGLBuffer buffer;
      GLsync fence = nullptr;
      unsigned kind = 0;
      std::uint64_t serial = 0;
    };
    std::array<Sample, 8> samples;
    std::array<Stats, 2> completed{};
    std::array<std::uint64_t, 2> last{};
    std::uint64_t serial = 0;
    Sample* sample = nullptr;
    bool const bench = qEnvironmentVariableIntValue("NOGGIT_VIS_BENCH") == 1;

    GpuVisibility(QOpenGLContext* ctx, Api& api) : QObject(ctx), gl(api)
    {
      connect(ctx, &QOpenGLContext::aboutToBeDestroyed, this, [this]{ delete this; });
      ready = program.addShaderFromSourceCode(QOpenGLShader::Compute, visibilityCompute)
           && program.link() && remap.create() && work.create() && output.create();
    }

    ~GpuVisibility() override
    {
      if (parent() == QOpenGLContext::currentContext() && parent())
        for (auto& item : samples)
          if (item.fence) gl.glDeleteSync(item.fence);
    }

    void start(glm::mat4 const& mvp, GLuint hizTexture)
    {
      gl.glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING, &generic);
      for (unsigned i = 0; i < saved.size(); ++i)
      {
        gl.glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 3+i, &saved[i].id);
        gl.glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_START, 3+i, &saved[i].start);
        gl.glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_SIZE, 3+i, &saved[i].size);
      }
      depth = hizTexture != 0;
      if (depth)
      {
        GLint unit;
        gl.glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
        gl.glActiveTexture(GL_TEXTURE0 + 16);
        gl.glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        gl.glGetIntegerv(GL_SAMPLER_BINDING, &sampler);
        gl.glBindTexture(GL_TEXTURE_2D, hizTexture);
        gl.glBindSampler(16, 0);
        gl.glActiveTexture(unit);
      }
      gl.glProgramUniformMatrix4fv(program.programId(), 0, 1, GL_FALSE, &mvp[0][0]);
      gl.glProgramUniform1i(program.programId(), 1, depth);
      if (bench) collect();
    }

    void collect()
    {
      for (auto& item : samples)
      {
        if (item.fence)
        {
          auto result = gl.glClientWaitSync(item.fence, 0, 0);
          if (result != GL_ALREADY_SIGNALED && result != GL_CONDITION_SATISFIED) continue;
          gl.glDeleteSync(item.fence);
          item.fence = nullptr;
          if (item.serial > last[item.kind])
          {
            gl.glGetNamedBufferSubData(item.buffer.bufferId(), 0, sizeof(Stats), &completed[item.kind]);
            last[item.kind] = item.serial;
          }
        }
        if (!sample) sample = &item;
      }
      Stats zero{};
      if (sample && !allocate(sample->buffer, 6, sizeof(zero), &zero)) sample = nullptr;
    }

    void finish()
    {
      if (sample)
      {
        sample->fence = gl.glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        sample->serial = ++serial;
        sample = nullptr;
      }
      if (depth)
      {
        GLint unit;
        gl.glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
        gl.glActiveTexture(GL_TEXTURE0 + 16);
        gl.glBindTexture(GL_TEXTURE_2D, texture);
        gl.glBindSampler(16, sampler);
        gl.glActiveTexture(unit);
      }
      for (unsigned i = 0; i < saved.size(); ++i)
      {
        auto const& b = saved[i];
        if (b.id && b.size) gl.glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 3+i, b.id, b.start, b.size);
        else gl.glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3+i, b.id);
      }
      gl.glBindBuffer(GL_SHADER_STORAGE_BUFFER, generic);
    }

    bool allocate(QOpenGLBuffer& buffer, GLuint binding, GLsizei bytes, void const* data)
    {
      if (!buffer.isCreated() && !buffer.create()) return false;
      // Initial bind instantiates Qt's reserved name. Orphan before reuse so
      // later dispatches cannot overwrite a preceding indirect draw's data.
      gl.glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer.bufferId());
      gl.glBufferData(GL_SHADER_STORAGE_BUFFER, bytes, data, GL_STREAM_DRAW);
      GLint allocated = 0;
      gl.glGetBufferParameteriv(GL_SHADER_STORAGE_BUFFER, GL_BUFFER_SIZE, &allocated);
      if (allocated != bytes) return false;
      gl.glBindBufferBase(GL_SHADER_STORAGE_BUFFER, binding, buffer.bufferId());
      return true;
    }

    GLuint compute(Run const& run, bool model, std::size_t commandOffset, unsigned firstRecord)
    {
      if (run.jobs.size() > 65535 || (model && (!run.ids || run.ids > (1u << 22)))
          || !allocate(work, 4, GLsizei(run.jobs.size() * sizeof(Job)), run.jobs.data())
          || !allocate(output, 5, GLsizei(run.draws * sizeof(IndexedCommand)), nullptr)
          || (model && !allocate(remap, 3, GLsizei(run.ids * sizeof(unsigned)), nullptr))) return 0;
      if (sample) sample->kind = model ? 0 : 1;
      GLint previous;
      gl.glGetIntegerv(GL_CURRENT_PROGRAM, &previous);
      gl.glUseProgram(program.programId());
      gl.glUniform1i(2, model);
      gl.glUniform1ui(3, GLuint(commandOffset / sizeof(unsigned)));
      gl.glUniform1ui(4, firstRecord);
      gl.glUniform1ui(5, GLuint(run.jobs.size()));
      gl.glUniform1i(6, sample != nullptr);
      gl.glDispatchCompute(GLuint(model ? run.jobs.size() : (run.jobs.size()+63)/64), 1, 1);
      gl.glMemoryBarrier(GL_COMMAND_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT
                         | (sample ? GL_BUFFER_UPDATE_BARRIER_BIT : 0));
      gl.glUseProgram(previous);
      return output.bufferId();
    }
  };
}
