// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include "LiquidRender.hpp"
#include <noggit/ChunkWater.hpp>
#include <noggit/DBC.h>
#include <noggit/MapTile.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/rendering/LiquidTextureManager.hpp>

#include <algorithm>
#include <ClientData.hpp>
#include <opengl/shader.hpp>

using namespace Noggit::Rendering;

LiquidRender::LiquidRender(MapTile* map_tile)
: _map_tile(map_tile)
{
}

void LiquidRender::draw(math::frustum const& frustum
    , const glm::vec3& camera
    , bool camera_moved
    , OpenGL::Scoped::use_program& water_shader
    , int animtime
    , int layer
    , display_mode display
    , LiquidTextureManager* tex_manager
)
{
  if (!_map_tile->Water.hasData() && !_map_tile->Water.needsUpdate())
  {
    return;
  }

  updateLayerData();
  for (auto& render_layer : _render_layers)
  {
    gl.bindBufferRange(GL_UNIFORM_BUFFER, OpenGL::ubo_targets::CHUNK_LIQUID_INSTANCE_INDEX,
                       render_layer.chunk_data_buf, 0, sizeof(render_layer.chunk_data));
    gl.activeTexture(GL_TEXTURE0);
    gl.bindTexture(GL_TEXTURE_2D_ARRAY, render_layer.vertex_data_tex);
    for (auto const& batch : render_layer.batches)
    {
      tex_manager->bindMaterial(batch.id, water_shader, false, batch.ocean);
      water_shader.uniform("first_chunk", batch.first);
      gl.drawArraysInstanced(GL_TRIANGLES, 0, 8 * 8 * 6, batch.count);
    }
  }
}

void LiquidRender::updateLayerData()
{
  if (!_need_buffer_update) return;
  auto* app = Noggit::Application::NoggitApplication::instance();
  bool const retail = app && app->clientData()
    && app->clientData()->version() == BlizzardArchive::ClientVersion::RETAIL;
  // Retail MH2O depth comes from the layer, independently of legacy LiquidType.dbc.
  bool const fallback_depth = !retail && gLiquidTypeDB.getRecordCount() == 0;

  _map_tile->Water._has_data = false;
  std::size_t layer_counter = 0;
  for (;; ++layer_counter)
  {
    std::array<liquid_layer*, 256> visible{};
    std::size_t n_chunks = 0;
    for (auto& row : _map_tile->Water.chunks)
    {
      for (auto& chunk : row)
      {
        auto& layers = *chunk->getLayers();
        if (layer_counter < layers.size())
          visible[n_chunks++] = &layers[layer_counter];
      }
    }
    if (!n_chunks) break;
    // Keep distinct water layers in their original order. Chunks in one layer
    // are disjoint, so group them by material to bind all authored slots once.
    std::sort(visible.begin(), visible.begin() + n_chunks, [](auto* a, auto* b) {
      return a->liquidID() < b->liquidID();
    });
    if (layer_counter >= _render_layers.size())
    {
      auto& render_layer = _render_layers.emplace_back();
      gl.genTextures(1, &render_layer.vertex_data_tex);
      gl.bindTexture(GL_TEXTURE_2D_ARRAY, render_layer.vertex_data_tex);
      gl.texImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA32F, 9, 9, 256, 0, GL_RGBA, GL_FLOAT, nullptr);
      gl.texParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      gl.texParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, 0);
      gl.genBuffers(1, &render_layer.chunk_data_buf);
      gl.bindBuffer(GL_UNIFORM_BUFFER, render_layer.chunk_data_buf);
      gl.bufferData(GL_UNIFORM_BUFFER, sizeof(render_layer.chunk_data), nullptr, GL_DYNAMIC_DRAW);
    }

    auto& layer_params = _render_layers[layer_counter];
    auto& batches = layer_params.batches;
    batches.clear();
    for (std::size_t chunkIndex = 0; chunkIndex < n_chunks; ++chunkIndex)
    {
      auto& layer = *visible[chunkIndex];
      auto const liquid_id = static_cast<unsigned>(layer.liquidID());
      bool const ocean = layer.mclq_liquid_type() == mclq_liquid_ocean;
      auto const subchunks = layer.getSubchunks();
      if (!subchunks) continue;
      _map_tile->Water._has_data = true;
      if (batches.empty() || batches.back().id != liquid_id ||
          batches.back().first + batches.back().count != chunkIndex)
        batches.push_back({liquid_id, ocean, static_cast<int>(chunkIndex), 0});
      ++batches.back().count;

      auto& params_data = layer_params.chunk_data[chunkIndex];
      params_data.xbase = layer.getChunk()->xbase;
      params_data.zbase = layer.getChunk()->zbase;

      params_data.subchunks_1 = static_cast<unsigned>(subchunks);
      params_data.subchunks_2 = static_cast<unsigned>(subchunks >> 32);
      auto const& vertices = layer.getVertices();
      for (unsigned i = 0; i < 81; ++i)
      {
        auto const& vertex = vertices[i];
        float const render_depth = fallback_depth ? 1.0f : vertex.depth;
        layer_params.vertex_data[chunkIndex][i] = glm::vec4(vertex.position.y, render_depth, vertex.uv.x, vertex.uv.y);
      }
    }
    gl.bindTexture(GL_TEXTURE_2D_ARRAY, layer_params.vertex_data_tex);
    gl.bindBuffer(GL_UNIFORM_BUFFER, layer_params.chunk_data_buf);
    gl.bufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(layer_params.chunk_data[0]) * n_chunks, layer_params.chunk_data.data());
    gl.texSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 9, 9, static_cast<GLsizei>(n_chunks),
                     GL_RGBA, GL_FLOAT, layer_params.vertex_data.data());
  }
  while (_render_layers.size() > layer_counter)
  {
    auto& layer_params = _render_layers.back();
    gl.deleteBuffers(1, &layer_params.chunk_data_buf);
    gl.deleteTextures(1, &layer_params.vertex_data_tex);
    _render_layers.pop_back();
  }
  _need_buffer_update = false;
}

void LiquidRender::unload()
{
  _need_buffer_update = true;

  for (auto& render_layer : _render_layers)
  {
    gl.deleteBuffers(1, &render_layer.chunk_data_buf);
    gl.deleteTextures(1, &render_layer.vertex_data_tex);
  }

  _render_layers.clear();

}

void LiquidRender::upload()
{

}
