// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <opengl/desktop_context.hpp>
#include <QOpenGLShaderProgram>
#include <QPointer>
#include <algorithm>
#include <bit>
#include <vector>

namespace Noggit::Rendering
{
  // Conventional depth (LEQUAL). Zero means that occlusion must be skipped.
  class HiZ final : public QObject
  {
    using GL = QOpenGLFunctions_4_5_Core;
  public:
    static GLuint build()
    {
      auto* ctx = QOpenGLContext::currentContext();
      auto* f = OpenGL::modernFunctions(ctx);
      if (!f || ctx->format().version() < qMakePair(4, 6)) return 0;
      std::erase_if(instances, [](auto const& p){ return !p; });
      for (auto const& p : instances)
        if (p->parent() == ctx) return p->update(*f);
      auto* p = new HiZ(ctx);
      instances.push_back(p);
      return p->update(*f);
    }

    static void unload()
    {
      for (auto const& p : instances)
        if (p && p->parent() == QOpenGLContext::currentContext()) delete p.data();
    }

  private:
    explicit HiZ(QOpenGLContext* ctx) : QObject(ctx)
    {
      connect(ctx, &QOpenGLContext::aboutToBeDestroyed, this, [this]{ delete this; });
    }

    ~HiZ() override
    {
      if (auto* f = OpenGL::modernFunctions(static_cast<QOpenGLContext*>(parent())))
        release(*f);
    }

    void release(GL& f)
    {
      f.glDeleteFramebuffers(1, &copyFbo);
      f.glDeleteTextures(1, &depth);
      f.glDeleteTextures(1, &chain);
      copyFbo = depth = chain = 0;
    }

    bool compile()
    {
      return program.addShaderFromSourceCode(QOpenGLShader::Compute, R"(
        #version 460 core
        layout(local_size_x=16, local_size_y=16) in;
        layout(binding=0) uniform sampler2D source;
        layout(binding=1) uniform sampler2DMS multi;
        layout(binding=0, r32f) writeonly uniform image2D dest;
        layout(location=0) uniform int level;
        layout(location=1) uniform int samples;
        void main() {
          ivec2 p = ivec2(gl_GlobalInvocationID.xy);
          if (any(greaterThanEqual(p, imageSize(dest)))) return;
          float d = 0.0;
          if (level == 0) {
            if (samples == 0) d = texelFetch(source, p, 0).r;
            for (int i=0; i<samples; ++i)
              d = max(d, texelFetch(multi, p, i).r);
          } else {
            // With odd input dimensions adjacent normalized cells overlap
            // by one texel. Keep that texel in both conservative maxima.
            ivec2 size = textureSize(source, level-1);
            ivec2 span = min(size, ivec2(2) + (size & ivec2(1)));
            for (int y=0; y<span.y; ++y)
              for (int x=0; x<span.x; ++x)
                d = max(d, texelFetch(source, p*2 + ivec2(x,y), level-1).r);
          }
          imageStore(dest, p, vec4(d));
        }
      )") && program.link();
    }

    bool allocate(GL& f, int w, int h, int ms, GLenum fmt)
    {
      if (chain && width == w && height == h && samples == ms && format == fmt) return true;
      release(f);
      width = w;
      height = h;
      samples = ms;
      format = fmt;
      levels = std::bit_width(unsigned(std::max(w,h)));
      f.glCreateTextures(GL_TEXTURE_2D, 1, &chain);
      f.glTextureStorage2D(chain, levels, GL_R32F, w, h);
      f.glTextureParameteri(chain, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
      f.glTextureParameteri(chain, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      f.glCreateTextures(ms ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D, 1, &depth);
      if (ms)
        f.glTextureStorage2DMultisample(depth, ms, fmt, w, h, GL_TRUE);
      else
        f.glTextureStorage2D(depth, 1, fmt, w, h);
      f.glCreateFramebuffers(1, &copyFbo);
      f.glNamedFramebufferTexture(copyFbo, GL_DEPTH_ATTACHMENT, depth, 0);
      f.glNamedFramebufferDrawBuffer(copyFbo, GL_NONE);
      f.glNamedFramebufferReadBuffer(copyFbo, GL_NONE);
      if (f.glGetError() == GL_NO_ERROR &&
          f.glCheckNamedFramebufferStatus(copyFbo, GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
        return true;
      release(f);
      return false;
    }

    GLuint update(GL& f)
    {
      GLint draw, vp[4], ms;
      f.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
      f.glGetIntegerv(GL_VIEWPORT, vp);
      f.glGetIntegerv(GL_SAMPLES, &ms);
      if (!draw || vp[0] < 0 || vp[1] < 0 || vp[2] <= 0 || vp[3] <= 0) return 0;
      auto attachment = [&](GLenum key) {
        GLint value = 0;
        f.glGetNamedFramebufferAttachmentParameteriv(draw, GL_DEPTH_ATTACHMENT, key, &value);
        return value;
      };
      auto type = attachment(GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE);
      if (type != GL_RENDERBUFFER && type != GL_TEXTURE) return 0;
      GLuint id = attachment(GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME);
      int mip = type == GL_TEXTURE ? attachment(GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL) : 0;
      auto parameter = [&](GLenum rb, GLenum tex) {
        GLint value = 0;
        if (type == GL_RENDERBUFFER) f.glGetNamedRenderbufferParameteriv(id, rb, &value);
        else f.glGetTextureLevelParameteriv(id, mip, tex, &value);
        return value;
      };
      if (vp[0] > parameter(GL_RENDERBUFFER_WIDTH, GL_TEXTURE_WIDTH) - vp[2] ||
          vp[1] > parameter(GL_RENDERBUFFER_HEIGHT, GL_TEXTURE_HEIGHT) - vp[3]) return 0;
      GLenum fmt = parameter(GL_RENDERBUFFER_INTERNAL_FORMAT, GL_TEXTURE_INTERNAL_FORMAT);
      if (fmt == GL_DEPTH_COMPONENT)
      {
        int bits = attachment(GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE);
        fmt = bits == 16 ? GL_DEPTH_COMPONENT16 : bits == 24 ? GL_DEPTH_COMPONENT24 : GL_DEPTH_COMPONENT32;
      }
      if (fmt == GL_DEPTH_STENCIL)
        fmt = attachment(GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE) == 24 ? GL_DEPTH24_STENCIL8 : GL_DEPTH32F_STENCIL8;
      if (!attempted)
      {
        attempted = true;
        if (!compile()) return 0;
      }
      if (!program.isLinked() || !allocate(f, vp[2], vp[3], ms, fmt)) return 0;

      // Qt usually supplies a packed renderbuffer. Keep the sample count
      // identical so the blit cannot resolve away an uncovered sample.
      bool scissor = f.glIsEnabledi(GL_SCISSOR_TEST, 0);
      if (scissor) f.glDisablei(GL_SCISSOR_TEST, 0);
      f.glBlitNamedFramebuffer(draw, copyFbo, vp[0], vp[1], vp[0]+width, vp[1]+height,
                               0, 0, width, height, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
      if (scissor) f.glEnablei(GL_SCISSOR_TEST, 0);
      if (f.glGetError() != GL_NO_ERROR) return 0;

      GLint previous, active, tex, multi, sampler, image, level, layered, layer, access, imageFormat;
      f.glGetIntegerv(GL_CURRENT_PROGRAM, &previous);
      f.glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
      f.glGetIntegeri_v(GL_TEXTURE_BINDING_2D, 0, &tex);
      f.glGetIntegeri_v(GL_TEXTURE_BINDING_2D_MULTISAMPLE, 1, &multi);
      f.glGetIntegeri_v(GL_SAMPLER_BINDING, 0, &sampler);
      f.glGetIntegeri_v(GL_IMAGE_BINDING_NAME, 0, &image);
      f.glGetIntegeri_v(GL_IMAGE_BINDING_LEVEL, 0, &level);
      f.glGetIntegeri_v(GL_IMAGE_BINDING_LAYERED, 0, &layered);
      f.glGetIntegeri_v(GL_IMAGE_BINDING_LAYER, 0, &layer);
      f.glGetIntegeri_v(GL_IMAGE_BINDING_ACCESS, 0, &access);
      f.glGetIntegeri_v(GL_IMAGE_BINDING_FORMAT, 0, &imageFormat);

      f.glUseProgram(program.programId());
      f.glBindSampler(0, 0);
      f.glBindTextureUnit(ms ? 1 : 0, depth);
      f.glUniform1i(1, ms);
      for (int i = 0; i < levels; ++i)
      {
        if (i == 1) f.glBindTextureUnit(0, chain);
        f.glBindImageTexture(0, chain, i, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);
        f.glUniform1i(0, i);
        auto groups = [i](int size) { return (std::max(1, size >> i) + 15) / 16; };
        f.glDispatchCompute(groups(width), groups(height), 1);
        f.glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
      }
      f.glBindImageTexture(0, image, level, layered, layer, access, imageFormat);
      f.glActiveTexture(GL_TEXTURE0);
      f.glBindTexture(GL_TEXTURE_2D, tex);
      f.glBindSampler(0, sampler);
      if (ms)
      {
        f.glActiveTexture(GL_TEXTURE1);
        f.glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, multi);
      }
      f.glActiveTexture(active);
      f.glUseProgram(previous);
      return f.glGetError() == GL_NO_ERROR ? chain : 0;
    }

    inline static thread_local std::vector<QPointer<HiZ>> instances;
    QOpenGLShaderProgram program;
    bool attempted = false;
    GLuint copyFbo = 0, depth = 0, chain = 0;
    GLenum format = 0;
    int width = 0, height = 0, samples = 0, levels = 0;
  };
}
