#pragma once

#include <QJsonObject>
#include <glm/vec3.hpp>

#include <cmath>
#include <limits>
#include <string>

namespace Noggit::Project
{
  struct NoggitProjectBookmarkMap
  {
    int map_id = 0;
    std::string name;
    glm::vec3 position{0.0f};
    float camera_yaw = 0.0f;
    float camera_pitch = 0.0f;
    unsigned preview_condition = 0;
    bool has_camera = true;

    QJsonObject toJson() const
    {
      QJsonObject bookmark{{"MapId", map_id}, {"BookmarkName", QString::fromStdString(name)}};
      if (has_camera)
      {
        bookmark.insert("CameraPitch", camera_pitch);
        bookmark.insert("CameraYaw", camera_yaw);
        bookmark.insert("Position", QJsonObject{{"X", position.x}, {"Y", position.y}, {"Z", position.z}});
      }
      if (preview_condition)
        bookmark.insert("PreviewCondition", static_cast<double>(preview_condition));
      return bookmark;
    }

    static NoggitProjectBookmarkMap fromJson(QJsonObject const& data)
    {
      NoggitProjectBookmarkMap bookmark{};
      bookmark.map_id = data.value("MapId").toInt();
      bookmark.name = data.value("BookmarkName").toString().toStdString();
      auto const position = data.value("Position").toObject();
      auto const x = position.value("X");
      auto const y = position.value("Y");
      auto const z = position.value("Z");
      auto const pitch = data.value("CameraPitch");
      auto const yaw = data.value("CameraYaw");
      auto const valid = [](QJsonValue const& value)
      {
        return value.isDouble() && std::abs(value.toDouble()) <= (std::numeric_limits<float>::max)();
      };
      bookmark.has_camera = valid(x) && valid(y) && valid(z) && valid(pitch) && valid(yaw);
      if (bookmark.has_camera)
      {
        bookmark.position = glm::vec3(x.toDouble(), y.toDouble(), z.toDouble());
        bookmark.camera_pitch = static_cast<float>(pitch.toDouble());
        bookmark.camera_yaw = static_cast<float>(yaw.toDouble());
      }

      // QJsonValue::toInt() cannot represent the full unsigned PlayerCondition ID range.
      double const id = data.value("PreviewCondition").toDouble();
      if (id > 0 && id <= (std::numeric_limits<unsigned>::max)() && std::trunc(id) == id)
        bookmark.preview_condition = static_cast<unsigned>(id);
      return bookmark;
    }
  };
}
