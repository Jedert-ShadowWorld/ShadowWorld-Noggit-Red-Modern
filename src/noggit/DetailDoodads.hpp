// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#pragma once

#include <noggit/ContextObject.hpp>
#include <noggit/ModelManager.h>

#include <glm/vec3.hpp>

#include <cstdint>
#include <vector>

class MapChunk;

namespace Noggit
{
  struct DetailDoodadPlacement
  {
    std::uint16_t model_index;
    bool terrain_align;   // GroundEffectDoodad flag 0x1
    glm::vec3 pos;        // world space
    float rot;            // [0, 2pi]
    float scale;          // Retail DB2 range or legacy [0.67, 1.33]
    glm::vec3 normal;     // terrain facet normal, written to every vertex
    std::uint32_t color;  // RGBA8: RGB = MCCV, A = independent MCSH sample
    std::uint16_t facet_idx; // 4 * cell + sub_tri; keys the client's per-batch rotation matrix cache
  };

  struct DetailDoodadStats
  {
    std::uint32_t picks = 0, unmasked = 0, attempts = 0, selected = 0, resolved = 0;
    std::uint32_t pending = 0, rejected = 0, batched = 0, drawn = 0;
  };

  // Ground effect doodad placements for one chunk, cached and
  // regenerated when the chunk is edited, the ground effect DBCs change or the
  // density setting moves.
  struct ChunkDetailDoodads
  {
    std::uint32_t chunk_stamp = 0;
    std::uint32_t dbc_stamp = 0;
    int density = -1;
    std::uint32_t revision = 0; // globally unique per regeneration; keys the GL batch cache
    bool retail = false;
    DetailDoodadStats stats;
    std::vector<scoped_model_reference> models;
    std::vector<DetailDoodadPlacement> placements;
  };

  namespace DetailDoodads
  {
    // bumped when ground effect DBC records are edited so cached placements rebuild
    std::uint32_t dbcStamp();
    void bumpDbcStamp();

    // Optional diagnostic output. Indices into placements survive vector growth.
    struct Selection
    {
      unsigned pick, cell, layer, effect, variant, doodad;
      int splat_density;
      std::size_t placement;
    };

    // Retains the 12340 seed and jitter sequence. Retail supplies the extended
    // layer index, full weight cycle and per-doodad size/rotation intervals.
    void generate(MapChunk* chunk, int density, NoggitRenderContext context, ChunkDetailDoodads& out,
                  std::vector<Selection>* trace = nullptr);
  }
}
