// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include "WMOGroupRender.hpp"
#include <noggit/rendering/WmoLodFrame.hpp>
#include <noggit/rendering/MaterialBatch.hpp>
#include <noggit/WMO.h>
#include <noggit/formats/WmoMaterial.hpp>
#include <noggit/wmo_liquid.hpp>
#include <noggit/Log.h> // LogDebug
#include <noggit/TextureManager.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/application/Configuration/NoggitApplicationConfiguration.hpp>
#include <noggit/project/CurrentProject.hpp>

#include <math/frustum.hpp>

#include <noggit/rendering/IndirectFrame.hpp>
#include <noggit/rendering/SharedGeometry.hpp>
#include <opengl/shader.hpp>

#include <QSettings>

using namespace Noggit::Rendering;

WMOGroupRender::WMOGroupRender(WMOGroup* wmo_group)
: _wmo_group(wmo_group)
{

}

namespace
{
  // Compare the original material ranges with the existing packed EBO path.
  // Never cross a blend, cull or sampler boundary.
  template<class Batches>
  bool indirectWmo(WMOCombinedDrawCall const& call, Batches const& batches, std::size_t& next)
  {
    if (MaterialBatch::get(GeometryPass::WMO)) return false;
    auto* stream = IndirectFrame::get(IndirectFrame::WorldObjects);
    if (!stream || call.blend_mode < 0) return false;
    std::uint32_t count = 0;
    while (next < batches.size() && count < call.index_count)
    {
      auto const& batch = batches[next++];
      if (batch.index_start != call.index_start + count || batch.index_count > call.index_count - count
          || batch.index_count % 3 != 0)
      {
        next = batches.size();
        return false;
      }
      if (batch.index_count)
        stream->commands.push_back({batch.index_count, 1, batch.index_start});
      count += batch.index_count;
    }
    if (count != call.index_count || !stream->submit()) return false;
    return true;
  }
}

namespace
{
  struct SharedWmoVertex
  {
    glm::vec3 position, normal;
    glm::vec2 uv1, uv2, uv3, uv4;
    glm::vec4 color, weights;
    float alpha;
    std::uint32_t batch;
  };
  static_assert(sizeof(SharedWmoVertex) == sizeof(WMORenderBatch));

  std::shared_ptr<SharedMesh> packWmoGeometry(
      std::span<glm::vec3 const> positions, std::span<glm::vec3 const> normals,
      std::span<glm::vec2 const> uv1, std::span<glm::vec2 const> uv2,
      std::span<glm::vec2 const> uv3, std::span<glm::vec2 const> uv4,
      std::span<glm::vec4 const> colors, std::span<glm::vec4 const> weights,
      std::span<float const> alpha, std::span<unsigned const> mapping,
      std::span<WMORenderBatch const> batches, std::span<std::uint16_t const> indices,
      bool secondUV, bool vertexColor)
  {
    auto const n = positions.size();
    if (normals.size() < n || uv1.size() < n || (secondUV && uv2.size() < n)
        || uv3.size() < n || uv4.size() < n || (vertexColor && colors.size() < n)
        || weights.size() < n || alpha.size() < n || mapping.size() < n) return {};
    std::vector<SharedWmoVertex> vertices;
    vertices.reserve(n);
    for (std::size_t i = 0; i < n; ++i)
    {
      // Preserve the discard sentinel. Material records follow all vertices.
      auto const batch = mapping[i];
      if (batch > batches.size()) return {};
      vertices.push_back({positions[i], normals[i], uv1[i], secondUV ? uv2[i] : glm::vec2(0),
          uv3[i], uv4[i], vertexColor ? colors[i] : glm::vec4(0,0,0,1), weights[i],
          alpha[i], batch ? static_cast<unsigned>(n + batch) : 0u});
    }
    return SharedMesh::upload(std::as_bytes(std::span(vertices)), indices, std::as_bytes(batches));
  }
}

static bool queueWmo(SharedMesh const* mesh, WMOCombinedDrawCall const& call)
{
  auto* batch = MaterialBatch::get(GeometryPass::WMO);
  if (!batch) return false;
  if (!mesh || !batch->fits() || !call.canQueueOpaque())
  {
    batch->flush();
    return false;
  }
  batch->append(*mesh, call.backface_cull, {call.index_count, 1, call.index_start},
                batch->object, {call.samplers.data(), call.n_used_samplers});
  return true;
}

// Pure opaque groups need no direct VAO, per-group uniform or blend setup.
// Mixed groups still take the normal path with explicit ordering barriers.
static bool queueOpaqueGroup(SharedMesh const* mesh, std::span<WMOCombinedDrawCall const> calls)
{
  auto* batch = MaterialBatch::get(GeometryPass::WMO);
  if (!batch || !batch->cachedState() || !mesh || calls.empty() || !batch->fits(calls.size())
      || mesh->page->owner != QOpenGLContext::currentContext()
      || std::any_of(calls.begin(), calls.end(), [](auto const& c)
          { return !c.canQueueOpaque(); })) return false;
  batch->beginOpaqueGroup();
  for (auto const& call : calls) queueWmo(mesh, call);
  return true;
}

void WMOGroupRender::upload()
{
  _upload_attempted = true;
  if (_reload_before_upload)
  {
    try
    {
      // Upload releases CPU-only streams. Read them again only if a surviving
      // cached group is drawn after its old OpenGL resources were released.
      _wmo_group->load();
      _reload_before_upload = false;
    }
    catch (std::exception const& error)
    {
      LogError << "Could not restore WMO group rendering data: " << error.what() << std::endl;
      return;
    }
  }
  auto const& materials = _wmo_group->wmo->materials;
  auto const& textures = _wmo_group->wmo->textures;
  if (materials.empty() || textures.empty())
  {
    auto const& group = *_wmo_group;
    auto const id = group._lodFile ? group._lodFile : group.wmo->primary_group_file_id(group.num);
    auto describe = [&](auto&& log)
    {
      log << "WMO group without material bindings: root=" << group.wmo->file_key().stringRepr()
          << " group=" << group.num << " file=" << id << " alternateLOD=" << bool(group._lodFile)
          << " batches=" << group._batches.size() << " vertices=" << group._vertices.size()
          << " materials=" << materials.size() << " textures=" << textures.size() << std::endl;
    };
    if (group._batches.empty()) describe(LogDebug);
    else describe(LogError);
    return;
  }

  bool const modern_wmo = _wmo_group->wmo->uses_file_data_ids();
  auto const* project = Noggit::Project::CurrentProject::get();
  bool const retail = modern_wmo && project && project->projectVersion == Noggit::Project::ProjectVersion::RETAIL;
  if (!retail)
    packLegacyBatches();
  else if (!packRetailBatches())
    return;

  // opengl resources
  _vertex_array.upload();
  _buffers.upload();
  gl.genTextures(1, &_render_batch_tex);

  gl.bufferData<GL_ARRAY_BUFFER> ( _vertices_buffer
      , _wmo_group->_vertices.size() * sizeof (*_wmo_group->_vertices.data())
      , _wmo_group->_vertices.data()
      , GL_STATIC_DRAW
  );

  gl.bufferData<GL_ARRAY_BUFFER> ( _normals_buffer
      , _wmo_group->_normals.size() * sizeof (*_wmo_group->_normals.data())
      , _wmo_group->_normals.data()
      , GL_STATIC_DRAW
  );

  gl.bufferData<GL_ARRAY_BUFFER> ( _texcoords_buffer
      , _wmo_group->_texcoords.size() * sizeof (*_wmo_group->_texcoords.data())
      , _wmo_group->_texcoords.data()
      , GL_STATIC_DRAW
  );

  gl.bufferData<GL_ARRAY_BUFFER> ( _render_batch_mapping_buffer
      , _render_batch_mapping.size() * sizeof(unsigned)
      , _render_batch_mapping.data()
      , GL_STATIC_DRAW
  );

  gl.bindBuffer(GL_TEXTURE_BUFFER, _render_batch_tex_buffer);
  gl.bufferData(GL_TEXTURE_BUFFER, _render_batches.size() * sizeof(WMORenderBatch),_render_batches.data(), GL_STATIC_DRAW);
  gl.bindTexture(GL_TEXTURE_BUFFER, _render_batch_tex);
  gl.texBuffer(GL_TEXTURE_BUFFER,  GL_RGBA32UI, _render_batch_tex_buffer);

  {
    // Element-buffer bindings belong to a VAO. A cold upload must not replace
    // the index buffer of another cached mesh that is currently bound.
    OpenGL::Scoped::vao_binder const upload_vao(_vao);
    gl.bufferData<GL_ELEMENT_ARRAY_BUFFER, std::uint16_t>(_indices_buffer, _wmo_group->_indices, GL_STATIC_DRAW);
  }

  if (_wmo_group->header.flags.has_two_motv)
  {
    gl.bufferData<GL_ARRAY_BUFFER, glm::vec2> ( _texcoords_buffer_2
        , _wmo_group->_texcoords_2
        , GL_STATIC_DRAW
    );
  }

  gl.bufferData<GL_ARRAY_BUFFER> ( _vertex_colors_buffer
      , _wmo_group->_vertex_colors.size() * sizeof (*_wmo_group->_vertex_colors.data())
      , _wmo_group->_vertex_colors.data()
      , GL_STATIC_DRAW
  );

  if (retail)
  {
    gl.bufferData<GL_ARRAY_BUFFER, glm::vec2>(_texcoords_buffer_3, _wmo_group->_texcoords_3, GL_STATIC_DRAW);
    gl.bufferData<GL_ARRAY_BUFFER, glm::vec2>(_texcoords_buffer_4, _wmo_group->_texcoords_4, GL_STATIC_DRAW);
    gl.bufferData<GL_ARRAY_BUFFER, glm::vec4>(_material_weights_buffer, _wmo_group->_material_weights, GL_STATIC_DRAW);
    gl.bufferData<GL_ARRAY_BUFFER, float>(_material_blend_alpha_buffer, _wmo_group->_material_blend_alpha, GL_STATIC_DRAW);
  }

  if (retail && GeometryPass::enabled(GeometryPass::WMO))
    _shared_mesh = packWmoGeometry(_wmo_group->_vertices, _wmo_group->_normals,
        _wmo_group->_texcoords, _wmo_group->_texcoords_2, _wmo_group->_texcoords_3,
        _wmo_group->_texcoords_4, _wmo_group->_vertex_colors, _wmo_group->_material_weights,
        _wmo_group->_material_blend_alpha, _render_batch_mapping, _render_batches, _wmo_group->_indices,
        _wmo_group->header.flags.has_two_motv, _wmo_group->header.flags.has_vertex_color);

  // free unused data
  _wmo_group->_normals.clear();
  _wmo_group->_texcoords.clear();
  _wmo_group->_texcoords_2.clear();
  _wmo_group->_texcoords_3.clear();
  _wmo_group->_texcoords_4.clear();
  _wmo_group->_material_weights.clear();
  _wmo_group->_material_blend_alpha.clear();
  _wmo_group->_vertex_colors.clear();
  _render_batches.clear();
  _render_batch_mapping.clear();

  _uploaded = true;
}

void WMOGroupRender::packLegacyBatches()
{
  auto const& materials = _wmo_group->wmo->materials;
  auto const& textures = _wmo_group->wmo->textures;

  // render batches

  bool const modern_wmo = _wmo_group->wmo->uses_file_data_ids();

  std::size_t batch_counter = 0;
  for (auto& batch : _wmo_group->_batches)
  {
    std::uint16_t material_to_use = batch.texture;
    if (modern_wmo && (batch.flags & 2))
        material_to_use = batch.unused[5];

    if (material_to_use >= materials.size())
    {
      LogError << "Invalid WMO material index " << material_to_use
               << "; using material 0." << std::endl;
      material_to_use = 0;
    }
    WMOMaterial const& mat(materials[material_to_use]);

    auto const texture1 = mat.texture1 < textures.size() ? mat.texture1 : 0;
    auto& tex1 = textures[texture1];

    tex1->wait_until_loaded();
    tex1->upload();

    std::uint32_t tex_array0 = tex1->texture_array();
    std::uint32_t array_index0 = tex1->array_index();

    std::uint32_t tex_array1 = 0;
    std::uint32_t array_index1 = 0;

    bool use_tex2 = mat.shader == 6 || mat.shader == 5 || mat.shader == 3 || mat.shader == 21 || mat.shader == 23;

    if (use_tex2)
    {
      auto const texture2 = mat.texture2 < textures.size() ? mat.texture2 : 0;
      auto& tex2 = textures[texture2];
      tex2->wait_until_loaded();
      tex2->upload();

      tex_array1 = tex2->texture_array();
      array_index1 = tex2->array_index();
    }

    _render_batches[batch_counter].tex_array0 = tex_array0;
    _render_batches[batch_counter].tex_array1 = tex_array1;
    _render_batches[batch_counter].tex0 = array_index0;
    _render_batches[batch_counter].tex1 = array_index1;

    batch_counter++;
  }

  _draw_calls.clear();
  WMOCombinedDrawCall* draw_call = nullptr;
  batch_counter = 0;
  for (auto& batch : _wmo_group->_batches)
  {
    std::uint16_t material_to_use = batch.texture;
    if (modern_wmo && (batch.flags & 2))
        material_to_use = batch.unused[5];

    if (material_to_use >= materials.size())
      material_to_use = 0;
    WMOMaterial const& mat(materials[material_to_use]);

    bool backface_cull = !mat.flags.unculled;
    bool use_tex2 = mat.shader == 6 || mat.shader == 5 || mat.shader == 3 || mat.shader == 21 || mat.shader == 23;

    bool create_draw_call = false;
    if (draw_call && draw_call->backface_cull == backface_cull && batch.index_start == draw_call->index_start + draw_call->index_count)
    {
      // identify if we can fit this batch into current draw_call
      unsigned n_avaliable_slots = static_cast<unsigned>(draw_call->samplers.size()) - draw_call->n_used_samplers;
      unsigned n_slots_to_be_occupied = 0;

      decltype(draw_call->samplers)::iterator it2;
      auto it = std::find(draw_call->samplers.begin(), draw_call->samplers.end(), _render_batches[batch_counter].tex_array0);

      if (it == draw_call->samplers.end())
      {
        if (n_avaliable_slots)
          n_slots_to_be_occupied++;
        else
          create_draw_call = true;
      }


      if (!create_draw_call && use_tex2)
      {
        it2 = std::find(draw_call->samplers.begin(), draw_call->samplers.end(), _render_batches[batch_counter].tex_array1);

        if (it2 == draw_call->samplers.end())
        {
          if (n_slots_to_be_occupied < n_avaliable_slots)
            n_slots_to_be_occupied++;
          else
            create_draw_call = true;
        }

      }

      if (!create_draw_call)
      {
        if (it != draw_call->samplers.end())
        {
          _render_batches[batch_counter].tex_array0 = it - draw_call->samplers.begin();
        }
        else
        {
          draw_call->samplers[draw_call->n_used_samplers] = _render_batches[batch_counter].tex_array0;
          _render_batches[batch_counter].tex_array0 = draw_call->n_used_samplers;
          draw_call->n_used_samplers++;
        }

        if (use_tex2)
        {
          if (it2 != draw_call->samplers.end())
          {
            _render_batches[batch_counter].tex_array1 = it2 - draw_call->samplers.begin();
          }
          else
          {
            draw_call->samplers[draw_call->n_used_samplers] = _render_batches[batch_counter].tex_array1;
            _render_batches[batch_counter].tex_array1 = draw_call->n_used_samplers;
            draw_call->n_used_samplers++;
          }
        }
      }

    }
    else
    {
      create_draw_call = true;
    }

    if (create_draw_call)
    {
      // create new combined draw call
      draw_call = &_draw_calls.emplace_back();
      draw_call->samplers.fill(-1);
      draw_call->index_start = batch.index_start;
      draw_call->index_count = 0;
      draw_call->n_used_samplers = use_tex2 ? 2 : 1;
      draw_call->backface_cull = backface_cull;

      draw_call->samplers[0] = _render_batches[batch_counter].tex_array0;
      _render_batches[batch_counter].tex_array0 = 0;

      if (use_tex2)
          [[unlikely]]
      {
        draw_call->samplers[1] = _render_batches[batch_counter].tex_array1;
        _render_batches[batch_counter].tex_array1 = 1;
      }

    }

    draw_call->index_count += batch.index_count;

    batch_counter++;
  }
}

bool WMOGroupRender::packRetailBatches()
{
  auto const& materials = _wmo_group->wmo->materials;
  auto const& textures = _wmo_group->wmo->textures;

  // BLP wait_until_loaded() does not block. Every texture of the group must be
  // resident before array/layer handles are cached and CPU streams are released.
  for (auto const& batch : _wmo_group->_batches)
  {
    auto const material_index = Noggit::Format::wmo_material_index(batch, true, materials.size());
    unsigned const texture_count = Noggit::Format::wmo_texture_count(materials[material_index].shader, true);
    for (unsigned slot = 0; slot < texture_count; ++slot)
    {
      auto const index = _wmo_group->wmo->material_textures[material_index][slot];
      auto const& texture = textures[index < textures.size() ? index : 0];
      if (!texture->finishedLoading())
      {
        _upload_attempted = false;
        return false;
      }
      if (texture->loading_failed())
      {
        LogError << "Skipping WMO group upload: texture load failed for material "
                 << material_index << ", slot " << slot << std::endl;
        return false;
      }
    }
  }
  _draw_calls.clear();
  WMOCombinedDrawCall* draw_call = nullptr;
  std::size_t batch_counter = 0;
  for (auto const& batch : _wmo_group->_batches)
  {
    auto const material_index = Noggit::Format::wmo_material_index(batch, true, materials.size());
    auto const& mat = materials[material_index];
    unsigned const texture_count = Noggit::Format::wmo_texture_count(mat.shader, true);
    auto& render_batch = _render_batches[batch_counter++];
    std::array<std::uint32_t, 9> arrays{};
    std::array<std::uint32_t, 9> needed{};
    unsigned needed_count = 0;
    for (unsigned slot = 0; slot < texture_count; ++slot)
    {
      auto index = _wmo_group->wmo->material_textures[material_index][slot];
      auto& texture = textures[index < textures.size() ? index : 0];
      texture->upload();
      arrays[slot] = texture->texture_array();
      render_batch.layer(slot) = texture->array_index();
      if (std::find(needed.begin(), needed.begin() + needed_count, arrays[slot]) == needed.begin() + needed_count)
        needed[needed_count++] = arrays[slot];
    }
    bool const backface_cull = !mat.flags.unculled;
    int const blend_mode = static_cast<int>(mat.blend_mode);
    // Exterior MOMT 16 has opaque depth semantics but shades over the terrain
    // using CVERTS2. Check after MOCV loading, once per upload. An absent
    // material stream defaults to one and keeps the ordinary opaque path.
    auto const& alpha = _wmo_group->_material_blend_alpha;
    bool const transition = mat.shader == 16 && blend_mode == 0 && _wmo_group->header.flags.exterior
        && _wmo_group->header.flags.use_mocv2_for_texture_blending
        && batch.vertex_start <= batch.vertex_end && batch.vertex_end < alpha.size()
        && std::any_of(alpha.begin() + batch.vertex_start, alpha.begin() + batch.vertex_end + 1,
                       [](float a) { return a < 1.f; });
    if (transition) render_batch.flags |= eWMOBatch_TerrainTransition;
    unsigned additional = 0;
    if (draw_call)
      for (unsigned i = 0; i < needed_count; ++i)
        if (std::find(draw_call->samplers.begin(), draw_call->samplers.end(), needed[i]) == draw_call->samplers.end()) ++additional;
    if (!draw_call || transition || wmoTransparent(blend_mode) ||
        draw_call->backface_cull != backface_cull || draw_call->blend_mode != blend_mode ||
        draw_call->terrain_transition != transition ||
        batch.index_start != draw_call->index_start + draw_call->index_count ||
        draw_call->n_used_samplers + additional > 15)
    {
      draw_call = &_draw_calls.emplace_back();
      draw_call->samplers.fill(-1);
      draw_call->index_start = batch.index_start;
      draw_call->backface_cull = backface_cull;
      draw_call->terrain_transition = transition;
      draw_call->blend_mode = blend_mode;
      if ((transition || wmoTransparent(blend_mode)) && batch.vertex_start <= batch.vertex_end &&
          batch.vertex_end < _wmo_group->_vertices.size())
      {
        // A single group may contain glass panels on opposite sides of a
        // hall. Keep their MOBA ranges separate and sort by the local bounds.
        auto const& vertices = _wmo_group->_vertices;
        auto lo = vertices[batch.vertex_start];
        auto hi = lo;
        for (std::size_t i = batch.vertex_start; i <= batch.vertex_end; ++i)
        {
          lo = glm::min(lo, vertices[i]);
          hi = glm::max(hi, vertices[i]);
        }
        draw_call->sort_center = (lo + hi) * 0.5f;
      }
    }
    for (unsigned slot = 0; slot < texture_count; ++slot)
    {
      auto it = std::find(draw_call->samplers.begin(), draw_call->samplers.end(), arrays[slot]);
      if (it == draw_call->samplers.end())
      {
        auto const index = draw_call->n_used_samplers++;
        draw_call->samplers[index] = arrays[slot];
        render_batch.sampler(slot) = index;
      }
      else render_batch.sampler(slot) = static_cast<std::uint32_t>(it - draw_call->samplers.begin());
    }
    draw_call->index_count += batch.index_count;
  }
  return true;
}

void WMOGroupRender::unload()
{
  if (!_uploaded)
  {
    _upload_attempted = false;
    return;
  }

  _shared_mesh.reset();
  _vertex_array.unload();
  _buffers.unload();

  gl.deleteTextures(1, &_render_batch_tex);
  _render_batch_tex = 0;

  _uploaded = false;
  _reload_before_upload = true;
  _upload_attempted = false;
  _vao_is_setup = false;
}

void WMOGroupRender::setupVao(OpenGL::Scoped::use_program& wmo_shader)
{
  auto const* project = Noggit::Project::CurrentProject::get();
  bool const retail = _wmo_group->wmo->uses_file_data_ids() && project
      && project->projectVersion == Noggit::Project::ProjectVersion::RETAIL;
  {
    OpenGL::Scoped::vao_binder const _ (_vao);

    wmo_shader.attrib("position", _vertices_buffer, 3, GL_FLOAT, GL_FALSE, 0, 0);
    wmo_shader.attrib("normal", _normals_buffer, 3, GL_FLOAT, GL_FALSE, 0, 0);
    wmo_shader.attrib("texcoord", _texcoords_buffer, 2, GL_FLOAT, GL_FALSE, 0, 0);
    wmo_shader.attribi("batch_mapping", _render_batch_mapping_buffer, 1, GL_UNSIGNED_INT, 0, 0);

    if (_wmo_group->header.flags.has_two_motv)
    {
      wmo_shader.attrib("texcoord_2", _texcoords_buffer_2, 2, GL_FLOAT, GL_FALSE, 0, 0);
    }

    if (retail)
    {
      wmo_shader.attrib("texcoord_3", _texcoords_buffer_3, 2, GL_FLOAT, GL_FALSE, 0, 0);
      wmo_shader.attrib("texcoord_4", _texcoords_buffer_4, 2, GL_FLOAT, GL_FALSE, 0, 0);
      wmo_shader.attrib("material_weights", _material_weights_buffer, 4, GL_FLOAT, GL_FALSE, 0, 0);
      wmo_shader.attrib("material_blend_alpha", _material_blend_alpha_buffer, 1, GL_FLOAT, GL_FALSE, 0, 0);
    }

    // even if the 2 flags are set there's only one vertex color vector, the 2nd chunk is used for alpha only
    if (_wmo_group->header.flags.has_vertex_color || (!retail && _wmo_group->header.flags.use_mocv2_for_texture_blending))
    {
      wmo_shader.attrib("vertex_color", _vertex_colors_buffer, 4, GL_FLOAT, GL_FALSE, 0, 0);
    }

    // The element buffer binding is VAO state and must not be restored after the VAO scope.
    gl.bindBuffer(GL_ELEMENT_ARRAY_BUFFER, _indices_buffer);
  }

  _vao_is_setup = true;
}

static void bindWmoCall(WMOCombinedDrawCall const& draw_call, bool& backface_cull)
{
  if (backface_cull != draw_call.backface_cull)
  {
    if (draw_call.backface_cull)
    {
      gl.enable(GL_CULL_FACE);
    }
    else
    {
      gl.disable(GL_CULL_FACE);
    }

    backface_cull = draw_call.backface_cull;
  }

  if (draw_call.blend_mode >= 0)
  {
    auto const mode = draw_call.blend_mode;
    if (draw_call.terrain_transition)
    {
      gl.enable(GL_BLEND);
      gl.blendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    }
    else if (mode == 0 || mode == 1 || mode > 13) gl.disable(GL_BLEND);
    else gl.enable(GL_BLEND);
    gl.depthMask(wmoTransparent(mode) ? GL_FALSE : GL_TRUE);
    switch (mode)
    {
    case 2: gl.blendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA); break;
    case 3: gl.blendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE); break;
    case 4: gl.blendFunc(GL_DST_COLOR, GL_ZERO); break;
    case 5: gl.blendFunc(GL_DST_COLOR, GL_SRC_COLOR); break;
    case 6: gl.blendFuncSeparate(GL_DST_COLOR, GL_ONE, GL_DST_ALPHA, GL_ONE); break;
    case 7: gl.blendFunc(GL_ONE_MINUS_SRC_ALPHA, GL_ONE); break;
    case 8: gl.blendFunc(GL_ONE_MINUS_SRC_ALPHA, GL_ZERO); break;
    case 9: gl.blendFunc(GL_SRC_ALPHA, GL_ZERO); break;
    case 10: gl.blendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, GL_ONE); break;
    // No per-instance constant alpha is available: use the neutral full-opacity preview.
    case 11: gl.blendColor(0.f, 0.f, 0.f, 1.f); gl.blendFunc(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA); break;
    case 12: gl.blendFunc(GL_ONE, GL_ONE_MINUS_SRC_COLOR); break;
    case 13: gl.blendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); break;
    }
  }

  for(std::size_t i = 0; i < draw_call.samplers.size(); ++i)
  {
    if (draw_call.samplers[i] < 0)
      break;

    gl.activeTexture(static_cast<GLenum>(GL_TEXTURE0 + 1 + i));
    gl.bindTexture(GL_TEXTURE_2D_ARRAY, draw_call.samplers[i]);
  }
}

void WmoTransparency::drawTerrain(OpenGL::Scoped::use_program& shader)
{
  if (!hasTerrain()) return;
  // MOMT16 can lie over an ADT hole with the cave wall in a later MOBA.
  // Composite over that wall, then retain depth for water and glass.
  OpenGL::Scoped::depth_mask_setter<GL_TRUE> const depth;
  composite(shader, terrain);
}

void WmoTransparency::draw(OpenGL::Scoped::use_program& shader)
{
  if (empty()) return;
  OpenGL::Scoped::depth_mask_setter<GL_FALSE> const depth;
  composite(shader, items);
}

void WmoTransparency::composite(OpenGL::Scoped::use_program& shader, std::vector<Item>& queue)
{
  // Negative eye-space Z is in front. Preserve authored order for coplanar
  // layers. M2 cutouts behind these surfaces now contribute to the blend.
  std::stable_sort(queue.begin(), queue.end(), [](Item const& a, Item const& b)
                   { return a.viewZ < b.viewZ; });
  // Every group retains its own VAO and batch texture even in SSBO mode.
  // The earlier material and geometry passes may have switched mesh pages.
  if (GeometryPass::enabled(GeometryPass::WMO)) shader.uniform("geometryBase", -1);
  if (MaterialBatch::enabled(GeometryPass::WMO)) shader.uniform("recordBase", -1);
  OpenGL::Scoped::bool_setter<GL_BLEND, GL_TRUE> const blend;
  bool const previousCull = gl.isEnabled(GL_CULL_FACE) == GL_TRUE;
  bool cull = previousCull;
  for (auto const& item : queue)
  {
    auto const& call = *item.call;
    OpenGL::Scoped::vao_binder const vao(item.group->_vao);
    gl.activeTexture(GL_TEXTURE0);
    gl.bindTexture(GL_TEXTURE_BUFFER, item.group->_render_batch_tex);
    shader.uniform("transform", item.transform);
    shader.uniform("ambient_color", item.ambient[0]);
    shader.uniform("ambient_horizon_color", item.ambient[1]);
    shader.uniform("ambient_ground_color", item.ambient[2]);
    bindWmoCall(call, cull);
    gl.drawElements(GL_TRIANGLES, call.index_count, GL_UNSIGNED_SHORT,
                    reinterpret_cast<void*>(sizeof(std::uint16_t) * call.index_start));
  }
  if (previousCull != cull)
  {
    if (previousCull) gl.enable(GL_CULL_FACE);
    else gl.disable(GL_CULL_FACE);
  }
  gl.blendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  queue.clear();
}

void WMOGroupRender::draw(OpenGL::Scoped::use_program& wmo_shader,
                          glm::mat4 const& model_view, glm::mat4 const& transform,
                          std::array<glm::vec3, 3> const& ambient, WmoTransparency* transparency)
{
  if (!_uploaded)
  [[unlikely]]
  {
    if (_upload_attempted)
      return;

    upload();

    if (!_uploaded)
    [[unlikely]]
    {
      return;
    }
  }

  if (!_vao_is_setup)
  [[unlikely]]
  {
    setupVao(wmo_shader);
  }

  // Use the selected LOD's vertex bounds, which can extend beyond MOGP.
  if (auto* batch = MaterialBatch::get(GeometryPass::WMO))
    batch->groupBounds(_wmo_group->VertexBoxMin, _wmo_group->VertexBoxMax);
  if (queueOpaqueGroup(_shared_mesh.get(), _draw_calls)) return;
  bool const storage = GeometryPass::uses(GeometryPass::WMO);
  bool const shared = storage && GeometryPass::bind(_shared_mesh.get());
  if (storage) wmo_shader.uniform("geometryBase", shared ? int(_shared_mesh->start / 16) : -1);
  auto const firstIndex = shared ? _shared_mesh->firstIndex : 0u;
  OpenGL::Scoped::vao_binder const _ (shared ? _shared_mesh->page->vao.objectId() : _vao);

  if (!shared)
  {
    gl.activeTexture(GL_TEXTURE0);
    gl.bindTexture(GL_TEXTURE_BUFFER, _render_batch_tex);
  }

  bool backface_cull = true;
  gl.enable(GL_CULL_FACE);

  std::size_t nextBatch = 0;
  for (auto& draw_call : _draw_calls)
  {
    if (transparency && (draw_call.terrain_transition || wmoTransparent(draw_call.blend_mode)))
    {
      auto const eye = model_view * (transform * glm::vec4(draw_call.sort_center, 1.f));
      auto& queue = draw_call.terrain_transition ? transparency->terrain : transparency->items;
      if (std::isfinite(eye.z))
        queue.push_back({this, &draw_call, transform, ambient, eye.z});
      // Deferred calls have a one-to-one mapping to the original MOBA.
      ++nextBatch;
      continue;
    }
    if (queueWmo(shared ? _shared_mesh.get() : nullptr, draw_call)) continue;
    bindWmoCall(draw_call, backface_cull);

    if (!shared && indirectWmo(draw_call, _wmo_group->_batches, nextBatch)) continue;
    gl.drawElements (GL_TRIANGLES, draw_call.index_count, GL_UNSIGNED_SHORT, reinterpret_cast<void*>(sizeof(std::uint16_t) * (firstIndex + draw_call.index_start)));

  }

  if (!_draw_calls.empty() && _draw_calls.front().blend_mode >= 0)
  {
    gl.disable(GL_BLEND);
    gl.depthMask(GL_TRUE);
    gl.blendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  }
}

void WMOGroupRender::initRenderBatches()
{
  auto const* project = Noggit::Project::CurrentProject::get();
  bool const retail = _wmo_group->wmo->uses_file_data_ids() && project
      && project->projectVersion == Noggit::Project::ProjectVersion::RETAIL;
  _render_batch_mapping.resize(_wmo_group->_vertices.size());
  std::fill(_render_batch_mapping.begin(), _render_batch_mapping.end(), 0);

  _render_batches.resize(_wmo_group->_batches.size());
  if (_wmo_group->wmo->materials.empty())
  {
    if (!_wmo_group->_batches.empty())
      LogError << "Skipping WMO render-batch initialization with no materials." << std::endl;
    return;
  }

  bool const modern_wmo = _wmo_group->wmo->uses_file_data_ids();

  std::size_t batch_counter = 0;
  for (auto& batch : _wmo_group->_batches)
  {
    // some custom models have bugged batch.vertex_end as 0, avoid crash
    if (batch.vertex_end >= batch.vertex_start && batch.vertex_start < _render_batch_mapping.size())
    {
        auto const vertex_end = std::min<std::size_t>(batch.vertex_end, _render_batch_mapping.size() - 1);
        for (std::size_t i = 0; i < (vertex_end - batch.vertex_start + 1); ++i)
        {
          _render_batch_mapping[batch.vertex_start + i] = static_cast<unsigned>(batch_counter + 1);
        }
    }
    else
        LogError << "WMO has incorrect render batch data. batch.vertex_end < batch.vertex_start" << std::endl;

    std::uint32_t flags = retail ? WMORenderBatchFlags::eWMOBatch_RetailMaterials : 0;

    if (_wmo_group->header.flags.exterior_lit || _wmo_group->header.flags.exterior)
    {
      flags |= WMORenderBatchFlags::eWMOBatch_ExteriorLit;
    }
    if (_wmo_group->header.flags.has_vertex_color || (!retail && _wmo_group->header.flags.use_mocv2_for_texture_blending))
    {
      flags |= WMORenderBatchFlags::eWMOBatch_HasMOCV;
      // Only transition batches with preserved primary MOCV alpha carry
      // outdoor visibility. Legacy color fixup sets every alpha to one.
      if (retail && _wmo_group->wmo->flags.do_not_fix_vertex_color_alpha
          && batch_counter < _wmo_group->header.transparency_batches_count
          && _wmo_group->header.transparency_batches_count <= _wmo_group->_batches.size()
          && _wmo_group->_vertex_colors.size() == _wmo_group->_vertices.size())
        flags |= WMORenderBatchFlags::eWMOBatch_OutdoorTransition;
    }

    std::uint16_t const requested_material = modern_wmo && (batch.flags & 2) ? batch.unused[5] : batch.texture;
    if (!retail && requested_material >= _wmo_group->wmo->materials.size())
      LogError << "Invalid WMO material index " << requested_material
               << " during batch initialization; using material 0." << std::endl;
    auto const material_to_use = Noggit::Format::wmo_material_index(
        batch, modern_wmo, _wmo_group->wmo->materials.size());
    WMOMaterial const& mat (_wmo_group->wmo->materials[material_to_use]);
    if (retail)
      flags |= std::uint32_t(_wmo_group->wmo->material_missing_textures[material_to_use]) << 8;

    if (retail && (((mat.shader == 3 || mat.shader == 5 || mat.shader == 12) && mat.texture_offset_2 == 0) ||
        (mat.shader == 23 && mat.texture_offset_1 == 0) ||
        (mat.shader == 7 && mat.texture_offset_3 == 0)))
      flags |= WMORenderBatchFlags::eWMOBatch_NoEnvironment;

    if (mat.flags.unlit)
    {
      flags |= WMORenderBatchFlags::eWMOBatch_Unlit;
    }

    if (mat.flags.unfogged)
    {
      flags |= WMORenderBatchFlags::eWMOBatch_Unfogged;
    }

    if (mat.flags.sidn)
    {
      flags |= WMORenderBatchFlags::eWMOBatch_SIDN;
    }

    std::uint32_t alpha_test;

    switch (mat.blend_mode)
    {
      case 1:
        alpha_test = 1; // 224/255
        break;
      case 2:
      case 3:
      case 4:
      case 5:
      case 6:
        alpha_test = 2;
        break;
      case 0:
      default:
        alpha_test = 0;
        break;
    }

    if (retail && mat.blend_mode >= 2 && mat.blend_mode <= 13) alpha_test = 2;

    auto sidn_color =
      (std::uint32_t(mat.sidn_color.a) << 24) |
      (std::uint32_t(mat.sidn_color.r) << 16) |
      (std::uint32_t(mat.sidn_color.g) << 8) |
      std::uint32_t(mat.sidn_color.b);

    _render_batches[batch_counter] = WMORenderBatch{flags, mat.shader, 0, 0, 0, 0, alpha_test, sidn_color};

    batch_counter++;
  }
}
