// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "../src/opengl/ShaderFog.hpp"
#include <QGuiApplication>
#include <QMatrix4x4>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLFunctions_4_1_Core>
#include <QOpenGLShaderProgram>
#include <array>
#include <cmath>
#include <iostream>
#include <vector>

int main(int argc, char** argv)
{
  QGuiApplication app(argc, argv);
  if (argc != 2) return 1;
  QSurfaceFormat format;
  format.setVersion(4, 1);
  format.setProfile(QSurfaceFormat::CoreProfile);
  QOpenGLContext context;
  context.setFormat(format);
  QOffscreenSurface surface;
  surface.setFormat(format);
  surface.create();
  if (!context.create() || !surface.isValid() || !context.makeCurrent(&surface)) return 77;
  auto* g = context.versionFunctions<QOpenGLFunctions_4_1_Core>();
  if (!g || !g->initializeOpenGLFunctions()) return 77;

  // Isolate the production optics from the choice of DB2 profile, fog and ripple map.
  QFile file(QString::fromLocal8Bit(argv[1]) + "/liquid_frag.glsl");
  auto const fragment = OpenGL::expandFog(R"GLSL(#version 410 core
    uniform mat4 projection, model_view;
    uniform vec3 to_camera, normal;
    uniform vec2 opaque_depth_origin;
    uniform bool has_opaque_depth;
    uniform sampler2D opaque_depth;
    uniform float path;
    uniform bool deepFloor;
    float refracted_opacity(float original, float shiftedPath) {
      return deepFloor && shiftedPath > 0.0 ? 1.0 : original;
    }
    out vec4 result;
    #include "liquid_optics.glsl"
    void main() {
      result = apply_water_optics(vec4(0.2, 0.3, 0.4, 0.6), normalize(normal),
                                  1.0, path, normalize(to_camera));
    }
  )GLSL", file);
  char const* vertex = R"GLSL(#version 410 core
    uniform mat4 projection;
    void main() {
      vec2 xy = vec2(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1);
      gl_Position = projection * vec4(0, 0, -10, 1);
      gl_Position.xy = xy * gl_Position.w;
    }
  )GLSL";
  QOpenGLShaderProgram shader;
  if (!shader.addShaderFromSourceCode(QOpenGLShader::Vertex, vertex)
      || !shader.addShaderFromSourceCode(QOpenGLShader::Fragment, fragment)
      || !shader.link() || !shader.bind())
  {
    std::cerr << shader.log().toStdString() << '\n';
    return 1;
  }

  constexpr int n = 129, middle = n / 2;
  QOpenGLFramebufferObject frame(n + 4, n + 6);
  if (!frame.bind()) return 1;
  g->glViewport(2, 3, n, n);
  GLuint vao = 0, textures[2]{};
  g->glGenVertexArrays(1, &vao);
  g->glBindVertexArray(vao);
  g->glGenTextures(2, textures);
  QMatrix4x4 projection, view;
  projection.perspective(60.f, 1.f, 0.1f, 100.f);
  QVector3D eye(0.f, 3.4202f, 9.3969f); // 20 degrees down, 10 yards to water
  view.lookAt(eye, QVector3D(), QVector3D(0.f, 1.f, 0.f));
  shader.setUniformValue("projection", projection);
  shader.setUniformValue("model_view", view);
  shader.setUniformValue("to_camera", eye);
  shader.setUniformValue("normal", -0.2f, 1.f, 0.f);
  shader.setUniformValue("opaque_depth_origin", 2.f, 3.f);
  shader.setUniformValue("has_opaque_depth", 1);
  shader.setUniformValue("opaque_depth", 1);
  shader.setUniformValue("scene_color", 8);
  shader.setUniformValue("path", 5.f);

  using Pixel = std::array<float, 4>;
  std::vector<Pixel> color(n * n);
  std::vector<float> depth(n * n);
  auto scene = [&](bool occluded, bool sky) {
    for (int y = 0; y < n; ++y)
      for (int x = 0; x < n; ++x)
      {
        // A red underwater step to the right, a green wall above the waterline.
        bool const wall = y > 80, step = !wall && x > middle;
        color[y*n+x] = {step ? 0.8f : 0.2f, wall ? 0.9f : 0.2f, 0.4f, 1.f};
        float distance = occluded && (step || wall) ? 7.f : 15.f;
        auto p = projection * QVector4D(0.f, 0.f, -distance, 1.f);
        depth[y*n+x] = sky ? 1.f : 0.5f * (p.z() / p.w() + 1.f);
      }
    for (int i = 0; i < 2; ++i)
    {
      g->glActiveTexture(i ? GL_TEXTURE8 : GL_TEXTURE1);
      g->glBindTexture(GL_TEXTURE_2D, textures[i]);
      g->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, i ? GL_LINEAR : GL_NEAREST);
      g->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, i ? GL_LINEAR : GL_NEAREST);
      g->glTexImage2D(GL_TEXTURE_2D, 0, i ? GL_RGBA8 : GL_R32F, n, n, 0,
                      i ? GL_RGBA : GL_RED, GL_FLOAT, i ? color.front().data() : depth.data());
    }
  };
  auto check = [&](int mode, bool red, bool green, int dx = 0, float expectedGreen = 0.3f) {
    shader.setUniformValue("water_optics", mode);
    g->glDrawArrays(GL_TRIANGLES, 0, 3);
    Pixel pixel{};
    g->glReadPixels(2 + middle + dx, 3 + middle, 1, 1, GL_RGBA, GL_FLOAT, pixel.data());
    auto close = [](float a, float b) { return std::abs(a - b) < 0.01f; };
    bool ok = g->glGetError() == GL_NO_ERROR && close(pixel[3], 0.6f) && close(pixel[2], 0.4f)
           && (red ? pixel[0] > 0.45f : close(pixel[0], 0.2f))
           && (green ? pixel[1] > 0.34f : close(pixel[1], expectedGreen));
    if (!ok) std::cerr << "mode " << mode << " expected refraction=" << red << " reflection=" << green
                       << " received " << pixel[0] << ' ' << pixel[1] << ' ' << pixel[2] << ' ' << pixel[3] << '\n';
    return ok;
  };
  scene(false, false);
  bool ok = check(0, false, false) && check(1, true, false) && check(2, false, true)
         && check(3, true, true) && check(3, false, false, middle);
  // The displaced floor is opaque. Replace its old transmitted colour
  // by water, retaining surface alpha 0.6 and leaving basic mode unchanged.
  shader.setUniformValue("deepFloor", 1);
  ok &= check(1, false, false, 0, 0.3f + 0.1f * 0.4f / 0.6f) && check(0, false, false);
  shader.setUniformValue("deepFloor", 0);
  shader.setUniformValue("normal", 0.f, 1.f, 0.f);
  ok &= check(1, false, false);
  shader.setUniformValue("normal", -0.2f, 1.f, 0.f);
  shader.setUniformValue("to_camera", -eye);
  ok &= check(3, false, false);
  shader.setUniformValue("to_camera", eye);
  shader.setUniformValue("has_opaque_depth", 0);
  ok &= check(3, false, false);
  shader.setUniformValue("has_opaque_depth", 1);
  shader.setUniformValue("path", 0.f);
  ok &= check(3, false, true);
  shader.setUniformValue("path", 5.f);
  scene(true, false);
  ok &= check(3, false, false);
  scene(false, true);
  ok &= check(3, false, false);
  scene(false, false);
  g->glActiveTexture(GL_TEXTURE8);
  g->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_FLOAT, color.front().data());
  ok &= check(3, false, false);
  g->glDeleteTextures(2, textures);
  g->glDeleteVertexArrays(1, &vao);
  return ok ? 0 : 1;
}
