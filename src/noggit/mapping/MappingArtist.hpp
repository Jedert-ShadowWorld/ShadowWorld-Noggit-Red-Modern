#pragma once

#include <QJsonObject>

class MapView;

namespace Noggit::Mapping
{
  class SideView;

  // Artist workflow safety and visual-diff commands for the mapping MCP:
  //   list_dirty_changes, undo_last_action, snapshot_view, compare_view.
  // Runs on the editor thread; invalid input or editor state throws
  // std::runtime_error with a message suitable for the caller.
  QJsonObject artistCommand(MapView& view, SideView& assistant, QString const& name, QJsonObject const& args);
}
