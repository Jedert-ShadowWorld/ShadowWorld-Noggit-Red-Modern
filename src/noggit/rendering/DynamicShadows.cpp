// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include "DynamicShadows.hpp"
#include <noggit/World.h>
#include <noggit/MapTile.h>
#include <noggit/Model.h>
#include <noggit/ModelInstance.h>
#include <noggit/TextureManager.h>
#include <noggit/WMOInstance.h>
#include <noggit/formats/WmoMaterial.hpp>
#include <noggit/formats/WmoPlaneGroup.hpp>
#include <noggit/project/CurrentProject.hpp>
#include <opengl/shader.hpp>
#include <external/tsl/robin_set.h>

#include <QOpenGLContext>
#include <QOpenGLFunctions_4_1_Core>
#include <cstddef>
#include <unordered_map>

namespace Noggit::Rendering
{
  using namespace ShadowProjection;

  namespace
  {
    using GL = QOpenGLFunctions_4_1_Core;
    constexpr int shadowUnit = 18; // terrain uses 0..17

    // Uploading a cold caster can also bind a buffer texture on unit zero.
    // The temporary VAO keeps mesh state and EBO bindings out of the main VAOs
    // and drops references to streamed buffers at the end of this pass.
    struct DepthPass
    {
      GL& f;
      GLint drawFbo, readFbo, viewport[4], vao, array, buffer, active;
      GLint tex2d, arrayTexture, bufferTexture, bones, sampler, depthFunc;
      GLboolean depthMask, depthTest, cull, scissor, offset;
      GLuint temporary = 0;

      explicit DepthPass(GL& functions) : f(functions)
      {
        f.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
        f.glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
        f.glGetIntegerv(GL_VIEWPORT, viewport);
        f.glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
        f.glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &array);
        f.glGetIntegerv(GL_TEXTURE_BUFFER, &buffer);
        f.glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        f.glActiveTexture(GL_TEXTURE1);
        f.glGetIntegerv(GL_TEXTURE_BINDING_BUFFER, &bones);
        f.glActiveTexture(GL_TEXTURE0);
        f.glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex2d);
        f.glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &arrayTexture);
        f.glGetIntegerv(GL_TEXTURE_BINDING_BUFFER, &bufferTexture);
        f.glGetIntegerv(GL_SAMPLER_BINDING, &sampler);
        f.glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
        f.glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
        depthTest = f.glIsEnabled(GL_DEPTH_TEST);
        cull = f.glIsEnabled(GL_CULL_FACE);
        scissor = f.glIsEnabled(GL_SCISSOR_TEST);
        offset = f.glIsEnabled(GL_POLYGON_OFFSET_FILL);
        f.glGenVertexArrays(1, &temporary);
        f.glBindVertexArray(temporary);
        f.glBindSampler(0, 0);
        f.glEnable(GL_DEPTH_TEST);
        f.glDepthMask(GL_TRUE);
        f.glDepthFunc(GL_LESS);
        f.glDisable(GL_CULL_FACE); // thin leaves and one-sided walls
        f.glDisable(GL_SCISSOR_TEST);
        f.glDisable(GL_POLYGON_OFFSET_FILL); // receiver handles slope bias
      }

      ~DepthPass()
      {
        f.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, drawFbo);
        f.glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo);
        f.glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        f.glBindVertexArray(vao);
        f.glDeleteVertexArrays(1, &temporary);
        f.glBindBuffer(GL_ARRAY_BUFFER, array);
        f.glBindBuffer(GL_TEXTURE_BUFFER, buffer);
        f.glActiveTexture(GL_TEXTURE1);
        f.glBindTexture(GL_TEXTURE_BUFFER, bones);
        f.glActiveTexture(GL_TEXTURE0);
        f.glBindTexture(GL_TEXTURE_2D, tex2d);
        f.glBindTexture(GL_TEXTURE_2D_ARRAY, arrayTexture);
        f.glBindTexture(GL_TEXTURE_BUFFER, bufferTexture);
        f.glBindSampler(0, sampler);
        f.glActiveTexture(active);
        f.glDepthFunc(depthFunc);
        f.glDepthMask(depthMask);
        if (!depthTest) f.glDisable(GL_DEPTH_TEST);
        if (cull) f.glEnable(GL_CULL_FACE);
        if (scissor) f.glEnable(GL_SCISSOR_TEST);
        if (offset) f.glEnable(GL_POLYGON_OFFSET_FILL);
      }
    };

    blp_texture* diffuseTexture(Model& model, ModelRenderPass const& pass)
    {
      auto const index = pass.textures[0];
      if (!pass.texture_count || index >= model.textureLookup().size()) return nullptr;
      auto const slot = model.textureLookup()[index];
      if (slot >= model._specialTextures.size()) return nullptr;
      auto const type = model._specialTextures[slot];
      if (type == -1)
        return slot < model.textureRefs().size() ? model.textureRefs()[slot].get() : nullptr;
      auto const it = model._replaceTextures.find(type);
      return it != model._replaceTextures.end() ? it->second.get() : nullptr;
    }
  }

  DynamicShadows::DynamicShadows() = default;
  DynamicShadows::~DynamicShadows() = default;

  DynamicShadows::Frame::Frame(GL& f, unsigned texture) : _gl(&f)
  {
    GLint active;
    f.glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    f.glActiveTexture(GL_TEXTURE0 + shadowUnit);
    f.glGetIntegerv(GL_TEXTURE_BINDING_2D, &_texture);
    f.glGetIntegerv(GL_SAMPLER_BINDING, &_sampler);
    f.glBindTexture(GL_TEXTURE_2D, texture);
    f.glBindSampler(shadowUnit, 0);
    f.glActiveTexture(active);
  }

  DynamicShadows::Frame::~Frame()
  {
    if (!_gl) return;
    GLint active;
    _gl->glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    _gl->glActiveTexture(GL_TEXTURE0 + shadowUnit);
    _gl->glBindTexture(GL_TEXTURE_2D, _texture);
    _gl->glBindSampler(shadowUnit, _sampler);
    _gl->glActiveTexture(active);
  }

  bool DynamicShadows::prepare(GL& f)
  {
    if (_fbo) return true;
    _program.reset(new OpenGL::program{
        {GL_VERTEX_SHADER, OpenGL::shader::src_from_qrc("dynamic_shadow_vs")},
        {GL_FRAGMENT_SHADER, OpenGL::shader::src_from_qrc("dynamic_shadow_fs")}});
    f.glGenTextures(1, &_depth);
    f.glBindTexture(GL_TEXTURE_2D, _depth);
    f.glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, resolution, resolution, 0,
                   GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
    f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    f.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    f.glGenFramebuffers(1, &_fbo);
    f.glBindFramebuffer(GL_FRAMEBUFFER, _fbo);
    f.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, _depth, 0);
    f.glDrawBuffer(GL_NONE);
    f.glReadBuffer(GL_NONE);
    if (f.glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
    {
      unload();
      return false;
    }
    f.glGenBuffers(1, &_transforms);
    return true;
  }

  void DynamicShadows::unload()
  {
    _ready = false;
    _program.reset();
    if (auto* ctx = QOpenGLContext::currentContext())
      if (auto* f = ctx->versionFunctions<GL>())
      {
        f->glDeleteFramebuffers(1, &_fbo);
        f->glDeleteTextures(1, &_depth);
        f->glDeleteBuffers(1, &_transforms);
      }
    _fbo = _depth = _transforms = 0;
  }

  DynamicShadows::Frame DynamicShadows::render(World& world, WorldRenderParams const& settings,
                                               glm::vec3 const& camera, glm::vec3 const& towardsSun)
  {
    _ready = false;
    if (!settings.draw_dynamic_shadows || settings.minimap_render || settings.secondary_view
        || settings.display_mode != display_mode::in_3D || !(towardsSun.y > .001f))
      return {};
    auto* ctx = QOpenGLContext::currentContext();
    auto* f = ctx ? ctx->versionFunctions<GL>() : nullptr;
    if (!f) return {};
    _matrix = lightMatrix(camera, glm::normalize(towardsSun));
    {
      DepthPass state(*f);
      if (!prepare(*f)) return {};
      f->glBindFramebuffer(GL_DRAW_FRAMEBUFFER, _fbo);
      f->glViewport(0, 0, resolution, resolution);
      constexpr GLfloat clear = 1.f;
      f->glClearBufferfv(GL_DEPTH, 0, &clear);
      drawCasters(*f, world, settings);
    }
    _ready = true;
    return Frame(*f, _depth);
  }

  void DynamicShadows::bind(OpenGL::Scoped::use_program& receiver) const
  {
    // A sampler2DShadow must not alias a different sampler type, even if the
    // run-time branch skips all depth comparisons.
    receiver.uniform("dynamic_shadow_map", shadowUnit);
    receiver.uniform("dynamic_shadow_params", glm::vec4(_ready ? 1.f : 0.f, 1.f / resolution,
                                                       texel / depthRange, .85f));
    if (_ready) receiver.uniform("dynamic_shadow_matrix", _matrix);
  }

  void DynamicShadows::drawCasters(GL& f, World& world, WorldRenderParams const& settings)
  {
    auto const* project = Noggit::Project::CurrentProject::get();
    bool const retail = project && project->projectVersion == Noggit::Project::ProjectVersion::RETAIL;
    // Prime buckets avoid clustering aligned pointers. No per-placement
    // node allocation and no object references retained across frames.
    tsl::robin_pg_set<SceneObject*> submitted;
    std::unordered_map<Model*, std::vector<glm::mat4>> models;
    std::vector<WMOInstance*> buildings;
    auto inVolume = [&](auto const& box) { return intersects(_matrix, box[0], box[1]); };
    auto addModel = [&](ModelInstance& instance)
    {
      auto* model = instance.model.get();
      if (!model->finishedLoading() || model->loading_failed() || model->skin_load_failed()
          || model->indexData().empty() || (!settings.draw_hidden_models && model->is_hidden())
          || !inVolume(instance.getExtents())) return;
      models[model].push_back(instance.transformMatrix());
    };
    auto addObject = [&](SceneObject* object)
    {
      if (!object || (settings.object_filter && !settings.object_filter->visible(object->uid))) return;
      if (object->which() == eMODEL)
      {
        if (settings.draw_models && submitted.insert(object).second)
          addModel(*static_cast<ModelInstance*>(object));
        return;
      }
      if (object->which() != eWMO || !submitted.insert(object).second) return;
      auto& instance = *static_cast<WMOInstance*>(object);
      auto* wmo = instance.wmo.get();
      if (!wmo->finishedLoading() || wmo->loading_failed()
          || (!settings.draw_hidden_models && wmo->is_hidden()) || !inVolume(instance.getExtents())) return;
      buildings.push_back(&instance);
      if (settings.draw_wmo_doodads)
        instance.visit_doodads(settings.draw_hidden_models, settings.draw_wmo_exterior,
            [&](wmo_doodad_instance& doodad, std::uint16_t) { addModel(doodad); });
    };
    // Visit streamed tiles in the light volume, without changing camera
    // occlusion flags, picking data, frame IDs or particle simulation.
    for (auto* tile : world.mapIndex.loaded_tiles())
    {
      if (!inVolume(tile->getCombinedExtents())) continue;
      for (auto const& [asset, instances] : tile->getObjectInstances())
      {
        if (!asset->finishedLoading() || asset->loading_failed()) continue;
        for (auto* instance : instances)
          if (settings.draw_wmo || instance->which() != eWMO) addObject(instance);
      }
    }
    if (world.mapIndex.hasAGlobalWMO()) addObject(world.getObjectInstance(world.mWmoEntry.uniqueID));

    if (models.empty() && buildings.empty()) return;
    OpenGL::Scoped::use_program shader(*_program);
    shader.uniform("light_matrix", _matrix);
    shader.uniform("diffuse", 0);
    shader.uniform("bones", 1);
    shader.uniform("animated", false);
    shader.uniform("instanced", false);
    shader.uniform("uv_matrix", glm::mat4(1.f));
    f.glEnableVertexAttribArray(0);
    f.glEnableVertexAttribArray(1);
    bool usingCutout = false;
    shader.uniform("cutout", glm::vec2(0.f));
    auto opaque = [&]()
    {
      if (usingCutout)
      {
        shader.uniform("cutout", glm::vec2(0.f));
        usingCutout = false;
      }
    };
    auto cutout = [&](blp_texture* texture, float threshold)
    {
      if (!texture || !texture->finishedLoading() || texture->loading_failed()) return false;
      texture->upload();
      if (!texture->is_uploaded() || !texture->texture_array() || texture->array_index() < 0) return false;
      f.glBindTexture(GL_TEXTURE_2D_ARRAY, texture->texture_array());
      shader.uniform("cutout", glm::vec2(float(texture->array_index()), threshold));
      usingCutout = true;
      return true;
    };
    auto offset = [](std::size_t n) { return reinterpret_cast<void const*>(n); };

    for (auto* instance : buildings)
    {
      auto& wmo = *instance->wmo.get();
      if (wmo.materials.empty()) continue;
      bool const modern = wmo.uses_file_data_ids();
      auto const transform = instance->transformMatrix();
      auto const local = _matrix * transform;
      shader.uniform("placement", transform);
      for (auto& group : wmo.groups)
      {
        if (Noggit::Format::isWmoHelperGroup(modern, group.groupFlags())
            || (!settings.draw_wmo_exterior && !group.is_indoor())
            || !group.drawTriangles() || !intersects(local, group.VertexBoxMin, group.VertexBoxMax)) continue;
        auto* mesh = group.renderer();
        if (!mesh->prepare()) continue;
        // The ordinary VBOs also exist on the shared-geometry path. Their
        // index offsets are local to the group and their CPU UV copy is gone.
        f.glBindBuffer(GL_ARRAY_BUFFER, mesh->_vertices_buffer);
        f.glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, nullptr);
        f.glBindBuffer(GL_ARRAY_BUFFER, mesh->_texcoords_buffer);
        f.glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        f.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh->_indices_buffer);
        auto draw = [&](std::size_t first, GLsizei count)
        {
          f.glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, offset(first * sizeof(std::uint16_t)));
        };
        OpaqueShadowRun run;
        for (auto const& batch : group._batches)
        {
          if (!batch.index_count || batch.index_start > group._indices.size()
              || batch.index_count > group._indices.size() - batch.index_start) continue;
          auto const slot = Noggit::Format::wmo_material_index(batch, modern, wmo.materials.size());
          auto const& material = wmo.materials[slot];
          if (material.blend_mode > 1) continue;
          bool const forceOpaque = retail && modern &&
              (material.shader == 3 || material.shader == 4 || material.shader == 5
               || material.shader == 13 || material.shader == 17);
          if (material.blend_mode == 0 || forceOpaque)
          {
            opaque();
            run.append(batch.index_start, batch.index_count, draw);
            continue;
          }
          run.flush(draw);
          auto index = material.texture1;
          if (retail && modern)
          {
            if (slot >= wmo.material_textures.size()) continue;
            // Shader 23 reserves stage zero for the environment map.
            index = wmo.material_textures[slot][material.shader == 23 ? 1 : 0];
          }
          if (index >= wmo.textures.size() || !cutout(wmo.textures[index].get(), 224.f / 255.f)) continue;
          draw(batch.index_start, batch.index_count);
        }
        run.flush(draw);
      }
    }

    // One instance stream per M2 asset, shared by all its opaque geosets.
    if (models.empty()) return;
    shader.uniform("instanced", true);
    f.glBindBuffer(GL_ARRAY_BUFFER, _transforms);
    for (GLuint i = 0; i < 4; ++i)
    {
      f.glEnableVertexAttribArray(4 + i);
      f.glVertexAttribDivisor(4 + i, 1);
      f.glVertexAttribPointer(4 + i, 4, GL_FLOAT, GL_FALSE, sizeof(glm::mat4), offset(i * sizeof(glm::vec4)));
    }
    f.glEnableVertexAttribArray(2);
    f.glEnableVertexAttribArray(3);
    for (auto const& [model, placements] : models)
    {
      auto* mesh = model->renderer();
      if (!mesh->uploaded()) mesh->upload();
      if (!mesh->uploaded() || model->trans <= 0.f) continue;
      f.glBindBuffer(GL_ARRAY_BUFFER, _transforms);
      f.glBufferData(GL_ARRAY_BUFFER, placements.size() * sizeof(glm::mat4), placements.data(), GL_STREAM_DRAW);
      f.glBindBuffer(GL_ARRAY_BUFFER, mesh->_vertices_buffer);
      f.glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(ModelVertex), offset(offsetof(ModelVertex, position)));
      f.glVertexAttribIPointer(2, 4, GL_UNSIGNED_BYTE, sizeof(ModelVertex), offset(offsetof(ModelVertex, weights)));
      f.glVertexAttribIPointer(3, 4, GL_UNSIGNED_BYTE, sizeof(ModelVertex), offset(offsetof(ModelVertex, bones)));
      f.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh->_indices_buffer);
      bool const animated = mesh->_bone_matrices_buf_tex && !model->bone_matrices.empty();
      shader.uniform("animated", animated);
      if (animated)
      {
        // Reuse the last evaluated pose, including edits made by picking.
        // Never advance the animation clock a second time for shadows.
        mesh->updateBoneMatrices();
        f.glActiveTexture(GL_TEXTURE1);
        f.glBindTexture(GL_TEXTURE_BUFFER, mesh->_bone_matrices_buf_tex);
        f.glActiveTexture(GL_TEXTURE0);
      }
      auto draw = [&](std::size_t first, GLsizei count)
      {
        f.glDrawElementsInstanced(GL_TRIANGLES, count, GL_UNSIGNED_SHORT,
                                  offset(first * sizeof(std::uint16_t)), static_cast<GLsizei>(placements.size()));
      };
      OpaqueShadowRun run;
      std::size_t boundUV = sizeof(ModelVertex);
      for (auto const& pass : mesh->renderPasses())
      {
        if (!pass.index_count || pass.surface_decal || !pass.pixel_shader
            || pass.submesh >= model->showGeosets.size() || !model->showGeosets[pass.submesh]
            || pass.renderflag_index >= model->_render_flags.size()
            || pass.index_start > model->indexData().size()
            || pass.index_count > model->indexData().size() - pass.index_start) continue;
        auto const& flags = model->_render_flags[pass.renderflag_index];
        if (flags.blend > 1 || flags.flags.billboard || flags.flags.z_buffered) continue;
        auto const uv = pass.tu_lookups[0] == texture_unit_lookup::t2 ? sizeof(glm::vec2) : 0;
        if (flags.blend == 1) run.flush(draw);
        if (boundUV != uv && (flags.blend == 1 || boundUV == sizeof(ModelVertex)))
        {
          f.glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(ModelVertex),
                                  offset(offsetof(ModelVertex, texcoords) + uv));
          boundUV = uv;
        }
        if (flags.blend == 0)
        {
          opaque();
          run.append(pass.index_start, pass.index_count, draw);
          continue;
        }
        if (!cutout(diffuseTexture(*model, pass), (retail ? 128.f : 224.f) / 255.f)) continue;
        auto const lookup = pass.uv_animations[0];
        auto const anim = lookup < model->_texture_animation_lookups.size()
            ? model->_texture_animation_lookups[lookup] : -1;
        shader.uniform("uv_matrix", anim >= 0 && std::size_t(anim) < model->_texture_animations.size()
            ? model->_texture_animations[anim].mat : glm::mat4(1.f));
        draw(pass.index_start, pass.index_count);
      }
      run.flush(draw);
    }
  }
}
