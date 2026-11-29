// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#pragma once

#include <QJsonObject>
#include <QString>

class MapView;

namespace Noggit::Mapping
{
  // Read-only chunk visibility audit for the mapping MCP.
  //
  //   inspect_chunk_visibility
  //
  // Scans 1-16 resident ADTs and reports compact per-tile counts plus exact,
  // cleanly capped lists of flagged chunks. A chunk is flagged for:
  //   hole_chunks       coarse MCNK holes or the 8x8 high-res hole mask
  //   impass_chunks     the MCNK impass flag
  //   empty_chunks      no terrain material set or zero texture layers
  //   over_8_chunks     more than eight texture layers (Retail renders eight)
  // MCSH, MCCV and do_not_fix_alpha_map are counted per tile and per map.
  //
  // Arguments, all optional:
  //   tiles       1-16 explicit [x,z] resident tile indices; otherwise the
  //               first resident tiles are scanned in map index order
  //   tile_limit  1-16 resident tiles to scan when tiles is absent (16)
  //   max_flagged 1-1024 entries per flagged list (256)
  QJsonObject chunkAuditCommand(MapView& view, QString const& name, QJsonObject const& args);
}
