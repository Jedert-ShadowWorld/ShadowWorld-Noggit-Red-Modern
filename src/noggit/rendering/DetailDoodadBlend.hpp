// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
#include <QOpenGLFunctions>

namespace Noggit::Rendering
{
  class DetailDoodadBlend
  {
    QOpenGLFunctions& gl;
    GLboolean blend, coverage, depthWrite;
    GLint src, dst, srcAlpha, dstAlpha;
  public:
    explicit DetailDoodadBlend(QOpenGLFunctions& api) : gl(api)
    {
      blend = gl.glIsEnabled(GL_BLEND);
      coverage = gl.glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE);
      gl.glGetBooleanv(GL_DEPTH_WRITEMASK, &depthWrite);
      gl.glGetIntegerv(GL_BLEND_SRC_RGB, &src);
      gl.glGetIntegerv(GL_BLEND_DST_RGB, &dst);
      gl.glGetIntegerv(GL_BLEND_SRC_ALPHA, &srcAlpha);
      gl.glGetIntegerv(GL_BLEND_DST_ALPHA, &dstAlpha);
      gl.glEnable(GL_BLEND);
      gl.glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
      gl.glDepthMask(GL_FALSE);
    }
    DetailDoodadBlend(DetailDoodadBlend const&) = delete;
    DetailDoodadBlend& operator=(DetailDoodadBlend const&) = delete;
    void apply(unsigned mode)
    {
      gl.glBlendFuncSeparate(GL_SRC_ALPHA, mode == 4 ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
    }
    ~DetailDoodadBlend()
    {
      gl.glBlendFuncSeparate(src, dst, srcAlpha, dstAlpha);
      gl.glDepthMask(depthWrite);
      if (coverage) gl.glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
      if (!blend) gl.glDisable(GL_BLEND);
    }
  };
}
