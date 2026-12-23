// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/rendering/RetailParticulateRender.hpp>

#include <noggit/Log.h>
#include <noggit/TextureManager.h>
#include <noggit/World.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/client_data/ModernMapDB2Writer.hpp>
#include <noggit/formats/wdt/RetailParticulate.hpp>
#include <noggit/scoped_blp_texture_reference.hpp>
#include <opengl/ScopedTextureArrayBinding.hpp>
#include <opengl/scoped.hpp>
#include <opengl/shader.hpp>
#include <ClientFile.hpp>
#include <QScopeGuard>

namespace Noggit::Rendering
{
  namespace MPV = Formats::RetailParticulate;
  using BlizzardArchive::Listfile::FileKey;

  struct RetailParticulateRender::State
  {
    std::vector<MPV::Volume> volumes;
    std::unordered_map<std::uint32_t, scoped_blp_texture_reference> textures;
    std::unique_ptr<OpenGL::program> program;
    OpenGL::Scoped::deferred_upload_vertex_arrays<1> vao;

    void load(World const& world, std::uint32_t fileId)
    {
      auto const path = "world/maps/" + world.basename + '/' + world.basename + "_mpv.wdt";
      auto* client = Application::NoggitApplication::instance()->clientData();
      BlizzardArchive::ClientFile source(FileKey(path, fileId), client);
      if (!source.getSize()) return;

      MPV::Conditions conditions;
      for (auto const& row : ClientData::supplementalRows("Particulate", {}, {"ID", "MapID", "PlayerConditionID"}))
      {
        bool valid = false;
        auto const map = row[1].toInt(&valid);
        if (!valid || map != world.mapIndex._map_id) continue;
        auto const condition = row[2].toUInt(&valid);
        if (valid) conditions.emplace(row[0].toUInt(), condition);
      }
      volumes = MPV::parse({source.getBuffer(), source.getBuffer() + source.getSize()}, conditions);
      Log << "[Retail] " << path << " particulate volumes=" << volumes.size() << std::endl;
    }

    void drawLayer(MPV::Volume const& volume, MPV::Layer const& layer, NoggitRenderContext context,
                   glm::mat4 const& view, glm::mat4 const& mvp, glm::vec3 const& camera,
                   glm::vec3 const& eye, int timeMs)
    {
      auto& texture = textures.try_emplace(layer.texture, FileKey(layer.texture), context).first->second;
      texture->upload();
      if (!texture->is_uploaded() || !texture->texture_array() || texture->array_index() < 0) return;

      if (!program)
      {
        program.reset(new OpenGL::program{
          {GL_VERTEX_SHADER, OpenGL::shader::src_from_qrc("particulate_vs")},
          {GL_FRAGMENT_SHADER, OpenGL::shader::src_from_qrc("particulate_fs")}
        });
        vao.upload();
        OpenGL::Scoped::use_program shader(*program);
        shader.bind_uniform_block("lighting", 1);
        shader.uniform("tex", 0);
      }

      OpenGL::Scoped::use_program shader(*program);
      OpenGL::Scoped::vao_binder const binding(vao[0]);
      OpenGL::Scoped::bool_setter<GL_CULL_FACE, GL_FALSE> const cull;
      OpenGL::Scoped::bool_setter<GL_BLEND, GL_TRUE> const blend;
      OpenGL::Scoped::depth_mask_setter<GL_FALSE> const depth;
      GLint unit, src, dst, srcAlpha, dstAlpha;
      gl.getIntegerv(GL_ACTIVE_TEXTURE, &unit);
      gl.getIntegerv(GL_BLEND_SRC_RGB, &src);
      gl.getIntegerv(GL_BLEND_DST_RGB, &dst);
      gl.getIntegerv(GL_BLEND_SRC_ALPHA, &srcAlpha);
      gl.getIntegerv(GL_BLEND_DST_ALPHA, &dstAlpha);
      auto restore = qScopeGuard([&]{
        gl.blendFuncSeparate(src, dst, srcAlpha, dstAlpha);
        gl.activeTexture(unit);
      });
      gl.activeTexture(GL_TEXTURE0);
      OpenGL::Scoped::texture_array_binding_restore const restoreTexture(gl);
      gl.bindTexture(GL_TEXTURE_2D_ARRAY, texture->texture_array());
      gl.blendFuncSeparate(GL_SRC_ALPHA, layer.blend == 3 ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
      shader.uniform("slice", texture->array_index());
      shader.uniform("mvp", mvp);
      shader.uniform("camera", camera);
      shader.uniform("retailEye", eye);
      shader.uniform("rightAxis", glm::vec3(view[0][0], view[1][0], view[2][0]));
      shader.uniform("upAxis", glm::vec3(view[0][1], view[1][1], view[2][1]));
      shader.uniform("lowerBound", volume.low);
      shader.uniform("upperBound", volume.high);
      shader.uniform("planeCount", static_cast<int>(volume.planes.size()));
      if (!volume.planes.empty()) shader.uniform("planes[0]", volume.planes);
      shader.uniform("seed", static_cast<int>(volume.id ^ layer.texture));
      shader.uniform("seconds", timeMs * 0.001f);
      shader.uniform("group", glm::vec3(layer.size, layer.edgeFade, layer.nearFade));
      shader.uniform("velocity", layer.velocity);
      shader.uniform("variation", layer.variation);
      shader.uniform("wander", layer.wander);
      shader.uniform("rotation", layer.rotation);
      shader.uniform("dimensions", layer.dimensions);
      shader.uniform("atlas", glm::vec4(layer.columns, layer.rows, layer.frames, layer.fps));
      shader.uniform("tint", glm::vec4(glm::vec3(layer.color), layer.color.a * layer.strength));
      shader.uniform("fx_blend", static_cast<int>(layer.blend));
      gl.drawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, static_cast<GLsizei>(layer.count));
    }
  };

  RetailParticulateRender::RetailParticulateRender() = default;
  RetailParticulateRender::~RetailParticulateRender() = default;

  void RetailParticulateRender::draw(World const& world, NoggitRenderContext context, glm::mat4 const& view,
      glm::mat4 const& mvp, glm::vec3 const& camera, std::uint32_t condition, int timeMs)
  {
    auto const fileId = world.mapIndex.retailMapParticulateFileDataId();
    if (!fileId) return;
    bool const initialize = !_state;
    if (initialize) _state = std::make_unique<State>();
    try
    {
      if (initialize) _state->load(world, fileId);
      glm::vec3 const eye(ZEROPOINT - camera.z, ZEROPOINT - camera.x, camera.y);
      for (auto const& volume : _state->volumes)
        for (auto const& layer : volume.layers)
          if (volume.intersects(eye, layer.size * 0.5f, condition))
            _state->drawLayer(volume, layer, context, view, mvp, camera, eye, timeMs);
    }
    catch (std::exception const& error)
    {
      // Optional map effects should not take down the editor or retry every frame.
      _state->volumes.clear();
      LogError << "[Retail] Cannot preview particulate volumes " << fileId << ": " << error.what() << std::endl;
    }
  }

  void RetailParticulateRender::unload()
  {
    _state.reset();
  }
}
