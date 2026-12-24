// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#pragma once

#include <noggit/DetailDoodads.hpp>
#include <noggit/rendering/DetailDoodadBounds.hpp>

#include <opengl/scoped.hpp>

#include <optional>
#include <unordered_map>
#include <vector>

class MapChunk;
class Model;

namespace Noggit::Rendering
{
  // Client-style detail doodad rendering: one merged static buffer per chunk
  // with rotation/scale baked in, the terrain facet normal in the normal slot
  // and MCCV/MCSH in the vertex colour, batched per texture like
  // CDetailDoodad's 4-batch model (without the 4-texture cap).
  class DetailDoodadRender
  {
  public:
    // builds/rebuilds the chunk's batches when its placements changed, then
    // draws them, keeping the already loaded subset while other models stream
    void drawChunk(OpenGL::Scoped::use_program& shader, MapChunk* chunk, ChunkDetailDoodads* cache, int frame,
                   math::frustum const& view);

    // deletes buffers of chunks that stopped being drawn
    void endFrame(int frame);

    void unload();

  private:
    struct Batch
    {
      Model* model; // texture lookup at draw; guarded by the revision check
      unsigned int texture_id;
      std::uint32_t placements;
      int index_count;
      std::size_t index_offset_bytes;
      DetailDoodadBounds bounds;
      std::uint16_t blend;
    };

    struct ChunkGL
    {
      std::uint32_t revision = 0xFFFFFFFF;
      bool ready = false;
      unsigned int vao = 0;
      unsigned int vbo = 0;
      unsigned int ibo = 0;
      std::vector<Batch> batches;
      std::vector<std::size_t> pending_models;
      std::optional<DetailDoodadBounds> deferred_bounds;
      int last_frame = 0;
    };

    void deleteBuffers(ChunkGL& gl_data);
    void build(ChunkGL& gl_data, ChunkDetailDoodads* cache);

    std::unordered_map<MapChunk*, ChunkGL> _chunks;
  };
}
