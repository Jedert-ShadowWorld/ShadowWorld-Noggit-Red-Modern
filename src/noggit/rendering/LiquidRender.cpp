// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include "LiquidRender.hpp"
#include <noggit/ChunkWater.hpp>
#include <noggit/DBC.h>
#include <noggit/MapTile.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/rendering/LiquidTextureManager.hpp>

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

  constexpr int N_SAMPLERS = 14;
  static std::vector<int> samplers_upload_buf {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};

  updateLayerData(tex_manager);

  if (_map_tile->Water._extents_changed)
  {
    _map_tile->Water.recalcExtents();
  }

  std::size_t n_render_blocks = _render_layers.size();

  for (auto& render_layer : _render_layers)
  {
    gl.bindBufferRange(GL_UNIFORM_BUFFER, OpenGL::ubo_targets::CHUNK_LIQUID_INSTANCE_INDEX, render_layer.chunk_data_buf, 0, sizeof(OpenGL::LiquidChunkInstanceDataUniformBlock) * 256);

    gl.activeTexture(GL_TEXTURE0);
    gl.bindTexture(GL_TEXTURE_2D_ARRAY, render_layer.vertex_data_tex);

    if (render_layer.texture_samplers.size() > N_SAMPLERS)
        [[unlikely]] // multi draw-call mode
    {
      // TODO:
    }
    else
    {
      // In some cases samplers_upload_buf becomes empty and causes crash
      if (samplers_upload_buf.size() < N_SAMPLERS)
          samplers_upload_buf.resize(N_SAMPLERS);

      std::fill(samplers_upload_buf.begin(), samplers_upload_buf.end(), -1);

      for (std::size_t j = 0; j < render_layer.texture_samplers.size(); ++j)
      {
        samplers_upload_buf[j] = render_layer.texture_samplers[j];
      }

      for (std::size_t j = 0; j < N_SAMPLERS; ++j)
      {
        if (samplers_upload_buf[j] < 0)
          break;

        gl.activeTexture(static_cast<GLenum>(GL_TEXTURE0 + 2 + j));
        gl.bindTexture(GL_TEXTURE_2D_ARRAY, samplers_upload_buf[j]);
      }

      gl.drawArraysInstanced(GL_TRIANGLES, 0, 8 * 8 * 6, render_layer.n_used_chunks);
    }

  }


}
void LiquidRender::updateLayerData(LiquidTextureManager* tex_manager)
{
  tsl::robin_map<unsigned, std::tuple<GLuint, glm::vec2, int, unsigned>> const& tex_frames = tex_manager->getTextureFrames();

  // Modern clients can expose MH2O before Noggit has a matching legacy
  // LiquidType.dbc bridge. In that case the texture-frame map can be empty.
  // Do not throw from tex_frames.at(); keep the terrain/editor alive and log
  // the missing renderer dependency so a procedural fallback can be attached.
  if (tex_frames.empty())
  {
    static bool warned_empty_profiles = false;
    if (!warned_empty_profiles)
    {
      LogError << "[ModernADT][WaterRender] No liquid texture profiles are available. "
               << "Skipping liquid GPU upload instead of throwing; MH2O geometry remains loaded."
               << std::endl;
      warned_empty_profiles = true;
    }
    return;
  }

  auto* app = Noggit::Application::NoggitApplication::instance();
  bool const retail = app && app->clientData()
    && app->clientData()->version() == BlizzardArchive::ClientVersion::RETAIL;
  // Retain the old depth treatment where the client has no usable depth decoding.
  bool const procedural_modern_fallback = gLiquidTypeDB.getRecordCount() == 0;

  // create opengl resources if needed
  if (_need_buffer_update)
  {
    _map_tile->Water._has_data = false;

    std::size_t layer_counter = 0;
    for(;;)
    {
      std::size_t n_chunks = 0;
      for (std::size_t z = 0; z < 16; ++z)
      {
        for (std::size_t x = 0; x < 16; ++x)
        {
          ChunkWater* chunk = _map_tile->Water.chunks[z][x].get();

          if (layer_counter >= chunk->getLayers()->size())
            continue;

          if (!_map_tile->Water._has_data)
          {
            _map_tile->Water._has_data = chunk->hasData(layer_counter);
          }

          liquid_layer& layer = (*chunk->getLayers())[layer_counter];

          // create layer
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
            gl.bufferData(GL_UNIFORM_BUFFER, sizeof(OpenGL::LiquidChunkInstanceDataUniformBlock) * 256, NULL, GL_DYNAMIC_DRAW);}

          auto& layer_params = _render_layers[layer_counter];

          auto const liquid_id = static_cast<unsigned>(layer.liquidID());
          auto tex_it = tex_frames.find(liquid_id);
          if (tex_it == tex_frames.end())
          {
            if (retail)
            {
              // Prefer the configured ocean or inland profile over hash-table order.
              tex_it = tex_frames.find(layer.mclq_liquid_type() == mclq_liquid_ocean ? LIQUID_OCEAN : 5u);
              if (tex_it == tex_frames.end()) tex_it = tex_frames.begin();
              if (tex_manager->firstMissingRetailProfile(liquid_id))
                LogDebug << "[ModernADT][WaterRender] LiquidType " << liquid_id
                         << " has no texture profile; using " << tex_it->first
                         << " (first seen on tile " << _map_tile->index.x << '_' << _map_tile->index.z << ")."
                         << std::endl;
            }
            else
            {
              static bool warned_missing_profile = false;
              if (!warned_missing_profile)
              {
                LogError << "[ModernADT][WaterRender] Missing liquid texture profile for id " << liquid_id
                         << "; using the first available legacy profile as a temporary renderer fallback."
                         << std::endl;
                warned_missing_profile = true;
              }
              tex_it = tex_frames.begin();
            }
          }
          std::tuple<GLuint, glm::vec2, int, unsigned> const& tex_profile = tex_it->second;
          OpenGL::LiquidChunkInstanceDataUniformBlock& params_data = layer_params.chunk_data[n_chunks];

          params_data.xbase = layer.getChunk()->xbase;
          params_data.zbase = layer.getChunk()->zbase;

          GLuint tex_array = std::get<0>(tex_profile);
          auto it = std::find(layer_params.texture_samplers.begin(), layer_params.texture_samplers.end(), tex_array);

          unsigned sampler_index = 0;

          if (it != layer_params.texture_samplers.end())
          {
            sampler_index = std::distance(layer_params.texture_samplers.begin(), it);
          }
          else
          {
            sampler_index = static_cast<unsigned int>(layer_params.texture_samplers.size());
            layer_params.texture_samplers.emplace_back(std::get<0>(tex_profile));
          }

          params_data.texture_array = sampler_index;
          auto const profile_type = static_cast<unsigned>(std::get<2>(tex_profile));
          // Basic Retail MH2O water has validated height/depth streams. Let its
          // scene-lit profile use native depth and the active atmosphere's alpha.
          bool const use_retail_atmosphere = retail && (profile_type == 4u || profile_type == 5u)
            && (liquid_id == LIQUID_WATER || liquid_id == LIQUID_OCEAN || liquid_id == 5u);
          constexpr unsigned retail_atmosphere_flag = 8u; // liquid_vert/frag.glsl
          params_data.type = profile_type | (use_retail_atmosphere ? retail_atmosphere_flag : 0u);
          params_data.n_texture_frames = std::get<3>(tex_profile);

          glm::vec2 anim = std::get<1>(tex_profile);
          params_data.anim_u = anim.x;
          params_data.anim_v = anim.y;

          std::uint64_t subchunks = layer.getSubchunks();

          params_data.subchunks_1 = subchunks & 0xFF'FF'FF'FF;
          params_data.subchunks_2 = subchunks >> 32;

          // fill vertex data
          auto& vertices = layer.getVertices();

          for (int z_v = 0; z_v < 9; ++z_v)
          {
            for (int x_v = 0; x_v < 9; ++x_v)
            {
              const unsigned v_index = z_v * 9 + x_v;
              glm::vec2& tex_coord = vertices[v_index].uv;
              float const render_depth = procedural_modern_fallback && !use_retail_atmosphere
                ? 1.0f : vertices[v_index].depth;
              layer_params.vertex_data[n_chunks][v_index] = glm::vec4(vertices[v_index].position.y, render_depth, tex_coord.x, tex_coord.y);
            }
          }

          n_chunks++;
        }
      }


      if (!n_chunks) // break and clean-up
      {
        if (long diff = static_cast<long>(_render_layers.size() - layer_counter); diff > 0)
        {
          for (int i = 0; i < diff; ++i)
          {
            auto& layer_params = _render_layers.back();

            gl.deleteBuffers(1, &layer_params.chunk_data_buf);
            gl.deleteTextures(1, &layer_params.vertex_data_tex);

            _render_layers.pop_back();
          }
        }

        break;
      }
      else
      {
        auto& layer_params = _render_layers[layer_counter];
        layer_params.n_used_chunks = static_cast<unsigned int>(n_chunks);

        gl.bindTexture(GL_TEXTURE_2D_ARRAY, layer_params.vertex_data_tex);
        gl.bindBuffer(GL_UNIFORM_BUFFER, layer_params.chunk_data_buf);

        gl.bufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(OpenGL::LiquidChunkInstanceDataUniformBlock) * 256, layer_params.chunk_data.data());
        gl.texSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 9, 9, 256, GL_RGBA, GL_FLOAT, layer_params.vertex_data.data());
      }

      layer_counter++;
    }

    _need_buffer_update = false;
  }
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
