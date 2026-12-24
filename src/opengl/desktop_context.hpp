#pragma once

#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions_4_1_Core>
#include <QOpenGLFunctions_4_5_Core>
#include <memory>

namespace OpenGL
{
  // Resolve the table for the current widget, never share it across contexts.
  inline QOpenGLFunctions_4_5_Core* modernFunctions(QOpenGLContext* context)
  {
    if (!context || context != QOpenGLContext::currentContext()
        || context->format().version() < qMakePair(4, 5))
      return nullptr;
    return context->versionFunctions<QOpenGLFunctions_4_5_Core>();
  }

  struct DesktopContext
  {
    QSurfaceFormat requested;
    QOffscreenSurface surface;
    QOpenGLContext context;

    static std::unique_ptr<DesktopContext> create(QSurfaceFormat format, bool legacy)
    {
      format.setRenderableType(QSurfaceFormat::OpenGL);
      format.setProfile(QSurfaceFormat::CoreProfile);
      for (int minor : {6, 1})
      {
        if (legacy && minor != 1)
          continue;
        format.setVersion(4, minor);
        auto probe = std::make_unique<DesktopContext>();
        probe->requested = format;
        auto& ctx = probe->context;
        ctx.setFormat(format);
        if (!ctx.create() || ctx.isOpenGLES())
          continue;
        probe->surface.setFormat(ctx.format());
        probe->surface.create();
        if (!probe->surface.isValid() || !ctx.makeCurrent(&probe->surface))
          continue;
        auto* gl41 = ctx.versionFunctions<QOpenGLFunctions_4_1_Core>();
        if (!gl41 || !gl41->initializeOpenGLFunctions())
          continue;
        GLint majorVersion = 0, minorVersion = 0, profile = 0;
        gl41->glGetIntegerv(GL_MAJOR_VERSION, &majorVersion);
        gl41->glGetIntegerv(GL_MINOR_VERSION, &minorVersion);
        gl41->glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
        if (qMakePair(majorVersion, minorVersion) < format.version()
            || !(profile & GL_CONTEXT_CORE_PROFILE_BIT))
          continue;
        return probe;
      }
      return {};
    }
  };
}
