// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/formats/WmoGroupIds.hpp>
#include <noggit/formats/WmoLiquidMesh.hpp>
#include <noggit/formats/WmoDoodads.hpp>
#include <noggit/rendering/WmoLodFrame.hpp>
#include <cstdlib>
#include <iostream>
#include <string>

static void require(bool ok) { if (!ok) std::abort(); }
static void put32(std::vector<char>& out, std::uint32_t n)
{ auto p = reinterpret_cast<char const*>(&n); out.insert(out.end(), p, p+4); }
static void chunk(std::vector<char>& out, char const* tag, std::vector<char> const& data)
{ out.insert(out.end(), tag, tag+4); put32(out, static_cast<std::uint32_t>(data.size())); out.insert(out.end(), data.begin(), data.end()); }
static std::vector<char> root(unsigned groups)
{
  std::vector<char> out, version; put32(version,17); chunk(out,"REVM",version);
  std::vector<char> header(64); std::memcpy(header.data()+4,&groups,4); chunk(out,"DHOM",header); return out;
}
static void ids(std::vector<char>& out, std::initializer_list<std::uint32_t> list)
{ std::vector<char> data; for (auto id:list) put32(data,id); chunk(out,"DIFG",data); }
static void rejects(std::vector<char> const& data)
{ bool rejected=false; try { Noggit::Format::primaryWmoGroupIds(data); } catch (std::runtime_error const&) { rejected=true; } require(rejected); }

static void checkLiquidMesh()
{
  using Noggit::Format::readWmoLiquidMesh;
  using Noggit::Format::wmoLiquidId;
  require(wmoLiquidId(1, true, false, 0) == 13 && wmoLiquidId(1, true, true, 0) == 14);
  require(wmoLiquidId(1163, true, false, 0) == 1163 && wmoLiquidId(20, false, false, 0) == 21);
  // Dalaran sewer arena group 249059 uses these high tile flags on a 36x36 grid.
  std::vector<char> pool(37 * 37 * 8 + 36 * 36);
  for (unsigned i = 0; i < 37 * 37; ++i) pool[i * 8] = static_cast<char>(157);
  for (unsigned i = 0; i < 36 * 36; ++i) pool[37 * 37 * 8 + i] = static_cast<char>(64 + 16 * (i % 4));
  auto arena = readWmoLiquidMesh(pool, 36, 36, glm::vec3(0.f), 5, true, false);
  require(arena.ranges.size() == 1 && arena.ranges[0].id == 13 && arena.indices.size() == 36 * 36 * 6);
  require(arena.depths.front() == 157.f / 255.f && arena.depths.back() == 157.f / 255.f);
  // Four tiles in one row. The second is hidden and the fourth uses magma UVs.
  std::vector<char> bytes(10 * 8 + 4);
  bytes[0] = 127;
  float height = 17.5f;
  std::memcpy(bytes.data() + 4, &height, sizeof(height));
  std::int16_t uv[2]{-255, 510};
  std::memcpy(bytes.data() + 3 * 8, uv, sizeof(uv));
  bytes[81] = 0x0f;
  bytes[83] = 2;
  glm::vec3 origin{1.f, 2.f, 3.f};
  auto mesh = readWmoLiquidMesh(bytes, 4, 1, origin, 15, false, false);
  require(mesh.ranges.size() == 2 && mesh.positions.size() == 12 && mesh.indices.size() == 18);
  require(mesh.ranges[0].id == 13 && mesh.ranges[0].count == 12);
  require(mesh.ranges[1].id == 19 && mesh.ranges[1].first == 12 && mesh.ranges[1].count == 6);
  require(mesh.positions[0] == glm::vec3(1.f, height, -2.f) && mesh.depths[0] == 127.f / 255.f);
  require(mesh.positions[4].x == 1.f + 2 * UNITSIZE && mesh.positions[2].z == -2.f - UNITSIZE);
  require(mesh.texcoords[8] == glm::vec2(-1.f, 2.f) && mesh.depths[8] == 1.f);
  auto direct = readWmoLiquidMesh(bytes, 4, 1, origin, 1163, true, false);
  require(direct.ranges.size() == 1 && direct.ranges.front().id == 1163);
  bytes.pop_back();
  require(readWmoLiquidMesh(bytes, 4, 1, origin, 15, false, false).indices.empty());
  require(readWmoLiquidMesh(bytes, 0xffffffffu, 1, origin, 15, false, false).indices.empty());
}

static void checkDoodadInstances()
{
  struct Model { unsigned fdid = 197007, ticks = 0, emitters = 6; };
  struct Group
  {
    std::vector<std::uint16_t> refs;
    std::uint32_t flags = 0;
    auto const& doodad_ref() const { return refs; }
    auto groupFlags() const { return flags; }
  };
  struct Set { int start, size; };
  std::vector<Model> models(40);
  std::vector<Group> groups(92);
  // Stratholme WMO 110153 has two MODD records shared by three MODR lists.
  for (auto i : {40, 41, 91}) groups[i].refs = {35, 36};
  groups[41].refs.push_back(35);
  groups[41].refs.push_back(65535); // invalid index
  groups[42].refs = {37, 38, 39};
  groups[43] = {{39}, 0x80002080u}; // Retail helper, also referenced by 42
  std::vector<Set> sets{{35, 2}, {36, 2}, {38, 2}, {-1, 200}};
  Noggit::Format::WmoDoodads<Model> first, second;
  first.reset(models, groups, sets, {}, true);
  second.reset(models, groups, sets, {}, true);
  auto visible = [](std::size_t) { return true; };
  std::vector<unsigned> refs;
  unsigned emitters = 0;
  first.forEachVisible(visible, [&](Model& model, std::uint16_t ref)
  {
    refs.push_back(ref);
    ++model.ticks;
    emitters += model.emitters;
  });
  require(refs == std::vector<unsigned>{35, 36} && emitters == 12);
  for (auto group : {40u, 41u, 91u})
  {
    refs.clear();
    first.forEachVisible([=](std::size_t i) { return i == group; },
      [&](Model& model, std::uint16_t ref) { require(model.ticks == 1); refs.push_back(ref); });
    require(refs == std::vector<unsigned>{35, 36});
  }
  first.forEachVisible([](std::size_t) { return false; }, [](Model&, std::uint16_t) { std::abort(); });
  refs.clear();
  second.forEach([&](Model& model, std::uint16_t ref) { require(!model.ticks); refs.push_back(ref); });
  require(refs == std::vector<unsigned>{35, 36});

  // Default plus overlapping, repeated and invalid selections, reload, helper-only links.
  std::vector<std::uint16_t> selected{1, 2, 1, 3, 80};
  groups[42].refs = {37, 38};
  for (bool retail : {true, false, true})
  {
    first.reset(models, groups, sets, selected, retail);
    refs.clear();
    first.forEach([&](Model& model, std::uint16_t ref) { require(!model.ticks); refs.push_back(ref); });
    require(refs == (retail ? std::vector<unsigned>{35, 36, 37, 38}
                            : std::vector<unsigned>{35, 36, 37, 38, 39}));
  }
  sets.clear();
  first.reset(models, groups, sets, selected, true);
  first.forEach([](Model&, std::uint16_t) { std::abort(); });
}

int main()
{
  checkLiquidMesh();
  checkDoodadInstances();
  std::vector<char> group, versionBytes; put32(versionBytes,17);
  chunk(group,"REVM",versionBytes); chunk(group,"PGOM",std::vector<char>(68));
  Noggit::Format::validateRetailWmoGroup(group);
  for (int failure=0; failure<4; ++failure)
  {
    auto broken=group;
    if (failure==0) broken.pop_back();
    if (failure==1) broken[8]=18;
    if (failure==2) broken[12]='X';
    if (failure==3) broken[16]=67;
    bool caught=false;
    try { Noggit::Format::validateRetailWmoGroup(broken); } catch (std::runtime_error const&) { caught=true; }
    require(caught);
  }
  auto data=root(2); require(Noggit::Format::primaryWmoGroupIds(data).empty());
  ids(data,{101,202,303,404,505,606});
  require(Noggit::Format::primaryWmoGroupIds(data)==std::vector<std::uint32_t>({101,202}));
  auto duplicate=data; ids(duplicate,{101,202}); rejects(duplicate);
  auto truncated=data; truncated.pop_back(); rejects(truncated);
  auto trailing=data; trailing.push_back(0); rejects(trailing);
  auto shortTable=root(2); ids(shortTable,{101}); rejects(shortTable);
  auto partialLod=root(2); ids(partialLod,{101,202,303}); rejects(partialLod);
  auto zero=root(2); ids(zero,{101,0}); rejects(zero);
  auto noGroups=root(0); ids(noGroups,{}); require(Noggit::Format::primaryWmoGroupIds(noGroups).empty());
  ids(noGroups,{1}); rejects(noGroups);
  auto badBytes=root(1); chunk(badBytes,"DIFG",{1,2,3}); rejects(badBytes);
  auto badHeader=root(1); badHeader[0]='X'; rejects(badHeader);
  auto version=root(1); version[8]=18; rejects(version);
  auto unknown=root(1); chunk(unknown,"ZZZZ",{1,2,3}); ids(unknown,{123});
  require(Noggit::Format::primaryWmoGroupIds(unknown)==std::vector<std::uint32_t>({123}));

  using Noggit::Format::readWmoGroupIds;
  auto const legacyCaps = readWmoGroupIds(data);
  require(legacyCaps[1].files[2] == 606 && legacyCaps[1].level(3) == 2);

  // Level-major with sparse IDs. Exercise the same custom GFIDs that the
  // Dalaran group 075 uses, without depending on an installed client.
  auto sparse = root(3);
  sparse[82] = 4;
  std::vector<char> caps;
  for (auto cap : {3u, 0u, 2u})
  {
    put32(caps, 0);
    put32(caps, cap | (234u << 16));
  }
  chunk(sparse, "2IGM", caps);
  ids(sparse, {11,12,13, 50000003,22,0, 50000004,0,33, 50000005,0,43});
  auto const groups = readWmoGroupIds(sparse);
  require(groups.size() == 3 && groups[0].files[3] == 50000005);
  require(groups[0].level(3) == 3 && groups[0].files[1] == 50000003);
  require(groups[1].level(1) == 0 && groups[1].files[1] == 0);
  require(groups[2].level(1) == 0 && groups[2].level(3) == 2 && groups[2].files[2] == 33);
  sparse[82] = 2;
  require(readWmoGroupIds(sparse)[0].level(3) == 1);
  chunk(sparse, "2IGM", caps);
  require(readWmoGroupIds(sparse)[0].level(3) == 0);
  auto damaged = root(1);
  ids(damaged, {123,456});
  chunk(damaged, "2IGM", {0,0,0,0});
  require(readWmoGroupIds(damaged)[0].level(3) == 0);

  using namespace Noggit::Rendering;
  for (auto mode : {"", "auto", "off", "0", "bogus"}) require(wmoLodMode(mode) == WmoLodMode::primary);
  require(wmoLodMode("distance") == WmoLodMode::distance && wmoLodMode("3") == WmoLodMode::three);
  require(wmoScreenLevel(0.f) == 0 && wmoScreenLevel(-1.f) == 0);
  require(wmoScreenLevel(256.f) == 0 && wmoScreenLevel(255.f) == 1);
  require(wmoScreenLevel(96.f) == 1 && wmoScreenLevel(95.f) == 2);
  require(wmoScreenLevel(32.f) == 2 && wmoScreenLevel(31.f) == 3);
  require(wmoScreenLevel(230.f, 0) == 0 && wmoScreenLevel(230.f, 1) == 1);
  require(wmoScreenLevel(100.f, 1) == 1 && wmoScreenLevel(100.f, 2) == 2);
  require(wmoScreenLevel(35.f, 2) == 2 && wmoScreenLevel(35.f, 3) == 3);
  require(wmoScreenLevel(10.f, 0) == 3 && wmoScreenLevel(500.f, 3) == 0);
  std::cout << "Retail WMO GFID validation passed\n";
}
