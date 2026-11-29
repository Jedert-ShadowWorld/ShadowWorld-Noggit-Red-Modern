// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <QJsonObject>

class MapView;
class SceneObject;
namespace Noggit::Scripting { class scripting_tool; }

namespace Noggit::Mapping
{
  QJsonObject terrainCommand(MapView& view, QString const& name, QJsonObject const& args);
  QJsonObject describeModel(SceneObject const& object);
  QJsonObject objectRow(MapView& view, QJsonObject const& args);
  // Accepts canonical client/project .blp paths: classic tileset/ diffuse maps as
  // well as custom terrain such as world/wmo/.../terrain/*.blp. Rejects height
  // maps (_h.blp), specular-only maps (_s.blp) and unsafe/traversal paths.
  // terrainCommand's select_texture and texture brushes also accept numeric
  // FileDataIDs; apply_brush reports the touched tiles/chunks in its response.
  bool isDiffuseTerrainPath(QString const& path);
  QJsonObject editorBrushCommand(MapView& view, Scripting::scripting_tool& panel, QString const& name, QJsonObject const& args);
}
