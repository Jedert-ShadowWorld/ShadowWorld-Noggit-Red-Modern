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
    float cornerReach = 0.f;
    Spray spray;
    bool grade = false;
    std::optional<texture_heightmapping_data> surfaceSettings;
    std::optional<texture_heightmapping_data> shoulderSettings;
  };

  struct Result
  {
    bool ok = false;
    bool pending = false;
    std::string error;
    std::vector<std::array<int, 2>> tiles;
    std::size_t changedChunks = 0;
    bool changed = false;
    float maxRaise = 0.f;
    float maxCut = 0.f;
    std::vector<std::array<int, 2>> scaleConflicts;
  };

  struct Preview
  {
    // Tile streaming can destroy a chunk while a draft is open.
    struct Material
    {
      std::string name;
      std::optional<std::tuple<std::uint32_t, float, float>> settings;
      bool operator==(Material const&) const = default;
    };
    struct Chunk
    {
      PaintFootprint footprint;
      Material surface, shoulder;
      bool operator==(Chunk const&) const = default;
    };
    std::map<std::pair<int, int>, Chunk> chunks;
    void clear(MapView& view);
  };

  bool available();
  Result edit(MapView& view, Stroke const& stroke, scoped_blp_texture_reference const* surface,
              scoped_blp_texture_reference const* shoulder, bool apply, Preview* preview = nullptr);

  void simplify(Branch& branch, float tolerance);
}
