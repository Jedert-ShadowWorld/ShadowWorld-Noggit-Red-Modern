#include <noggit/MapHeaders.h>
#include <noggit/formats/RetailWorldTables.hpp>
#include <noggit/formats/wdt/RetailMapLights.hpp>
#include <noggit/formats/WmoLights.hpp>
#include <noggit/rendering/MapLightSelection.hpp>
#include <noggit/rendering/MapLightGrid.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace Lights = Noggit::Formats::RetailMapLights;
namespace Tables = Noggit::Formats::RetailWorldTables;
using Lights::Bytes;

namespace
{
  void require(bool condition, char const* message)
  {
    if (!condition)
      throw std::runtime_error(message);
  }

  template<class F>
  void requireFailure(F action, char const* message)
  {
    try
    {
      action();
    }
    catch (std::runtime_error const&)
    {
      return;
    }
    throw std::runtime_error(message);
  }

  void appendChunk(Bytes& bytes, std::string_view tag, Bytes const& payload)
  {
    auto const offset = bytes.size();
    bytes.insert(bytes.end(), tag.rbegin(), tag.rend());
    auto const size = static_cast<std::uint32_t>(payload.size());
    bytes.resize(offset + 8);
    std::memcpy(bytes.data() + offset + 4, &size, 4);
    bytes.insert(bytes.end(), payload.begin(), payload.end());
  }

  Bytes pointRecord(std::uint32_t id)
  {
    Bytes record(56);
    std::memcpy(record.data(), &id, sizeof(id));
    constexpr unsigned char bgra[] = {17, 34, 51, 68};
    std::memcpy(record.data() + 4, bgra, sizeof(bgra));
    constexpr float transform[] = {256.f, 512.f, 42.f, 10.f, 20.f, 3.f, 0.2f, 0.4f, 0.6f};
    std::memcpy(record.data() + 8, transform, sizeof(transform));
    constexpr std::uint16_t other[] = {31, 31, 0, 9, 1, 0x3800};
    std::memcpy(record.data() + 44, other, sizeof(other));
    return record;
  }
}

int main()
try
{
  auto record = pointRecord(0);
  auto const second = pointRecord(19);
  record.insert(record.end(), second.begin(), second.end());

  Bytes original;
  appendChunk(original, "MVER", {20, 0, 0, 0});
  appendChunk(original, "TEST", {'o', 'p', 'a', 'q', 'u', 'e'});
  appendChunk(original, "MPL3", record);
  Bytes spot(64, 0x57);
  std::uint32_t const spotId = 400;
  std::memcpy(spot.data(), &spotId, sizeof(spotId));
  appendChunk(original, "MSLT", spot);
  appendChunk(original, "MLTA", Bytes(12, 0x44));

  auto points = Lights::parse(original);
  require(points.size() == 2 && points.front().id == 0 && points.back().id == 19, "Original IDs including zero must load.");
  require(points.front().color == std::array<std::uint8_t, 4>{51, 34, 17, 68}, "Point color must convert BGRA to RGBA.");
  require(points.front().position == glm::vec3{ZEROPOINT - 512.f, 42.f, ZEROPOINT - 256.f}, "Unexpected native to editor coordinate transform.");
  require(Lights::update(original, points) == original, "An unchanged file must round trip byte for byte.");
  require(Lights::changes(original, points).empty(), "Unchanged lights must have no pending changes.");
  require(Lights::spotCount(original) == 1 && Lights::nextPointId(original) == 401, "New IDs must avoid spot light IDs.");

  points.front().position = {1000.f, 35.f, 17000.f};
  points.front().color = {12, 13, 14, 15};
  points.pop_back();
  auto added = points.front();
  added.id = Lights::nextPointId(original);
  added.intensity = 7.f;
  points.push_back(added);
  auto const pending = Lights::changes(original, points);
  require(pending.added == 1 && pending.updated == 1 && pending.removed == 1,
          "Pending changes must separate added, edited and removed IDs including original ID zero.");
  auto const edited = Lights::update(original, points);
  auto const reloaded = Lights::parse(edited);
  require(reloaded.size() == 2 && reloaded.front().id == 0 && reloaded.back().id == 401, "Add and delete must persist stable IDs.");
  require(reloaded.front().position == points.front().position && reloaded.front().tileX == 1
          && reloaded.front().tileY == 31, "Moving a point must recompute the serialized tile.");
  require(reloaded.front().color == points.front().color && reloaded.back().intensity == added.intensity,
          "Edited color and new light intensity must persist.");
  require(Lights::changes(edited, reloaded).empty(), "A reloaded save must be clean after coordinate normalization.");

  auto const pointChunk = Tables::chunks(original)[2];
  auto const start = pointChunk.payload;
  require(std::equal(original.begin(), original.begin() + start, edited.begin()), "Unrelated chunks before MPL3 must be preserved.");
  require(std::equal(original.begin() + start + pointChunk.size, original.end(), edited.begin() + start + pointChunk.size),
          "Spot lights, animation records and remaining chunks must be preserved.");
  require(std::equal(original.begin() + start + 32, original.begin() + start + 44, edited.begin() + start + 32),
          "Existing rotation must be preserved.");
  require(std::equal(original.begin() + start + 48, original.begin() + start + 56, edited.begin() + start + 48),
          "Existing animation, texture references and light scale must be preserved.");
  require(Tables::read(edited, start + 56 + 48) == 0xffffffffu, "A new light must have no animation or texture reference.");
  require(Lights::parse(Lights::update(original, {})).empty(), "Deleting all points must leave an empty point list.");

  auto bad = original;
  bad.pop_back();
  requireFailure([&] { Lights::parse(bad); }, "Truncated chunks must be rejected.");
  bad = original;
  appendChunk(bad, "MVER", {20, 0, 0, 0});
  requireFailure([&] { Lights::parse(bad); }, "Duplicate version chunks must be rejected.");
  bad = original;
  bad[4] = 8;
  requireFailure([&] { Lights::parse(bad); }, "An invalid version payload size must be rejected.");
  bad = original;
  appendChunk(bad, "MPL3", {});
  requireFailure([&] { Lights::parse(bad); }, "Duplicate point chunks must be rejected.");
  points.back().id = points.front().id;
  requireFailure([&] { Lights::update(original, points); }, "Duplicate edited IDs must be rejected.");
  requireFailure([&] { Lights::changes(original, points); }, "Pending changes must reject duplicate draft IDs.");
  points.back().id = spotId;
  requireFailure([&] { Lights::update(original, points); }, "New IDs must not collide with spot lights.");
  points.back().id = 401;
  points.back().attenuationStart = 25.f;
  requireFailure([&] { Lights::update(original, points); }, "Reversed attenuation must be rejected.");

  namespace Grid = Noggit::Rendering::MapLightGrid;
  {
    using namespace Noggit::Format;
    Bytes mask(156);
    std::memcpy(mask.data(), "BLP2", 4);
    mask[8] = 2; mask[12] = mask[16] = 4;
    mask[20] = char(148); mask[84] = 8;
    mask[148] = mask[149] = char(255);
    mask[153] = mask[154] = 0x14; // black at the centre, white elsewhere
    require(wmoCookieProfile(mask) == glm::vec3(0,1,1), "A dark cookie centre must mask the projector axis.");
    mask.pop_back();
    require(wmoCookieProfile(mask) == glm::vec3(1), "A truncated cookie must retain the ordinary cone.");
    Bytes mnld(2 * 0xb8);
    auto field = [&](std::size_t offset, auto value) { std::memcpy(mnld.data()+offset, &value, sizeof(value)); };
    field(0, 1u); field(4, 77u); field(8, 1u); field(12, 3u);
    field(16, 0xffc04020u); field(20, 1.f); field(24, 2.f); field(28, 3.f);
    field(44, 1.f); field(48, 10.f); field(52, 2.f);
    field(60, 2.f); field(64, 5.f);
    field(124, 3.f); field(128, 1.f); field(132, 2.f);
    field(0xb8 + 48, 5.f); field(0xb8 + 52, 1.f);
    auto const lights = readWmoLights(mnld);
    require(lights.size() == 2 && lights[0].point.id == 77 &&
            lights[0].point.position == glm::vec3(1,3,-2) &&
            lights[0].point.color == std::array<std::uint8_t,4>{192,64,32,255},
            "MNLD position or BGRA colour did not reach the editor coordinate system.");
    std::array<std::uint16_t, 2> const sets{2,3};
    require(lights[0].active(sets) && !lights[0].active({}) && lights[1].active({}) && !lights[1].shaped(),
            "MNLD placement selection must retain global lights and all active doodad sets.");
    auto transform = glm::translate(glm::mat4(1.f), glm::vec3(10,20,30));
    transform = glm::rotate(transform, glm::radians(90.f), glm::vec3(1,0,0));
    auto const cone = lights[0].placed(glm::scale(transform, glm::vec3(2.f)), 2.f);
    auto const shape = cone.shape();
    require(cone.shaped() && cone.radius() == 10.f && cone.point.attenuationEnd == 20.f &&
            glm::distance(cone.point.position, glm::vec3(12,24,36)) < .00001f &&
            glm::distance(glm::vec3(shape[0]), glm::vec3(0,0,1)) < .00001f &&
            std::abs(shape[0].w - std::cos(1.f)) < .00001f && std::abs(shape[1].w - std::cos(.5f)) < .00001f &&
            shape[2] == glm::vec4(2,4,10,3),
            "MNLD cone, colour ramp and attenuation must follow the WMO instance exactly once.");
    field(56, 0xff0000ffu);
    field(0xb8 + 52, std::numeric_limits<float>::quiet_NaN());
    auto const valid = readWmoLights(mnld);
    require(valid.size() == 1 && valid.front().radius() == 10.f &&
            glm::vec3(valid.front().shape()[1]) == glm::vec3(0,0,2),
            "A coloured outer ramp retains full radius, while invalid emitters are ignored.");
    mnld.pop_back();
    require(readWmoLights(mnld).empty(), "An incomplete MNLD table must not be reinterpreted as lights.");
    require(usesWmoDoodadLight(0x3c) && !usesWmoDoodadLight(0x1e) && !usesWmoDoodadLight(0),
            "Only explicit MODD colour and direct overrides should replace outdoor lighting.");
    auto const petals = wmoDoodadDirect(glm::vec3(50,2,2)/255.f, glm::vec3(113,7,7)*(.14f/255.f));
    require(glm::distance(petals, glm::vec3(112,4.48f,4.48f)/255.f) < .00001f &&
            wmoDoodadDirect(glm::vec3(0), glm::vec3(2,1,1)) == glm::vec3(1,.5f,.5f),
            "Interior MODD hue and high-intensity MOLT normalization must be preserved.");
  }
  {
    Grid::Layout layout;
    for (unsigned id = 0; id < Grid::Slots; ++id)
      layout.sources.push_back({id, id, 1.f, {{0, 0}, {1, 0}}, true, true});
    layout.build(true);
    require(layout.sources.size() == Grid::Slots/4 && layout.cells[1].size() == layout.sources.size(),
            "Shared cone metadata must not overwrite point lights in the bounded UBO.");
  }
  glm::mat4 const perspective = glm::perspective(glm::radians(90.f), 1.f, 1.f, 1000.f);
  Grid::Projection const projection(perspective);
  auto nearTile = projection.bounds({-7.f, 4.f, -10.f}, .05f);
  auto distantTile = projection.bounds({70.f, -40.f, -100.f}, .5f);
  require(nearTile && distantTile && nearTile->last.x < distantTile->first.x,
          "A visible distant pool must have its own screen region away from crowded foreground lights.");
  for (bool bounded : {false, true})
  {
    Grid::Layout layout;
    for (unsigned id = 1; id <= 500; ++id)
      layout.sources.push_back({id, id, float(id), {{0, 0}, {0, 0}}});
    layout.sources.push_back({0, 0, .1f, {{0, 0}, {1, 0}}});
    layout.sources.push_back({501, 501, std::numeric_limits<float>::infinity(), {{0, 0}, {1, 0}}});
    layout.build(bounded);
    require(layout.sources.size() == (bounded ? Grid::Slots - 1 : 502),
            "Only the legacy path may discard complete emitters.");
    require(layout.cells[1].size() == (bounded ? 1 : 2), "No partial coverage on the sparse side.");
    for (auto i : layout.cells[1])
      require(std::ranges::find(layout.cells[0], i) != layout.cells[0].end(), "A shared light must cover both cells.");
    require(!bounded || layout.sources.front().id == 501, "Selection wins on overflow.");
  }
  {
    Grid::Layout layout;
    layout.sources = {{0, 0, 1.f, {{1, 0}, {2, 0}, 3, 5}},
                      {1, 1, 2.f, {{2, 0}, {2, 0}, 5, 6}}};
    layout.build(false);
    int constexpr header = Grid::Cells * Grid::Slices;
    // Appended cone metadata must not change point addresses or be overwritten by links.
    std::vector<glm::vec4> data(header + 4 + 3);
    data[header + 6] = glm::vec4(1,2,3,4);
    layout.appendClusters(data);
    require(data[header + 6] == glm::vec4(1,2,3,4), "SSBO depth links overlapped WMO light data.");
    auto links = [&](int x, int z)
    {
      glm::ivec2 range(data[x * Grid::Slices + z]);
      std::vector<int> result;
      for (int i = range.x; i < range.x + range.y; ++i)
        result.push_back(int(data.at(i / 4)[i % 4]) - header);
      return result;
    };
    require(links(1, 2).empty() && links(1, 3) == std::vector<int>{0}
            && links(1, 5) == std::vector<int>{0} && links(2, 5) == std::vector<int>{0, 2}
            && links(2, 6) == std::vector<int>{2} && links(2, 7).empty(),
            "Depth bins must preserve both endpoints and all shared emitters.");
    require(Grid::slice(-1.f) == 0 && Grid::slice(100000.f) == Grid::Slices - 1,
            "Out-of-range depth must map into the first or last slice.");
  }
  require(Grid::mouseCell({100.f, 200.f}, {1600.f, 800.f}, {2000.f, 1000.f}).y == 2,
          "A mouse on a horizontal tile edge at 125% display scale must pick the actual framebuffer pixel.");
  auto crossingEye = projection.bounds({0.f, 0.f, -.5f}, 1.f);
  require(crossingEye && crossingEye->first == glm::ivec2(0,0)
          && crossingEye->last == glm::ivec2(Grid::Columns - 1, Grid::Rows - 1)
          && !projection.bounds({0.f, 0.f, 5.f}, 1.f),
          "Spheres straddling the eye plane must cover the frame; spheres entirely behind it must be skipped.");

  namespace Pick = Noggit::Rendering::MapLightSelection;
  require(!Pick::showRadius(0, false, {}, {}) && Pick::showRadius(0, false, 0, 1)
          && Pick::showRadius(1, false, 0, 1) && !Pick::showRadius(2, false, 0, 1)
          && Pick::showRadius(0, false, 0, 0) && Pick::showRadius(2, true, {}, {}),
          "Radii must follow selection and hover without filtering markers.");
  Lights::PointLight purple;
  purple.id = 0;
  purple.position = {0.f, 2.f, 0.f};
  purple.color = {176, 31, 253, 0};
  purple.attenuationStart = 1.45f;
  purple.attenuationEnd = 12.f;
  purple.intensity = 1.333f;
  auto below = purple;
  below.id = 433;
  below.position.y = -1.f;
  below.intensity = 100.f;
  auto distant = purple;
  distant.id = 434;
  distant.position.x = 40.f;
  distant.intensity = 100.f;
  std::vector<Lights::PointLight> preview{purple, below, distant};
  require(Pick::contributorAt(preview, glm::vec3(0.f)) == 0,
          "A ground click must choose the visible purple contributor, including ID zero, not a source below terrain or outside its radius.");
  require(!Pick::contributorAt(preview, {20.f, 0.f, 0.f}),
          "Unlit terrain must not produce a light hit.");
  require(Pick::contributorAt(preview, glm::vec3(0.f), {0.f, -1.f, 0.f}) == 433,
          "Picking must use the clicked surface normal rather than camera distance.");
  {
    // Both points lie inside the full-intensity radius. A grazing light
    // contributes 1^2 * .5, more energy than the overhead .6^2 * 1.
    auto overhead = purple;
    overhead.position = {0.f, 1.f, 0.f};
    overhead.intensity = .6f;
    auto grazing = overhead;
    grazing.id = 435;
    grazing.position = {std::sqrt(.75f), .5f, 0.f};
    grazing.intensity = 1.f;
    std::array const pair{overhead, grazing};
    require(Pick::contributorAt(pair, glm::vec3(0.f)) == grazing.id,
            "Ground light picking must follow the energy used by the fragment shader.");
  }
  distant.position = {0.f, 1.f, 0.f};
  preview.push_back(distant);
  require(Pick::contributorAt(std::span(preview).first(3), glm::vec3(0.f)) == 0,
          "A stronger source outside the preview set must not steal a ground click.");
  preview[0].intensity = std::numeric_limits<float>::quiet_NaN();
  require(!Pick::contributorAt(std::span(preview).first(1), glm::vec3(0.f)),
          "Invalid point data must not create a selectable contribution.");

  purple.position = {0.f, 0.f, 0.f};
  preview = {purple};
  require(Pick::handleAt(preview, glm::mat4(1.f), {50.f, 50.f}, {100.f, 100.f}) == 0,
          "A center handle must be selectable without a terrain intersection.");
  require(!Pick::handleAt(preview, glm::mat4(1.f), {65.f, 50.f}, {100.f, 100.f}),
          "Center handles must stay independent of attenuation radius.");
  preview[0].position.z = 0.5f;
  require(!Pick::handleAt(preview, glm::mat4(1.f), {50.f, 50.f}, {100.f, 100.f}, glm::vec3(0.f)),
          "Terrain in front of a center handle must occlude that handle.");
  preview[0].position.z = 2.f;
  require(!Pick::handleAt(preview, glm::mat4(1.f), {50.f, 50.f}, {100.f, 100.f}),
          "Handles outside the clip volume must not be selectable.");
  require(!Pick::handleAt({}, glm::mat4(1.f), {50.f, 50.f}, {100.f, 100.f}),
          "An empty sky click must not reuse an old terrain position.");
  preview[0].position = {0.f, 0.05f, 0.f};
  require(!Pick::pickAt(preview, {}, glm::mat4(1.f), {50.f, 50.f}, {100.f, 100.f}, {}),
          "Hidden handles (zero alpha or draw-current-only) must not steal a click from the surface or sky.");
  require(Pick::pickAt(preview, {}, glm::mat4(1.f), {50.f, 50.f}, {100.f, 100.f}, glm::vec3(0.f)) == 0,
          "Hiding center handles must still allow selecting a visible pool on the clicked terrain.");
  preview[0].position = glm::vec3(0.f);
  preview[0].attenuationEnd = .5f;
  require(Pick::pickAt({}, preview, glm::mat4(1.f), {68.f, 50.f}, {100.f, 100.f}, {}) == 0,
          "Clicking an emitter volume outside its center must select its ID.");
  require(!Pick::pickAt({}, preview, glm::mat4(1.f), {82.f, 50.f}, {100.f, 100.f}, {}),
          "Empty space beyond the visible sphere must not select a light.");
  require(!Pick::pickAt({}, preview, glm::mat4(1.f), {68.f, 50.f}, {100.f, 100.f}, glm::vec3(.36f, 0.f, -.8f)),
          "A visible terrain surface must occlude the sphere behind it.");
  preview[0].attenuationEnd = 2.f;
  require(!Pick::pickAt({}, preview, glm::mat4(1.f), {68.f, 50.f}, {100.f, 100.f}, {}),
          "An emitter surrounding the camera must not capture every sky click.");
  return 0;
}
catch (std::exception const& exception)
{
  std::cerr << exception.what() << '\n';
  return 1;
}
