// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/TextureManager.h>
#include <noggit/scoped_blp_texture_reference.hpp>
#include <noggit/RoadStrokeGeometry.hpp>

class MapView;

namespace Noggit::Road
{
  struct Stroke
  {
    std::vector<Branch> branches;
    float width = 6.f;
    float leftShoulder = 1.5f;
    float rightShoulder = 1.5f;
    float opacity = 1.f;
    bool grade = false;
    std::optional<texture_heightmapping_data> surfaceSettings;
    std::optional<texture_heightmapping_data> shoulderSettings;
  };

  struct Result
  {
    bool ok = false;
    std::string error;
    std::vector<std::array<int, 2>> tiles;
    std::size_t changedChunks = 0;
    bool changed = false;
    float maxRaise = 0.f;
    float maxCut = 0.f;
    std::vector<std::array<int, 2>> scaleConflicts;
  };

  bool available();
  Result edit(MapView& view, Stroke const& stroke, scoped_blp_texture_reference const* surface,
              scoped_blp_texture_reference const* shoulder, bool apply);

  void simplify(Branch& branch, float tolerance);
  void smoothCorner(Branch& branch, std::size_t corner, float reach, float defaultWidth);
}
