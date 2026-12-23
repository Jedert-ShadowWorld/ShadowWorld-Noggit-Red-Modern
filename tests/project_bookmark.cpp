#include <noggit/project/ProjectBookmark.hpp>

#include <QJsonDocument>
#include <limits>
#include <stdexcept>

int main()
{
  using Noggit::Project::NoggitProjectBookmarkMap;
  auto const legacy = QJsonDocument::fromJson(R"({
    "MapId": 3, "BookmarkName": "View", "CameraPitch": -6.75, "CameraYaw": 91.25,
    "Position": {"X": -8.5, "Y": 14, "Z": 2.125}
  })").object();
  auto bookmark = NoggitProjectBookmarkMap::fromJson(legacy);
  if (!bookmark.has_camera || bookmark.preview_condition != 0 || bookmark.toJson() != legacy)
    throw std::runtime_error("Legacy camera bookmark changed");

  auto incomplete = legacy;
  incomplete.remove("Position");
  auto const no_camera = NoggitProjectBookmarkMap::fromJson(incomplete);
  if (no_camera.has_camera || NoggitProjectBookmarkMap::fromJson(no_camera.toJson()).has_camera)
    throw std::runtime_error("Missing camera must use the default map view");
  incomplete = legacy;
  incomplete.insert("CameraPitch", 1.0e45);
  if (NoggitProjectBookmarkMap::fromJson(incomplete).has_camera)
    throw std::runtime_error("Out-of-range camera must use the default map view");

  constexpr auto max_id = (std::numeric_limits<unsigned>::max)();
  for (auto const id : {1u, 137865u, max_id})
  {
    bookmark.preview_condition = id;
    auto const serialized = QJsonDocument(bookmark.toJson()).toJson();
    auto const data = QJsonDocument::fromJson(serialized).object();
    auto const restored = NoggitProjectBookmarkMap::fromJson(data);
    auto expected = legacy;
    expected.insert("PreviewCondition", static_cast<double>(id));
    if (restored.preview_condition != id || restored.toJson() != expected)
      throw std::runtime_error("Camera bookmark lost its condition or transform");
  }

  auto invalid = legacy;
  for (QJsonValue const id : {QJsonValue(-1), QJsonValue(0), QJsonValue(1.5),
                              QJsonValue(max_id + 1.0), QJsonValue("19"), QJsonValue()})
  {
    invalid.insert("PreviewCondition", id);
    if (NoggitProjectBookmarkMap::fromJson(invalid).toJson() != legacy)
      throw std::runtime_error("Invalid preview condition should select the default lighting");
  }
}
