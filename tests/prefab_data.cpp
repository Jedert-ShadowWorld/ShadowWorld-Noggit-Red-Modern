// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/ui/PrefabData.hpp>

#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
  using namespace Noggit::Ui::Prefabs;

  void require(bool ok, char const* message)
  {
    if (!ok) throw std::runtime_error(message);
  }

  Part makePart(bool wmo)
  {
    Part part;
    part.wmo = wmo;
    part.id = wmo ? 700 : 701;
    part.path = wmo ? "world/house.wmo" : "world/lamp.m2";
    part.offset = {2.2f, -4.f, 5.f};
    part.angles = {40.f, -25.f, 67.f};
    part.scale = .25f;
    if (wmo) part.state = {0x80, 3, 4, {}};
    auto& source = part.state.source.emplace();
    source.lodKnown = true;
    for (bool lod : {false, true})
    {
      auto& row = lod ? source.lod.emplace() : source.primary;
      row.wmo = wmo;
      row.record.resize(wmo ? (lod ? 40 : 64) : 36);
      Transfer::store(row.record, 0, part.id);
      Transfer::store(row.record, 4, wmo ? 453u : 454u);
      if (wmo)
      {
        row.sets = {4, 15, 144};
        Transfer::store(row.record, lod ? 32 : 56, 0x80u);
      }
      if (lod)
      {
        row.byte = 17;
        row.levels = 5;
        if (!wmo)
        {
          row.lod = 19;
          row.definition = Transfer::Bytes(32, 44);
        }
      }
    }
    return part;
  }

  template<class Change>
  void rejects(Prefab invalid, Change change, char const* message)
  {
    change(invalid);
    try { decode(encode(invalid)); }
    catch (std::runtime_error const&) { return; }
    throw std::runtime_error(message);
  }
}

int main()
try
{
  Prefab const original{"House and lamp", {makePart(false), makePart(true)}};
  auto const copy = decode(encode(original));
  require(copy.name == original.name && copy.parts.size() == 2, "Prefab header changed");
  for (std::size_t i = 0; i < copy.parts.size(); ++i)
  {
    auto const& part = copy.parts[i];
    auto const& input = original.parts[i];
    require(part.id == input.id && part.path == input.path && part.wmo == input.wmo, "Wrong model");
    require(part.offset == input.offset && part.angles == input.angles && part.scale == input.scale,
            "Relative transform changed");
    require(part.state.flags == input.state.flags && part.state.nameSet == input.state.nameSet &&
            part.state.doodadSet == input.state.doodadSet, "WMO placement flags or sets changed");
    auto expected = *input.state.source;
    Transfer::store(expected.primary.record, 4, 0u);
    Transfer::store(expected.lod->record, 4, 0u);
    require(part.state.source == expected, "Source UID leaked or OBJ0/OBJ1 metadata changed");
  }
  auto const rotated = rotateOffset({1.f, 3.f, 0.f}, 90.f);
  require(std::abs(rotated.x) < .0001f && rotated.y == 3.f && std::abs(rotated.z + 1.f) < .0001f,
          "Yaw must rotate around the vertical pivot");
  rejects(original, [](Prefab& p) { p.parts[1].id = 701; }, "Accepted mismatched FileDataID");
  rejects(original, [](Prefab& p) { p.parts[1].path = "../abc.wmo"; }, "Accepted path traversal");
  rejects(original, [](Prefab& p) { p.parts[1].scale = 0; }, "Accepted zero scale");
  rejects(original, [](Prefab& p) { p.parts[0].state.source->lodKnown = false; }, "Accepted unknown LOD");
}
catch (std::exception const& error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
