#include <noggit/rendering/IndirectFrame.hpp>
#include <QGuiApplication>
#include <QOpenGLFramebufferObject>
#include <QOpenGLShaderProgram>
#include <array>
#include <iostream>

using namespace Noggit::Rendering;

int main(int argc, char** argv)
{
  QGuiApplication app(argc, argv);
  auto probe = OpenGL::DesktopContext::create({}, false);
  if (!probe || probe->requested.minorVersion() < 6) return 77;
  QSurfaceFormat::setDefaultFormat(probe->requested);
  qputenv("NOGGIT_GL_MDI", "3");
  auto* f = OpenGL::modernFunctions(&probe->context);
  if (!f) return 1;
  QOpenGLFramebufferObject target(32, 32);
  QOpenGLShaderProgram program;
  if (!target.bind() || !program.addShaderFromSourceCode(QOpenGLShader::Vertex, R"(
    #version 410 core
    const vec2 pos[4] = vec2[4](vec2(-1,-1),vec2(1,-1),vec2(-1,1),vec2(1,1));
    void main() { gl_Position = vec4(pos[gl_VertexID],0,1); }
  )") || !program.addShaderFromSourceCode(QOpenGLShader::Fragment, R"(
    #version 410 core
    out vec4 color;
    void main() { color = vec4(0.25,0.0,0.0,1.0); }
  )") || !program.link() || !program.bind()) return 1;

  GLuint vao, buffers[2];
  f->glGenVertexArrays(1, &vao);
  f->glBindVertexArray(vao);
  f->glGenBuffers(2, buffers);
  f->glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[0]);
  GLushort const indices[] = {0,1,2,0,0,0,2,1,3};
  f->glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
  f->glBindBuffer(GL_DRAW_INDIRECT_BUFFER, buffers[1]);
  f->glViewport(0,0,32,32);
  f->glEnable(GL_BLEND);
  f->glBlendFunc(GL_ONE,GL_ONE);
  std::array<unsigned char, 32*32*4> expected{}, actual{};
  f->glClear(GL_COLOR_BUFFER_BIT);
  f->glDrawElementsInstanced(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, nullptr, 2);
  f->glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, reinterpret_cast<void*>(12));
  f->glReadPixels(0,0,32,32,GL_RGBA,GL_UNSIGNED_BYTE,expected.data());
  {
    IndirectFrame frame;
    for (int kind : {IndirectFrame::Models, IndirectFrame::WorldObjects})
    {
      auto* stream = IndirectFrame::get(kind);
      if (!stream) return 1;
      stream->commands.push_back({3,2,0});
      if (stream->submit()) return 1;
      stream->commands.push_back({3,1,6});
      f->glClear(GL_COLOR_BUFFER_BIT);
      if (!stream->submit()) return 1;
      f->glReadPixels(0,0,32,32,GL_RGBA,GL_UNSIGNED_BYTE,actual.data());
      if (expected != actual || actual.front() < 120 || actual[actual.size()-4] < 60) return 1;
    }
  }
  GLint bound = 0;
  f->glGetIntegerv(GL_DRAW_INDIRECT_BUFFER_BINDING, &bound);
  f->glDeleteBuffers(2, buffers);
  f->glDeleteVertexArrays(1, &vao);
  if (GLuint(bound) != buffers[1] || f->glGetError() != GL_NO_ERROR) return 1;
  std::cout << "PASS: indirect offsets, instances, pixels and binding restoration\n";
  return 0;
}
