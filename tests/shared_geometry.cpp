// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/rendering/SharedGeometry.hpp>
#include "../src/opengl/ShaderFog.hpp"
#include <noggit/rendering/IndirectFrame.hpp>
#include <noggit/rendering/MaterialStream.hpp>
#include <QFile>
#include <QGuiApplication>
#include <QOpenGLFramebufferObject>
#include <QOpenGLShaderProgram>
#include <array>
#include <map>
#include <iostream>

using namespace Noggit::Rendering;

static int failed(int line, QString const& detail = {})
{
  std::cerr << "Shared geometry check failed at line " << line << " " << detail.toStdString() << '\n';
  return 1;
}

int main(int argc, char** argv)
{
  QGuiApplication app(argc, argv);
  auto probe = OpenGL::DesktopContext::create({}, false);
  if (!probe || probe->requested.minorVersion() < 6) return 77;
  QSurfaceFormat::setDefaultFormat(probe->requested);
  qputenv("NOGGIT_GL_SSBO", "3");
  auto* f = OpenGL::modernFunctions(&probe->context);
  if (!f || argc != 2) return failed(__LINE__);
  MaterialTable table;
  std::array<unsigned, 16> remap{};
  if (!table.map(std::array{11,22}, 3, remap) || table.map(std::array{33,44}, 3, remap)
      || table.count != 2 || !table.map(std::array{22,55,11}, 3, remap)
      || remap[0] != 1 || remap[1] != 2 || remap[2] != 0 || table.names[2] != 55)
    return failed(__LINE__);
  for (bool batch : {false,true})
  for (auto model : {QStringLiteral("m2"), QStringLiteral("wmo")})
  {
    QOpenGLShaderProgram program;
    for (bool vertex : {true,false})
    {
      QFile file(QString::fromLocal8Bit(argv[1]) + "/" + model + (vertex ? "_vert.glsl" : "_frag.glsl"));
      if (!file.open(QFile::ReadOnly)) return failed(__LINE__);
      auto source = OpenGL::expandFog(file.readAll(),file);
      source.remove(0, source.indexOf("#version"));
      int const pos = 0;
      auto end = source.indexOf('\n', pos);
      if (model == "m2") source.insert(end, "\n#define instanced");
      if (vertex) source.insert(end, "\n#define SHARED_GEOMETRY");
      if (batch) source.insert(end, materialShaderPrefix);
      if (vertex || batch) source.replace(pos, end-pos, "#version 460 core");
      if (!program.addShaderFromSourceCode(vertex ? QOpenGLShader::Vertex : QOpenGLShader::Fragment, source))
        return failed(__LINE__, program.log());
    }
    if (!program.link() || program.uniformLocation("geometryBase") < 0
        || (batch && program.uniformLocation("recordBase") < 0))
      return failed(__LINE__, program.log());
  }

  std::array<float, 12> vertices{-1,-1,0,1, 3,-1,0,1, -1,3,0,1};
  std::array<std::uint16_t, 3> indices{0,1,2};
  auto upload = [&]{ return SharedMesh::upload(std::as_bytes(std::span(vertices)), indices); };
  auto first = upload();
  auto second = upload();
  if (!first || !second || first->page != second->page || !second->start) return failed(__LINE__);
  first.reset();
  auto reused = upload();
  if (!reused || reused->start != 0 || reused->page != second->page) return failed(__LINE__);

  QOpenGLFramebufferObject target(16,16);
  QOpenGLShaderProgram program;
  if (!target.bind() || !program.addShaderFromSourceCode(QOpenGLShader::Vertex, R"(
    #version 460 core
    layout(std430,binding=0) readonly buffer Mesh { vec4 pos[]; };
    layout(std430,binding=1) readonly buffer Matrices { mat4 model[]; };
    uniform int base;
    void main() { gl_Position = model[gl_BaseInstance+gl_InstanceID] * pos[base+gl_VertexID]; }
  )") || !program.addShaderFromSourceCode(QOpenGLShader::Fragment, R"(
    #version 460 core
    out vec4 color;
    void main() { color = vec4(1,0,0,1); }
  )") || !program.link() || !program.bind()) return failed(__LINE__);
  f->glViewport(0,0,16,16);
  f->glClear(GL_COLOR_BUFFER_BIT);
  GLuint previous;
  f->glGenBuffers(1, &previous);
  f->glBindBuffer(GL_SHADER_STORAGE_BUFFER, previous);
  f->glBufferData(GL_SHADER_STORAGE_BUFFER, 256, nullptr, GL_STATIC_DRAW);
  f->glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 0, previous, 0, 128);
  {
    GeometryPass pass;
    using Matrix = std::array<float, 16>;
    std::map<int, std::vector<Matrix>> groups;
    groups[0].push_back(Matrix{}); // A wrong base would collapse the triangle.
    groups[1] = {};
    groups[2].push_back(Matrix{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1});
    pass.uploadInstances(groups);
    auto base = GeometryPass::instanceBase(groups[2].data());
    if (!base || *base != 1) return failed(__LINE__);
    if (!GeometryPass::bind(second.get())) return failed(__LINE__);
    program.setUniformValue("base", int(second->start / 16));
    f->glBindVertexArray(second->page->vao.objectId());
    GeometryPass::drawInstances(3, reinterpret_cast<void*>(2ull * second->firstIndex), 1, *base);
    f->glBindVertexArray(0);
  }
  std::array<unsigned char,4> pixel{};
  f->glReadPixels(8,8,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel.data());
  GLint buffer = 0, bytes = 0;
  f->glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 0, &buffer);
  f->glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_SIZE, 0, &bytes);
  f->glDeleteBuffers(1, &previous);
  if (GLuint(buffer) != previous || bytes != 128 || pixel[0] != 255 || f->glGetError() != GL_NO_ERROR)
    return failed(__LINE__);
  // Two draws in one submission reference distinct records, skipping the
  // sentinel at index zero. Check both the shader stride and the draw ID.
  QOpenGLShaderProgram mdi;
  QByteArray prefix = QByteArray("#version 460 core") + materialShaderPrefix;
  if (!mdi.addShaderFromSourceCode(QOpenGLShader::Vertex, prefix + R"(
    flat out int record;
    void main() {
      record = recordBase + gl_DrawID;
      vec2 p = vec2(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1);
      gl_Position = vec4(p, 0, 1);
    }
  )") || !mdi.addShaderFromSourceCode(QOpenGLShader::Fragment, prefix + R"(
    flat in int record;
    out vec4 color;
    void main() {
      if (int(gl_FragCoord.x >= 8) != records[record].info.x) discard;
      color = records[record].color;
    }
  )") || !mdi.link() || !mdi.bind()) return failed(__LINE__, mdi.log());
  struct TestRecord { float matrix[16], color[4], ambient[8]; int info[4], tail[20]; };
  static_assert(sizeof(TestRecord) == 208);
  std::array<TestRecord, 3> data{};
  data[1].color[0] = data[2].color[1] = 1.f;
  data[2].info[0] = 1;
  IndexedCommand draws[] = {{3,1,second->firstIndex}, {3,1,reused->firstIndex}};
  GLuint stream;
  f->glGenBuffers(1, &stream);
  f->glBindBuffer(GL_DRAW_INDIRECT_BUFFER, stream);
  f->glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof(data) + sizeof(draws), nullptr, GL_STREAM_DRAW);
  f->glBufferSubData(GL_DRAW_INDIRECT_BUFFER, 0, sizeof(data), data.data());
  f->glBufferSubData(GL_DRAW_INDIRECT_BUFFER, sizeof(data), sizeof(draws), draws);
  f->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, stream);
  f->glBindVertexArray(second->page->vao.objectId());
  mdi.setUniformValue("recordBase", 1);
  f->glClear(GL_COLOR_BUFFER_BIT);
  f->glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT,
      reinterpret_cast<void const*>(sizeof(data)), 2, 0);
  for (int i = 0; i < 2; ++i)
  {
    f->glReadPixels(4 + i * 8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
    if (pixel[i] != 255 || pixel[1-i] != 0) return failed(__LINE__);
  }
  f->glBindVertexArray(0);
  f->glDeleteBuffers(1, &stream);
  if (f->glGetError() != GL_NO_ERROR) return failed(__LINE__);
  // Exercise all three coherent slots, then edit a cached material.
  // The fragment colors verify both gl_DrawID and the ring's byte offsets.
  for (int frame = 0; frame < 10; ++frame)
  {
    auto* ring = MaterialStream::acquire(*f, GeometryPass::WMO);
    if (!ring || MaterialStream::acquire(*f, GeometryPass::WMO)) return failed(__LINE__);
    // Mimic an overlay before a fully batched group, including on hits.
    f->glEnable(GL_BLEND);
    f->glBlendFunc(GL_ONE, GL_ONE);
    f->glDepthMask(GL_FALSE);
    f->glDisable(GL_CULL_FACE);
    ring->beginOpaqueGroup(*f);
    GLint src = 0, dst = 0;
    GLboolean depth = GL_FALSE;
    f->glGetIntegerv(GL_BLEND_SRC_RGB, &src);
    f->glGetIntegerv(GL_BLEND_DST_RGB, &dst);
    f->glGetBooleanv(GL_DEPTH_WRITEMASK, &depth);
    if (f->glIsEnabled(GL_BLEND) || !depth || !f->glIsEnabled(GL_CULL_FACE)
        || src != GL_SRC_ALPHA || dst != GL_ONE_MINUS_SRC_ALPHA) return failed(__LINE__);
    for (unsigned i = 0; i < 2; ++i)
    {
      MaterialInput input{};
      input.data.color[(i + (frame >= 6)) % 2] = 1.f;
      input.data.info.x = int(i);
      input.command = draws[i];
      input.page = second->page->storage.bufferId();
      input.vao = second->page->vao.objectId();
      input.textures[0] = 11 + i;
      input.textureCount = 1;
      ring->pending.push_back(input);
    }
    bool reused;
    auto const& run = ring->prepare(true, reused);
    if (reused != (frame >= 3 && frame % 6 >= 3) || run.packets.size() != 1)
      return failed(__LINE__);
    auto const& packet = run.packets.front();
    if (packet.count != 2 || packet.arrays.count != 2) return failed(__LINE__);
    f->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, ring->id());
    f->glBindBuffer(GL_DRAW_INDIRECT_BUFFER, ring->id());
    f->glBindVertexArray(packet.vao);
    f->glClear(GL_COLOR_BUFFER_BIT);
    mdi.setUniformValue("recordBase", int(packet.first));
    auto const offset = MaterialStream::commandStart + packet.first * sizeof(IndexedCommand);
    f->glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT,
        reinterpret_cast<void const*>(offset), packet.count, 0);
    ring->finish(*f);
    for (int i = 0; i < 2; ++i)
    {
      int channel = (i + (frame >= 6)) % 2;
      f->glReadPixels(4 + i * 8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
      if (pixel[channel] != 255 || pixel[1-channel] != 0) return failed(__LINE__);
    }
  }
  f->glBindVertexArray(0);
  f->glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, 0);
  f->glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
  MaterialStream::unload();
  if (f->glGetError() != GL_NO_ERROR) return failed(__LINE__);

  // Texture, placement, culling, order, and instance changes invalidate
  // a run even when the number of submitted commands stays constant.
  MaterialRun run;
  std::array<MaterialInput, 2> inputs{};
  std::array<std::byte, 3 * sizeof(MaterialRecord)> recordBytes{};
  std::array<std::byte, 3 * sizeof(IndexedCommand)> commandBytes{};
  auto match = [&](unsigned base = 0)
  {
    return run.prepare(inputs, base, 3, recordBytes.data(), commandBytes.data(), true);
  };
  if (match() || !match() || match(1) || match()) return failed(__LINE__);
  inputs[0].data.transform[3].x = 2.f;
  if (match()) return failed(__LINE__);
  inputs[1].command.baseInstance = 7;
  if (match()) return failed(__LINE__);
  inputs[1].data.horizon.y = 0.3f;
  if (match()) return failed(__LINE__);
  inputs[0].textureCount = inputs[1].textureCount = 2;
  inputs[0].textures = {1,2};
  inputs[1].textures = {2,3};
  if (match() || run.packets.size() != 1) return failed(__LINE__);
  inputs[1].textures[0] = 4;
  if (match() || run.packets.size() != 2) return failed(__LINE__);
  inputs[1].cull = 1;
  if (match()) return failed(__LINE__);
  std::swap(inputs[0], inputs[1]);
  if (match() || !match()) return failed(__LINE__);
  std::cout << "PASS: M2/WMO shader links, shared EBO/SSBO offsets, reuse and range restoration\n";
  return 0;
}
