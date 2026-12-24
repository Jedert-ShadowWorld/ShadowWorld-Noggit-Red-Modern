// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/rendering/HiZ.hpp>
#include <QGuiApplication>
#include <QOpenGLFramebufferObject>
#include <array>
#include <cmath>
#include <iostream>

using Noggit::Rendering::HiZ;

static int failed(int line)
{
  std::cerr << "Hi-Z check failed at line " << line << '\n';
  return 1;
}

int main(int argc, char** argv)
{
  QGuiApplication app(argc, argv);
  auto probe = OpenGL::DesktopContext::create({}, false);
  if (!probe || probe->requested.minorVersion() < 6) return 77;
  auto* f = OpenGL::modernFunctions(&probe->context);
  if (!f) return failed(__LINE__);
  QOpenGLFramebufferObject empty(8, 8);
  f->glViewport(1,1,5,3);
  if (!empty.bind() || HiZ::build()) return failed(__LINE__);

  QOpenGLShaderProgram draw;
  if (!draw.addShaderFromSourceCode(QOpenGLShader::Vertex, R"(
    #version 460 core
    void main() {
      gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0, 1);
    }
  )") || !draw.addShaderFromSourceCode(QOpenGLShader::Fragment, R"(
    #version 460 core
    void main() {
      ivec2 p = ivec2(gl_FragCoord.xy);
      gl_FragDepth = p == ivec2(5,3) && gl_SampleID == max(0, gl_NumSamples-1) ? 0.9 :
                     p == ivec2(3,2) ? 0.6 : 0.2;
    }
  )") || !draw.link() || !draw.bind()) return failed(__LINE__);
  GLuint vao, image, sampler;
  f->glCreateVertexArrays(1, &vao);
  f->glBindVertexArray(vao);
  f->glCreateTextures(GL_TEXTURE_2D, 1, &image);
  f->glTextureStorage2D(image, 2, GL_R32F, 2, 2);
  f->glBindImageTexture(0, image, 1, GL_FALSE, 0, GL_READ_ONLY, GL_R32F);
  f->glBindTextureUnit(0, image);
  f->glCreateSamplers(1, &sampler);
  f->glBindSampler(0, sampler);
  f->glActiveTexture(GL_TEXTURE3);
  f->glEnable(GL_DEPTH_TEST);
  f->glDepthFunc(GL_LEQUAL);
  f->glEnable(GL_MULTISAMPLE);

  for (int samples : {0, 4})
  {
    QOpenGLFramebufferObjectFormat format;
    format.setSamples(samples);
    format.setAttachment(QOpenGLFramebufferObject::CombinedDepthStencil);
    QOpenGLFramebufferObject target(8, 8, format);
    if (!target.bind() || target.format().samples() != samples) return failed(__LINE__);
    f->glBindFramebuffer(GL_READ_FRAMEBUFFER, empty.handle());
    f->glViewport(1,1,5,3);
    f->glClear(GL_DEPTH_BUFFER_BIT);
    f->glDrawArrays(GL_TRIANGLES, 0, 3);
    f->glEnable(GL_SCISSOR_TEST);
    f->glScissor(0,0,1,1);
    if (f->glGetError() != GL_NO_ERROR) return failed(__LINE__);
    auto chain = HiZ::build();
    if (!chain || !f->glIsEnabled(GL_SCISSOR_TEST)) return failed(__LINE__);
    auto state = [&](GLenum key) {
      GLint value = -1;
      f->glGetIntegerv(key, &value);
      return GLuint(value);
    };
    auto binding = [&](GLenum key) {
      GLint value = -1;
      f->glGetIntegeri_v(key, 0, &value);
      return GLuint(value);
    };
    if (state(GL_DRAW_FRAMEBUFFER_BINDING) != target.handle() ||
        state(GL_READ_FRAMEBUFFER_BINDING) != empty.handle() ||
        state(GL_CURRENT_PROGRAM) != draw.programId() || state(GL_ACTIVE_TEXTURE) != GL_TEXTURE3 ||
        binding(GL_IMAGE_BINDING_NAME) != image || binding(GL_IMAGE_BINDING_LEVEL) != 1 ||
        binding(GL_IMAGE_BINDING_ACCESS) != GL_READ_ONLY || binding(GL_TEXTURE_BINDING_2D) != image ||
        binding(GL_SAMPLER_BINDING) != sampler) return failed(__LINE__);
    f->glDisable(GL_SCISSOR_TEST);
    auto check = [&](int level, int count, float base) {
      f->glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
      std::array<float, 15> data{};
      f->glGetTextureImage(chain, level, GL_RED, GL_FLOAT, sizeof(data), data.data());
      for (int i = 0; i < count; ++i)
      {
        float expected = i == count-1 ? 0.9f : level == 0 && i == 7 ? 0.6f : base;
        if (!(std::abs(data[i]-expected) < 0.00001f)) {
          std::cerr << "samples " << samples << " level " << level << " texel " << i
                    << " expected " << expected << " got " << data[i] << std::endl;
          return false;
        }
      }
      return f->glGetError() == GL_NO_ERROR;
    };
    if (!check(0,15,0.2f) || !check(1,2,0.6f) || !check(2,1,0)) return failed(__LINE__);
    f->glViewport(1,1,6,3);
    if (HiZ::build() == 0) return failed(__LINE__);
    f->glViewport(5,5,5,5);
    if (HiZ::build()) return failed(__LINE__);
  }
  HiZ::unload();
  f->glDeleteSamplers(1, &sampler);
  f->glDeleteTextures(1, &image);
  f->glDeleteVertexArrays(1, &vao);
  if (f->glGetError() != GL_NO_ERROR) return failed(__LINE__);
  std::cout << "PASS: Hi-Z maxima, odd viewport, MSAA and GL state restoration\n";
  return 0;
}
