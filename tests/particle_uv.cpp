// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/formats/ParticleUV.hpp>
#include <noggit/formats/ParticleExtension.hpp>
#include <noggit/ModelHeaders.h>
#include <noggit/rendering/ParticleTexture.hpp>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <iostream>

namespace
{
  void require(bool ok, char const* message)
  {
    if (!ok)
    {
      std::cerr << message << '\n';
      std::exit(EXIT_FAILURE);
    }
  }
}

int main()
{
  // On disk, emitter 3 of 6404171 has grid bytes 02 00 04 00. Its
  // 256x128 flame atlas contains eight 64x64 frames, four across.
  static_assert(offsetof(ModelParticleEmitterDef, rows) == 48);
  static_assert(offsetof(ModelParticleEmitterDef, cols) == 50);
  static_assert(sizeof(ModelParticleEmitterDef) == 476);
  constexpr auto brazier = Noggit::Rendering::particleTextures(0x74830225u, 0x1086);
  static_assert(brazier.count == 3 && brazier.ids == std::array<unsigned,3>{6,4,4});

  using Noggit::Rendering::independentParticleEmission;
  std::array<glm::vec3,4> const portal{{{0,0,0}, {47,76,122}, {44,80,119}, {0,0,0}}};
  std::array<glm::vec3,4> const sparks{{{245,212,114}, {255,221,135}, {255,203,139}, {255,180,114}}};
  require(independentParticleEmission(portal), "Portal RGB ramp lost independent emission");
  require(!independentParticleEmission(sparks) && !independentParticleEmission({}) &&
          !independentParticleEmission(std::span(portal).first(3)),
          "Incomplete RGB fade must retain particle opacity");

  using Noggit::Format::particleExtensions;
  std::array<char, 72> bytes{};
  std::uint32_t header[] = {2, 16};
  float first[] = {0.f, 1.f, 1.f}, second[] = {2.f, 0.75f, 0.5f};
  std::memcpy(bytes.data(), header, sizeof(header));
  std::memcpy(bytes.data() + 16, first, sizeof(first));
  std::memcpy(bytes.data() + 44, second, sizeof(second));
  auto ext = particleExtensions(bytes, true);
  require(ext.size() == 2 && ext[0].present && ext[0].zSource == 0.f &&
          ext[1].zSource == 2.f && ext[1].color == 0.75f && ext[1].alpha == 0.5f,
          "EXP2 overrides legacy zSource even at zero and respects record stride");
  require(particleExtensions({bytes.data(), 71}, true).empty(), "truncated EXP2");
  require(particleExtensions({bytes.data()+44, 12}, false).size() == 1, "EXPT scalar record");
  bytes[7] = 127;
  require(particleExtensions(bytes, true).empty(), "out of range EXP2 offset");

  using Noggit::Format::particleUV;
  using Noggit::Rendering::particleTextures;
  constexpr std::uint32_t flags = 0x74a32221u;
  // 977431 and 1093200/02/03 share this extension, with different TXID slots.
  constexpr std::array<char, 16> line{
    12, 0, 25, 0, 12, char(0x80), 51, 0, 12, 0, 12, 0, 25, 0, 25, 0};
  auto const uv = particleUV(flags, 8, 16, line);
  require(uv.animated && uv.scale == glm::vec2(.25f, .5f), "Layer scales lost");
  require(uv.mid == glm::vec4(12, 25, -12, 51) / 512.f, "Signed scroll center");
  require(uv.range == glm::vec4(12, 12, 25, 25) / 512.f, "Scroll range");
  auto const jitter = glm::vec4(1, -1, 0, 1);
  require(uv.offset(0.f, jitter) == glm::vec4(0.f), "Spawn offset");
  require(uv.offset(2.f, jitter) == glm::vec4(24, 13, -12, 76) / 256.f, "Per-layer age");
  require(uv.offset(1.f, jitter) * 2.f == uv.offset(2.f, jitter), "Stable variation");
  require(particleTextures(flags, 0x420).ids == std::array<unsigned,3>{0,1,1}
          && particleTextures(flags, 0xc62).ids == std::array<unsigned,3>{2,3,3},
          "Duplicate detail slots must remain separate");

  // Alternate scales and a nonzero high byte from different particle systems.
  constexpr std::array<char, 16> fire{
    51, 0, 0, 2, 0, 0, 0, 1, 2, 0, 2, 0, 2, 0, 2, 0};
  auto const flame = particleUV(0x74a30121u, 24, 4, fire);
  require(flame.scale == glm::vec2(.75f, .125f) && flame.mid.y == 1.f && flame.mid.w == .5f,
          "6.9 integer and fractional fields");
  require(particleUV(flags, 0xa0, 64, line).scale == glm::vec2(-1.f, 2.f), "Signed scales");
  require(!particleUV(0, 8, 16, line).animated, "Single texture interpreted as layered");
  require(!particleUV(flags, 8, 16, {}).animated, "Absent legacy extension");
  for (std::size_t n = 1; n < line.size(); ++n)
    require(!particleUV(flags, 8, 16, std::span(line).first(n)).animated, "Truncated extension");
  std::cout << "PASS: M2 detail scroll, scale, age, texture slots and record bounds\n";
}
