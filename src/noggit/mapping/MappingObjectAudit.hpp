// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <QJsonObject>
#include <QString>

class MapView;

namespace Noggit::Mapping
{
  // Read-only object audit tools for the mapping MCP endpoint. No command here
  // starts an undo action, edits a placement or saves anything.
  //
  //   scan_objects
  //
  // Walks the deduplicated placements of 1-16 resident ADTs and samples the
  // terrain height under every pivot. A placement is reported as floating when
  // its pivot is more than floating_threshold (default 0.5) world units above
  // the sampled ground, sunk when it is more than |sunk_threshold| (default
  // 2.0) units below it, loading_failed when its M2/WMO asset failed to load
  // and obj0_only when its Retail placement source carries no OBJ1 (far LOD)
  // metadata. Placements without any stored Retail source are also obj0_only:
  // there is no OBJ1 record that could describe their far LOD.
  //
  // The audit stays read-only: World::get_ground_height() normally marks the
  // sampled tile as changed through MapIndex::setChanged(), so scan_objects
  // restores the previous dirty flag of every tile it samples.
  QJsonObject objectAuditCommand(MapView& view, QString const& name, QJsonObject const& args);
}
