// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/Log.h>
#include <QOpenGLContext>
#include <QOpenGLFunctions_4_1_Core>
#include <QPointer>
#include <algorithm>
#include <array>
#include <chrono>
#include <sstream>
#include <vector>

namespace Noggit::Rendering
{
  // GPU timeline intervals include idle time when the CPU cannot feed the GPU.
  // Keep the measurements opt-in: timestamp commands themselves have a cost.
  class GpuFrameTimings final
  {
    using GL = QOpenGLFunctions_4_1_Core;
    using Clock = std::chrono::steady_clock;
    static constexpr std::array labels{
      "start", "setup", "horizon", "dynamic_shadows", "terrain", "visibility",
      "grass", "wmo", "occlusion", "animations", "m2", "boxes", "wmo_ground",
      "water_copy", "wmo_transparent", "fx", "guides", "water", "overlays"};
    struct Sample
    {
      std::array<GLuint, labels.size()> queries{};
      std::array<unsigned, labels.size()> phases{};
      unsigned count = 0;
    };

    struct Queue final : QObject
    {
      std::array<Sample, 8> ring{};
      unsigned head = 0, pending = 0, skipped = 0, frames = 0;
      bool recording = false;
      std::array<double, labels.size()> sums{};
      double maximum = 0;
      Clock::time_point report = Clock::now();

      Queue(QOpenGLContext* ctx, GL& f) : QObject(ctx)
      {
        for (auto& sample : ring)
          f.glGenQueries(static_cast<GLsizei>(sample.queries.size()), sample.queries.data());
        connect(ctx, &QOpenGLContext::aboutToBeDestroyed, this, [this]{ delete this; });
      }

      ~Queue() override
      {
        // Query names are context-local. If another context is current, the
        // dying context will reclaim its own query objects.
        auto* ctx = QOpenGLContext::currentContext();
        if (ctx && ctx == parent())
          if (auto* f = ctx->versionFunctions<GL>())
            for (auto& sample : ring)
              f->glDeleteQueries(static_cast<GLsizei>(sample.queries.size()), sample.queries.data());
      }

      void collect(GL& f)
      {
        while (pending)
        {
          auto& sample = ring[head];
          // All queries have the same target, so once the final timestamp
          // is available, all earlier ones in this frame are ready too.
          GLuint ready = 0;
          f.glGetQueryObjectuiv(sample.queries[sample.count - 1], GL_QUERY_RESULT_AVAILABLE, &ready);
          if (!ready) break;
          GLuint64 previous = 0;
          double elapsed = 0;
          for (unsigned i = 0; i < sample.count; ++i)
          {
            GLuint64 stamp = 0;
            f.glGetQueryObjectui64v(sample.queries[i], GL_QUERY_RESULT, &stamp);
            if (i && stamp >= previous)
            {
              double const ms = static_cast<double>(stamp - previous) / 1e6;
              sums[sample.phases[i]] += ms;
              elapsed += ms;
            }
            previous = stamp;
          }
          maximum = std::max(maximum, elapsed);
          ++frames;
          --pending;
          head = (head + 1) % ring.size();
        }
        auto const now = Clock::now();
        if (now - report < std::chrono::seconds(5)) return;
        std::ostringstream line;
        line.setf(std::ios::fixed);
        line.precision(3);
        line << "[Performance] WorldRenderGPU frames=" << frames
             << " pending=" << pending << " skipped=" << skipped;
        if (frames)
        {
          double total = 0;
          for (unsigned i = 1; i < labels.size(); ++i)
          {
            line << ' ' << labels[i] << "_ms=" << sums[i] / frames;
            total += sums[i];
          }
          line << " avg_ms=" << total / frames << " max_ms=" << maximum;
        }
        Log << line.str() << '\n';
        sums.fill(0);
        frames = skipped = 0;
        maximum = 0;
        report = now;
      }
    };

    inline static thread_local std::vector<QPointer<Queue>> queues;
    QPointer<Queue> queue;
    GL* functions = nullptr;
    Sample* sample = nullptr;

  public:
    enum Phase : unsigned {
      Start, Setup, Horizon, DynamicShadows, Terrain, Visibility, Grass, Wmo,
      Occlusion, Animations, M2, Boxes, WmoGround, WaterCopy, WmoTransparent,
      Fx, Guides, Water, Overlays
    };
    static_assert(Overlays + 1 == labels.size());

    explicit GpuFrameTimings(bool mainRetail)
    {
      static bool const enabled = qEnvironmentVariableIntValue("NOGGIT_GL_TIMINGS") == 1;
      if (!mainRetail || !enabled) return;
      auto* ctx = QOpenGLContext::currentContext();
      functions = ctx ? ctx->versionFunctions<GL>() : nullptr;
      if (!functions) return;
      std::erase_if(queues, [](auto const& q){ return !q; });
      for (auto const& q : queues)
        if (q->parent() == ctx) queue = q;
      if (!queue)
      {
        GLint bits = 0;
        functions->glGetQueryiv(GL_TIMESTAMP, GL_QUERY_COUNTER_BITS, &bits);
        if (!bits) return;
        queue = new Queue(ctx, *functions);
        queues.push_back(queue);
      }
      if (queue->recording) return;
      queue->collect(*functions);
      if (queue->pending == queue->ring.size())
      {
        ++queue->skipped;
        return;
      }
      queue->recording = true;
      sample = &queue->ring[(queue->head + queue->pending) % queue->ring.size()];
      sample->count = 0;
      mark(Start);
    }

    void mark(Phase phase)
    {
      if (!sample || !queue) return;
      if (QOpenGLContext::currentContext() != queue->parent())
      {
        queue->recording = false;
        sample = nullptr;
        return;
      }
      auto const i = sample->count++;
      sample->phases[i] = phase;
      functions->glQueryCounter(sample->queries[i], GL_TIMESTAMP);
    }

    ~GpuFrameTimings()
    {
      mark(Overlays);
      if (!sample || !queue) return;
      ++queue->pending;
      queue->recording = false;
    }
    GpuFrameTimings(GpuFrameTimings const&) = delete;
    GpuFrameTimings& operator=(GpuFrameTimings const&) = delete;
  };
}
