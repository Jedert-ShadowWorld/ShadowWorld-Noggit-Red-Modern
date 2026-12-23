// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/rendering/IndirectFrame.hpp>
#include <noggit/rendering/MaterialTable.hpp>
#include <QOpenGLBuffer>
#include <QPointer>
#include <glm/glm.hpp>
#include <cstring>

namespace Noggit::Rendering
{
  struct MaterialRecord
  {
    glm::mat4 transform{1.f};
    glm::vec4 color{0.f}, horizon{0.f}, ground{0.f};
    glm::ivec4 info{0}, layer{0};
    std::array<unsigned, 16> remap{};
  };
  static_assert(sizeof(MaterialRecord) == 208 && offsetof(MaterialRecord, remap) == 144);

  // The key describes the actual draw, not a model pointer. A reused mesh
  // range with identical offsets is safe: the shader reads its current data.
  struct MaterialInput
  {
    MaterialRecord data;
    IndexedCommand command;
    unsigned page, vao, cull, textureCount;
    std::array<int, 15> textures{};
  };
  static_assert(sizeof(MaterialInput) == 304);

  struct MaterialPacket
  {
    unsigned page, vao, cull, first, count;
    MaterialTable arrays;
  };

  // A run ends before any direct draw or other external state change.
  // Cache only within one ring slot. Never read back write-combined memory.
  struct MaterialRun
  {
    std::vector<MaterialInput> inputs;
    std::vector<MaterialPacket> packets;

    bool prepare(std::span<MaterialInput const> draws, unsigned base, unsigned limit,
                 std::byte* records, std::byte* commands, bool cache)
    {
      if (cache && !packets.empty() && packets.front().first == base
          && inputs.size() == draws.size()
          && std::memcmp(inputs.data(), draws.data(), draws.size_bytes()) == 0)
        return true;

      packets.clear();
      if (cache) inputs.assign(draws.begin(), draws.end());
      else inputs.clear();
      for (auto const& draw : draws)
      {
        auto record = draw.data;
        auto const textures = std::span(draw.textures).first(draw.textureCount);
        if (packets.empty() || packets.back().page != draw.page || packets.back().vao != draw.vao
            || packets.back().cull != draw.cull || !packets.back().arrays.map(textures, limit, record.remap))
        {
          packets.push_back({draw.page, draw.vao, draw.cull, base, 0, {}});
          // Each source call is already limited to the program's sampler count.
          packets.back().arrays.map(textures, limit, record.remap);
        }
        ++packets.back().count;
        std::memcpy(records + base * sizeof(record), &record, sizeof(record));
        std::memcpy(commands + base * sizeof(draw.command), &draw.command, sizeof(draw.command));
        ++base;
      }
      return false;
    }
  };

  // One three-slot stream per context and shader kind. The GL context owns
  // the QObject; unload also releases it while the widget is current.
  class MaterialStream final : public QObject
  {
  public:
    static constexpr unsigned capacity = 4096;
    static constexpr unsigned frames = 3;
    static constexpr unsigned commandStart = frames * capacity * sizeof(MaterialRecord);

    static MaterialStream* acquire(QOpenGLFunctions_4_5_Core& api, int kind)
    {
      auto* ctx = QOpenGLContext::currentContext();
      std::erase_if(streams, [](auto const& p){ return !p; });
      for (auto const& stream : streams)
        if (stream->parent() == ctx && stream->kind == kind)
          return stream->begin(api) ? stream.data() : nullptr;

      auto* stream = new MaterialStream(ctx, kind);
      streams.push_back(stream);
      return stream->begin(api) ? stream : nullptr;
    }

    static void unload()
    {
      for (auto& stream : streams)
        if (stream && !stream->inUse && stream->parent() == QOpenGLContext::currentContext())
          delete stream.data();
    }

    GLuint id() const { return storage.bufferId(); }

    std::vector<MaterialInput> pending;
    unsigned used = 0;

    // WMOInstance may leave blending enabled after a selection box. Match
    // the normal group postconditions once per uninterrupted opaque run.
    void beginOpaqueGroup(QOpenGLFunctions_4_5_Core& api)
    {
      if (opaqueGroup) return;
      api.glEnable(GL_CULL_FACE);
      api.glDisable(GL_BLEND);
      api.glDepthMask(GL_TRUE);
      api.glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
      opaqueGroup = true;
    }

    MaterialRun const& prepare(bool cache, bool& reused)
    {
      auto& runs = slotsData[index].runs;
      if (runIndex == runs.size()) runs.emplace_back();
      auto& run = runs[runIndex++];
      reused = run.prepare(pending, index * capacity + used, limit, mapped, mapped + commandStart, cache);
      used += unsigned(pending.size());
      pending.clear();
      opaqueGroup = false;
      return run;
    }

    void finish(QOpenGLFunctions_4_5_Core& api)
    {
      auto& slot = slotsData[index];
      slot.runs.resize(runIndex);
      if (used)
      {
        slot.sync = api.glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        // Failing to create a fence must never permit an early overwrite.
        if (!slot.sync) disabled = true;
      }
      inUse = false;
    }

  private:
    MaterialStream(QOpenGLContext* ctx, int type) : QObject(ctx), kind(type), limit(type == 1 ? 3 : 15)
    {
      connect(ctx, &QOpenGLContext::aboutToBeDestroyed, this, [this]{ delete this; });
    }

    ~MaterialStream() override
    {
      auto* ctx = QOpenGLContext::currentContext();
      if (ctx && parent() && QOpenGLContext::areSharing(ctx, static_cast<QOpenGLContext*>(parent())))
        if (auto* api = OpenGL::modernFunctions(ctx))
          for (auto& slot : slotsData)
            if (slot.sync) api->glDeleteSync(slot.sync);
      // QOpenGLBuffer defers destruction if the owner isn't current.
    }

    bool begin(QOpenGLFunctions_4_5_Core& api)
    {
      if (disabled || inUse) return false;
      if (!mapped)
      {
        disabled = true;
        if (!storage.create()) return false;
        constexpr auto bytes = commandStart + frames * capacity * sizeof(IndexedCommand);
        constexpr auto flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
        // First bind turns the Qt-reserved name into a buffer object.
        GLint previous;
        api.glGetIntegerv(GL_DRAW_INDIRECT_BUFFER_BINDING, &previous);
        api.glBindBuffer(GL_DRAW_INDIRECT_BUFFER, id());
        api.glBufferStorage(GL_DRAW_INDIRECT_BUFFER, bytes, nullptr, flags);
        GLint size = 0;
        api.glGetBufferParameteriv(GL_DRAW_INDIRECT_BUFFER, GL_BUFFER_SIZE, &size);
        if (size == bytes)
          mapped = static_cast<std::byte*>(api.glMapBufferRange(GL_DRAW_INDIRECT_BUFFER, 0, bytes, flags));
        api.glBindBuffer(GL_DRAW_INDIRECT_BUFFER, previous);
        if (!mapped) return false;
        disabled = false;
      }
      for (unsigned i = 0; i < frames; ++i)
      {
        index = (index + 1) % frames;
        auto& fence = slotsData[index].sync;
        if (fence)
        {
          auto const result = api.glClientWaitSync(fence, 0, 0);
          if (result != GL_ALREADY_SIGNALED && result != GL_CONDITION_SATISFIED) continue;
          api.glDeleteSync(fence);
          fence = nullptr;
        }
        used = runIndex = 0;
        inUse = true;
        return true;
      }
      return false; // GPU still owns all slots. Use the transient buffer.
    }

    struct Slot
    {
      GLsync sync = nullptr;
      std::vector<MaterialRun> runs;
    };
    inline static thread_local std::vector<QPointer<MaterialStream>> streams;
    std::array<Slot, frames> slotsData;
    QOpenGLBuffer storage;
    std::byte* mapped = nullptr;
    int kind;
    unsigned limit, index = frames - 1, runIndex = 0;
    bool inUse = false, disabled = false, opaqueGroup = false;
  };
}
