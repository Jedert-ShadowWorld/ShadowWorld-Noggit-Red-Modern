// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include "WMORender.hpp"
#include <noggit/rendering/WmoLodFrame.hpp>
#include <QByteArray>
#include <algorithm>
#include <noggit/rendering/MaterialBatch.hpp>
#include <noggit/Model.h>
#include <noggit/ModelInstance.h>
#include <noggit/WMO.h>
#include <noggit/formats/WmoPlaneGroup.hpp>
#include <noggit/rendering/Primitives.hpp>

#include <math/frustum.hpp>

#include <opengl/shader.hpp>


using namespace Noggit::Rendering;

WmoLodFrame::WmoLodFrame(bool enabled)
  : _previous(_active), _enabled(enabled)
{
  static auto const configured = wmoLodMode(qgetenv("NOGGIT_WMO_LOD").constData());
  if (enabled) mode = configured;
  if (mode == WmoLodMode::distance)
  {
    GLint viewport[4]{};
    glGetIntegerv(GL_VIEWPORT, viewport);
    viewportHeight = static_cast<float>(viewport[3]);
  }
  _active = this;
}

WmoLodFrame::~WmoLodFrame()
{
  if (_enabled) _last = stats;
  _active = _previous;
}

WMORender::WMORender(WMO* wmo)
: _wmo(wmo)
{
}

void WMORender::upload()
{

}

void WMORender::unload()
{
  _wmo->releaseLods(true);
  _lodHistory.clear();
  for (auto& group : _wmo->groups)
  {
    if (group.liquid()) group.liquid()->unload();
    group.renderer()->unload();
  }
}

void WMORender::draw(OpenGL::Scoped::use_program& wmo_shader
    , glm::mat4x4 const& model_view
    , glm::mat4x4 const& projection
    , glm::mat4x4 const& transform_matrix
    , bool boundingbox
    , math::frustum const& frustum
    , const float& cull_distance
    , const glm::vec3& camera
    , bool // draw_doodads
    , bool draw_fog
    , int animtime
    , bool world_has_skies
    , display_mode display
    , bool interior_only
    , bool render_group_bounds
    , bool grouped
    , std::span<std::uint16_t const> selected_doodad_sets
)
{

  if (!_wmo->finishedLoading())
  [[unlikely]]
  {
    return;
  }

  auto const ambient = Noggit::Format::wmo_ambient_colors(_wmo->ambient_volumes,
      selected_doodad_sets, glm::vec3(_wmo->ambient_light_color));
  if (auto* batch = MaterialBatch::get(GeometryPass::WMO))
  {
    batch->object.transform = transform_matrix;
    batch->object.color = glm::vec4(ambient[0], 1.f);
    batch->object.horizon = glm::vec4(ambient[1], 1.f);
    batch->object.ground = glm::vec4(ambient[2], 1.f);
  }
  wmo_shader.uniform("ambient_color", ambient[0]);
  wmo_shader.uniform("ambient_horizon_color", ambient[1]);
  wmo_shader.uniform("ambient_ground_color", ambient[2]);

  auto* frame = WmoLodFrame::current();
  bool const allowLod = frame && frame->mode != WmoLodMode::primary
      && !boundingbox && !interior_only && display == display_mode::in_3D
      && _wmo->uses_file_data_ids() && _wmo->_groupIds.size() == _wmo->groups.size();
  std::vector<std::uint8_t>* history = nullptr;
  float pixelScale = 0.f;
  if (allowLod && frame->mode == WmoLodMode::distance)
  {
    // History belongs to the placed object, not the shared file. Bound its
    // lifetime even for files reused across a long series of streamed tiles.
    if (_lodHistory.size() > 4096) _lodHistory.clear();
    history = &_lodHistory[frame->instanceId];
    history->resize(_wmo->groups.size(), 4);
    float const scale = std::max({glm::length(glm::vec3(transform_matrix[0])),
                                  glm::length(glm::vec3(transform_matrix[1])),
                                  glm::length(glm::vec3(transform_matrix[2]))});
    pixelScale = scale * frame->viewportHeight * std::abs(projection[1][1]);
  }

  for (std::size_t i = 0; i < _wmo->groups.size(); ++i)
  {
    auto& group = _wmo->groups[i];
    if (Noggit::Format::isWmoHelperGroup(_wmo->uses_file_data_ids(), group.groupFlags())) continue;
    if (interior_only && !group.is_indoor()) continue;
    unsigned level = 0;
    if (allowLod && group.drawTriangles() && _wmo->_groupIds[i].level(3))
    {
      if (history)
      {
        // Use the stable primary bounding sphere for selection. Switching
        // meshes cannot itself move the projected diameter over a threshold.
        auto const eye = model_view * (transform_matrix * glm::vec4(group.center, 1.f));
        float const radius = glm::length(group.VertexBoxMax - group.center);
        float const pixels = eye.z < 0.f ? pixelScale * radius / -eye.z : 0.f;
        level = wmoScreenLevel(pixels, (*history)[i]);
        (*history)[i] = static_cast<std::uint8_t>(level);
      }
      else level = static_cast<unsigned>(frame->mode);
    }
    auto& mesh = level ? _wmo->renderGroup(i, level, frame->stats) : group;
    bool const prepared = !frame || mesh.renderer()->prepare();
    // MLIQ belongs to the primary group even when an optional GFID mesh
    // supplies its solid geometry. Its own bounds can extend past that mesh.
    if (frame && frame->liquids && group.liquid() && group.liquid()->visible(transform_matrix, frustum))
      frame->liquids->push_back({group.liquid(), transform_matrix});
    if (!prepared) continue;
    if (frame && mesh.drawTriangles())
    {
      ++frame->stats.levels[level];
      frame->stats.triangles += mesh.drawTriangles();
    }
    mesh.renderer()->draw(wmo_shader, model_view, transform_matrix, ambient,
                          frame ? frame->transparency : nullptr);
  }

  if (boundingbox)
  {
    if (auto* batch = MaterialBatch::get(GeometryPass::WMO)) batch->flush();
    //OpenGL::Scoped::bool_setter<GL_BLEND, GL_TRUE> const blend;
    //gl.blendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    // group bounds
    if (render_group_bounds && !grouped)
    {
      for (auto& group : _wmo->groups)
      {
        Noggit::Rendering::Primitives::WireBox::getInstance(_wmo->_context).draw( model_view
            , projection
            , transform_matrix
            , {0.5f, 0.5f, 0.5f, 1.0f} // grey
            , group.BoundingBoxMin
            , group.BoundingBoxMax
        );
      }
    }

    glm::vec4 color = grouped ? glm::vec4(0.5f, 0.5f, 1.0f, 0.5f) // light purple-blue
      : glm::vec4(1.0f, 1.0f, 1.0f, 1.0f); // white
    // non axis aligned bounding box
    Noggit::Rendering::Primitives::WireBox::getInstance(_wmo->_context).draw ( model_view
        , projection
        , transform_matrix
        , color // white
        , glm::vec3(_wmo->extents[0].x, _wmo->extents[0].z, -_wmo->extents[0].y)
        , glm::vec3(_wmo->extents[1].x, _wmo->extents[1].z, -_wmo->extents[1].y)
    );

  }
}


bool WMORender::drawSkybox(const glm::mat4x4& model_view, const glm::vec3& camera_pos,
                           OpenGL::Scoped::use_program& m2_shader, const math::frustum& frustum,
                           const float& cull_distance, int animtime, bool draw_particles, glm::vec3 aabb_min,
                           glm::vec3 aabb_max,
                           const std::map<int, std::pair<glm::vec3, glm::vec3>>& group_extents) const
{
  if (!_wmo->skybox || !math::is_inside_of_aabb(camera_pos,aabb_min, aabb_max))
  {
    return false;
  }

  for (int i=0; i < _wmo->groups.size(); ++i)
  {
    auto const& g = _wmo->groups[i];

    if (!g.has_skybox())
    {
      continue;
    }

    auto& extent(group_extents.at(i));

    if (math::is_inside_of_aabb(camera_pos, extent.first, extent.second))
    {
      ModelInstance sky(_wmo->skybox.value()->file_key().filepath(), _wmo->_context);
      sky.pos = camera_pos;
      sky.scale = 2.f;
      sky.recalcExtents();

      OpenGL::M2RenderState model_render_state;
      model_render_state.tex_arrays = {0, 0};
      model_render_state.tex_indices = {0, 0};
      model_render_state.tex_unit_lookups = {-1, -1};
      gl.blendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
      gl.disable(GL_BLEND);
      gl.depthMask(GL_TRUE);
      m2_shader.uniform("blend_mode", 0);
      m2_shader.uniform("unfogged", static_cast<int>(model_render_state.unfogged));
      m2_shader.uniform("unlit",  static_cast<int>(model_render_state.unlit));
      m2_shader.uniform("tex_unit_lookup_1", 0);
      m2_shader.uniform("tex_unit_lookup_2", 0);
      m2_shader.uniform("pixel_shader", 0);

      _wmo->skybox->get()->renderer()->draw(model_view
                                           , sky
                                           , m2_shader
                                           , model_render_state
                                           , frustum
                                           , cull_distance
                                           , camera_pos
                                           , animtime
                                           , display_mode::in_3D
                                           , true
                                           , true);

      return true;
    }
  }

  return false;
}
