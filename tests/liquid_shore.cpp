// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "../src/opengl/ShaderFog.hpp"
#include <noggit/rendering/LiquidDepth.hpp>
#include <QGuiApplication>
#include <QMatrix4x4>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLFunctions_4_1_Core>
#include <QOpenGLShaderProgram>
#include <algorithm>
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

  // A constant authored depth lets us isolate the sub-cell transition in the
  // production fragment shader. Exercise a nonzero viewport offset as well.
  char const* vertex = R"GLSL(#version 410 core
    layout (std140) uniform matrices { mat4 model_view; mat4 projection; };
    uniform vec3 eye;
    uniform float footprint;
    uniform float authored_depth;
    out vec3 to_camera;
    out vec2 tex_coord_, surface_uv;
    out float depth_, dist_from_camera_;
    void main() {
      vec2 xy = vec2(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1);
      gl_Position = projection * vec4(0.0, 0.0, -10.0, 1.0);
      gl_Position.xy = xy * gl_Position.w;
      to_camera = eye + vec3(xy.x * 2.5, 0.0, xy.y * 1.5) * footprint;
      dist_from_camera_ = length(eye);
      depth_ = authored_depth;
      tex_coord_ = surface_uv = vec2(0.0);
    }
  )GLSL";
  QFile file(QString::fromLocal8Bit(argv[1]) + "/liquid_frag.glsl");
  if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return 1;
  auto const source = OpenGL::expandFog(file.readAll(), file);
  int const version = source.indexOf("#version");
  if (version < 0) return 1;
  QOpenGLShaderProgram water;
  if (!water.addShaderFromSourceCode(QOpenGLShader::Vertex, vertex)
      || !water.addShaderFromSourceCode(QOpenGLShader::Fragment, source.mid(version))
      || !water.link() || !water.bind())
  {
    std::cerr << water.log().toStdString() << '\n';
    return 1;
  }

  using Noggit::Rendering::LiquidDepth;
  QOpenGLFramebufferObject frame(7, 5);
  if (!frame.bind() || LiquidDepth::capture().texture) return 1;
  g->glViewport(1, 1, 5, 3);
  GLuint vao = 0, buffers[2]{};
  g->glGenVertexArrays(1, &vao);
  g->glBindVertexArray(vao);
  g->glGenBuffers(2, buffers);
  auto block = [&](GLuint index, char const* name, float const* data, int bytes) {
    g->glBindBuffer(GL_UNIFORM_BUFFER, buffers[index]);
    g->glBufferData(GL_UNIFORM_BUFFER, bytes, data, GL_STATIC_DRAW);
    g->glBindBufferBase(GL_UNIFORM_BUFFER, index, buffers[index]);
    g->glUniformBlockBinding(water.programId(), g->glGetUniformBlockIndex(water.programId(), name), index);
  };
  GLint size = 0;
  g->glGetActiveUniformBlockiv(water.programId(), g->glGetUniformBlockIndex(water.programId(), "lighting"),
                              GL_UNIFORM_BLOCK_DATA_SIZE, &size);
  if (size < 8 * 16) return 1;
  std::vector<float> lights(size / sizeof(float));
  // Ocean shallow red (0.4 alpha), deep blue (0.8 alpha).
  lights[4] = lights[5] = lights[6] = 1.f;
  lights[16] = lights[22] = 1.f;
  lights[19] = 0.4f;
  lights[23] = 0.8f;
  // River shallow green (0.1 alpha), deep blue (0.75 alpha).
  lights[25] = lights[30] = 1.f;
  lights[27] = 0.1f;
  lights[31] = 0.75f;
  block(1, "lighting", lights.data(), size);
  water.setUniformValue("liquid_material", 1);
  water.setUniformValue("authored_depth", 0.5f);
  water.setUniformValue("liquid_kind", 5);
  water.setUniformValue("opaque_depth", 1);
  water.setUniformValue("scene_color", 8);
  int const units[] = {2, 3, 4, 5, 6, 7};
  water.setUniformValueArray("texture_samplers", units, 6);
  auto check = [&](bool ortho, bool snapshot, float height, bool transition, int samples = 0) {
    QMatrix4x4 view, projection;
    view.rotate(90.f, 1.f, 0.f, 0.f);
    if (ortho) projection.ortho(-1.f, 1.f, -1.f, 1.f, 0.1f, 100.f);
    else projection.perspective(60.f, 1.f, 0.1f, 100.f);
    float matrices[32];
    std::copy_n(view.constData(), 16, matrices);
    std::copy_n(projection.constData(), 16, matrices + 16);
    block(0, "matrices", matrices, sizeof(matrices));
    auto sample = [&](float distance) {
      auto p = projection * QVector4D(0.f, 0.f, -distance, 1.f);
      return 0.5f * (p.z() / p.w() + 1.f);
    };
    float scene[] = {sample(10.f), sample(10.25f), sample(10.5f), sample(14.f), 1.f};
    QOpenGLFramebufferObjectFormat format;
    format.setSamples(samples);
    format.setAttachment(samples ? QOpenGLFramebufferObject::CombinedDepthStencil
                                 : QOpenGLFramebufferObject::Depth);
    QOpenGLFramebufferObject source(7, 5, format);
    if (!source.bind()) return false;
    g->glBindFramebuffer(GL_READ_FRAMEBUFFER, frame.handle());
    g->glViewport(1, 1, 5, 3);
    g->glEnable(GL_SCISSOR_TEST);
    for (int i = 0; i < 5; ++i)
    {
      g->glScissor(i + 1, 1, 1, 3);
      g->glClearDepth(scene[i]);
      g->glClear(GL_DEPTH_BUFFER_BIT);
    }
    auto depth = LiquidDepth::capture();
    GLint draw = 0, read = 0;
    g->glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    g->glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    if (!depth.texture || depth.x != 1 || depth.y != 1 || !g->glIsEnabled(GL_SCISSOR_TEST)
        || GLuint(draw) != source.handle() || GLuint(read) != frame.handle()) return false;
    g->glDisable(GL_SCISSOR_TEST);
    if (!frame.bind()) return false;
    g->glActiveTexture(GL_TEXTURE1);
    g->glBindTexture(GL_TEXTURE_2D, snapshot ? depth.texture : 0);
    water.setUniformValue("opaque_depth_origin", float(depth.x), float(depth.y));
    water.setUniformValue("has_opaque_depth", int(snapshot));
    water.setUniformValue("eye", 0.f, height, std::sqrt(100.f - height * height));
    g->glDrawArrays(GL_TRIANGLES, 0, 3);
    float row[5][4]{};
    g->glReadPixels(1, 2, 5, 1, GL_RGBA, GL_FLOAT, row);
    if (g->glGetError() != GL_NO_ERROR) return false;
    for (int i = 0; i < 5; ++i)
    {
      float const coverage[] = {0.f, 0.15625f, 0.5f, 1.f, 1.f};
      float c = transition ? coverage[i] : 1.f;
      float expected[] = {1.f - c * 0.5f, 0.f, c * 0.5f, (0.4f + 0.2f * c) * c};
      for (int j = 0; j < 4; ++j)
        if (!(std::abs(row[i][j] - expected[j]) < 0.01f))
        {
          std::cerr << "shore pixel " << i << " channel " << j << " expected " << expected[j]
                    << " got " << row[i][j] << " ortho=" << ortho << " height=" << height << '\n';
          return false;
        }
    }
    return true;
  };
  bool ok = check(true, true, 10.f, true)
         && check(false, true, 10.f, true, 4)
         && check(false, false, 10.f, false) && check(false, true, 0.001f, false)
         && check(false, true, -1.f, false)
         && check(false, true, 10.f, true);

  // The final perspective snapshot contains 0, .25, .5 and 4 yards of
  // water, then one sky sample. Check the production shader before blending.
  auto probe = [&](char const* name, int pixel, QVector4D expected) {
    g->glDrawArrays(GL_TRIANGLES, 0, 3);
    float rgba[4]{};
    g->glReadPixels(1 + pixel, 2, 1, 1, GL_RGBA, GL_FLOAT, rgba);
    if (g->glGetError() != GL_NO_ERROR) return false;
    for (int channel = 0; channel < 4; ++channel)
      if (!(std::abs(rgba[channel] - expected[channel]) < 0.01f))
      {
        std::cerr << name << " channel " << channel << " expected " << expected[channel]
                  << " got " << rgba[channel] << '\n';
        return false;
      }
    return true;
  };
  water.setUniformValue("liquid_values[3]", 4.f, 0.f, 0.f, 0.f);
  // The floor changes transmission but should not draw a false contour in
  // the ocean tint when the ray leaves the streamed terrain.
  ok = ok && probe("ocean floor", 3, {0.5f, 0, 0.5f, 0.8f})
          && probe("missing floor", 4, {0.5f, 0, 0.5f, 0.6f})
          && probe("sub-cell depth", 2, {0.75f, 0, 0.25f, 0.25f});
  water.setUniformValue("liquid_values[3]", 2.f, 0.5f, 0.25f, 0.5f);
  ok = ok && probe("two extinction lengths", 3, {0.125f, 0, 0.875f, 0.7f})
          && probe("open ocean beyond terrain", 4, {0.125f, 0, 0.875f, 0.8f});
  water.setUniformValue("liquid_values[3]", 4.f, 0.f, 0.f, 0.f);
  water.setUniformValue("liquid_debug", 1);
  ok = ok && probe("authored depth", 3, {0.5f, 0.5f, 0.5f, 1});
  water.setUniformValue("liquid_debug", 2);
  ok = ok && probe("path length", 3, {0.0625f, 0.0625f, 0.0625f, 1});
  water.setUniformValue("liquid_debug", 3);
  ok = ok && probe("base alpha", 3, {0.8f, 0.8f, 0.8f, 1});
  water.setUniformValue("liquid_debug", 4);
  water.setUniformValue("liquid_id", 941);
  water.setUniformValue("use_transform", 1);
  ok = ok && probe("MLIQ source", 3, {173.f / 255, 3.f / 255, 129.f / 255, 1});
  water.setUniformValue("use_transform", 0);
  ok = ok && probe("MH2O source", 3, {173.f / 255, 3.f / 255, 1.f / 255, 1});
  water.setUniformValue("liquid_debug", 0);
  water.setUniformValue("liquid_values[3]", 0.f, 0.f, 0.f, 0.f);
  water.setUniformValue("liquid_kind", 4);
  water.setUniformValue("use_transform", 1);
  water.setUniformValue("eye", 0.f, 5.f, std::sqrt(75.f));
  ok = ok && probe("oblique pool", 3, {0, 0.25f, 0.75f, 0.5875f})
          && probe("pool without floor", 4, {0, 0.5f, 0.5f, 0.425f});

  // At the same angle an outdoor MH2O floor receives a vertical light ray
  // and a return ray twice that length. Preserve both profile endpoints.
  water.setUniformValue("use_transform", 0);
  lights[13] = -1.f;
  block(1, "lighting", lights.data(), size);
  ok = ok && probe("deep alpha limit", 3, {0, 0.125f, 0.875f, 0.75f});
  water.setUniformValue("authored_depth", 0.2f);
  float const transmission = 1.f - (0.1f + 0.65f * 0.2f);
  float const riverAlpha = 1.f - transmission * transmission * transmission;
  for (int mode = 0; mode != 4; ++mode)
  {
    water.setUniformValue("water_optics", mode);
    ok = ok && probe("outdoor return path", 3, {0, 0.512f, 0.488f, riverAlpha})
            && probe("outdoor missing floor", 4, {0, 0.8f, 0.2f, 0.23f})
            && probe("dry bank", 0, {0, 1, 0, 0});
  }
  lights[4] = 0.8f;
  lights[5] = 0.6f;
  lights[6] = 0.4f;
  block(1, "lighting", lights.data(), size);
  float const luminance = 0.8f * 0.2126f + 0.6f * 0.7152f + 0.4f * 0.0722f;
  ok = ok && probe("outdoor light tint", 3, {0, 0.512f * (1.f + (0.6f - luminance) * riverAlpha),
                                             0.488f * (1.f + (0.4f - luminance) * riverAlpha), riverAlpha});
  water.setUniformValue("use_transform", 1);
  water.setUniformValue("authored_depth", 0.5f);
  ok = ok && probe("indoor pool ignores outdoor tint", 3, {0, 0.25f, 0.75f, 0.5875f});
  lights[4] = lights[5] = lights[6] = 1.f;
  block(1, "lighting", lights.data(), size);

  // One-pixel client maps isolate ripple alpha and foam coverage. The
  // optical setting must never remove either contribution or change alpha.
  GLuint maps[2]{};
  g->glGenTextures(2, maps);
  auto layer = [&](GLuint map, int slot, QVector4D value) {
    float rgba[] = {value.x(), value.y(), value.z(), value.w()};
    g->glActiveTexture(GL_TEXTURE0 + units[slot]);
    g->glBindTexture(GL_TEXTURE_2D_ARRAY, map);
    g->glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA32F, 1, 1, 1, 0, GL_RGBA, GL_FLOAT, rgba);
    g->glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  };
  layer(maps[0], 0, {0.5f, 0, 0, 0.25f});
  layer(maps[1], 3, {0.5f, 0.5f, 0.5f, 1});
  int const counts[] = {1, 0, 0, 1, 0, 0};
  water.setUniformValueArray("liquid_counts", counts, 6);
  water.setUniformValue("eye", 0.f, 10.f, 0.f);
  // The same quarter-yard depth change over two yards of gently sloping beach
  // must not give the same band as the steep bank at a quarter-yard pitch.
  water.setUniformValue("liquid_debug", 7);
  constexpr float mask = 0.1017f; // half-strength texture, .25 yards into a .35 yard band
  for (int wmo : {0, 1})
  {
    water.setUniformValue("use_transform", wmo);
    water.setUniformValue("footprint", 2.f);
    ok = ok && probe("shallow shoal", 1, {0, 0, 0, 1});
    water.setUniformValue("footprint", 0.25f);
    ok = ok && probe("steep bank", 1, {mask, mask, mask, 1})
            && probe("no foam at dry edge", 0, {0, 0, 0, 1})
            && probe("no foam against sky", 4, {0, 0, 0, 1});
  }
  water.setUniformValue("liquid_debug", 0);
  float const base = (0.1f + 0.65f * 0.078125f) * 0.15625f;
  float const alpha = base * (1.f - mask) + mask;
  auto foam = [&](float lit) { return (mask + (1.f - mask) * base * lit) / alpha; };
  for (int material : {1, 3, 5})
    for (int mode = 0; mode != 4; ++mode)
    {
      water.setUniformValue("liquid_material", material);
      water.setUniformValue("water_optics", mode);
      ok = ok && probe("foam band", 1, {foam(0.125f), foam(0.921875f), foam(0.078125f), alpha})
              && probe("outside foam band", 2, {0.125f, 0.75f, 0.25f, 0.13125f})
              && probe("open water", 3, {0.125f, 0.5f, 0.5f, 0.425f})
              && probe("no contact", 4, {0.125f, 0.5f, 0.5f, 0.425f});
    }
  water.setUniformValue("footprint", 0.f);
  // Two constant frames isolate the crest contribution, including the
  // last-to-first transition. The water profile must keep its own opacity.
  water.setUniformValue("water_optics", 0);
  water.setUniformValue("liquid_material", 1);
  int const crests[] = {2, 0, 0, 0, 0, 0};
  water.setUniformValueArray("liquid_counts", crests, 6);
  float const frames[] = {0, 0, 0, 1, 0.4f, 0, 0, 1};
  g->glActiveTexture(GL_TEXTURE0 + units[0]);
  g->glBindTexture(GL_TEXTURE_2D_ARRAY, maps[0]);
  g->glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA32F, 1, 1, 2, 0, GL_RGBA, GL_FLOAT, frames);
  water.setUniformValue("animtime", 15.f);
  ok = ok && probe("crest interpolation", 3, {0.1f, 0.5f, 0.5f, 0.425f});
  water.setUniformValue("animtime", 60.f);
  ok = ok && probe("crest key frame", 3, {0.4f, 0.5f, 0.5f, 0.425f});
  water.setUniformValue("animtime", 75.f);
  ok = ok && probe("crest wrap", 3, {0.3f, 0.5f, 0.5f, 0.425f});
  // With a level bump and no floor, only the painted lake glint varies
  // with the viewing angle. The indoor MLIQ profile keeps the full frame.
  int const lake[] = {2, 0, 1, 0, 0, 0};
  layer(maps[1], 2, {0.5f, 0.5f, 1.f, 1.f});
  water.setUniformValueArray("liquid_counts", lake, 6);
  water.setUniformValue("eye", 0.f, 5.f, std::sqrt(75.f));
  water.setUniformValue("animtime", 60.f);
  ok = ok && probe("indoor crest", 4, {0.4f, 0.5f, 0.5f, 0.425f});
  water.setUniformValue("use_transform", 0);
  ok = ok && probe("oblique lake crest", 4, {0.25f, 0.5f, 0.5f, 0.425f});
  lights[4] = lights[5] = lights[6] = 0.5f;
  block(1, "lighting", lights.data(), size);
  float const leg = 1.f - 0.5f * 0.5f * 0.75f;
  float const dim = leg * leg;
  ok = ok && probe("dim lake floor", 3, {0.25f, 0.125f * dim, 0.875f * dim, 0.75f})
          && probe("dim lake without floor", 4, {0.25f, 0.5f, 0.5f, 0.425f});
  lights[4] = lights[5] = lights[6] = 1.f;
  block(1, "lighting", lights.data(), size);
  water.setUniformValue("eye", 0.f, 10.f, 0.f);
  ok = ok && probe("overhead lake crest", 4, {0.4f, 0.5f, 0.5f, 0.425f});
  // Frame zero is black, so the highlight isolates the retained fraction
  // of frame one. The indoor ocean keeps its own angular response.
  water.setUniformValue("liquid_kind", 5);
  water.setUniformValue("liquid_debug", 6);
  ok = ok && probe("overhead ocean crest", 4, {0.22f, 0, 0, 1});
  water.setUniformValue("eye", 0.f, 4.25f, std::sqrt(100.f - 4.25f * 4.25f));
  ok = ok && probe("partially resolved ocean crest", 4, {0.16f, 0, 0, 1});
  water.setUniformValue("eye", 0.f, 1.f, -10.f);
  ok = ok && probe("grazing ocean crest", 4, {0.10f, 0, 0, 1});
  water.setUniformValue("use_transform", 1);
  ok = ok && probe("indoor ocean crest", 4, {0.04f, 0, 0, 1});
  water.setUniformValue("liquid_debug", 0);
  water.setUniformValue("animtime", 0.f);

  // A flat normal isolates the angular change in ocean lighting. The light
  // is above the horizon in both views and the reflection pass is off.
  lights[0] = lights[1] = lights[2] = 1.f;
  lights[12] = 0.8f;
  lights[13] = -0.6f;
  block(1, "lighting", lights.data(), size);
  int const normalOnly[] = {0, 0, 1, 0, 0, 0};
  layer(maps[0], 2, {0.5f, 0.5f, 1.f, 1.f});
  water.setUniformValueArray("liquid_counts", normalOnly, 6);
  water.setUniformValue("use_transform", 0);
  water.setUniformValue("water_optics", 0);
  water.setUniformValue("liquid_kind", 5);
  water.setUniformValue("liquid_material", 1);
  water.setUniformValue("liquid_values[3]", 0.f, 0.f, 0.f, 0.5f);
  water.setUniformValue("eye", 0.f, 6.f, 8.f);
  ok = ok && probe("sun behind camera", 4, {0.35f, 0.225f, 1.f, 0.6f});
  water.setUniformValue("eye", 0.f, 6.f, -8.f);
  ok = ok && probe("sun ahead", 4, {0.254f, 0.129f, 1.f, 0.6f});

  // Orthogonal UV rotations turn the same encoded slope into two axes.
  // MH2O averages the two slopes, while the WMO keeps its local map.
  layer(maps[0], 2, {0.75f, 0.5f, 1.f, 1.f});
  int const waves[] = {1, 0, 1, 0, 0, 0};
  water.setUniformValueArray("liquid_counts", waves, 6);
  water.setUniformValue("liquid_values[4]", 1.f, 0.f, 0.f, 0.f);
  water.setUniformValue("liquid_values[5]", 2.f, 90.f, 0.f, 0.f);
  water.setUniformValue("liquid_debug", 5);
  auto normal = [](float x, float z) {
    float const scale = 0.5f / std::sqrt(1.f + x*x + z*z);
    return QVector4D(0.5f + scale*x, 0.5f + scale, 0.5f + scale*z, 1.f);
  };
  ok = ok && probe("MH2O crest and fine normal", 3, normal(0.25f, 0.25f));
  water.setUniformValue("eye", 0.f, 1.f, -10.f);
  ok = ok && probe("oblique MH2O swell", 3, normal(0.5f, 0.f));
  water.setUniformValue("use_transform", 1);
  ok = ok && probe("MLIQ fine normal", 3, normal(0.f, 0.5f));
  g->glDeleteTextures(2, maps);
  g->glDeleteBuffers(2, buffers);
  LiquidDepth::unload();
  g->glDeleteVertexArrays(1, &vao);
  return ok ? 0 : 1;
}
