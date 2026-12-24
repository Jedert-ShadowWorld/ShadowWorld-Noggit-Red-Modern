// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/rendering/FarObjectLod.hpp>
#include <limits>

namespace Lod = Noggit::Rendering::FarObjectLod;
using Bytes = Noggit::Formats::ADT::RetailObjectTables::Bytes;

namespace
{
  void chunk(Bytes& file, char const* name, Bytes const& data)
  {
    auto const size = static_cast<std::uint32_t>(data.size());
    file.insert(file.end(), name, name + 4);
    auto const at = file.size();
    file.resize(at + 4);
    std::memcpy(file.data() + at, &size, 4);
    file.insert(file.end(), data.begin(), data.end());
  }

  template<class T>
  void add(Bytes& data, T value)
  {
    auto const at = data.size();
    data.resize(at + sizeof(value));
    std::memcpy(data.data() + at, &value, sizeof(value));
  }
}

int main()
{
  Bytes file, objects, bounds;
  // Tower, 39_11. The native OBJ1 has no MLFD and its ground-level pivot is
  // displaced from the centre of its MLMX bounding box.
  add(objects, 5733776u);
  add(objects, 64478160u);
  for (auto v : {21103.666f, 66.916f, 6049.966f, 0.f, 178.f, 0.f}) add(objects, v);
  add(objects, 140u);
  add(objects, 1024u << 16);
  for (auto v : {10996.549f, -4063.348f, 66.181f, 11036.624f, -4017.176f, 185.577f, 119.396f})
    add(bounds, v);
  chunk(file, "DMLM", objects);
  chunk(file, "XMLM", bounds);
  auto rows = Lod::read(file);
  if (rows.size() != 1 || !rows.front().wmo || rows.front().uid != 64478160u) return 1;
  auto const tower = rows.front();
  if (glm::distance(tower.low, glm::vec3(21083.843f, 66.181f, 6030.043f)) > .01f ||
      glm::distance(tower.high, glm::vec3(21130.015f, 185.577f, 6070.118f)) > .01f ||
      tower.scale != 1.f || glm::vec3(tower.transform()[3]) != tower.position) return 2;
  glm::vec3 const camera(21636.93f, 54.45f, 8014.25f);
  if (!tower.priority(camera, 1.96f, 4800.f, false) || tower.priority(camera, 1.96f, 1200.f, true)) return 3;
  auto const centre = .5f * (tower.low + tower.high);
  auto const eye = centre + glm::vec3(0.f, 0.f, 3750.f);
  if (tower.priority(eye, 2.f, 4800.f, false) || !tower.priority(eye, 2.f, 4800.f, true)) return 4;

  // MLDD stores the scale in the low word. A zero scale is invisible,
  // not a reference to a model at its default size.
  objects.resize(32);
  add(objects, 0x00400200u);
  chunk(file, "DDLM", objects);
  chunk(file, "XDLM", bounds);
  rows = Lod::read(file);
  if (rows.size() != 2 || rows.front().wmo || rows.front().scale != .5f) return 5;
  objects[33] = 0;
  file.clear();
  chunk(file, "DDLM", objects);
  chunk(file, "XDLM", bounds);
  if (!Lod::read(file).empty()) return 6;

  file.clear();
  objects[33] = 2;
  chunk(file, "DDLM", objects);
  try { (void)Lod::read(file); return 7; } catch (std::runtime_error const&) {}
  auto const invalid = std::numeric_limits<float>::quiet_NaN();
  std::memcpy(bounds.data(), &invalid, 4);
  chunk(file, "XDLM", bounds);
  if (!Lod::read(file).empty()) return 8;
  file.pop_back();
  try { (void)Lod::read(file); return 9; } catch (std::runtime_error const&) {}

  Lod::MeshBudget budget;
  if (!budget.admit(5947463, 2) || !budget.admit(5733776, 2) ||
      budget.admit(5947453, 2) || !budget.admit(5733776, 2)) return 10;
  budget.selected.clear();
  if (!budget.admit(5947453, 2)) return 11;
  return 0;
}
