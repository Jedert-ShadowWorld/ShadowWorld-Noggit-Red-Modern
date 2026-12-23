// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/formats/wdt/RetailParticulate.hpp>

namespace MPV = Noggit::Formats::RetailParticulate;
using MPV::Tables::Bytes;

namespace
{
  void require(bool test, char const* message)
  {
    if (!test) throw std::runtime_error(message);
  }

  template<typename T>
  void put(Bytes& bytes, std::size_t offset, T value)
  {
    static_assert(sizeof(T) == 4);
    std::memcpy(&bytes.at(offset), &value, 4);
  }

  std::size_t append(Bytes& bytes, char const* tag, unsigned length)
  {
    auto const pos = bytes.size();
    bytes.resize(pos + 8 + length);
    std::reverse_copy(tag, tag + 4, bytes.data() + pos);
    put(bytes, pos + 4, length);
    return pos + 8;
  }

  std::size_t addVolume(Bytes& bytes, unsigned id)
  {
    auto const p = append(bytes, "PVMI", 4312);
    put(bytes, p + 4268, 2u);
    put(bytes, p + 4296, id);
    put(bytes, p + 4300, 1u);
    for (auto offset : {4284, 4288, 4292}) put(bytes, p + offset, 100.f);
    for (unsigned j = 0; j < 2; ++j)
    {
      auto const layer = p + j * 844;
      put(bytes, layer + 48, 0x2708bu);
      put(bytes, layer + 52, 12000u);
      put(bytes, layer + 60, 1.f);
      put(bytes, layer + 744, 0.1f);
      put(bytes, layer + 784, 60.f);
      put(bytes, layer + 788, 0.11f);
      put(bytes, layer + 804, 0.17453f);
      put(bytes, layer + 860, 1.f);
      put(bytes, layer + 868, 2058148u + j);
      put(bytes, layer + 872, 3u - j);
      put(bytes, layer + 876, 4u);
      put(bytes, layer + 880, 4u);
      put(bytes, layer + 884, 16u);
      put(bytes, layer + 888, 12.f);
    }
    auto const plane = append(bytes, "PVPD", 16);
    put(bytes, plane, 1.f);
    put(bytes, plane + 12, -50.f);
    append(bytes, "PVBD", 64);
    return p;
  }
}

int main()
{
  Bytes data;
  auto const version = append(data, "MVER", 4);
  put(data, version, 3u);
  auto const first = addVolume(data, 1536);
  addVolume(data, 1692);
  addVolume(data, 9000);
  MPV::Conditions const map{{1536, 146319}, {1692, 0}};
  auto const volumes = MPV::parse(data, map);
  require(volumes.size() == 2, "Unmapped volume must be skipped");
  auto const& pollen = volumes.at(0);
  require(pollen.layers.size() == 2 && pollen.layers[1].blend == 2, "PVMI layer stride");
  auto const& firstLayer = pollen.layers[0];
  require(firstLayer.texture == 2058148 && firstLayer.count == 12000 && firstLayer.size == 60.f
          && firstLayer.velocity.z == 0.1f && firstLayer.dimensions.x == 0.11f && firstLayer.blend == 3,
          "Differentiate the layer header, animation and texture fields");
  require(firstLayer.columns == 4 && firstLayer.rows == 4 && firstLayer.frames == 16 && firstLayer.fps == 12.f,
          "Atlas layout");
  require(firstLayer.rotation.x == 0.17453f && firstLayer.rotation.z == 1.f, "Random initial rotation and spin");
  glm::vec3 const inside(70.f, 50.f, 50.f);
  require(!pollen.intersects(inside, 30.f, 0) && !pollen.intersects(inside, 30.f, 145649), "Wrong phase");
  require(pollen.intersects(inside, 30.f, 146319), "Matching phase");
  require(volumes[1].intersects(inside, 0.f, 145649), "Unconditional volume");
  require(!pollen.intersects({19.f, 50.f, 50.f}, 30.f, 146319), "Outside clipping plane");
  require(pollen.intersects({20.f, 50.f, 50.f}, 30.f, 146319), "Moving group touches plane");
  require(!pollen.intersects({70.f, 50.f, 131.f}, 30.f, 146319), "Outside height range");

  auto reject = [&](std::size_t pos, unsigned value)
  {
    auto bad = data;
    put(bad, pos, value);
    try { MPV::parse(bad, map); }
    catch (std::runtime_error const&) { return; }
    throw std::runtime_error("Malformed volume accepted");
  };
  reject(version, 4);
  reject(first + 4268, 6);
  reject(first + 4300, 2);
  reject(first + 52, 0xffffffffu);
  reject(first + 884, 17);
  reject(first + 784, 0x7fc00000u);
  reject(first - 4, 0xffffffffu);
}
