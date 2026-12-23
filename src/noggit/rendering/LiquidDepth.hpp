// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <QOpenGLContext>
#include <QOpenGLFunctions_4_1_Core>
#include <QPointer>
#include <algorithm>
#include <vector>

namespace Noggit::Rendering
{
  // Resolve the opaque depth once, before any liquid or editor geometry.
  // Never sample the attachment currently being drawn into.
  class LiquidDepth final : public QObject
  {
    using GL = QOpenGLFunctions_4_1_Core;
  public:
    struct View { GLuint texture = 0; int x = 0, y = 0; GLuint color = 0; };

    static View capture(bool withColor = false)
    {
      auto* ctx = QOpenGLContext::currentContext();
      auto* f = ctx ? ctx->versionFunctions<GL>() : nullptr;
      if (!f) return {};
      std::erase_if(instances, [](auto const& p){ return !p; });
      for (auto const& p : instances)
        if (p->parent() == ctx) return p->resolve(*f, withColor);
      auto* p = new LiquidDepth(ctx);
      instances.push_back(p);
      return p->resolve(*f, withColor);
    }

    static void unload()
    {
      for (auto const& p : instances)
        if (p && p->parent() == QOpenGLContext::currentContext()) delete p.data();
    }

  private:
    explicit LiquidDepth(QOpenGLContext* ctx) : QObject(ctx)
    {
      connect(ctx, &QOpenGLContext::aboutToBeDestroyed, this, [this]{ delete this; });
    }

    ~LiquidDepth() override
    {
      auto* ctx = QOpenGLContext::currentContext();
      if (ctx && ctx == parent())
        if (auto* f = ctx->versionFunctions<GL>()) release(*f);
    }

    void release(GL& f)
    {
      f.glDeleteFramebuffers(1, &target);
      f.glDeleteTextures(1, &depth);
      f.glDeleteTextures(1, &color);
      target = depth = color = 0;
    }

    View resolve(GL& f, bool withColor)
    {
      GLint source, vp[4];
      f.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &source);
      if (!source) return {};
      f.glGetIntegerv(GL_VIEWPORT, vp);
      if (vp[0] < 0 || vp[1] < 0 || vp[2] <= 0 || vp[3] <= 0) return {};
      auto attachment = [&](GLenum prop) {
        GLint value = 0;
        f.glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, prop, &value);
        return value;
      };
      if (attachment(GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE) == GL_NONE) return {};
      int const bits = attachment(GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE);
      bool const packed = attachment(GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE) != 0;
      bool const fp = attachment(GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE) == GL_FLOAT;
      GLenum const fmt = packed ? (fp ? GL_DEPTH32F_STENCIL8 : GL_DEPTH24_STENCIL8)
        : fp ? GL_DEPTH_COMPONENT32F : bits == 16 ? GL_DEPTH_COMPONENT16
        : bits == 24 ? GL_DEPTH_COMPONENT24 : GL_DEPTH_COMPONENT32;

      if (!target || vp[2] != width || vp[3] != height || fmt != format)
      {
        release(f);
        width = vp[2];
        height = vp[3];
        format = fmt;
        GLint previous;
        f.glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
        f.glGenTextures(1, &depth);
        f.glBindTexture(GL_TEXTURE_2D, depth);
        f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        f.glTexImage2D(GL_TEXTURE_2D, 0, fmt, width, height, 0,
          packed ? GL_DEPTH_STENCIL : GL_DEPTH_COMPONENT,
          packed ? (fp ? GL_FLOAT_32_UNSIGNED_INT_24_8_REV : GL_UNSIGNED_INT_24_8) : GL_FLOAT, nullptr);
        f.glBindTexture(GL_TEXTURE_2D, previous);
        f.glGenFramebuffers(1, &target);
        f.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
        f.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
        f.glDrawBuffer(GL_NONE);
        if (f.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        {
          f.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, source);
          release(f);
          return {};
        }
      }
      else f.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);

      GLint read;
      f.glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
      if (read != source) f.glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
      // Keep using the same depth resolve when switching modes. Never return
      // a stale scene texture in depth-only mode, even after an optical frame.
      if (withColor)
      {
        GLint buffer = GL_NONE;
        f.glGetIntegerv(GL_READ_BUFFER, &buffer);
        withColor = buffer != GL_NONE;
      }
      if (withColor && !color)
      {
        GLint previous;
        f.glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
        f.glGenTextures(1, &color);
        f.glBindTexture(GL_TEXTURE_2D, color);
        f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        f.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        f.glBindTexture(GL_TEXTURE_2D, previous);
        f.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
        f.glDrawBuffer(GL_COLOR_ATTACHMENT0);
        if (f.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        {
          f.glDrawBuffer(GL_NONE);
          f.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
          f.glDeleteTextures(1, &color);
          color = 0;
          withColor = false;
        }
      }
      bool const scissor = f.glIsEnabledi(GL_SCISSOR_TEST, 0);
      if (scissor) f.glDisablei(GL_SCISSOR_TEST, 0);
      f.glBlitFramebuffer(vp[0], vp[1], vp[0]+width, vp[1]+height,
                          0, 0, width, height, GL_DEPTH_BUFFER_BIT | (withColor ? GL_COLOR_BUFFER_BIT : 0), GL_NEAREST);
      if (scissor) f.glEnablei(GL_SCISSOR_TEST, 0);
      if (read != source) f.glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
      f.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, source);
      return {depth, vp[0], vp[1], withColor ? color : 0};
    }

    inline static thread_local std::vector<QPointer<LiquidDepth>> instances;
    GLuint target = 0, depth = 0, color = 0;
    GLenum format = 0;
    int width = 0, height = 0;
  };
}
