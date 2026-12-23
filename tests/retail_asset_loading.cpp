#include <noggit/GroundEffectAsset.hpp>
#include <noggit/client_data/RetailFog.hpp>
#include <noggit/formats/ParticleEmitter.hpp>
#include <glm/gtc/quaternion.hpp>
#include <noggit/rendering/ParticleTexture.hpp>
#include <noggit/formats/WmoPlaneGroup.hpp>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <vector>

void check(bool value) { if (!value) throw std::runtime_error("Retail asset regression failed"); }
int main(int argc, char** argv)
{
  using namespace Noggit::DetailDoodads;
  {
    using namespace Noggit::ClientData;
    FogTracks tracks;
    RetailFog morning{}, night{};
    morning.density.x = 2.f;
    night.density.x = 8.f;
    morning.range.w = night.range.w = 1.f;
    night.groundColor.g = 1.f;
    tracks[17] = {{120, morning}, {2760, night}};
    check(sampleFog(tracks, 17, 0).density.x == 5.f);
    check(sampleFog(tracks, 17, 2880).groundColor.g == .5f);
    check(sampleFog(tracks, 17, -120).density.x == 8.f);
    check(sampleFog(tracks, 17, 120).density.x == 2.f);
    check(sampleFog(tracks, 17, 1440).density.x == 5.f);
    check(sampleFog(tracks, 18, 0).range.w == 0.f);
    tracks[18] = {{0, morning}};
    check(sampleFog(tracks, 18, 2570).range.w == 1.f);
  }
  using Noggit::Format::packedParticleGravity;
  using Noggit::Format::sphereParticleDirection;
  // Actual flagged gravity keys from the floating crystal and the broom.
  check(std::abs(packedParticleGravity(std::bit_cast<float>(0xffbf0000u)).y + 2.75512f) < .001f);
  check(std::abs(packedParticleGravity(std::bit_cast<float>(0xfff00000u)).y + .67818f) < .001f);
  auto diagonal = packedParticleGravity(std::bit_cast<float>(0x00a340c0u));
  check(diagonal.x < 0 && diagonal.y > 0 && diagonal.z < 0);
  check(std::isfinite(packedParticleGravity(std::bit_cast<float>(0xffff7f7fu)).y));
  // 6or_garrison_brazier01, bone 3. The second emitter is above the
  // bowl, with its narrow spherical cap rotated back towards the coals.
  glm::quat rotation(.5f, -.5f, -.5f, -.5f);
  auto point = glm::vec3(0,16.35f,0) + rotation * sphereParticleDirection(0,0) * 15.278f;
  check(glm::length(point - glm::vec3(0,1.072f,0)) < .001f);
  check(sphereParticleDirection(1.2f, 0.f).x == 0.f);
  constexpr auto mist = Noggit::Rendering::particleTextures(0x74830220u, 0x420);
  static_assert(mist.count == 3 && mist.ids == std::array<unsigned, 3>{0, 1, 1});
  constexpr auto ordinary = Noggit::Rendering::particleTextures(0x66931220u, 4);
  static_assert(ordinary.count == 1 && ordinary.ids[0] == 4);
  std::array<std::uint8_t, 16> mask{};
  mask[8] = mask[10] = 255;
  mask[9] = 231;
  mask[11] = 7;
  check(Noggit::Rendering::redMaskBC3(mask));
  mask[8] = 0;
  check(!Noggit::Rendering::redMaskBC3(mask));
  for (auto id : {218813u, 306986u, 331310u, 4294967295u})
  {
    auto ref = "filedataid:" + std::to_string(id);
    check(modelReference(ref, true) == ref);
    check(fileDataId(ref, true) == id);
    check(!fileDataId(ref, false));
    check(modelReference(ref, false) == "world/nodxt/detail/" + ref);
  }
  for (auto bad : {"filedataid:", "filedataid:0", "filedataid:-1", "filedataid:4294967296", "filedataid:1x"})
  {
    bool rejected = false;
    try { fileDataId(bad, true); } catch (std::runtime_error const&) { rejected = true; }
    check(rejected);
  }
  for (bool retail : {false, true})
  {
    check(modelReference("grass.MDX", retail) == "world/nodxt/detail/grass.m2");
    check(modelReference("grass.m2", retail) == "world/nodxt/detail/grass.m2");
  }
  using Noggit::Format::isWmoHelperGroup;
  static_assert(isWmoHelperGroup(true, 0x80002085u));
  static_assert(!isWmoHelperGroup(false, 0x80002085u));
  static_assert(!isWmoHelperGroup(true, 0x80002005u));
  static_assert(!isWmoHelperGroup(true, 0x80012085u));
  static_assert(!isWmoHelperGroup(true, 0x00002085u));
  using Noggit::Format::isPlaneOnlyGroup;
  std::vector<char> chunk(24);
  std::memcpy(chunk.data(), "LPOM", 4);
  std::uint32_t size = 16;
  std::memcpy(chunk.data() + 4, &size, 4);
  float plane[] = {0, 1, 0, -5};
  std::memcpy(chunk.data() + 8, plane, 16);
  check(isPlaneOnlyGroup(true, 0x08002080, 0, chunk));
  check(!isPlaneOnlyGroup(false, 0x08002080, 0, chunk));
  check(!isPlaneOnlyGroup(true, 0x2000, 0, chunk));
  check(!isPlaneOnlyGroup(true, 0x08002000, 0, chunk));
  check(!isPlaneOnlyGroup(true, 0x08002080, 1, chunk));
  check(!isPlaneOnlyGroup(true, 0x08002080, 0, {}));
  chunk.push_back(0);
  check(!isPlaneOnlyGroup(true, 0x08002080, 0, chunk));
  chunk.pop_back();
  plane[1] = std::numeric_limits<float>::quiet_NaN();
  std::memcpy(chunk.data() + 8, plane, 16);
  check(!isPlaneOnlyGroup(true, 0x08002080, 0, chunk));
  plane[1] = 0;
  std::memcpy(chunk.data() + 8, plane, 16);
  check(!isPlaneOnlyGroup(true, 0x08002080, 0, chunk));
  // Optional local client fixture, never bundled with the tests.
  if (argc == 2)
  {
    std::ifstream input(argv[1], std::ios::binary);
    std::vector<char> bytes{std::istreambuf_iterator<char>(input), {}};
    check(bytes.size() >= 88);
    std::uint32_t flags;
    std::memcpy(&flags, bytes.data() + 28, 4);
    unsigned batches = 0;
    for (int offset : {60, 62, 64, 66})
    {
      std::uint16_t count;
      std::memcpy(&count, bytes.data() + offset, 2);
      batches += count;
    }
    check(isPlaneOnlyGroup(true, flags, batches, {bytes.data() + 88, bytes.size() - 88}));
  }
}
