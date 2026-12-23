// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <opengl/ShaderFog.hpp>
#include <opengl/types.hpp>
#include <QGuiApplication>
#include <QMatrix4x4>
#include <QOffscreenSurface>
#include <QOpenGLFramebufferObject>
#include <QOpenGLFunctions_4_1_Core>
#include <QOpenGLShaderProgram>
#include <array>
#include <cmath>
#include <iostream>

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

  auto source = [&](QString const& name, QByteArray const& defines) {
    QFile file(QString::fromLocal8Bit(argv[1]) + "/" + name + ".glsl");
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return QByteArray{};
    auto text = OpenGL::expandFog(file.readAll(), file);
    text = text.mid(text.indexOf("#version"));
    text.insert(text.indexOf('\n') + 1, defines);
    return text;
  };
  QByteArray const live = "#define NOGGIT_DYNAMIC_SHADOWS\n";
  QByteArray const fallback = "#define NOGGIT_VERTEX_SHADOWS\n";
  auto link = [&](QString const& name, QByteArray const& vs, QByteArray const& fs) {
    QOpenGLShaderProgram program;
    if (program.addShaderFromSourceCode(QOpenGLShader::Vertex, source(name + "_vert", vs))
        && program.addShaderFromSourceCode(QOpenGLShader::Fragment, source(name + "_frag", fs))
        && program.link() && program.uniformLocation("dynamic_shadow_map") >= 0
        && program.uniformLocation("dynamic_shadow_matrix") >= 0
        && program.uniformLocation("dynamic_shadow_params") >= 0) return true;
    std::cerr << name.toStdString() << " receiver link failed " << program.log().toStdString() << '\n';
    return false;
  };
  GLint units = 0;
  g->glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
  QByteArray const instanced = "#define instanced\n";
  if (!link("terrain", fallback, fallback) || (units > 16 && !link("terrain", {}, live))
      || !link("wmo", {}, live) || !link("m2", instanced, instanced + live)
      || !link("detail_doodad", {}, live)) return 1;

  // Isolate WMO lighting. Red comes from the sun, green from ambient and blue
  // from a point source. Only red should respond to the occluder.
  char const* vertex = R"GLSL(#version 410 core
    out vec3 f_position, f_normal;
    out vec4 f_vertex_color;
    flat out uint flags;
    uniform uint test_flags;
    void main() {
      gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0, 1);
      f_position = vec3(0);
      f_normal = vec3(0, 1, 0);
      f_vertex_color = vec4(0);
      flags = test_flags;
    }
  )GLSL";
  auto fragment = source("wmo_frag", live);
  int const mainOffset = fragment.indexOf("void main()");
  if (mainOffset < 0) return 1;
  fragment.truncate(mainOffset);
  fragment += "void main() { out_color = vec4(apply_lighting(vec3(1)), 1); }\n";
  QOpenGLShaderProgram program;
  if (!program.addShaderFromSourceCode(QOpenGLShader::Vertex, vertex)
      || !program.addShaderFromSourceCode(QOpenGLShader::Fragment, fragment)
      || !program.link() || !program.bind())
  {
    std::cerr << program.log().toStdString() << '\n';
    return 1;
  }
  QOpenGLFramebufferObject frame(1, 1);
  if (!frame.bind()) return 1;
  GLuint vao = 0, ubo = 0, depth = 0;
  g->glGenVertexArrays(1, &vao);
  g->glBindVertexArray(vao);
  g->glViewport(0, 0, 1, 1);
  OpenGL::LightingUniformBlock lighting{};
  lighting.DiffuseColor_FogStart = {0.8f, 0.f, 0.f, 0.f};
  lighting.AmbientColor_FogEnd = {0.f, 0.5f, 0.f, 0.f};
  lighting.LightDir_FogRate = {0.f, -1.f, 0.f, 0.f};
  lighting.MapLightRanges[0] = {0, 1, 0, 0};
  lighting.MapLightPosition_Outer[0] = {0.f, 1.f, 0.f, 4.f};
  lighting.MapLightColor_Inner[0] = {0.f, 0.f, 0.25f, 2.f};
  g->glGenBuffers(1, &ubo);
  g->glBindBuffer(GL_UNIFORM_BUFFER, ubo);
  g->glBufferData(GL_UNIFORM_BUFFER, sizeof(lighting), &lighting, GL_STATIC_DRAW);
  g->glBindBufferBase(GL_UNIFORM_BUFFER, 0, ubo);
  g->glUniformBlockBinding(program.programId(), g->glGetUniformBlockIndex(program.programId(), "lighting"), 0);

  std::array<float, 16> blocker;
  blocker.fill(0.25f);
  g->glGenTextures(1, &depth);
  g->glActiveTexture(GL_TEXTURE18);
  g->glBindTexture(GL_TEXTURE_2D, depth);
  g->glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 4, 4, 0, GL_DEPTH_COMPONENT, GL_FLOAT, blocker.data());
  g->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  g->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  g->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
  g->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
  program.setUniformValue("dynamic_shadow_map", 18);

  auto check = [&](bool enabled, float x, float z, float red, bool unlit = false) {
    QMatrix4x4 matrix;
    matrix.translate(x, 0.f, z);
    program.setUniformValue("dynamic_shadow_matrix", matrix);
    program.setUniformValue("dynamic_shadow_params", float(enabled), 0.25f, 0.0001f, 0.85f);
    g->glUniform1ui(program.uniformLocation("test_flags"), unlit ? 0x45u : 0x41u);
    g->glDrawArrays(GL_TRIANGLES, 0, 3);
    float pixel[4]{};
    g->glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, pixel);
    if (g->glGetError() == GL_NO_ERROR && std::abs(pixel[0] - red) < 0.01f
        && std::abs(pixel[1] - (unlit ? 1.f : 0.55f)) < 0.01f
        && std::abs(pixel[2] - (unlit ? 1.f : 0.25f)) < 0.01f) return true;
    std::cerr << "shadow receiver enabled=" << enabled << " x=" << x << " z=" << z
              << " expected red " << red << " got " << pixel[0] << ',' << pixel[1] << ',' << pixel[2] << '\n';
    return false;
  };
  bool const ok = check(false, 0.f, 0.f, 0.8f) && check(true, 0.f, 0.f, 0.8f * std::sqrt(0.15f))
               && check(true, 0.f, -0.75f, 0.8f) && check(true, 0.95f, 0.f, 0.8f * std::sqrt(0.575f))
               && check(true, 1.1f, 0.f, 0.8f) && check(true, 0.f, 0.f, 1.f, true);
  g->glDeleteBuffers(1, &ubo);
  g->glDeleteTextures(1, &depth);
  g->glDeleteVertexArrays(1, &vao);
  return ok ? 0 : 1;
}
