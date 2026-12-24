// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <opengl/ShaderFog.hpp>
#include <opengl/types.hpp>
#include <noggit/rendering/DetailDoodadBlend.hpp>

#include <QDir>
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

  QDir const dir(QString::fromLocal8Bit(argv[1]));
  QOpenGLShaderProgram program;
  auto add = [&](QOpenGLShader::ShaderType type, char const* name) {
    QFile file(dir.filePath(name));
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return false;
    auto source = OpenGL::expandFog(file.readAll(), file);
    int const version = source.indexOf("#version");
    if (version < 0) return false;
    if (type == QOpenGLShader::Fragment)
      source.insert(source.indexOf('\n', version) + 1, "#define NOGGIT_DYNAMIC_SHADOWS\n");
    return program.addShaderFromSourceCode(type, source.mid(version));
  };
  if (!add(QOpenGLShader::Vertex, "detail_doodad_vert.glsl")
      || !add(QOpenGLShader::Fragment, "detail_doodad_frag.glsl")
      || !program.link() || !program.bind())
  {
    std::cerr << program.log().toStdString() << '\n';
    return 1;
  }

  QOpenGLFramebufferObject target(1, 1);
  QOpenGLFramebufferObjectFormat msFormat;
  msFormat.setSamples(4);
  QOpenGLFramebufferObject multi(1, 1, msFormat);
  if (!target.bind() || !multi.isValid()) return 1;
  g->glViewport(0, 0, 1, 1);
  g->glDisable(GL_DITHER);
  g->glDisable(GL_BLEND);
  g->glClearColor(0, 0, 0, 0);

  // Keep the vertex buffer immutable throughout the shadow and coverage tests.
  struct Vertex
  {
    float position[3];
    GLubyte color[4];
  };
  Vertex const vertices[] = {
    {{-1.f, -1.f, 0.f}, {204, 204, 204, 85}},
    {{ 3.f, -1.f, 0.f}, {204, 204, 204, 85}},
    {{-1.f,  3.f, 0.f}, {204, 204, 204, 85}}
  };
  GLuint vao = 0, vbo = 0, blocks[3]{};
  g->glGenVertexArrays(1, &vao);
  g->glBindVertexArray(vao);
  g->glGenBuffers(1, &vbo);
  g->glBindBuffer(GL_ARRAY_BUFFER, vbo);
  g->glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
  auto attr = [&](char const* name, int size, GLenum type, GLboolean normalized, std::size_t offset) {
    auto const location = program.attributeLocation(name);
    g->glEnableVertexAttribArray(location);
    g->glVertexAttribPointer(location, size, type, normalized, sizeof(Vertex), reinterpret_cast<void*>(offset));
  };
  attr("position", 3, GL_FLOAT, GL_FALSE, offsetof(Vertex, position));
  attr("color", 4, GL_UNSIGNED_BYTE, GL_TRUE, offsetof(Vertex, color));
  program.setAttributeValue("normal", 0.f, 1.f, 0.f);
  program.setAttributeValue("uv", 0.5f, 0.5f);

  g->glGenBuffers(3, blocks);
  auto block = [&](GLuint binding, char const* name, auto const& data) {
    g->glBindBuffer(GL_UNIFORM_BUFFER, blocks[binding]);
    g->glBufferData(GL_UNIFORM_BUFFER, sizeof(data), &data, GL_DYNAMIC_DRAW);
    g->glBindBufferBase(GL_UNIFORM_BUFFER, binding, blocks[binding]);
    g->glUniformBlockBinding(program.programId(), g->glGetUniformBlockIndex(program.programId(), name), binding);
  };
  OpenGL::MVPUniformBlock const matrices{glm::mat4(1.f), glm::mat4(1.f)};
  OpenGL::LightingUniformBlock lights{};
  OpenGL::TerrainParamsUniformBlock overlays{};
  lights.DiffuseColor_FogStart = glm::vec4(0.6f);
  lights.AmbientColor_FogEnd = glm::vec4(0.1f);
  lights.LightDir_FogRate = {0.f, -1.f, 0.f, 0.f};
  block(0, "matrices", matrices);
  block(1, "lighting", lights);

  GLuint textures[2]{};
  g->glGenTextures(2, textures);
  g->glActiveTexture(GL_TEXTURE0 + 18);
  g->glBindTexture(GL_TEXTURE_2D, textures[1]);
  // An occluder in front of the receiver at depth 0.5.
  float const depth = 0.25f;
  g->glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 1, 1, 0, GL_DEPTH_COMPONENT, GL_FLOAT, &depth);
  g->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  g->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
  g->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
  program.setUniformValue("dynamic_shadow_map", 18);
  program.setUniformValue("dynamic_shadow_matrix", QMatrix4x4());
  g->glActiveTexture(GL_TEXTURE0);
  g->glBindTexture(GL_TEXTURE_2D_ARRAY, textures[0]);
  g->glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  g->glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  program.setUniformValue("tex", 0);
  program.setUniformValue("tex_index", 0);
  program.setUniformValue("retail_materials", 1);
  program.setUniformValue("fade_dist", 300.f);
  auto sample = [&](bool baked, float shadow, GLubyte alpha = 255, bool coverage = false) {
    overlays.draw_shadows = baked;
    block(2, "overlay_params", overlays);
    program.setUniformValue("dynamic_shadow_params", shadow > 0.f ? 1.f : 0.f, 1.f, 0.f, shadow);
    program.setUniformValue("alpha_to_coverage", int(coverage));
    GLubyte const rgba[] = {255, 255, 255, alpha};
    g->glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (coverage)
    {
      if (!multi.bind() || multi.format().samples() < 2) return -1;
      g->glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    }
    g->glClear(GL_COLOR_BUFFER_BIT);
    g->glDrawArrays(GL_TRIANGLES, 0, 3);
    if (coverage)
    {
      g->glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
      g->glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.handle());
      g->glBlitFramebuffer(0, 0, 1, 1, 0, 0, 1, 1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
      if (!target.bind()) return -1;
    }
    std::array<GLubyte, 4> pixel{};
    g->glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
    return g->glGetError() == GL_NO_ERROR ? int(pixel[0]) : -1;
  };
  auto expect = [](char const* test, int actual, float expected) {
    if (std::abs(actual - expected) <= 1.f && actual >= 0) return true;
    std::cerr << test << ": expected " << expected << ", got " << actual << '\n';
    return false;
  };
  // MCCV = 204, MCSH = 85/255. Baked and dynamic shadows affect only sunlight.
  if (!expect("sun", sample(false, 0.f), 204.f * 0.71f)
      || !expect("MCSH", sample(true, 0.f), 204.f * 0.51f)
      || !expect("stronger baked", sample(true, 0.2f), 204.f * 0.51f)
      // The receiver converts linear transmission to gamma space before applying direct light.
      || !expect("stronger dynamic", sample(true, 0.7f), 204.f * (0.11f + 0.6f * std::sqrt(0.3f)))
      || !expect("fully shadowed", sample(false, 1.f), 204.f * 0.11f)
      || !expect("restore", sample(false, 0.f), 204.f * 0.71f)) return 1;

  // Distinct axes expose sign and basis errors that a vertical light can hide.
  lights.LightDir_FogRate = {-2.f, -3.f, 1.f, 0.f};
  block(1, "lighting", lights);
  program.setAttributeValue("normal", 2.f, 1.f, -3.f);
  if (!expect("sloped terrain", sample(false, 0.f), 204.f * (0.09f + 0.62f * 11.f / 14.f))) return 1;

  program.setAttributeValue("normal", 0.f, 1.f, 0.f);
  lights.LightDir_FogRate = {0.f, -1.f, 0.f, 0.f};
  lights.DiffuseColor_FogStart = lights.AmbientColor_FogEnd = glm::vec4(0.f);
  lights.MapLightRanges[0] = {0, 1, 0, 0};
  lights.MapLightPosition_Outer[0] = {0.f, 1.f, 0.f, 2.f};
  lights.MapLightColor_Inner[0] = {0.3f, 0.f, 0.f, 1.f};
  block(1, "lighting", lights);
  if (!expect("local light", sample(true, 1.f), 204.f * 0.3f)
      || !expect("cutout", sample(false, 0.f, 127), 0.f)
      || !expect("alpha key", sample(false, 0.f, 128), 204.f * 0.3f)
      || !expect("transparent", sample(false, 0.f, 0, true), 0.f)
      || !expect("solid", sample(false, 0.f, 255, true), 204.f * 0.3f)) return 1;
  int const edge = sample(false, 0.f, 128, true);
  if (edge <= 0 || edge >= 61)
  {
    std::cerr << "Expected partial MSAA coverage, got " << edge << '\n';
    return 1;
  }
  // Sand cards have opacity below the cutout threshold. Blend it exactly once
  // over a non-black background, leaving coverage and depth state intact.
  g->glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
  g->glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE_MINUS_SRC_ALPHA, GL_SRC_ALPHA);
  g->glClearColor(32.f / 255.f, 0.f, 0.f, 1.f);
  {
    Noggit::Rendering::DetailDoodadBlend blend(*context.functions());
    GLboolean writes = GL_TRUE;
    g->glGetBooleanv(GL_DEPTH_WRITEMASK, &writes);
    if (writes || !g->glIsEnabled(GL_BLEND) || g->glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE)) return 1;
    float const alpha = 64.f / 255.f;
    for (int mode : {2, 4})
    {
      blend.apply(mode);
      program.setUniformValue("detail_blend", mode);
      float const background = mode == 4 ? 32.f : 32.f * (1.f - alpha);
      if (!expect("blended sand", sample(false, 0.f, 64), 204.f * 0.3f * alpha + background)
          || !expect("empty sand texel", sample(false, 0.f, 0), 32.f)) return 1;
    }
  }
  auto state = [&](GLenum parameter) {
    GLint value = 0;
    g->glGetIntegerv(parameter, &value);
    return value;
  };
  if (!state(GL_DEPTH_WRITEMASK) || g->glIsEnabled(GL_BLEND) || !g->glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE)
      || state(GL_BLEND_SRC_RGB) != GL_ONE || state(GL_BLEND_DST_RGB) != GL_ZERO
      || state(GL_BLEND_SRC_ALPHA) != GL_ONE_MINUS_SRC_ALPHA || state(GL_BLEND_DST_ALPHA) != GL_SRC_ALPHA)
    return 1;
  g->glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
  g->glClearColor(0, 0, 0, 0);
  program.setUniformValue("detail_blend", 0);
  program.setUniformValue("fade_dist", 0.f);
  if (!expect("disabled distance", sample(false, 0.f), 0.f)) return 1;
  g->glDeleteBuffers(3, blocks);
  g->glDeleteBuffers(1, &vbo);
  g->glDeleteVertexArrays(1, &vao);
  g->glDeleteTextures(2, textures);
  return 0;
}
