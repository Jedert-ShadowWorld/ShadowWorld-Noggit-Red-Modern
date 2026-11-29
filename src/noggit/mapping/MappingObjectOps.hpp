// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <QJsonObject>

class MapView;

namespace Noggit::Mapping
{
  // Object operation tools for the mapping MCP endpoint. Both tools are
  // two-phase: they preview unless args["preview"] is false, and the MCP
  // endpoint owns the operation_id handshake and re-dispatches the stored
  // preview arguments with preview=false for the apply step.
  //
  //   replace_models  swap 1-128 loaded instances to one client .m2/.wmo asset
  //                   at their exact placement transforms in a single undo step
  //                   (eOBJECTS_ADDED | eOBJECTS_REMOVED).
  //   scatter_models  deterministic std::mt19937 rejection scatter of one .m2
  //                   over resident terrain, snapped to the ground and filtered
  //                   by max slope, holes and water, in a single undo step
  //                   (eOBJECTS_ADDED).
  //
  // Both tools return the planned/affected tiles and per-object placements so
  // the caller can inspect the preview before applying it.
  QJsonObject objectOpsCommand(MapView& view, QString const& name, QJsonObject const& args);
}
