#include <noggit/MapHeaders.h>
#include <noggit/formats/RetailWorldTables.hpp>
#include <noggit/formats/wdt/RetailMapLights.hpp>
#include <noggit/rendering/MapLightSelection.hpp>
#include <noggit/rendering/MapLightGrid.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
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
  glm::mat4 const perspective = glm::perspective(glm::radians(90.f), 1.f, 1.f, 1000.f);
  Grid::Projection const projection(perspective);
  auto nearTile = projection.bounds({-7.f, 4.f, -10.f}, .05f);
  auto distantTile = projection.bounds({70.f, -40.f, -100.f}, .5f);
  require(nearTile && distantTile && nearTile->last.x < distantTile->first.x,
          "A visible distant pool must have its own screen region away from crowded foreground lights.");
  std::array<Grid::Bucket, Grid::Cells> buckets;
  auto offer = [&](Grid::Bounds bounds, Grid::Candidate point)
  {
    for (int y = bounds.first.y; y <= bounds.last.y; ++y)
      for (int x = bounds.first.x; x <= bounds.last.x; ++x)
        buckets[y * Grid::Columns + x].offer(point);
  };
  for (unsigned id = 1; id <= 50; ++id) offer(*nearTile, {id, id, static_cast<float>(id)});
  offer(*distantTile, {0, 0, .1f});
  auto const& farBucket = buckets[distantTile->first.y * Grid::Columns + distantTile->first.x];
  require(farBucket.count == 1 && farBucket.points[0].id == 0,
          "Foreground lights must not evict the distant emitter at ID zero.");
  offer(*nearTile, {91, 91, std::numeric_limits<float>::infinity()});
  auto const& nearBucket = buckets[nearTile->first.y * Grid::Columns + nearTile->first.x];
  require(nearBucket.count == Grid::Capacity
          && std::ranges::any_of(nearBucket.points, [](auto const& point) { return point.id == 91; }),
          "A selected emitter must be previewed in a saturated region.");
  auto const looseCounts = Grid::counts(buckets);
  require(looseCounts[nearTile->first.y * Grid::Columns + nearTile->first.x] == Grid::Capacity,
          "An isolated busy region must borrow capacity from empty parts of the frame.");
  for (auto& bucket : buckets) bucket.count = Grid::Capacity;
  auto const fullCounts = Grid::counts(buckets);
  require(std::ranges::all_of(fullCounts, [](int n) { return n == Grid::Guaranteed; }),
          "When all regions are saturated each must keep its guaranteed share.");
  require(Grid::mouseCell({100.f, 200.f}, {1600.f, 800.f}, {2000.f, 1000.f}).y == 2,
          "A mouse on a horizontal tile edge at 125% display scale must pick the actual framebuffer pixel.");
  auto crossingEye = projection.bounds({0.f, 0.f, -.5f}, 1.f);
  require(crossingEye && crossingEye->first == glm::ivec2(0,0)
          && crossingEye->last == glm::ivec2(Grid::Columns - 1, Grid::Rows - 1)
          && !projection.bounds({0.f, 0.f, 5.f}, 1.f),
          "Spheres straddling the eye plane must cover the frame; spheres entirely behind it must be skipped.");

  namespace Pick = Noggit::Rendering::MapLightSelection;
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
