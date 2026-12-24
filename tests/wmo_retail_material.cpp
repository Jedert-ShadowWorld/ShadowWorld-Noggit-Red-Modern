#include <QGuiApplication>
#include "../src/opengl/ShaderFog.hpp"
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions_4_1_Core>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <noggit/rendering/WMOGroupRender.hpp>
#include <noggit/formats/WmoVertexColors.hpp>
#include <noggit/formats/WmoMaterial.hpp>
#include <opengl/types.hpp>

namespace
{
  void require(bool ok, char const* message)
  {
    if (!ok) throw std::runtime_error(message);
  }
  char const* vertexSource = R"GLSL(#version 410 core
uniform uint fixtureFlags;
uniform uint fixtureShader;
uniform uint fixtureAlphaMode;
uniform vec4 fixtureWeights;
uniform vec4 fixtureUVScale;
uniform float fixtureBlendAlpha;
uniform float fixtureLightingAlpha;
uniform vec3 fixtureNormal;
out vec3 f_position;
out vec3 f_normal;
out vec2 f_texcoord;
out vec2 f_texcoord_2;
out vec2 f_texcoord_3;
out vec2 f_texcoord_4;
out vec4 f_material_weights;
out vec2 f_env_texcoord;
out vec4 f_vertex_color;
out float f_material_blend_alpha;
flat out uint flags;
flat out uint shader;
flat out uint tex_array0;
flat out uint tex_array1;
flat out uint tex0;
flat out uint tex1;
flat out uint alpha_test_mode;
flat out uint sidn_color;
flat out uvec2 extra_textures[7];
void main()
{
  vec2 positions[3] = vec2[3](vec2(-1.,-1.), vec2(3.,-1.), vec2(-1.,3.));
  gl_Position = vec4(positions[gl_VertexID], 0., 1.);
  f_position = vec3(0.);
  f_normal = fixtureNormal;
  f_texcoord = vec2(.5) + positions[gl_VertexID] * fixtureUVScale[0];
  f_texcoord_2 = vec2(.5) + positions[gl_VertexID] * fixtureUVScale[1];
  f_texcoord_3 = vec2(.5) + positions[gl_VertexID] * fixtureUVScale[2];
  f_texcoord_4 = vec2(.5) + positions[gl_VertexID] * fixtureUVScale[3];
  f_env_texcoord = vec2(.5);
  f_material_weights = fixtureWeights;
  for (uint i = 0u; i < 7u; ++i) extra_textures[i] = uvec2(i + 2u, 0u);
  f_vertex_color = vec4(vec3((fixtureFlags & 0x20000u) != 0u ? 0. : 1.), fixtureLightingAlpha);
  f_material_blend_alpha = fixtureBlendAlpha;
  flags = fixtureFlags;
  shader = fixtureShader;
  tex_array0 = 0u;
  tex_array1 = 1u;
  tex0 = 0u;
  tex1 = 0u;
  alpha_test_mode = fixtureAlphaMode;
  sidn_color = 0u;
}
)GLSL";
}

int main(int argc, char** argv)
{
  QGuiApplication app(argc, argv);
  QSurfaceFormat format;
  format.setVersion(4, 1);
  format.setProfile(QSurfaceFormat::CoreProfile);
  QOpenGLContext context;
  context.setFormat(format);
  QOffscreenSurface surface;
  surface.setFormat(format);
  surface.create();
  if (!context.create() || !surface.isValid() || !context.makeCurrent(&surface))
  {
    std::cout << "SKIP: OpenGL 4.1 context unavailable\n";
    return 77;
  }
  auto* f = context.versionFunctions<QOpenGLFunctions_4_1_Core>();
  if (!f || !f->initializeOpenGLFunctions()) return 77;
  try
  {
    using Noggit::Format::wmo_color_streams;
    auto const soleBlend = wmo_color_streams(false, true, 1);
    require(!soleBlend.lighting && soleBlend.blending == 0, "Sole CVERTS2 must bypass lighting fixups");
    auto const bothColors = wmo_color_streams(true, true, 2);
    require(bothColors.lighting == 0 && bothColors.blending == 1, "Lighting and blend streams must stay separate");
    auto const soleLighting = wmo_color_streams(true, false, 1);
    require(soleLighting.lighting == 0 && !soleLighting.blending, "Lighting-only MOCV must not drive material blending");
    require(!wmo_color_streams(true, true, 0).lighting && !wmo_color_streams(true, true, 1).blending,
        "Absent streams must use defaults rather than indexing absent chunks");
    require(argc == 2, "Expected production WMO fragment shader path");
    QFile fragment(QString::fromLocal8Bit(argv[1]));
    require(fragment.open(QIODevice::ReadOnly), "Cannot read production WMO fragment shader");
    // Compile the production source directly, without Qt's GLSL preamble rewriting.
    auto compile = [&](GLenum type, QByteArray const& source)
    {
      GLuint const shader = f->glCreateShader(type);
      auto const* text = source.constData();
      GLint const size = source.size();
      f->glShaderSource(shader, 1, &text, &size);
      f->glCompileShader(shader);
      GLint compiled = 0;
      f->glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
      if (!compiled)
      {
        GLint length = 0;
        f->glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
        QByteArray log(length, '\0');
        f->glGetShaderInfoLog(shader, length, nullptr, log.data());
        f->glDeleteShader(shader);
        throw std::runtime_error(log.constData());
      }
      return shader;
    };
    GLuint const vertex = compile(GL_VERTEX_SHADER, vertexSource);
    GLuint const pixel = compile(GL_FRAGMENT_SHADER, OpenGL::expandFog(fragment.readAll(),fragment));
    GLuint const program = f->glCreateProgram();
    f->glAttachShader(program, vertex);
    f->glAttachShader(program, pixel);
    f->glLinkProgram(program);
    GLint linked = 0;
    f->glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked)
    {
      GLint length = 0;
      f->glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
      QByteArray log(length, '\0');
      f->glGetProgramInfoLog(program, length, nullptr, log.data());
      throw std::runtime_error(log.constData());
    }
    QFile productionVertex(QFileInfo(fragment).dir().filePath("wmo_vert.glsl"));
    require(productionVertex.open(QIODevice::ReadOnly), "Cannot read production WMO vertex shader");
    GLuint const realVertex = compile(GL_VERTEX_SHADER, productionVertex.readAll());
    GLuint const realProgram = f->glCreateProgram();
    f->glAttachShader(realProgram, realVertex);
    f->glAttachShader(realProgram, pixel);
    f->glLinkProgram(realProgram);
    f->glGetProgramiv(realProgram, GL_LINK_STATUS, &linked);
    if (!linked)
    {
      GLint length = 0;
      f->glGetProgramiv(realProgram, GL_INFO_LOG_LENGTH, &length);
      QByteArray log(length, '\0');
      f->glGetProgramInfoLog(realProgram, length, nullptr, log.data());
      throw std::runtime_error(log.constData());
    }
    f->glDeleteShader(realVertex);
    f->glDeleteShader(vertex);
    f->glDeleteShader(pixel);
    f->glUseProgram(program);
    f->glUniform1f(f->glGetUniformLocation(program, "fixtureBlendAlpha"), 1.f);
    f->glUniform1f(f->glGetUniformLocation(program, "fixtureLightingAlpha"), 1.f);
    f->glUniform3f(f->glGetUniformLocation(program, "fixtureNormal"), 0.f, 0.f, 1.f);

    GLuint vao = 0, lightingBuffer = 0, framebuffer = 0, color = 0;
    std::array<GLuint, 9> textures{};
    f->glGenVertexArrays(1, &vao);
    f->glBindVertexArray(vao);
    f->glGenBuffers(1, &lightingBuffer);
    f->glBindBuffer(GL_UNIFORM_BUFFER, lightingBuffer);
    OpenGL::LightingUniformBlock lighting{};
    f->glBufferData(GL_UNIFORM_BUFFER, sizeof(lighting), &lighting, GL_STATIC_DRAW);
    auto const block = f->glGetUniformBlockIndex(program, "lighting");
    require(block != GL_INVALID_INDEX, "Production lighting block is missing");
    GLint lightingBytes = 0;
    f->glGetActiveUniformBlockiv(program, block, GL_UNIFORM_BLOCK_DATA_SIZE, &lightingBytes);
    require(lightingBytes == sizeof(lighting), "GPU and CPU map-light grid layout differ");
    f->glUniformBlockBinding(program, block, 0);
    f->glBindBufferBase(GL_UNIFORM_BUFFER, 0, lightingBuffer);
    f->glUniform1f(f->glGetUniformLocation(program, "preview_texture_lod_bias"), 0.f);
    f->glUniform1f(f->glGetUniformLocation(program, "sidn_intensity"), 0.f);
    f->glUniform3f(f->glGetUniformLocation(program, "camera"), 0.f, 0.f, 1.f);
    f->glUniform3f(f->glGetUniformLocation(program, "ambient_color"), 0.f, 0.f, 0.f);
    auto indoorAmbient = [&](std::array<float, 3> sky, std::array<float, 3> horizon, std::array<float, 3> ground)
    {
      f->glUniform3fv(f->glGetUniformLocation(program, "ambient_color"), 1, sky.data());
      f->glUniform3fv(f->glGetUniformLocation(program, "ambient_horizon_color"), 1, horizon.data());
      f->glUniform3fv(f->glGetUniformLocation(program, "ambient_ground_color"), 1, ground.data());
    };

    std::array<unsigned char, 4> const diffuse{64, 128, 192, 255}, darkLightmap{0, 0, 0, 255};
    std::array<std::array<unsigned char, 4>, 9> pixels{diffuse, darkLightmap,
      std::array<unsigned char, 4>{180, 20, 40, 255}, {20, 180, 40, 255}, {20, 40, 180, 255},
      {0, 0, 0, 255}, {0, 0, 0, 255}, {0, 0, 0, 255}, {0, 0, 0, 255}};
    f->glGenTextures(static_cast<GLsizei>(textures.size()), textures.data());
    for (unsigned index = 0; index < textures.size(); ++index)
    {
      f->glActiveTexture(GL_TEXTURE0 + index);
      f->glBindTexture(GL_TEXTURE_2D_ARRAY, textures[index]);
      auto const& pixel = pixels[index];
      f->glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
      f->glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      f->glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      f->glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, 0);
    }
    std::array<GLint, 15> samplers{};
    for (unsigned unit = 0; unit < samplers.size(); ++unit)
    {
      samplers[unit] = unit;
      f->glActiveTexture(GL_TEXTURE0 + unit);
      f->glBindTexture(GL_TEXTURE_2D_ARRAY, textures[unit < textures.size() ? unit : 1]);
    }
    f->glUniform1iv(f->glGetUniformLocation(program, "texture_samplers[0]"),
        static_cast<GLsizei>(samplers.size()), samplers.data());

    f->glGenTextures(1, &color);
    f->glBindTexture(GL_TEXTURE_2D, color);
    f->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    f->glGenFramebuffers(1, &framebuffer);
    f->glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    f->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    require(f->glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "WMO test framebuffer incomplete");
    GLenum const colorAttachment = GL_COLOR_ATTACHMENT0;
    f->glDrawBuffers(1, &colorAttachment);
    f->glViewport(0, 0, 4, 4);
    f->glDisable(GL_DEPTH_TEST);
    f->glDisable(GL_BLEND);
    f->glDisable(GL_DITHER);
    f->glDisable(GL_FRAMEBUFFER_SRGB);
    auto draw = [&](unsigned shader, unsigned flags, auto const& expected)
    {
      f->glUniform1ui(f->glGetUniformLocation(program, "fixtureShader"), shader);
      f->glUniform1ui(f->glGetUniformLocation(program, "fixtureFlags"), flags);
      f->glClearColor(1.f, 0.f, 1.f, 1.f);
      f->glClear(GL_COLOR_BUFFER_BIT);
      f->glDrawArrays(GL_TRIANGLES, 0, 3);
      std::array<unsigned char, 4> actual{};
      f->glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
      for (std::size_t channel = 0; channel < actual.size(); ++channel)
        if (std::abs(int(actual[channel]) - int(expected[channel])) > 1)
          throw std::runtime_error("WMO shader " + std::to_string(shader) + " flags " + std::to_string(flags)
              + " channel " + std::to_string(channel) + ": got " + std::to_string(actual[channel])
              + ", expected " + std::to_string(expected[channel]));
    };
    constexpr unsigned unlitUnfogged = 0x4u | 0x8u;
    constexpr unsigned retail = 0x40u;
    auto absentTexture = [](unsigned slot) { return 1u << (8u + slot); };
    draw(21, unlitUnfogged | retail, diffuse);
    draw(21, unlitUnfogged, darkLightmap);
    draw(0, unlitUnfogged | retail, diffuse);
    draw(0, unlitUnfogged, diffuse);
    // Legacy 23 keeps the second texture, independent of Retail material data.
    draw(23, unlitUnfogged, darkLightmap);
    f->glActiveTexture(GL_TEXTURE0);
    f->glBindTexture(GL_TEXTURE_2D_ARRAY, textures[1]); // black environment, isolate diffuse
    auto weights = [&](float r, float g, float b, float a = 0.f)
    { f->glUniform4f(f->glGetUniformLocation(program, "fixtureWeights"), r, g, b, a); };
    weights(1, 0, 0); draw(23, unlitUnfogged | retail, pixels[1]);
    weights(0, 1, 0); draw(23, unlitUnfogged | retail, pixels[2]);
    weights(0, 0, 1); draw(23, unlitUnfogged | retail, pixels[3]);
    weights(0, 0, 0); draw(23, unlitUnfogged | retail, pixels[4]);
    weights(0, .5f, .5f); draw(23, unlitUnfogged | retail, std::array<unsigned char, 4>{100, 100, 40, 255});
    // Reuse a single BLP page at four different MOTV scales. On a 4x4
    // viewport, the 16x16 texture covers 1, 2, 4 and 8 texels per pixel.
    // Only mip 2 has zero height, so using the wrong UV on the height
    // sampler also changes the two-layer result.
    {
      GLuint mipPage = 0;
      f->glGenTextures(1, &mipPage);
      f->glActiveTexture(GL_TEXTURE0);
      f->glBindTexture(GL_TEXTURE_2D_ARRAY, mipPage);
      f->glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
      f->glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      std::array<std::array<unsigned char, 4>, 16 * 16> texels{};
      auto mipColor = [](int mip)
      {
        auto const v = static_cast<unsigned char>(16 + 48 * mip);
        return std::array<unsigned char, 4>{v, v, v, 255};
      };
      for (int mip = 0; mip <= 4; ++mip)
      {
        auto pixel = mipColor(mip);
        if (mip == 2) pixel[3] = 0;
        texels.fill(pixel);
        f->glTexImage3D(GL_TEXTURE_2D_ARRAY, mip, GL_RGBA8, 16 >> mip, 16 >> mip,
                        1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
      }
      for (unsigned unit : {1u, 2u, 3u, 4u, 7u})
      {
        f->glActiveTexture(GL_TEXTURE0 + unit);
        f->glBindTexture(GL_TEXTURE_2D_ARRAY, mipPage);
      }
      auto const scales = f->glGetUniformLocation(program, "fixtureUVScale");
      auto const bias = f->glGetUniformLocation(program, "preview_texture_lod_bias");
      f->glUniform4f(scales, .125f, .25f, .5f, 1.f);
      auto const layered = unlitUnfogged | retail | 0x80u; // no environment
      weights(1, 0, 0); draw(23, layered, mipColor(0));
      weights(0, 1, 0); draw(23, layered, mipColor(1));
      weights(0, 0, 1); draw(23, layered, mipColor(2));
      weights(0, 0, 0); draw(23, layered, mipColor(3));
      weights(0, .5f, .5f); draw(23, layered, mipColor(1));
      draw(0, unlitUnfogged | retail, mipColor(0));
      draw(23, unlitUnfogged, mipColor(1));
      f->glUniform1f(bias, 1.f);
      weights(0, 0, 0); draw(23, layered, mipColor(4));
      draw(0, unlitUnfogged, mipColor(1));
      f->glUniform1f(bias, 0.f);
      f->glUniform4f(scales, 0.f, 0.f, 0.f, 0.f);
      for (unsigned unit : {0u, 1u, 2u, 3u, 4u, 7u})
      {
        f->glActiveTexture(GL_TEXTURE0 + unit);
        f->glBindTexture(GL_TEXTURE_2D_ARRAY, textures[unit == 0 ? 1 : unit]);
      }
      f->glDeleteTextures(1, &mipPage);
    }
    // A weight on a missing diffuse layer must not sample a placeholder
    // or darken the surviving layer, even if its own weight was zero.
    unsigned const redOnly = unlitUnfogged | retail | absentTexture(1) | absentTexture(3) | absentTexture(4);
    weights(0, .4f, .6f); draw(23, redOnly, pixels[2]);
    weights(0, 0, 1); draw(23, redOnly, pixels[2]);
    // The red layer has low height while green is high: height blending selects green.
    f->glActiveTexture(GL_TEXTURE6);
    auto lowHeight = pixels[6]; lowHeight[3] = 0;
    f->glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, lowHeight.data());
    weights(0, .5f, .5f); draw(23, unlitUnfogged | retail, std::array<unsigned char, 4>{20, 180, 40, 255});
    // Authored FDID 0 means no height modulation. A debug/fallback texture's
    // alpha must not choose the other diffuse layer (the ship has zero height slots).
    weights(0, .5f, .5f); draw(23, unlitUnfogged | retail | absentTexture(6),
        std::array<unsigned char, 4>{100, 100, 40, 255});
    weights(0, .5f, .5f); draw(23, unlitUnfogged | retail | absentTexture(6) | absentTexture(7),
        std::array<unsigned char, 4>{100, 100, 40, 255});
    // Height alpha 0 must remain finite; MOC2 alpha must not darken unlit materials.
    for (unsigned i = 5; i < 9; ++i)
    {
      f->glActiveTexture(GL_TEXTURE0 + i);
      auto pixel = pixels[i]; pixel[3] = 0;
      f->glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
    }
    weights(0, 1, 0); draw(23, unlitUnfogged | retail, pixels[2]);
    weights(0, 1, 0, 1); draw(23, unlitUnfogged | retail, pixels[2]);

    auto setLighting = [&](float ambient, float direct)
    {
      lighting = {};
      lighting.DiffuseColor_FogStart = {direct, direct, direct, 0.f};
      lighting.AmbientColor_FogEnd = {ambient, ambient, ambient, 0.f};
      lighting.LightDir_FogRate.x = 1.f; // MCNR-space +X points toward model-world +Z after conversion.
      f->glBindBuffer(GL_UNIFORM_BUFFER,lightingBuffer);
      f->glBufferSubData(GL_UNIFORM_BUFFER,0,sizeof(lighting),&lighting);
    };
    constexpr unsigned exteriorUnfogged = 0x1u | 0x8u;
    setLighting(.5f,0.f);
    weights(0,1,0,0);draw(23,retail|exteriorUnfogged,std::array<unsigned char,4>{99,11,22,255});
    weights(0,1,0,1);draw(23,retail|exteriorUnfogged,darkLightmap);
    setLighting(0.f,.5f);
    weights(0,1,0,0);draw(23,retail|exteriorUnfogged,std::array<unsigned char,4>{90,10,20,255});
    weights(0,1,0,1);draw(23,retail|exteriorUnfogged,std::array<unsigned char,4>{90,10,20,255});
    // Authored MOCV lighting is independent of ambient visibility.
    setLighting(0.f,0.f);
    constexpr unsigned doorway = retail | 0x8u | 0x2u | 0x20000u;
    setLighting(.5f,0.f);
    weights(0,1,0,0);
    draw(23,doorway,std::array<unsigned char,4>{99,11,22,255});
    f->glUniform1f(f->glGetUniformLocation(program, "fixtureLightingAlpha"), .5f);
    draw(23,doorway,std::array<unsigned char,4>{50,6,11,255});
    f->glUniform1f(f->glGetUniformLocation(program, "fixtureLightingAlpha"), 0.f);
    draw(23,doorway,darkLightmap);
    f->glUniform1f(f->glGetUniformLocation(program, "fixtureLightingAlpha"), 1.f);
    setLighting(0.f,0.f);
    weights(0,1,0,0);draw(23,retail|exteriorUnfogged|0x2u,std::array<unsigned char,4>{198,22,44,255});
    weights(0,1,0,1);draw(23,retail|exteriorUnfogged|0x2u,std::array<unsigned char,4>{198,22,44,255});
    // The same ambient-only rule applies to interior ambient_color.
    indoorAmbient({.5f,.5f,.5f}, {.5f,.5f,.5f}, {.5f,.5f,.5f});
    weights(0,1,0,0);draw(23,retail|0x8u,std::array<unsigned char,4>{81,9,18,255});
    weights(0,1,0,1);draw(23,retail|0x8u,darkLightmap);
    indoorAmbient({0.f,0.f,0.f}, {0.f,0.f,0.f}, {0.f,0.f,0.f});
    f->glActiveTexture(GL_TEXTURE0);
    f->glBindTexture(GL_TEXTURE_2D_ARRAY,textures[0]);
    weights(0,1,0,0);draw(23,retail|exteriorUnfogged,std::array<unsigned char,4>{45,10,30,255});
    weights(0,1,0,1);draw(23,retail|exteriorUnfogged,std::array<unsigned char,4>{45,10,30,255});

    f->glActiveTexture(GL_TEXTURE0);
    f->glBindTexture(GL_TEXTURE_2D_ARRAY, textures[0]);
    // Directional interior ambient must follow the normal, rather than an
    // exterior sun or a zero MOHD color. Non-Retail retains its single color.
    indoorAmbient({.4f,.2f,.1f}, {.1f,.3f,.2f}, {.2f,.1f,.5f});
    auto normal = [&](float x, float y, float z)
    { f->glUniform3f(f->glGetUniformLocation(program, "fixtureNormal"), x, y, z); };
    normal(0.f,1.f,0.f);
    draw(0,retail|0x8u,std::array<unsigned char,4>{23,23,17,255});
    normal(0.f,0.f,1.f);
    draw(0,retail|0x8u,std::array<unsigned char,4>{6,35,35,255});
    // Rotate the sun through the wall. Only the outdoor half of a portal
    // responds, while the room's authored ambient and baked light stay fixed.
    setLighting(0.f,.5f);
    f->glUniform1f(f->glGetUniformLocation(program, "fixtureLightingAlpha"), .5f);
    draw(0,doorway,std::array<unsigned char,4>{19,49,65,255});
    for (float direction : {1.f, -1.f})
    {
      lighting.LightDir_FogRate.x = direction;
      f->glBufferSubData(GL_UNIFORM_BUFFER,0,sizeof(lighting),&lighting);
      draw(0,retail|0x8u,std::array<unsigned char,4>{6,35,35,255});
      weights(0,1,0,1);
      draw(23,retail|0x8u|0x2u|0x80u,pixels[2]); // Suppress environment reflection.
    }
    draw(0,doorway,std::array<unsigned char,4>{3,17,17,255});
    f->glUniform1f(f->glGetUniformLocation(program, "fixtureLightingAlpha"), 1.f);
    setLighting(0.f,0.f);
    draw(0,0x8u,std::array<unsigned char,4>{23,23,17,255});
    normal(0.f,-1.f,0.f);
    draw(0,retail|0x8u,std::array<unsigned char,4>{12,12,86,255});
    draw(0,retail|unlitUnfogged,diffuse);
    normal(0.f,0.f,1.f);
    indoorAmbient({0.f,0.f,0.f}, {0.f,0.f,0.f}, {0.f,0.f,0.f});

    auto setPointLight = [&](float z, float intensity = 1.f, float x = 0.f, int count = 1)
    {
      // draw() samples pixel (1,1) of a 4x4 viewport, which is cell (2,1).
      // An equally strong red emitter assigned to cell zero must not affect it.
      constexpr int cell = 1 * 7 + 2;
      lighting.MapLightViewport = {0.f, 0.f, .25f, .25f};
      lighting.MapLightRanges[0] = {0, 1, 0, 0};
      lighting.MapLightPosition_Outer[0] = {0.f, 0.f, 1.f, 6.f};
      lighting.MapLightColor_Inner[0] = {1.f, 0.f, 0.f, 2.f};
      lighting.MapLightRanges[cell] = {37, count, 0, 0};
      for (int i = 0; i < count; ++i)
      {
        lighting.MapLightPosition_Outer[37+i] = {x, 0.f, z, 6.f};
        lighting.MapLightColor_Inner[37+i] = {0.f, intensity, 0.f, 2.f};
      }
      f->glBindBuffer(GL_UNIFORM_BUFFER, lightingBuffer);
      f->glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(lighting), &lighting);
    };
    setPointLight(1.f);
    draw(0, retail | exteriorUnfogged, std::array<unsigned char, 4>{0, 128, 0, 255});
    // A shaped WMO light shares the point grid, with its cone and ramp at the UBO tail.
    lighting.MapLightColor_Inner[37].w = -447.f;
    lighting.MapLightPosition_Outer[446] = {0.f, 0.f, -1.f, .5f};
    lighting.MapLightColor_Inner[446] = {1.f, 0.f, 0.f, 1.f};
    lighting.MapLightPosition_Outer[447] = {2.f, 0.f, 2.f, 1.f};
    f->glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(lighting), &lighting);
    draw(0, retail | 0x8u, std::array<unsigned char, 4>{32, 64, 0, 255});
    lighting.MapLightPosition_Outer[446] = {1.f, 0.f, 0.f, .5f};
    f->glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(lighting), &lighting);
    draw(0, retail | 0x8u, darkLightmap);
    // A projector with an opaque centre leaves the floor beneath its axis dark.
    lighting.MapLightPosition_Outer[37].w = -6.f;
    lighting.MapLightPosition_Outer[446] = {0.f, 0.f, -1.f, .5f};
    lighting.MapLightColor_Inner[446] = {0.f, 1.f, 1.f, 1.f};
    lighting.MapLightPosition_Outer[447] = {2.f, -1.f, 0.f, 1.f};
    f->glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(lighting), &lighting);
    draw(0, retail | exteriorUnfogged, darkLightmap);
    lighting.MapLightColor_Inner[446].x = 1.f;
    f->glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(lighting), &lighting);
    draw(0, retail | exteriorUnfogged, std::array<unsigned char, 4>{0, 128, 0, 255});
    f->glUniform1f(f->glGetUniformLocation(program, "fixtureLightingAlpha"), 0.f);
    draw(0, doorway, std::array<unsigned char, 4>{0, 64, 0, 255});
    // A fully baked interior should not count this fixture twice.
    draw(0, retail | 0x8u | 0x2u, diffuse);
    setPointLight(1.f); // Ordinary MPL3 must retain full strength indoors.
    draw(0, doorway, std::array<unsigned char, 4>{0, 128, 0, 255});
    f->glUniform1f(f->glGetUniformLocation(program, "fixtureLightingAlpha"), 1.f);
    // Outside fog is opaque at the fixture. The three transition alpha
    // values admit none, half and all of it, independent of material alpha.
    setLighting(0.f, 0.f);
    lighting.FogColor_FogOn = {1.f,0.f,0.f,1.f};
    f->glBufferSubData(GL_UNIFORM_BUFFER,0,sizeof(lighting),&lighting);
    draw(0, retail, darkLightmap);
    draw(0, doorway & ~0x8u, std::array<unsigned char,4>{255,0,0,255});
    f->glUniform1f(f->glGetUniformLocation(program, "fixtureLightingAlpha"), .5f);
    draw(0, doorway & ~0x8u, std::array<unsigned char,4>{128,0,0,255});
    f->glUniform1f(f->glGetUniformLocation(program, "fixtureLightingAlpha"), 0.f);
    draw(0, doorway & ~0x8u, darkLightmap);
    f->glUniform1f(f->glGetUniformLocation(program, "fixtureLightingAlpha"), 1.f);
    setLighting(0.f,0.f);
    // Bright lights keep detail instead of clipping the green channel.
    setPointLight(1.f, 2.f);
    draw(0, retail | exteriorUnfogged, std::array<unsigned char, 4>{0, 192, 0, 255});
    setPointLight(1.f, 4.f);
    draw(0, retail | exteriorUnfogged, std::array<unsigned char, 4>{0, 223, 0, 255});
    setPointLight(4.f);
    draw(0, retail | exteriorUnfogged, std::array<unsigned char, 4>{0, 64, 0, 255});
    draw(0, retail | unlitUnfogged, diffuse);
    setPointLight(6.f);
    draw(0, retail | exteriorUnfogged, darkLightmap);
    setPointLight(-1.f);
    draw(0, retail | exteriorUnfogged, darkLightmap);
    // At N.L = 1/2 the cosine scales energy, giving 128 * sqrt(.5).
    setPointLight(.5f, 1.f, std::sqrt(.75f));
    draw(0, retail | exteriorUnfogged, std::array<unsigned char, 4>{0, 91, 0, 255});
    // Two half-strength point lights over a half-strength sun.
    // Only the green channel changes, to 128 * sqrt(.25 + .25 + .25).
    setLighting(0.f, .5f);
    setPointLight(1.f, .5f, 0.f, 2);
    draw(0, retail | exteriorUnfogged, std::array<unsigned char, 4>{32, 111, 96, 255});
    draw(0, retail | unlitUnfogged, diffuse);

    // MCNR stores world normals in the basis (-z,y,-x). Match its lighting dot
    // product for the editor's no-directional-light vector and an oblique one.
    for (std::array<float,3> direction : {std::array<float,3>{0,-1,0}, {-2,-3,1}})
    {
      float const length=std::sqrt(direction[0]*direction[0]+direction[1]*direction[1]+direction[2]*direction[2]);
      for (auto& component : direction) component/=length;
      for (std::array<float,3> faceNormal : {std::array<float,3>{0,1,0}, {0,-1,0}, {2,1,-3}})
      {
        float const normalLength=std::sqrt(faceNormal[0]*faceNormal[0]+faceNormal[1]*faceNormal[1]+faceNormal[2]*faceNormal[2]);
        for (auto& component : faceNormal) component/=normalLength;
        normal(faceNormal[0],faceNormal[1],faceNormal[2]);
        lighting = {};
        lighting.DiffuseColor_FogStart = {.6f, .6f, .6f, 0.f};
        lighting.AmbientColor_FogEnd = {.1f, .1f, .1f, 0.f};
        lighting.LightDir_FogRate = {direction[0], direction[1], direction[2], 0.f};
        f->glBindBuffer(GL_UNIFORM_BUFFER,lightingBuffer);
        f->glBufferSubData(GL_UNIFORM_BUFFER,0,sizeof(lighting),&lighting);
        for (bool modern : {true,false})
        {
          auto const light=modern ? direction : std::array<float,3>{-direction[0],direction[2],-direction[1]};
          auto const lightingNormal=modern ? std::array<float,3>{-faceNormal[2],faceNormal[1],-faceNormal[0]} : faceNormal;
          float const nDotL=std::max(-(lightingNormal[0]*light[0]+lightingNormal[1]*light[1]+lightingNormal[2]*light[2]),0.f);
          float const expectedLight=.1f*(.9f+.2f*nDotL)+.6f*nDotL;
          std::array<unsigned char,4> expected{0,0,0,255};
          for (unsigned channel=0;channel<3;++channel) expected[channel]=static_cast<unsigned char>(std::lround(diffuse[channel]*expectedLight));
          draw(0,exteriorUnfogged|(modern ? retail : 0u),expected);
        }
      }
    }
    normal(0.f,0.f,1.f);
    setLighting(0.f,0.f);
    weights(0, 1, 0);
    draw(23, unlitUnfogged | retail | 0x80u, pixels[2]); // absent environment stays black
    auto blendAlpha = [&](float alpha)
    { f->glUniform1f(f->glGetUniformLocation(program, "fixtureBlendAlpha"), alpha); };
    constexpr unsigned hasMocv = 0x2u;
    blendAlpha(1.f);
    draw(7, unlitUnfogged | retail | hasMocv | 0x80u, diffuse);
    draw(7, unlitUnfogged | retail | hasMocv, std::array<unsigned char, 4>{109, 138, 222, 255});
    blendAlpha(0.f);
    draw(7, unlitUnfogged | retail | hasMocv | 0x80u, darkLightmap);
    draw(7, unlitUnfogged | retail | hasMocv, darkLightmap);
    blendAlpha(.5f);
    draw(7, unlitUnfogged | retail | hasMocv | 0x80u, std::array<unsigned char, 4>{32, 64, 96, 255});
    draw(7, unlitUnfogged | retail | hasMocv, std::array<unsigned char, 4>{55, 69, 111, 255});
    // MOMT 13 uses the material-blend MOCV, independently of lighting alpha.
    // The ship's authored second-stream values 127/178 legitimately blend its
    // second texture; copying wow.export's first-stream shortcut would hide that.
    f->glActiveTexture(GL_TEXTURE1);
    f->glBindTexture(GL_TEXTURE_2D_ARRAY, textures[1]);
    std::array<unsigned char, 4> const secondLayer{20, 40, 60, 0};
    f->glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, secondLayer.data());
    blendAlpha(0.f);
    draw(13, unlitUnfogged | retail | hasMocv, std::array<unsigned char, 4>{20, 40, 60, 255});
    blendAlpha(127.f / 255.f);
    draw(13, unlitUnfogged | retail | hasMocv, std::array<unsigned char, 4>{42, 84, 126, 255});
    blendAlpha(178.f / 255.f);
    draw(13, unlitUnfogged | retail | hasMocv, std::array<unsigned char, 4>{51, 101, 152, 255});
    auto lightingAlpha = [&](float alpha)
    { f->glUniform1f(f->glGetUniformLocation(program, "fixtureLightingAlpha"), alpha); };
    lightingAlpha(0.f);
    draw(13, unlitUnfogged | retail | hasMocv, std::array<unsigned char, 4>{51, 101, 152, 255});
    lightingAlpha(.5f);
    blendAlpha(.5f);
    draw(13, unlitUnfogged | retail | hasMocv, std::array<unsigned char, 4>{42, 84, 126, 255});
    lightingAlpha(1.f);
    blendAlpha(1.f);
    draw(13, unlitUnfogged | retail | hasMocv, diffuse);
    lightingAlpha(0.f);
    draw(13, unlitUnfogged | retail, diffuse); // no lighting stream is required
    draw(13, unlitUnfogged | hasMocv, diffuse); // legacy behavior is unchanged
    lightingAlpha(1.f);
    // MOMT 9 emissive must remain visible with both ambient and diffuse at zero.
    // No MOCV lighting contribution: the default material blend alpha is one.
    std::array<unsigned char, 4> const emissiveLayer{80, 120, 160, 128};
    blendAlpha(1.f);
    f->glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, emissiveLayer.data());
    draw(9, retail | 0x8u, std::array<unsigned char, 4>{40, 60, 80, 255});
    draw(9, 0x8u, darkLightmap);
    blendAlpha(.5f);
    draw(9, unlitUnfogged | retail | hasMocv, std::array<unsigned char, 4>{84, 158, 232, 255});
    f->glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, darkLightmap.data());
    // Distinct color and alpha values separate each MOMT composition from a
    // diffuse fallback; legacy uses diffuse.
    std::array<std::array<unsigned char,4>,3> const compositionPixels{{{64,128,192,128},{96,48,24,64},{32,160,80,192}}};
    for(unsigned i=0;i<3;++i){f->glActiveTexture(GL_TEXTURE0+i);f->glBindTexture(GL_TEXTURE_2D_ARRAY,textures[i]);f->glTexSubImage3D(GL_TEXTURE_2D_ARRAY,0,0,0,0,1,1,1,GL_RGBA,GL_UNSIGNED_BYTE,compositionPixels[i].data());}
    blendAlpha(.25f);
    draw(16,retail|unlitUnfogged,compositionPixels[0]); // No terrain mask on ordinary opaque groups.
    struct Composition {unsigned shader,count;std::array<unsigned char,4> expected;};
    std::array<Composition,8> const compositions{{
      {8,2,{88,68,66,128}}, {11,3,{55,99,118,128}}, {12,3,{82,170,216,128}},
      {15,2,{88,68,66,128}}, {17,3,{59,103,122,255}}, {18,3,{18,142,101,128}},
      {19,2,{60,108,153,128}}, {20,3,{17,154,114,128}}}};
    for(auto const& test:compositions){
      require(Noggit::Format::wmo_texture_count(test.shader,true)==test.count,"Material texture policy missing a used slot");
      require(Noggit::Format::wmo_texture_count(test.shader,false)==1,"Legacy texture count changed");
      draw(test.shader,retail|unlitUnfogged,test.expected);
      draw(test.shader,unlitUnfogged,std::array<unsigned char,4>{64,128,192,255});
    }
    // Poison absent bindings with bright green to detect placeholder sampling.
    std::array<unsigned char, 4> const greenPlaceholder{128, 255, 0, 255};
    f->glActiveTexture(GL_TEXTURE1);
    f->glTexSubImage3D(GL_TEXTURE_2D_ARRAY,0,0,0,0,1,1,1,GL_RGBA,GL_UNSIGNED_BYTE,greenPlaceholder.data());
    // The ship's MOMT 7 mast and building MOMT 15 have an authored zero second
    // diffuse FDID. Transparent black retains their distinct blend equations.
    blendAlpha(.5f);
    draw(7,retail|unlitUnfogged|0x80u|absentTexture(1),std::array<unsigned char,4>{32,64,96,128});
    draw(13,retail|unlitUnfogged|absentTexture(1),std::array<unsigned char,4>{32,64,96,255});
    draw(15,retail|unlitUnfogged|absentTexture(1),std::array<unsigned char,4>{32,64,96,128});
    draw(6,retail|unlitUnfogged|absentTexture(1),compositionPixels[0]);
    // Without an absence flag a present green texture must remain observable.
    draw(7,retail|unlitUnfogged|0x80u,std::array<unsigned char,4>{96,192,96,128});
    draw(15,unlitUnfogged|absentTexture(1),std::array<unsigned char,4>{64,128,192,255});
    f->glTexSubImage3D(GL_TEXTURE_2D_ARRAY,0,0,0,0,1,1,1,GL_RGBA,GL_UNSIGNED_BYTE,compositionPixels[1].data());
    blendAlpha(.25f);
    // Retail building 5947466 uses MOMT 12 with a zero third (emissive) FDID.
    // Absence removes emission, retaining diffuse and the valid environment.
    f->glActiveTexture(GL_TEXTURE2);
    f->glTexSubImage3D(GL_TEXTURE_2D_ARRAY,0,0,0,0,1,1,1,GL_RGBA,GL_UNSIGNED_BYTE,greenPlaceholder.data());
    draw(12,retail|unlitUnfogged|absentTexture(2),std::array<unsigned char,4>{76,140,201,128});
    draw(12,retail|unlitUnfogged|absentTexture(1)|absentTexture(2),compositionPixels[0]);
    draw(12,unlitUnfogged|absentTexture(1)|absentTexture(2),std::array<unsigned char,4>{64,128,192,255});
    f->glTexSubImage3D(GL_TEXTURE_2D_ARRAY,0,0,0,0,1,1,1,GL_RGBA,GL_UNSIGNED_BYTE,compositionPixels[2].data());
    draw(12,retail|unlitUnfogged|absentTexture(1),std::array<unsigned char,4>{70,158,207,128});
    draw(12,retail|unlitUnfogged|0x80u,std::array<unsigned char,4>{70,158,207,128});
    draw(9,retail|unlitUnfogged|absentTexture(1),compositionPixels[0]);
    draw(3,retail|unlitUnfogged|absentTexture(1),std::array<unsigned char,4>{64,128,192,255});
    draw(5,retail|unlitUnfogged|absentTexture(1),std::array<unsigned char,4>{64,128,192,255});
    draw(3,retail|unlitUnfogged|0x80u,std::array<unsigned char,4>{64,128,192,255});
    draw(5,retail|unlitUnfogged|0x80u,std::array<unsigned char,4>{64,128,192,255});
    draw(3,retail|unlitUnfogged,std::array<unsigned char,4>{112,152,204,255});
    f->glUniform1ui(f->glGetUniformLocation(program,"fixtureAlphaMode"),1u);
    draw(3,retail|unlitUnfogged,std::array<unsigned char,4>{112,152,204,255}); // Env alpha is reflection strength, not opacity.
    draw(0,retail|unlitUnfogged,std::array<unsigned char,4>{255,0,255,255}); // Diffuse alpha-key still discards.
    f->glUniform1ui(f->glGetUniformLocation(program,"fixtureAlphaMode"),0u);
    draw(3,unlitUnfogged,std::array<unsigned char,4>{88,152,210,255});
    // Production vertex shader and CPU batch layout. The second batch is used so
    // a wrong batch stride cannot pass.
    for(unsigned i=0;i<textures.size();++i){f->glActiveTexture(GL_TEXTURE0+i);f->glBindTexture(GL_TEXTURE_2D_ARRAY,textures[i]);f->glTexSubImage3D(GL_TEXTURE_2D_ARRAY,0,0,0,0,1,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixels[i].data());}

    f->glUseProgram(realProgram);
    auto const realLighting = f->glGetUniformBlockIndex(realProgram, "lighting");
    f->glUniformBlockBinding(realProgram, realLighting, 0);
    f->glUniform1iv(f->glGetUniformLocation(realProgram, "texture_samplers[0]"), 15, samplers.data());
    f->glUniform1f(f->glGetUniformLocation(realProgram, "preview_texture_lod_bias"), 0.f);
    f->glUniform1f(f->glGetUniformLocation(realProgram, "sidn_intensity"), 0.f);
    f->glUniform3f(f->glGetUniformLocation(realProgram, "camera"), 0.f, 0.f, 1.f);
    f->glUniform3f(f->glGetUniformLocation(realProgram, "ambient_color"), 0.f, 0.f, 0.f);
    std::array<float, 16> identity{};
    for (unsigned i = 0; i < 4; ++i) identity[i * 5] = 1.f;
    f->glUniformMatrix4fv(f->glGetUniformLocation(realProgram, "transform"), 1, GL_FALSE, identity.data());
    std::array<float, 32> matrices{};
    std::copy(identity.begin(), identity.end(), matrices.begin());
    std::copy(identity.begin(), identity.end(), matrices.begin() + 16);
    GLuint matrixBuffer = 0, positionBuffer = 0, batchBuffer = 0, batchTexture = 0;
    f->glGenBuffers(1, &matrixBuffer);
    f->glBindBuffer(GL_UNIFORM_BUFFER, matrixBuffer);
    f->glBufferData(GL_UNIFORM_BUFFER, sizeof(matrices), matrices.data(), GL_STATIC_DRAW);
    f->glUniformBlockBinding(realProgram, f->glGetUniformBlockIndex(realProgram, "matrices"), 1);
    f->glBindBufferBase(GL_UNIFORM_BUFFER, 1, matrixBuffer);
    std::array<float, 12> const positions{-1,-1,0,1, 3,-1,0,1, -1,3,0,1};
    f->glGenBuffers(1, &positionBuffer);
    f->glBindBuffer(GL_ARRAY_BUFFER, positionBuffer);
    f->glBufferData(GL_ARRAY_BUFFER, sizeof(positions), positions.data(), GL_STATIC_DRAW);
    auto attribute = [&](char const* name) { auto a=f->glGetAttribLocation(realProgram,name);require(a>=0,"Production vertex attribute missing");return GLuint(a); };
    auto const positionAttribute = attribute("position");
    f->glEnableVertexAttribArray(positionAttribute);
    f->glVertexAttribPointer(positionAttribute, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    std::vector<GLuint> attributeBuffers;
    auto floatAttribute = [&](char const* name, std::array<float,4> value)
    {
      GLuint buffer=0;f->glGenBuffers(1,&buffer);attributeBuffers.push_back(buffer);
      std::array<std::array<float,4>,3> values{value,value,value};
      f->glBindBuffer(GL_ARRAY_BUFFER,buffer);
      f->glBufferData(GL_ARRAY_BUFFER,sizeof(values),values.data(),GL_DYNAMIC_DRAW);
      auto const index=attribute(name);f->glEnableVertexAttribArray(index);
      f->glVertexAttribPointer(index,4,GL_FLOAT,GL_FALSE,0,nullptr);
      return buffer;
    };
    floatAttribute("normal",{0.f,0.f,1.f,0.f});
    floatAttribute("vertex_color",{1.f,1.f,1.f,1.f});
    auto const blendAlphaBuffer = floatAttribute("material_blend_alpha",{1.f,0.f,0.f,0.f});
    std::array<char const*,4> const uvNames{"texcoord","texcoord_2","texcoord_3","texcoord_4"};
    for(unsigned i=0;i<4;++i) floatAttribute(uvNames[i],{i%2 ? .75f : .25f,.5f,0.f,0.f});
    auto const weightsBuffer=floatAttribute("material_weights",{0.f,0.f,0.f,0.f});
    GLuint mappingBuffer=0;f->glGenBuffers(1,&mappingBuffer);attributeBuffers.push_back(mappingBuffer);
    std::array<GLuint,3> mapping{2,2,2};
    f->glBindBuffer(GL_ARRAY_BUFFER,mappingBuffer);
    f->glBufferData(GL_ARRAY_BUFFER,sizeof(mapping),mapping.data(),GL_STATIC_DRAW);
    f->glEnableVertexAttribArray(attribute("batch_mapping"));
    f->glVertexAttribIPointer(attribute("batch_mapping"),1,GL_UNSIGNED_INT,0,nullptr);
    std::array<Noggit::Rendering::WMORenderBatch,2> batches{};
    auto& batch=batches[1];
    batch.flags=unlitUnfogged|retail|0x80u;batch.shader=23;
    for(unsigned slot=0;slot<9;++slot) {batch.sampler(slot)=8-slot;batch.layer(slot)=1;}
    f->glGenBuffers(1,&batchBuffer);
    f->glBindBuffer(GL_TEXTURE_BUFFER,batchBuffer);
    f->glBufferData(GL_TEXTURE_BUFFER,sizeof(batches),batches.data(),GL_STATIC_DRAW);
    f->glGenTextures(1,&batchTexture);
    f->glActiveTexture(GL_TEXTURE15);
    f->glBindTexture(GL_TEXTURE_BUFFER,batchTexture);
    f->glTexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32UI,batchBuffer);
    f->glUniform1i(f->glGetUniformLocation(realProgram,"render_batches_tex"),15);
    for(unsigned slot=0;slot<9;++slot)
    {
      f->glActiveTexture(GL_TEXTURE0+8-slot);
      f->glBindTexture(GL_TEXTURE_2D_ARRAY,textures[slot]);
      std::array<std::array<unsigned char,4>,4> data{};
      for(auto& p:data)p={255,0,255,255}; // wrong array layer or UV remains visible
      if(slot>=1 && slot<=4) data[2+(slot-1)%2]=pixels[slot];
      else {data[2]=pixels[slot];data[3]=pixels[slot];}
      f->glTexImage3D(GL_TEXTURE_2D_ARRAY,0,GL_RGBA8,2,1,2,0,GL_RGBA,GL_UNSIGNED_BYTE,data.data());
    }
    for(unsigned layer=0;layer<4;++layer)
    {
      std::array<float,4> weight{layer==0?1.f:0.f,layer==1?1.f:0.f,layer==2?1.f:0.f,0.f};
      std::array<std::array<float,4>,3> values{weight,weight,weight};
      f->glBindBuffer(GL_ARRAY_BUFFER,weightsBuffer);
      f->glBufferSubData(GL_ARRAY_BUFFER,0,sizeof(values),values.data());
      f->glClear(GL_COLOR_BUFFER_BIT);
      f->glDrawArrays(GL_TRIANGLES,0,3);
      std::array<unsigned char,4> actual{};
      f->glReadPixels(1,1,1,1,GL_RGBA,GL_UNSIGNED_BYTE,actual.data());
      require(actual==pixels[layer+1],"Production WMO vertex/batch stride, UV, sampler or array-layer mapping failed");
    }
    batch.shader = 7;
    batch.flags = unlitUnfogged | retail | hasMocv;
    f->glBindBuffer(GL_TEXTURE_BUFFER, batchBuffer);
    f->glBufferSubData(GL_TEXTURE_BUFFER, 0, sizeof(batches), batches.data());
    auto layerPixels = [&](unsigned slot, std::array<unsigned char, 4> left, std::array<unsigned char, 4> right)
    {
      f->glActiveTexture(GL_TEXTURE0 + batch.sampler(slot));
      std::array<std::array<unsigned char, 4>, 2> data{left, right};
      f->glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 1, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, data.data());
    };
    layerPixels(0, diffuse, diffuse);
    layerPixels(1, darkLightmap, darkLightmap);
    // At the sampled fragment reflection X is negative and repeats into the
    // right texel; the incorrect sphere projection would select black at left.
    layerPixels(2, darkLightmap, pixels[2]);
    f->glClear(GL_COLOR_BUFFER_BIT);
    f->glDrawArrays(GL_TRIANGLES, 0, 3);
    std::array<unsigned char, 4> reflected{};
    f->glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, reflected.data());
    std::array<unsigned char, 4> const expectedReflection{109, 138, 222, 255};
    for (unsigned channel = 0; channel < 4; ++channel)
      require(std::abs(int(reflected[channel]) - int(expectedReflection[channel])) <= 1,
          "Production shader 7 must use reflection XY rather than sphere-map UVs");
    // Exterior cave lip. CVERTS2 controls coverage independently of texture alpha.
    batch.shader = 16;
    batch.flags = unlitUnfogged | retail | hasMocv | Noggit::Rendering::eWMOBatch_TerrainTransition;
    f->glBindBuffer(GL_TEXTURE_BUFFER, batchBuffer);
    f->glBufferSubData(GL_TEXTURE_BUFFER, 0, sizeof(batches), batches.data());
    layerPixels(0, {64,128,192,0}, {64,128,192,0});
    GLuint edgeDepth = 0;
    f->glGenRenderbuffers(1, &edgeDepth);
    f->glBindRenderbuffer(GL_RENDERBUFFER, edgeDepth);
    f->glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, 4, 4);
    f->glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, edgeDepth);
    require(f->glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "Invalid terrain transition framebuffer");
    f->glEnable(GL_DEPTH_TEST);
    f->glDepthMask(GL_TRUE);
    f->glDepthFunc(GL_LESS);
    f->glEnable(GL_BLEND);
    f->glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    f->glClearColor(0, 0, 0, 1);
    auto drawEdge = [&](float opacity, float terrainDepth)
    {
      std::array<float,4> value{opacity,0,0,0};
      std::array<std::array<float,4>,3> values{value,value,value};
      f->glBindBuffer(GL_ARRAY_BUFFER, blendAlphaBuffer);
      f->glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(values), values.data());
      f->glClearDepth(terrainDepth);
      f->glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
      f->glDrawArrays(GL_TRIANGLES, 0, 3);
      std::array<unsigned char,4> actual{};
      float depth = 0.f;
      f->glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
      f->glReadPixels(1, 1, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth);
      bool const covered = opacity > 0.f && terrainDepth > .5f;
      for (unsigned c = 0; c < 3; ++c)
        require(std::abs(float(actual[c]) - (covered ? diffuse[c] * opacity : 0.f)) < 1.6f, "Wrong CVERTS2 coverage");
      require(actual[3] == 255 && std::abs(depth - (covered ? .5f : terrainDepth)) < .0001f, "Wrong WMO transition depth or alpha");
    };
    drawEdge(0.f, .75f);
    drawEdge(52.f / 255.f, .75f);
    drawEdge(127.f / 255.f, .75f);
    drawEdge(1.f, .75f);
    drawEdge(1.f, .25f);
    f->glDisable(GL_BLEND);
    f->glDisable(GL_DEPTH_TEST);
    f->glDeleteRenderbuffers(1, &edgeDepth);
    f->glDisableVertexAttribArray(positionAttribute);
    f->glDeleteBuffers(1,&matrixBuffer);f->glDeleteBuffers(1,&positionBuffer);f->glDeleteBuffers(1,&batchBuffer);
    f->glDeleteBuffers(static_cast<GLsizei>(attributeBuffers.size()),attributeBuffers.data());
    f->glDeleteTextures(1,&batchTexture);
    require(f->glGetError() == GL_NO_ERROR, "OpenGL error during WMO material regression");
    f->glDeleteFramebuffers(1, &framebuffer);
    f->glDeleteTextures(1, &color);
    f->glDeleteTextures(static_cast<GLsizei>(textures.size()), textures.data());
    f->glDeleteBuffers(1, &lightingBuffer);
    f->glDeleteVertexArrays(1, &vao);
    f->glUseProgram(0);
    f->glDeleteProgram(program);
    f->glDeleteProgram(realProgram);
    std::cout << "PASS: production WMO shaders link; Retail MOMT layers/compositions, opacity, emission, height blend, environment and legacy paths render correctly; "
              << reinterpret_cast<char const*>(f->glGetString(GL_RENDERER)) << '\n';
    return 0;
  }
  catch (std::exception const& error)
  {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
