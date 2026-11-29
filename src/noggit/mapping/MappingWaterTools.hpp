// This file is part of Noggit3, licensed under GNU General Public License (version 3).
//
// Region-level water diagnostics and batch water editing for the mapping MCP
// endpoint.
//
// Noggit stores liquids as MH2O data: every 8x8-cell MapChunk owns a ChunkWater,
// which in turn owns a vector of liquid_layer. Each layer keeps its own 9x9
// vertex grid, an 8x8 subchunk coverage bitmask and cached min/max heights.
// The tools here work on that data directly, so a single undo step can cover a
// whole region instead of one brush footprint.
//
// Entry points are deliberately free of rendering/side-view dependencies: the
// MCP endpoint in MappingViewport.cpp dispatches to waterToolsCommand() exactly
// like it dispatches to terrainCommand()/batchCommand()/lightCommand(). The
// edit_water two-phase preview/apply handshake is owned by the endpoint
// (operation_id); the command itself only looks at args["preview"].
#pragma once

#include <QJsonObject>

class MapView;

namespace Noggit::Mapping
{
  // Reads liquid layers of the requested (or up to 16 resident) tiles.
  //
  //   inspect_water_region (read-only)
  //     args: tiles? [[x,z], ...] 1..16; absent = first 16 resident tiles.
  //     Returns per-tile summaries plus a flat water-chunk list with per-layer
  //     index/liquid_id/min_height/max_height/cells, a liquid-id histogram and
  //     the total water chunk count.
  //
  // Edits a tiles/chunks scope (<= 512 chunks) in one eCHUNKS_WATER action.
  //
  //   edit_water (two-phase: preview unless args["preview"] is false)
  //     scope: tiles [[x,z], ...] 1..16 (<= 2 tiles / 512 chunks) or
  //            chunks [{tile:[x,z], chunk:[x,z]}, ...] 1..512.
  //     op:
  //       "set_height"        height: float, layer?: int
  //                           Sets all 9x9 layer vertex heights in scope.
  //       "set_type"          liquid_id: int 1..65535, layer?: int
  //                           Changes the layer liquid id via changeLiquidID().
  //       "clear_chunks"      Removes every liquid layer of the selected chunks.
  //       "crop_under_terrain"
  //                           Drops 8x8 water subchunks that are below all four
  //                           of their surrounding terrain vertices (MH2O crop),
  //                           i.e. removes hidden under-terrain water.
  //
  // Every mutated chunk is snapshotted with registerChunkLiquidChange() before
  // the first write, the owning tile is marked changed and the tile liquid
  // renderer is tagged for a buffer update.
  QJsonObject waterToolsCommand(MapView& view, QString const& name, QJsonObject const& args);
}
