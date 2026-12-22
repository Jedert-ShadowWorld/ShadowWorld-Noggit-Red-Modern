// This file is part of Noggit3, licensed under GNU General Public License (version 3).
//
// Two-phase terrain repair tools for the mapping MCP endpoint.
//
// Every tool previews by default (unless args["preview"] is false) and applies
// the whole batch in exactly one editor undo step when preview is false. The MCP
// endpoint owns the operation_id handshake, so a preview request returns the
// reported counters and the apply request is the same command replayed with the
// stored arguments and preview=false.
//
//   edit_holes
//     Cut (hole=true) or fill (hole=false) the coarse 4x4 MCNK hole mask on a
//     tiles/chunks scope of at most 512 chunks. Optional cells [[x,z], ...]
//     limit the edit to coarse cells 0..3; omitting cells edits whole chunks.
//
//   edit_impass
//     Set (impass=true) or clear (impass=false) the MCNK impassable flag on a
//     tiles/chunks scope of at most 512 chunks.
//
//   stitch_terrain_seams
//     Average the nine matching border vertices of every adjacent chunk edge
//     (inside one tile and between the 1..4 selected resident tiles) whose
//     heights differ by more than threshold (default 0.05 world units), then
//     recalculate the normals of every touched chunk in a second pass.
#pragma once

#include <QJsonObject>

class MapView;

namespace Noggit::Mapping
{
  // Unknown names throw std::runtime_error like the other mapping commands; the
  // endpoint converts it into a JSON-RPC error.
  QJsonObject terrainRepairCommand(MapView& view, QString const& name, QJsonObject const& args);
}
