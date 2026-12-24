// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/rendering/GpuVisibility.hpp>
#include <noggit/rendering/MaterialStream.hpp>
#include <noggit/rendering/SharedGeometry.hpp>
#include <QGuiApplication>
#include <QOpenGLFramebufferObject>
#include <iostream>

using namespace Noggit::Rendering;

static int failed(int line)
{
  std::cerr << "GPU visibility check failed at line " << line << '\n';
  return 1;
}

int main(int argc, char** argv)
{
  QGuiApplication app(argc, argv);
  auto probe = OpenGL::DesktopContext::create({}, false);
  if (!probe || probe->requested.minorVersion() < 6) return 77;
  QSurfaceFormat::setDefaultFormat(probe->requested);
  qputenv("NOGGIT_GL_CULL", "hiz");
  qputenv("NOGGIT_VIS_BENCH", "1");
  auto* f = OpenGL::modernFunctions(&probe->context);
  if (!f || !GpuVisibility::enabled()) return failed(__LINE__);

  GLuint pyramid, previous, source, matrices;
  f->glCreateTextures(GL_TEXTURE_2D, 1, &pyramid);
  f->glTextureStorage2D(pyramid, 4, GL_R32F, 8, 8);
  f->glTextureParameteri(pyramid, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
  f->glTextureParameteri(pyramid, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  float const depth = 0.4f;
  for (int level = 0; level < 4; ++level)
    f->glClearTexImage(pyramid, level, GL_RED, GL_FLOAT, &depth);

  f->glCreateBuffers(1, &previous);
  f->glNamedBufferData(previous, 512, nullptr, GL_STATIC_DRAW);
  f->glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 3, previous, 0, 128);
  f->glBindBuffer(GL_DRAW_INDIRECT_BUFFER, previous);
  f->glActiveTexture(GL_TEXTURE0 + 4);

  // Two M2 passes address the same 131 placements. Cover two complete
  // workgroups' worth of IDs, a partial block and a nonzero matrix base.
  std::vector<glm::mat4> transforms(133, glm::mat4(1));
  std::vector<unsigned> visible;
  for (unsigned i = 2; i < transforms.size(); ++i)
  {
    if (i % 3 == 0) transforms[i][3].x = 3.f;
    else if (i % 3 == 1) transforms[i][3].z = 0.5f;
    else
    {
      transforms[i][3].z = -0.5f;
      visible.push_back(i);
    }
  }
  f->glCreateBuffers(1, &matrices);
  f->glNamedBufferData(matrices, GLsizei(transforms.size() * sizeof(glm::mat4)), transforms.data(), GL_STATIC_DRAW);
  f->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, matrices);
  IndexedCommand original[] = {{3,131,0,0,2}, {6,131,3,7,2}};
  f->glCreateBuffers(1, &source);
  f->glNamedBufferData(source, 64 + sizeof(original), nullptr, GL_STATIC_DRAW);
  f->glNamedBufferSubData(source, 64, sizeof(original), original);
  f->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, source);
  glm::vec3 const lo(-0.1f), hi(0.1f);
  if (!GpuVisibility::begin(glm::mat4(1), pyramid)) return failed(__LINE__);
  GpuVisibility::Run run;
  for (auto cmd : original) run.append(true, cmd, lo, hi);
  GLuint result = run.dispatch(true, 64, 0);
  if (!result) return failed(__LINE__);
  IndexedCommand commands[2]{};
  f->glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
  f->glGetNamedBufferSubData(result, 0, sizeof(commands), commands);
  GLint ids = 0;
  f->glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 3, &ids);
  std::vector<unsigned> actual(visible.size());
  f->glGetNamedBufferSubData(ids, 0, GLsizei(actual.size() * sizeof(unsigned)), actual.data());
  if (actual != visible || commands[0].instances != visible.size() || commands[0].baseInstance
      || commands[1].instances != visible.size() || commands[1].count != 6
      || commands[1].baseInstance || commands[1].firstIndex != 3 || commands[1].baseVertex != 7)
    return failed(__LINE__);
  // Consume the generated command directly. A stale base or missing remap
  // addresses the identity sentinel, which cannot cover the target.
  QOpenGLFramebufferObject target(8, 8);
  QOpenGLShaderProgram draw;
  if (!target.bind() || !draw.addShaderFromSourceCode(QOpenGLShader::Vertex, R"(
    #version 460 core
    layout(std430,binding=1) readonly buffer Matrices { mat4 model[]; };
    layout(std430,binding=3) readonly buffer Visible { uint ids[]; };
    void main() {
      uint index = ids[gl_BaseInstance + gl_InstanceID];
      vec2 p = vec2(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1);
      gl_Position = model[index][3].z < 0 ? vec4(p, 0, 1) : vec4(2, 2, 2, 1);
    }
  )") || !draw.addShaderFromSourceCode(QOpenGLShader::Fragment, R"(
    #version 460 core
    out vec4 color;
    void main() { color = vec4(0, 1, 0, 1); }
  )") || !draw.link() || !draw.bind()) return failed(__LINE__);
  GLuint vao, indices;
  f->glCreateVertexArrays(1, &vao);
  f->glCreateBuffers(1, &indices);
  GLushort triangle[] = {0, 1, 2};
  f->glNamedBufferData(indices, sizeof(triangle), triangle, GL_STATIC_DRAW);
  f->glVertexArrayElementBuffer(vao, indices);
  f->glBindVertexArray(vao);
  f->glViewport(0, 0, 8, 8);
  f->glClear(GL_COLOR_BUFFER_BIT);
  f->glBindBuffer(GL_DRAW_INDIRECT_BUFFER, result);
  f->glDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT, nullptr);
  std::array<GLubyte, 4> pixel{};
  f->glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
  if (pixel[1] != 255) return failed(__LINE__);
  f->glBindBuffer(GL_DRAW_INDIRECT_BUFFER, previous);
  f->glDeleteVertexArrays(1, &vao);
  f->glDeleteBuffers(1, &indices);
  draw.release();
  GpuVisibility::end();
  GLint binding, bytes, unit;
  f->glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 3, &binding);
  f->glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_SIZE, 3, &bytes);
  f->glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
  if (GLuint(binding) != previous || bytes != 128 || unit != GL_TEXTURE0 + 4) return failed(__LINE__);

  // Feed the real coherent ring. Revisit slots with the same commands and
  // different depth or camera, including invalid bounds and near-plane overlap.
  for (int frame = 0; frame < 6; ++frame)
  {
    auto* ring = MaterialStream::acquire(*f, GeometryPass::WMO);
    if (!ring) return failed(__LINE__);
    glm::mat4 view(1);
    if (frame == 4) view[3].x = -3.f;
    if (!GpuVisibility::begin(view, frame == 3 ? 0 : pyramid)) return failed(__LINE__);
    for (unsigned i = 0; i < 4; ++i)
    {
      MaterialInput in{};
      in.command = {3, 1, 3*i};
      if (i == 1) in.data.transform[3].x = 3.f;
      if (i == 2) in.data.transform[3].z = -1.f;
      ring->pending.push_back(in);
      run.append(false, in.command, i == 3 ? hi : lo, i == 3 ? lo : hi);
    }
    bool reused = false;
    auto const& packed = ring->prepare(true, reused);
    if (reused != (frame >= 3) || packed.packets.size() != 1) return failed(__LINE__);
    auto first = packed.packets.front().first;
    auto offset = MaterialStream::commandStart + first * sizeof(IndexedCommand);
    f->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, ring->id());
    result = run.dispatch(false, offset, first);
    if (!result) return failed(__LINE__);
    IndexedCommand out[4]{};
    f->glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    f->glGetNamedBufferSubData(result, 0, sizeof(out), out);
    if (out[0].instances != unsigned(frame == 3) || out[1].instances != 0
        || out[2].instances != unsigned(frame != 4) || out[3].instances != 1
        || out[2].firstIndex != 6 || out[3].count != 3) return failed(__LINE__);
    ring->finish(*f);
    GpuVisibility::end();
    f->glFinish(); // deterministic slot reuse and asynchronous counter collection
  }
  auto stats = GpuVisibility::stats();
  if (!stats.hiz || !stats.frustum || stats.instances < visible.size()
      || stats.triangles < 3 * visible.size()) return failed(__LINE__);
  f->glGetIntegerv(GL_DRAW_INDIRECT_BUFFER_BINDING, &binding);
  if (GLuint(binding) != previous) return failed(__LINE__);
  f->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, 0);
  GpuVisibility::unload();
  MaterialStream::unload();
  f->glDeleteBuffers(1, &previous);
  f->glDeleteBuffers(1, &matrices);
  f->glDeleteBuffers(1, &source);
  f->glDeleteTextures(1, &pyramid);
  if (f->glGetError() != GL_NO_ERROR) return failed(__LINE__);
  std::cout << "PASS: stable M2 compaction, WMO ring reuse, frustum, Hi-Z and binding restoration\n";
  return 0;
}
