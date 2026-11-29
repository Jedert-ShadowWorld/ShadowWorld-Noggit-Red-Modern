// This file is part of Noggit3, licensed under GNU General Public License (version 3).
//
// P1 mapping MCCV (vertex color) artist shading tools for the mapping MCP.
//
// MCCV is the per-vertex multiplier the client uses to tint terrain. Noggit
// keeps it as a glm::vec3 in the shader's 0..2 range where every ADT byte maps
// to value / 127.0: 0 is black, 127 is neutral white and 255 is a 2x brighten.
// The tools speak 0..255 artist RGB and normalize with byte / 127.0 so the ADT
// bytes round-trip exactly.
//
//   inspect_vertex_colors  read-only: scans 1..16 resident tiles and reports MCCV
//                          coverage plus per-tile min/max/mean RGB in 0..255.
//   edit_vertex_colors     two-phase preview -> apply of paint_circle, set_chunks
//                          or reset_white; exactly one
//                          ActionFlags::eCHUNKS_VERTEX_COLOR undo step. The
//                          endpoint owns the operation_id handshake and re-invokes
//                          the command with args["preview"] = false to apply.
//
// Unknown tool names throw std::runtime_error, like the other mapping commands.
#pragma once

#include <QJsonObject>

class MapView;

namespace Noggit::Mapping
{
  QJsonObject vertexColorsCommand(MapView& view, QString const& name, QJsonObject const& args);
}
