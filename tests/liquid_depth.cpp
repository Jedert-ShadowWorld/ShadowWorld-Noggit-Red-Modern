// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/rendering/LiquidDepth.hpp>
#include <opengl/desktop_context.hpp>
#include <QGuiApplication>
#include <QOpenGLFramebufferObject>
#include <cmath>
#include <iostream>

using Noggit::Rendering::LiquidDepth;
#define CHECK(test) if (!(test)) { std::cerr << "Depth resolve failed at line " << __LINE__ << '\n'; return 1; }

int main(int argc, char** argv)
{
  QGuiApplication app(argc, argv);
  auto probe = OpenGL::DesktopContext::create({}, argc > 1);
  if (!probe) return 77;
  auto* f = probe->context.versionFunctions<QOpenGLFunctions_4_1_Core>();
  QOpenGLFramebufferObject empty(12, 9);
  CHECK(empty.bind() && !LiquidDepth::capture().texture);
  for (int samples : {0, 4})
  for (auto attachment : {QOpenGLFramebufferObject::Depth, QOpenGLFramebufferObject::CombinedDepthStencil})
  {
    QOpenGLFramebufferObjectFormat format;
    format.setSamples(samples);
    format.setAttachment(attachment);
    QOpenGLFramebufferObject source(12, 9, format);
    CHECK(source.bind());
    f->glViewport(1, 2, 7, 5);
    f->glClearDepth(0.625);
    f->glClearColor(0, 1, 0, 1);
    f->glClear(GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT);
    f->glEnable(GL_SCISSOR_TEST);
    f->glScissor(1, 2, 1, 1);
    f->glClearDepth(0.125);
    f->glClearColor(1, 0, 0, 1);
    f->glClear(GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT);
    f->glBindFramebuffer(GL_READ_FRAMEBUFFER, empty.handle());
    auto const result = LiquidDepth::capture();
    CHECK(result.texture && result.x == 1 && result.y == 2);
    CHECK(!result.color);
    auto const optics = LiquidDepth::capture(true);
    CHECK(optics.texture == result.texture && optics.color);
    CHECK(!LiquidDepth::capture().color);
    CHECK(LiquidDepth::capture(true).color == optics.color);
    GLint draw = 0, read = 0;
    f->glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    f->glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    CHECK(source.handle() == draw && empty.handle() == read && f->glIsEnabled(GL_SCISSOR_TEST));
    f->glDisable(GL_SCISSOR_TEST);
    float pixels[35] = {};
    f->glBindTexture(GL_TEXTURE_2D, result.texture);
    f->glGetTexImage(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, GL_FLOAT, pixels);
    CHECK(f->glGetError() == GL_NO_ERROR);
    for (int i = 0; i < 35; ++i)
    {
      CHECK(std::abs(pixels[i] - (i ? 0.625f : 0.125f)) < 0.0001f);
    }
    unsigned char rgba[35 * 4] = {};
    f->glBindTexture(GL_TEXTURE_2D, optics.color);
    f->glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    CHECK(f->glGetError() == GL_NO_ERROR);
    for (int i = 0; i < 35; ++i)
    {
      CHECK(rgba[i * 4] == (i ? 0 : 255));
      CHECK(rgba[i * 4 + 1] == (i ? 255 : 0));
    }
    f->glBindTexture(GL_TEXTURE_2D, 0);
  }
  LiquidDepth::unload();
}
