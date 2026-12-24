// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/rendering/DynamicShadows.hpp>
#include <opengl/desktop_context.hpp>
#include <QFile>
#include <QGuiApplication>
#include <QOpenGLShaderProgram>
#include <glm/gtc/type_ptr.hpp>
#include <array>
#include <cstddef>
#include <iostream>
#include <vector>

#define CHECK(test) do { if (!(test)) { std::cerr << "Dynamic shadow check failed at line " << __LINE__ << '\n'; return 1; } } while (false)

int main(int argc, char** argv)
{
  Noggit::Rendering::OpaqueShadowRun run;
  using Ranges = std::vector<std::pair<std::size_t, int>>;
  Ranges calls;
  auto draw = [&](std::size_t first, int count) { calls.emplace_back(first, count); };
  run.append(0, 6, draw);
  run.append(6, 6, draw);
  run.append(6, 6, draw); // repeated opaque layer
  run.append(9, 6, draw); // overlapping triangles
  run.flush(draw); // cutout or mesh change
  run.append(15, 3, draw);
  run.append(21, 4, draw); // gap and incomplete triangle
  run.append(22, 3, draw); // different triangle alignment
  run.append(25, 2, draw);
  run.flush(draw);
  run.flush(draw);
  CHECK((calls == Ranges{{0, 15}, {15, 3}, {21, 3}, {22, 3}}));

  namespace projection = Noggit::Rendering::ShadowProjection;
  glm::vec3 const up(0.f, 1.f, 0.f);
  auto const vertical = projection::lightMatrix(glm::vec3(0.f), up);
  CHECK(projection::intersects(vertical, glm::vec3(-1), glm::vec3(1)));
  CHECK(!projection::intersects(vertical, glm::vec3(170, 0, 0), glm::vec3(180, 5, 5)));
  CHECK(projection::intersects(vertical, glm::vec3(159, 0, 0), glm::vec3(180, 5, 5)));
  CHECK(vertical == projection::lightMatrix(glm::vec3(.2f * projection::texel, 0, 0), up));
  glm::vec3 const camera(21686.076f, 35.047f, 9166.954f);
  glm::vec3 const sun = glm::normalize(glm::vec3(-.562f, .585f, -.585f));
  auto const solar = projection::lightMatrix(camera, sun);
  auto const receiver = solar * glm::vec4(camera, 1.f);
  auto const caster = solar * glm::vec4(camera + 12.f * sun, 1.f);
  CHECK(caster.z < receiver.z && glm::length(glm::vec2(caster - receiver)) < .0001f);
  CHECK(projection::intersects(solar, camera - glm::vec3(10.f), camera + glm::vec3(10.f)));

  QGuiApplication app(argc, argv);
  CHECK(argc >= 2);
  auto probe = OpenGL::DesktopContext::create({}, true);
  if (!probe) return 77;
  auto* f = probe->context.versionFunctions<QOpenGLFunctions_4_1_Core>();
  QOpenGLShaderProgram shader;
  for (bool vertex : {true, false})
  {
    QFile file(QString::fromLocal8Bit(argv[1]) + (vertex ? "/dynamic_shadow_vert.glsl" : "/dynamic_shadow_frag.glsl"));
    CHECK(file.open(QFile::ReadOnly));
    auto text = file.readAll();
    text.remove(0, text.indexOf("#version"));
    CHECK(shader.addShaderFromSourceCode(vertex ? QOpenGLShader::Vertex : QOpenGLShader::Fragment, text));
  }
  CHECK(shader.link() && shader.bind());
  GLuint vao, framebuffer, depth, mask, vertices, bones, palette;
  f->glGenVertexArrays(1, &vao);
  f->glBindVertexArray(vao);
  f->glGenFramebuffers(1, &framebuffer);
  f->glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  f->glGenTextures(1, &depth);
  f->glBindTexture(GL_TEXTURE_2D, depth);
  f->glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 4, 1, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
  f->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
  f->glDrawBuffer(GL_NONE);
  f->glReadBuffer(GL_NONE);
  CHECK(f->glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  f->glEnable(GL_DEPTH_TEST);
  f->glViewport(0, 0, 4, 1);
  float const triangle[] = {-1,-1,0,0,0,  3,-1,0,2,0,  -1,3,0,0,2};
  f->glGenBuffers(1, &vertices);
  f->glBindBuffer(GL_ARRAY_BUFFER, vertices);
  f->glBufferData(GL_ARRAY_BUFFER, sizeof(triangle), triangle, GL_STATIC_DRAW);
  f->glEnableVertexAttribArray(0);
  f->glEnableVertexAttribArray(1);
  f->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 20, nullptr);
  f->glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 20, reinterpret_cast<void const*>(12));
  GLubyte const skinData[8] = {255, 0, 0, 0, 0, 0, 0, 0};
  GLuint skinBuffer, instanceBuffer;
  f->glGenBuffers(1, &skinBuffer);
  f->glBindBuffer(GL_ARRAY_BUFFER, skinBuffer);
  f->glBufferData(GL_ARRAY_BUFFER, sizeof(skinData), skinData, GL_STATIC_DRAW);
  for (GLuint i = 0; i < 2; ++i)
  {
    f->glEnableVertexAttribArray(2 + i);
    f->glVertexAttribIPointer(2 + i, 4, GL_UNSIGNED_BYTE, 8, reinterpret_cast<void const*>(std::size_t(i) * 4));
    f->glVertexAttribDivisor(2 + i, 1);
  }
  glm::mat4 const identity(1.f);
  auto const transform = glm::translate(identity, glm::vec3(0, 0, .2f));
  f->glGenBuffers(1, &instanceBuffer);
  f->glBindBuffer(GL_ARRAY_BUFFER, instanceBuffer);
  f->glBufferData(GL_ARRAY_BUFFER, sizeof(transform), glm::value_ptr(transform), GL_STATIC_DRAW);
  for (GLuint i = 0; i < 4; ++i)
  {
    f->glEnableVertexAttribArray(4 + i);
    f->glVertexAttribPointer(4 + i, 4, GL_FLOAT, GL_FALSE, sizeof(transform),
                             reinterpret_cast<void const*>(i * sizeof(glm::vec4)));
    f->glVertexAttribDivisor(4 + i, 1);
  }
  auto const pose = glm::translate(identity, glm::vec3(0, 0, -.6f));
  f->glGenBuffers(1, &palette);
  f->glBindBuffer(GL_TEXTURE_BUFFER, palette);
  f->glBufferData(GL_TEXTURE_BUFFER, sizeof(pose), glm::value_ptr(pose), GL_STATIC_DRAW);
  f->glActiveTexture(GL_TEXTURE1);
  f->glGenTextures(1, &bones);
  f->glBindTexture(GL_TEXTURE_BUFFER, bones);
  f->glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, palette);
  f->glActiveTexture(GL_TEXTURE0);
  f->glGenTextures(1, &mask);
  f->glBindTexture(GL_TEXTURE_2D_ARRAY, mask);
  // The cutout uses layer one. Layer zero is transparent everywhere.
  GLubyte const pixels[32] = {0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0,
                               0,0,0,127, 0,0,0,128, 0,0,0,223, 0,0,0,224};
  f->glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 4, 1, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
  f->glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  f->glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  shader.setUniformValue("bones", 1);
  shader.setUniformValue("diffuse", 0);
  for (auto name : {"light_matrix", "placement", "uv_matrix"})
    f->glUniformMatrix4fv(shader.uniformLocation(name), 1, GL_FALSE, glm::value_ptr(identity));
  auto checkDepth = [&](int threshold, bool instanced, bool skin, std::array<float, 4> expected)
  {
    shader.setUniformValue("cutout", 1.f, float(threshold) / 255.f);
    shader.setUniformValue("instanced", int(instanced));
    shader.setUniformValue("animated", int(skin));
    f->glClear(GL_DEPTH_BUFFER_BIT);
    f->glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 1);
    std::array<float, 4> result{};
    f->glReadPixels(0, 0, 4, 1, GL_DEPTH_COMPONENT, GL_FLOAT, result.data());
    for (unsigned i = 0; i < result.size(); ++i)
      if (std::abs(result[i] - expected[i]) > .0001f) return false;
    return f->glGetError() == GL_NO_ERROR;
  };
  CHECK(checkDepth(0, false, false, {.5f, .5f, .5f, .5f}));
  CHECK(checkDepth(224, false, false, {1, 1, 1, .5f}));
  CHECK(checkDepth(128, true, false, {1, .6f, .6f, .6f}));
  CHECK(checkDepth(128, true, true, {1, .3f, .3f, .3f}));
  // The animated UV stage shifts the mask one texel to the left and wraps.
  auto const scroll = glm::translate(identity, glm::vec3(.25f, 0, 0));
  f->glUniformMatrix4fv(shader.uniformLocation("uv_matrix"), 1, GL_FALSE, glm::value_ptr(scroll));
  CHECK(checkDepth(128, true, true, {.3f, .3f, .3f, 1}));
  std::cout << "PASS: solar projection, stable texels, WMO and skinned M2 alpha cutouts\n";
}
