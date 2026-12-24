// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <noggit/rendering/DetailDoodadRender.hpp>
#include <noggit/rendering/DetailDoodadBlend.hpp>

#include <noggit/MapChunk.h>
#include <noggit/RetailGroundEffects.hpp>
#include <noggit/Model.h>
#include <noggit/rendering/ModelRender.hpp>
#include <noggit/TextureManager.h>

#include <opengl/context.hpp>
#include <opengl/context.inl>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <QOpenGLContext>
#include <QScopeGuard>

namespace Noggit::Rendering
{
  namespace
  {
    struct DDVertex
    {
      glm::vec3 pos;
      glm::vec3 normal;
      std::uint32_t color; // Normalized MCCV.rgb and MCSH.a, independent of texture opacity.
      glm::vec2 uv;
    };

    // the client computes doodad rotations on its own axes; conjugate its
    // matrices into noggit space instead of re-deriving them, so the math
    // below can stay a verbatim port of the binary.
    // client world direction -> noggit world direction: (x, y, z) -> (-y, z, -x)
    glm::mat3 const client_to_noggit{ { 0.f, 0.f, -1.f }, { -1.f, 0.f, 0.f }, { 0.f, 1.f, 0.f } };
    // noggit model space -> client model space, undoes Model.cpp's
    // fixCoordSystem (x, y, z) -> (x, z, -y) applied to the loaded vertices
    glm::mat3 const noggit_model_to_client{ { 1.f, 0.f, 0.f }, { 0.f, 0.f, 1.f }, { 0.f, -1.f, 0.f } };

    // A terrain AABB alone would clip large plants at the edge of the view.
    // Only scan mesh data on cold, off-screen chunks. Both rotation paths
    // preserve length, so an origin-centred radius covers every orientation.
    std::optional<DetailDoodadBounds> deferredBounds(ChunkDetailDoodads const& cache, math::frustum const& view)
    {
      DetailDoodadBounds bounds;
      float scale = 0.f;
      for (auto const& placement : cache.placements)
      {
        bounds.include(placement.pos);
        scale = std::max(scale, std::abs(placement.scale));
      }
      if (bounds.visible(view)) return std::nullopt;

      float radius2 = 0.f;
      for (auto const& ref : cache.models)
      {
        auto const* model = ref.get();
        // A later arrival can extend the bounds. Keep partial builds working.
        if (!model->finishedLoading() || model->loading_failed()) return std::nullopt;
        for (auto const& v : model->vertexData())
          radius2 = std::max(radius2, glm::dot(v.position, v.position));
      }
      float const padding = std::sqrt(radius2) * scale * 1.001f;
      bounds.low -= padding;
      bounds.high += padding;
      if (bounds.visible(view)) return std::nullopt;
      return bounds;
    }
  }

  void DetailDoodadRender::deleteBuffers(ChunkGL& gl_data)
  {
    if (gl_data.vao)
    {
      gl.deleteVertexArray(1, &gl_data.vao);
      gl.deleteBuffers(1, &gl_data.vbo);
      gl.deleteBuffers(1, &gl_data.ibo);
      gl_data.vao = gl_data.vbo = gl_data.ibo = 0;
    }
    gl_data.batches.clear();
    gl_data.pending_models.clear();
    gl_data.ready = false;
  }

  void DetailDoodadRender::build(ChunkGL& gl_data, ChunkDetailDoodads* cache)
  {
    gl_data.pending_models.clear();
    auto& stats = cache->stats;
    stats.pending = stats.rejected = stats.batched = 0;
    struct ModelGeo
    {
      bool pending = false;
      Model* model = nullptr;
      unsigned int texture_id = 0;
      std::uint32_t vertex_start = 0;
      std::uint32_t vertex_count = 0;
      std::uint32_t index_start = 0;
      std::uint32_t index_count = 0;
      std::uint16_t blend = 1;
    };

    std::vector<ModelGeo> geo(cache->models.size());
    for (std::size_t i = 0; i < cache->models.size(); ++i)
    {
      Model* model = cache->models[i].get();
      if (!model->finishedLoading() && !model->loading_failed())
      {
        geo[i].pending = true;
        gl_data.pending_models.push_back(i);
        continue;
      }

      if (model->loading_failed()
        || model->skin_load_failed()
        || model->renderer()->renderPasses().empty()
        || model->vertexData().empty())
      {
        continue;
      }

      // detail doodads never go through the regular M2 draw path, so the
      // lazy first-draw upload that fills Model::_textures hasn't happened
      if (!model->renderer()->uploaded())
      {
        model->renderer()->upload();
      }

      auto const& passes = model->renderer()->renderPasses();

      // the client only draws submesh 0 with the first batch's texture
      auto const pass = std::min_element(passes.begin(), passes.end()
        , [](auto const& a, auto const& b) { return a.index_start < b.index_start; });

      if (!pass->index_count || pass->textures[0] >= model->textureLookup().size())
      {
        continue;
      }

      // resolved like ModelRenderPass::bindTexture
      std::uint16_t const tex = model->textureLookup()[pass->textures[0]];
      if (tex >= model->textureRefs().size())
      {
        continue;
      }

      // SKIN index_start can exceed 65535. Resolve the real vertex range
      // after the model's index lookup, before allocating merged buffers.
      auto const span = DetailDoodads::vertexSpan(model->indexData(), model->vertexData().size(),
                                                   pass->index_start, pass->index_count);
      if (!span.count) continue;
      ModelGeo& g = geo[i];
      g.model = model;
      g.texture_id = tex;
      g.blend = pass->blend_mode;
      g.vertex_start = span.start;
      g.vertex_count = span.count;
      g.index_start = pass->index_start;
      g.index_count = pass->index_count;
    }

    auto const budget = static_cast<unsigned>(std::min(std::clamp(cache->density, 16, 256) * 64, 4096));
    DetailDoodads::DrawGroups plan{cache->retail, budget};
    for (std::size_t pi = 0; pi < cache->placements.size(); ++pi)
    {
      ModelGeo const& g = geo[cache->placements[pi].model_index];
      if (g.pending) ++stats.pending;
      else if (!g.model || !plan.add(g.model->textureRefs()[g.texture_id].get(), static_cast<std::uint32_t>(pi),
                                    g.vertex_count, g.index_count, g.blend))
        ++stats.rejected;
      else ++stats.batched;
    }

    plan.orderMaterials();
    std::vector<DDVertex> vertices;
    std::vector<std::uint32_t> indices;
    vertices.reserve(plan.vertexCount);
    indices.reserve(plan.indexCount);
    gl_data.batches.clear();
    gl_data.batches.reserve(plan.groups.size());

    for (auto const& sb : plan.groups)
    {

      DetailDoodadBounds bounds;
      std::size_t const batch_index_offset = indices.size();

      // CDetailDoodad::BuildVertexBuffer (0x7B1B50) keeps 4 rotation
      // matrices per batch with a dirty mask keyed on facetIdx & 0xFC (cell)
      // and facetIdx & 3 (sub-triangle): in a run of aligned instances on
      // one cell only the first to hit each sub-triangle builds a matrix
      // from its own angle, the rest reuse it. A genuine client quirk that
      // identical facing requires; upright instances neither use nor
      // invalidate the cache.
      glm::mat3 cached_rot[4];
      std::uint16_t cached_cell = 0xFFFF;
      std::uint8_t cached_mask = 0;

      for (std::uint32_t pi : sb.members)
      {
        auto const& p = cache->placements[pi];
        ModelGeo const& g = geo[p.model_index];
        auto const& model_vertices = g.model->vertexData();
        auto const& model_indices = g.model->indexData();

        glm::mat3 rot3;
        if (p.terrain_align)
        {
          std::uint16_t const cell = p.facet_idx & 0xFC;
          int const slot = p.facet_idx & 3;
          if (cell != cached_cell)
          {
            cached_cell = cell;
            cached_mask = 0;
          }
          // A Retail model may restrict its rotation to part of the circle.
          // Reusing a different placement's angle can violate that interval.
          if (cache->retail || !(cached_mask & (1 << slot)))
          {
            // the client's deterministic terrain-aligned basis
            // (BuildRotationMatrix @0x7B1000) from the facet normal
            // n = (a,b,c) on client axes; rows 0/1 span the terrain plane
            // and get spun about the normal (row 2) by the instance angle
            float const a = -p.normal.z;
            float const b = -p.normal.x;
            float const c = p.normal.y;
            float const L = std::sqrt(b * b + c * c);
            float const iL = 1.0f / L;
            glm::vec3 const r0{ -L, a * b * iL, a * c * iL };
            glm::vec3 const r1{ 0.f, c * iL, -b * iL };
            glm::vec3 const r2{ a, b, c };
            float const cs = std::cos(p.rot);
            float const sn = std::sin(p.rot);
            // the client transform is v' = v.x*row0 + v.y*row1 + v.z*row2,
            // i.e. the rows as glm columns
            cached_rot[slot] = client_to_noggit
                             * glm::mat3(cs * r0 + sn * r1, cs * r1 - sn * r0, r2)
                             * noggit_model_to_client;
            cached_mask |= static_cast<std::uint8_t>(1 << slot);
          }
          rot3 = cached_rot[slot];
        }
        else
        {
          // upright: a plain spin about the client's up axis, per instance
          float const cs = std::cos(p.rot);
          float const sn = std::sin(p.rot);
          rot3 = client_to_noggit
               * glm::mat3(glm::vec3(cs, sn, 0.f), glm::vec3(-sn, cs, 0.f), glm::vec3(0.f, 0.f, 1.f))
               * noggit_model_to_client;
        }

        std::uint32_t const base_vertex = static_cast<std::uint32_t>(vertices.size());

        for (std::uint32_t v = 0; v < g.vertex_count; ++v)
        {
          auto const& mv = model_vertices[g.vertex_start + v];
          DDVertex out;
          out.pos = rot3 * mv.position * p.scale + p.pos;
          out.normal = p.normal;
          out.color = p.color;
          out.uv = mv.texcoords[0];
          bounds.include(out.pos);
          vertices.push_back(out);
        }

        for (std::uint32_t idx = 0; idx < g.index_count; ++idx)
        {
          indices.push_back(base_vertex + (model_indices[g.index_start + idx] - g.vertex_start));
        }
      }

      std::size_t const count = indices.size() - batch_index_offset;
      if (count)
      {
        ModelGeo const& bg = geo[cache->placements[sb.members.front()].model_index];
        gl_data.batches.push_back({ bg.model, bg.texture_id
                                  , static_cast<std::uint32_t>(sb.members.size())
                                  , static_cast<int>(count)
                                  , batch_index_offset * sizeof(std::uint32_t), bounds, sb.blend });
      }
    }

    if (!indices.empty())
    {
      if (!gl_data.vao)
      {
        gl.genVertexArrays(1, &gl_data.vao);
        gl.genBuffers(1, &gl_data.vbo);
        gl.genBuffers(1, &gl_data.ibo);
      }

      gl.bufferData<GL_ARRAY_BUFFER, DDVertex>(gl_data.vbo, vertices, GL_STATIC_DRAW);
      gl.bufferData<GL_ELEMENT_ARRAY_BUFFER, std::uint32_t>(gl_data.ibo, indices, GL_STATIC_DRAW);
    }

    gl_data.revision = cache->revision;
    gl_data.ready = true;
  }

  void DetailDoodadRender::drawChunk(OpenGL::Scoped::use_program& shader, MapChunk* chunk, ChunkDetailDoodads* cache, int frame,
                                     math::frustum const& view)
  {
    ChunkGL& gl_data = _chunks[chunk];
    gl_data.last_frame = frame;

    cache->stats.drawn = 0;
    // Never inspect indices from a previous revision. Rebuild only when
    // another model settles, not every frame during an asynchronous load.
    bool const rebuild = gl_data.revision != cache->revision || !gl_data.ready
        || std::any_of(gl_data.pending_models.begin(), gl_data.pending_models.end(), [&](std::size_t i) {
          auto const& model = cache->models[i];
          return model->finishedLoading() || model->loading_failed();
        });
    if (rebuild)
    {
      if (gl_data.deferred_bounds && gl_data.revision == cache->revision)
      {
        if (!gl_data.deferred_bounds->visible(view)) return;
      }
      else if (!view.intersects(chunk->vmax, chunk->vmin))
      {
        gl_data.deferred_bounds = deferredBounds(*cache, view);
        if (gl_data.deferred_bounds)
        {
          deleteBuffers(gl_data);
          gl_data.revision = cache->revision;
          cache->stats.pending = cache->stats.rejected = cache->stats.batched = 0;
          return;
        }
      }
      gl_data.deferred_bounds.reset();
      build(gl_data, cache);
    }

    if (gl_data.batches.empty())
    {
      return;
    }

    auto const first = std::find_if(gl_data.batches.begin(), gl_data.batches.end(),
                                    [&](Batch const& b) { return b.bounds.visible(view); });
    // A new VAO needs its attributes configured even if no batch is visible yet.
    if (!rebuild && first == gl_data.batches.end()) return;
    OpenGL::Scoped::vao_binder const _ (gl_data.vao);

    // All chunks use one program. Attribute pointers and the element buffer
    // belong to this VAO and stay valid until its buffers are rebuilt.
    if (rebuild)
    {
      gl.bindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl_data.ibo);
      OpenGL::Scoped::buffer_binder<GL_ARRAY_BUFFER> const binder (gl_data.vbo);
      shader.attrib("position", 3, GL_FLOAT, GL_FALSE, sizeof(DDVertex), reinterpret_cast<void*>(offsetof(DDVertex, pos)));
      shader.attrib("normal", 3, GL_FLOAT, GL_FALSE, sizeof(DDVertex), reinterpret_cast<void*>(offsetof(DDVertex, normal)));
      shader.attrib("color", 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(DDVertex), reinterpret_cast<void*>(offsetof(DDVertex, color)));
      shader.attrib("uv", 2, GL_FLOAT, GL_FALSE, sizeof(DDVertex), reinterpret_cast<void*>(offsetof(DDVertex, uv)));
    }

    // The program defaults to cutout mode and is shared by all chunks.
    // Only chunks with a visible blended card require GL state queries.
    std::optional<DetailDoodadBlend> blended;
    auto const restoreMaterial = qScopeGuard([&] {
      if (blended) shader.uniform("detail_blend", 0);
    });
    for (auto it = first; it != gl_data.batches.end(); ++it)
    {
      auto const& batch = *it;
      if (it != first && !batch.bounds.visible(view)) continue;
      auto const& texture = batch.model->textureRefs()[batch.texture_id];
      if (!texture->is_uploaded())
      {
        texture->upload();
        if (!texture->is_uploaded()) continue;
      }
      gl.activeTexture(GL_TEXTURE0);
      gl.bindTexture(GL_TEXTURE_2D_ARRAY, texture->texture_array());
      shader.uniform("tex_index", texture->array_index());
      if (batch.blend > 1)
      {
        if (!blended) blended.emplace(*gl.getCurrentContext()->functions());
        blended->apply(batch.blend);
        shader.uniform("detail_blend", static_cast<int>(batch.blend));
      }

      gl.drawElements(GL_TRIANGLES, batch.index_count, GL_UNSIGNED_INT
        , reinterpret_cast<void*>(batch.index_offset_bytes));
      cache->stats.drawn += batch.placements;
    }
  }

  void DetailDoodadRender::endFrame(int frame)
  {
    for (auto it = _chunks.begin(); it != _chunks.end();)
    {
      // dropped out of range or unloaded a while ago: free the buffers.
      // only GL handles are touched, the chunk pointer is never dereferenced
      if (frame - it->second.last_frame > 120 || frame < it->second.last_frame)
      {
        deleteBuffers(it->second);
        it = _chunks.erase(it);
      }
      else
      {
        ++it;
      }
    }
  }

  void DetailDoodadRender::unload()
  {
    for (auto& pair : _chunks)
    {
      deleteBuffers(pair.second);
    }
    _chunks.clear();
  }
}
