// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <noggit/rendering/MaterialBatch.hpp>
#include <noggit/rendering/GpuVisibility.hpp>
#include <noggit/rendering/HiZ.hpp>
#include <noggit/rendering/HorizonCoverage.hpp>
#include <noggit/rendering/RetailClutter.hpp>
#include <noggit/rendering/LiquidDepth.hpp>
#include <noggit/rendering/WmoLodFrame.hpp>
#include <noggit/wmo_liquid.hpp>
#include <noggit/rendering/TerrainSamplers.hpp>
#include <noggit/rendering/IndirectFrame.hpp>
#include <noggit/rendering/SharedGeometry.hpp>
#include "WorldRender.hpp"
#include <noggit/FrameWorkers.hpp>
#include <noggit/FrameTimings.hpp>
#include <noggit/rendering/MapPreviewQuality.hpp>
#include <noggit/rendering/MapLightSelection.hpp>
#include <noggit/rendering/MapLightGrid.hpp>
#include <noggit/rendering/SurfaceDecalPreview.hpp>
#include <external/PNG2BLP/Png2Blp.h>
#include <noggit/formats/RetailMapTexture.hpp>
#include <external/tracy/Tracy.hpp>
#include <math/frustum.hpp>
#include <noggit/application/Configuration/NoggitApplicationConfiguration.hpp>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/client_data/RetailMapLightFile.hpp>
#include <noggit/DBC.h>
#include <noggit/DetailDoodads.hpp>
#include <noggit/MapChunk.h>
#include <noggit/MapTile.h>
#include <noggit/TileIndex.hpp>
#include <noggit/MinimapRenderSettings.hpp>
#include <noggit/TerrainExportLog.hpp>
#include <noggit/Misc.h>
#include <noggit/Model.h>
#include <noggit/ModelInstance.h>
#include <noggit/project/CurrentProject.hpp>
#include <noggit/texture_set.hpp>
#include <noggit/World.h>

#include <noggit/ui/MinimapCreator.hpp>

#include <opengl/shader.hpp>

#include <glm/gtx/euler_angles.hpp>

#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QListWidget>
#include <QOpenGLFramebufferObjectFormat>
#include <QOpenGLFunctions>
#include <QScopeGuard>
#include <QSettings>
#include <QSaveFile>
#include <memory>
#include <cstdlib>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>

using namespace Noggit::Rendering;

namespace
{
  std::string lightShader(std::string source);

  bool isMapTexture(MinimapRenderSettings const& settings)
  {
    return settings.export_mode == LOD_MAPTEXTURES || settings.export_mode == LOD_MAPTEXTURES_N;
  }

  bool isBlankImage(QImage const& image)
  {
    for (int y = 0; y < image.height(); y += 4)
    {
      auto const* row = reinterpret_cast<std::uint8_t const*>(image.constScanLine(y));
      for (int x = 0; x < image.width(); x += 4)
        if (row[x * 4] + row[x * 4 + 1] + row[x * 4 + 2] >= 30)
          return false;
    }
    return true;
  }

  void requireTerrainTextures(MapTile* tile)
  {
    if (tile->loading_failed())
      throw std::runtime_error("Terrain tile failed to load: " + tile->file_key().stringRepr());
    // One deadline for the tile, not a separate timeout for every texture.
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    auto require = [&](blp_texture* texture)
    {
      while (!texture->finishedLoading() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      if (!texture->finishedLoading() || texture->loading_failed())
        throw std::runtime_error("Terrain texture failed to load: " + texture->file_key().stringRepr());
    };
    for (unsigned z = 0; z < 16; ++z)
      for (unsigned x = 0; x < 16; ++x)
      {
        auto chunk = tile->getChunk(x, z);
        if (!chunk || !chunk->texture_set)
          throw std::runtime_error("Terrain tile has an incomplete chunk table.");
        auto& textures = *chunk->texture_set->getTextures();
        for (std::size_t layer = 0; layer < textures.size(); ++layer)
        {
          require(textures[layer].get());
          // TileRender skips the whole tile while any layer height texture
          // (MTXP _h.blp or MHID override) is still loading.
          if (auto* height = chunk->texture_set->heightTexture(layer))
            require(height);
        }
      }
  }

  // WMO F_SIDN emissive pulse from 3.3.5 client DayNight::SetColors (0x007F3230) 
  // interpolates the SIDN emissive scalar from the fixed 4-key table at
  // 0x00AF4C80: 06:00=1, 07:00=0, 20:30=0, 21:30=1.
  float compute_wmo_sidn_pulse(float world_time)
  {
    float k_minutes_per_noggit_time_unit = 0.5f;
    float k_minutes_per_hour = 60.0f;
    float k_noggit_time_units_per_hour = k_minutes_per_hour / k_minutes_per_noggit_time_unit;
    float k_dawn_full_hour = 6.0f;
    float k_dawn_off_hour = 7.0f;
    float k_dusk_off_hour = 20.5f;
    float k_dusk_full_hour = 21.5f;

    float time = std::fmod(world_time, static_cast<float>(DAY_DURATION));
    if (time < 0.0f)
      time += static_cast<float>(DAY_DURATION);

    float hours = time / k_noggit_time_units_per_hour;

    if (hours < k_dawn_full_hour)
      return 1.0f;
    if (hours < k_dawn_off_hour)
      return (k_dawn_off_hour - hours) / (k_dawn_off_hour - k_dawn_full_hour);
    if (hours < k_dusk_off_hour)
      return 0.0f;
    if (hours < k_dusk_full_hour)
      return (hours - k_dusk_off_hour) / (k_dusk_full_hour - k_dusk_off_hour);

    return 1.0f;
  }
}

WorldRender::WorldRender(World* world)
: BaseRender()
, _world(world)
, _liquid_texture_manager(world->_context)
, _view_distance(world->_settings->value("view_distance", 2000.f).toFloat() + TILE_RADIUS) // add adt radius to make sure tiles aren't culled too soon, todo: improve adt culling to prevent that from happening
, _cull_distance(0.f)
, directional_lightning(world->_settings->value("directional_lightning", true).toBool())
, local_lightning(world->_settings->value("local_lightning", true).toBool())
{
  auto const* project = Project::CurrentProject::get();
  if (project && project->projectVersion == Project::ProjectVersion::RETAIL)
  {
    RetailClutter clutter;
    if (!project->ClientPath.empty())
    {
      QDir client(QString::fromStdString(project->ClientPath));
      if (client.dirName() == "_retail_" || client.cd("_retail_"))
      {
        QFile settings(client.filePath("WTF/Config.wtf"));
        if (settings.open(QIODevice::ReadOnly | QIODevice::Text))
          while (!settings.atEnd())
          {
            auto line = settings.readLine();
            clutter.readSetting({line.constData(), static_cast<std::size_t>(line.size())});
          }
      }
    }
    _detail_doodad_density = clutter.density;
    _detail_doodad_distance = static_cast<float>(clutter.distance);
  }
}

WorldRender::~WorldRender() = default;

Noggit::ClientData::RetailMapLightFile* WorldRender::mapLights()
{
  if (!_map_lights)
  {
    auto const* project = Project::CurrentProject::get();
    if (!project || project->projectVersion != Project::ProjectVersion::RETAIL || !project->ClientData)
      return nullptr;

    _map_lights = std::make_unique<ClientData::RetailMapLightFile>(ClientData::RetailMapLightFile::load(
      *project->ClientData, _world->basename, _world->mapIndex.retailMapLightFileDataId()));
    if (!_map_lights->error.empty())
      LogError << "Map lighting for " << _world->basename << ": " << _map_lights->error << std::endl;
  }
  return _map_lights.get();
}

bool WorldRender::hasUnsavedMapLights() const
{
  return _map_lights && _map_lights->hasUnsavedChanges();
}

std::optional<std::uint32_t> WorldRender::pickMapLight(glm::vec2 mouse, glm::vec2 viewport,
    glm::mat4 const& viewProjection, std::optional<glm::vec3> terrainHit, glm::vec3 terrainNormal) const
{
  auto const inverseSize = glm::vec2(_lighting_ubo_data.MapLightViewport.z, _lighting_ubo_data.MapLightViewport.w);
  if (!previewMapLights || viewport.x <= 0 || viewport.y <= 0 || inverseSize.x <= 0 || inverseSize.y <= 0)
    return {};
  // Qt mouse coordinates start at the upper left; gl_FragCoord starts at the lower left.
  auto const tile = MapLightGrid::mouseCell(mouse, viewport, 1.f / inverseSize);
  int const cell = tile.y * MapLightGrid::Columns + tile.x;
  std::vector<Formats::RetailMapLights::PointLight> lights;
  lights.reserve(_light_grid.cells[cell].size());
  for (int i : _light_grid.cells[cell])
    if (!_light_grid.sources[i].fromWmo) lights.push_back(_map_light_preview[i]);
  return MapLightSelection::pickAt(lights, _map_light_handles, viewProjection, mouse, viewport, terrainHit, terrainNormal, showAllMapLightRadii, _selected_map_light);
}

void WorldRender::updateMapLightPreview(glm::vec3 const& camera_pos, glm::mat4 const& mvp,
                                       math::frustum const& frustum, bool enabled, WorldRenderParams const& settings)
{
  static_assert(MapLightGrid::Slots == OpenGL::MapLightSlots);
  std::ranges::fill(_lighting_ubo_data.MapLightRanges, glm::ivec4(0));
  _light_grid.clear();
  _map_light_preview.clear();
  if (!enabled) return;
  auto const* file = mapLights();

  GLint viewport[4];
  glGetIntegerv(GL_VIEWPORT, viewport);
  if (viewport[2] <= 0 || viewport[3] <= 0) return;
  _lighting_ubo_data.MapLightViewport = {float(viewport[0]), float(viewport[1]), 1.f / viewport[2], 1.f / viewport[3]};

  MapLightGrid::Projection const projection(mvp);

  using Point = Formats::RetailMapLights::PointLight;
  auto submit = [&](Point const& light, std::size_t index, float radius, bool selected, bool fromWmo, bool shaped)
  {
    int const peak = std::max({light.color[0], light.color[1], light.color[2]});
    if (!(radius > 0.f && light.intensity > 0.f && light.attenuationStart >= 0.f && light.attenuationStart <= light.attenuationEnd)
        || !std::isfinite(radius) || !std::isfinite(light.intensity) || !peak)
      return false;
    auto const delta = camera_pos - light.position;
    float const distanceSquared = glm::dot(delta, delta);
    float const limit = _view_distance + radius;
    if (!std::isfinite(distanceSquared) || distanceSquared > limit * limit || !frustum.intersectsSphere(light.position, radius))
      return false;
    auto const bounds = projection.bounds(light.position, radius);
    if (!bounds) return false;
    // Estimate apparent lit area times brightness when a cell is oversubscribed.
    float const score = selected ? std::numeric_limits<float>::infinity()
        : light.intensity * peak * std::min(1.f, radius * radius / std::max(distanceSquared, 0.0001f));
    _light_grid.sources.push_back({index, light.id, score, *bounds, fromWmo, shaped});
    return true;
  };

  std::span<Point const> points;
  if (file && file->lights) points = *file->lights;
  for (std::size_t index = 0; index < points.size(); ++index)
  {
    auto const& light = points[index];
    bool const selected = _map_light_editor_active && _selected_map_light == light.id;
    float const radius = light.attenuationEnd;
    // Register the marker once, independently of illumination, capacity
    // and isolated preview. Zero-intensity points remain editable.
    if (_map_light_editor_active)
    {
      float const extent = std::isfinite(radius) ? std::max(0.f, radius) : 0.f;
      auto const delta = camera_pos - light.position;
      auto const limit = _view_distance + extent;
      if (glm::dot(delta, delta) <= limit * limit && frustum.intersectsSphere(light.position, extent))
        _map_light_handles.push_back(light);
      if (previewSelectedMapLightOnly && _selected_map_light && !selected) continue;
    }
    submit(light, index, radius, selected, false, false);
  }

  std::vector<Format::WmoLight> wmoLights;
  bool const includeWmo = settings.draw_wmo || (!settings.secondary_view && _world->mapIndex.hasAGlobalWMO());
  if (includeWmo && !(_map_light_editor_active && previewSelectedMapLightOnly && _selected_map_light))
  {
    _world->_model_instance_storage.for_each_wmo_instance([&](WMOInstance& instance)
    {
      if (settings.object_filter && !settings.object_filter->visible(instance.uid)) return;
      auto& model = instance.wmo;
      if (!model->finishedLoading() || model->loading_failed() || model->retail_lights.empty() ||
          (!settings.draw_hidden_models && model->is_hidden())) return;
      auto const& source = instance.retail_source();
      auto const selected = instance.doodadset();
      auto const sets = source && (instance.mFlags & 0x80)
          ? std::span<std::uint16_t const>(source->primary.sets)
          : std::span<std::uint16_t const>(&selected, 1);
      auto const transform = instance.transformMatrix();
      float const scale = glm::length(glm::vec3(transform[0]));
      if (!(scale > 0.f && std::isfinite(scale))) return;
      for (auto const& light : model->retail_lights)
      {
        if (!light.active(sets)) continue;
        auto placed = light.placed(transform, scale);
        if (submit(placed.point, wmoLights.size(), placed.radius(), false, true, placed.shaped()))
          wmoLights.push_back(placed);
      }
    });
  }

  _light_grid.build(!_storage_lights);
  _light_upload.clear();
  if (_light_grid.sources.empty()) return;
  std::size_t const base = _storage_lights ? MapLightGrid::Cells * MapLightGrid::Slices : 0;
  _light_upload.resize(base + 2 * _light_grid.sources.size());
  int tail = MapLightGrid::Slots;
  for (std::size_t i = 0; i < _light_grid.sources.size(); ++i)
  {
    auto const& source = _light_grid.sources[i];
    auto const& light = source.fromWmo ? wmoLights[source.index].point : points[source.index];
    _map_light_preview.push_back(light);
    auto const color = glm::vec3(light.color[0], light.color[1], light.color[2]) * (light.intensity / 255.f);
    float inner = light.attenuationStart;
    if (source.shaped)
    {
      // A negative inner radius encodes the address of a cone/gradient.
      // Share this data between cells, growing down from the UBO end.
      auto const shape = wmoLights[source.index].shape();
      if (_storage_lights)
      {
        inner = -1.f - float(_light_upload.size());
        _light_upload.insert(_light_upload.end(), shape.begin(), shape.end());
      }
      else
      {
        tail -= 2;
        inner = -1.f - float(tail);
        _lighting_ubo_data.MapLightPosition_Outer[tail] = shape[0];
        _lighting_ubo_data.MapLightColor_Inner[tail] = shape[1];
        _lighting_ubo_data.MapLightPosition_Outer[tail + 1] = shape[2];
      }
    }
    // Mark MNLD in the radius sign, keeping the MPL3 illumination path separate.
    _light_upload[base + 2*i] = glm::vec4(light.position, source.fromWmo ? -light.attenuationEnd : light.attenuationEnd);
    _light_upload[base + 2*i + 1] = glm::vec4(color, inner);
  }

  // Keep the 4.1 UBO layout. The SSBO adds a depth directory before
  // the source array and packs four references into each trailing vec4.
  int offset = 0;
  for (int cell = 0; cell < MapLightGrid::Cells; ++cell)
  {
    auto const& list = _light_grid.cells[cell];
    _lighting_ubo_data.MapLightRanges[cell] = {offset, int(list.size()), 0, 0};
    if (_storage_lights) continue;
    for (int i : list)
    {
      _lighting_ubo_data.MapLightPosition_Outer[offset] = _light_upload[2*i];
      _lighting_ubo_data.MapLightColor_Inner[offset] = _light_upload[2*i+1];
      ++offset;
    }
  }
  if (_storage_lights)
  {
    _light_grid.appendClusters(_light_upload);
    auto const bytes = _light_upload.size() * sizeof(glm::vec4);
    gl.bindBuffer(GL_SHADER_STORAGE_BUFFER, _light_storage);
    gl.bufferData(GL_SHADER_STORAGE_BUFFER, bytes, _light_upload.data(), GL_STREAM_DRAW);
    gl.bindBufferRange(GL_SHADER_STORAGE_BUFFER, 7, _light_storage, 0, bytes);
  }
}

void WorldRender::draw (glm::mat4x4 const& model_view
    , glm::mat4x4 const& projection
    , glm::vec3 const& cursor_pos
    , glm::vec4 const& cursor_color
    , glm::vec3 const& ref_pos
    , glm::vec3 const& camera_pos
    , MinimapRenderSettings* minimap_render_settings
    , WorldRenderParams const& render_settings
    , std::span<MapTile* const> terrain_tiles
)
{
  IndirectFrame indirectFrame;
  GeometryPass geometryPass;
  _map_light_handles.clear();

  ZoneScoped;

  auto* client_data = Noggit::Application::NoggitApplication::instance()->clientData();
  bool const retail_client = client_data && client_data->version() == BlizzardArchive::ClientVersion::RETAIL;
  bool const profileRetail = !render_settings.minimap_render && retail_client;
  static Noggit::FrameTimings::Counters frameCounters{
      "setup_sky", "terrain", "objects", "wmo", "animations", "m2", "boxes",
      "fx_update", "particles", "ribbons", "water_angles", "occluders", "light_overlays"};
  Noggit::FrameTimings timings(frameCounters, "WorldRender", profileRetail);

  glm::mat4x4 const mvp(projection * model_view);
  math::frustum const frustum (mvp);
  bool const mainView = !render_settings.secondary_view && !render_settings.minimap_render
                     && render_settings.display_mode == display_mode::in_3D;
  bool const gpuCull = mainView && GpuVisibility::enabled();
  static bool const requestDepth = qgetenv("NOGGIT_GL_CULL") == "hiz";
  // MaterialBatch must flush its last commands before restoring SSBO bindings.
  struct VisibilityScope
  {
    bool active;
    ~VisibilityScope() { if (active) GpuVisibility::end(); }
  };
  auto startVisibility = [&](int kind)
  {
    if (!gpuCull || !MaterialBatch::enabled(kind)) return false;
    GLuint const pyramid = requestDepth ? HiZ::build() : 0;
    return GpuVisibility::begin(mvp, pyramid);
  };

  if (render_settings.camera_moved)
    updateMVPUniformBlock(model_view, projection);

  gl.disable(GL_DEPTH_TEST);

  if (!render_settings.minimap_render)
  {
    int daytime = static_cast<int>(_world->time) % 2880;
    // always render local lights in sky/lightning editing mode.
    bool render_local_lightning = render_settings.editing_mode == editing_mode::light ? true : local_lightning;
    _skies->update_sky_colors(camera_pos, daytime, !(render_local_lightning && previewLocalDb2Lights));
    updateMapLightPreview(camera_pos, mvp, frustum, render_local_lightning && previewMapLights, render_settings);
    updateLightingUniformBlock(render_settings.draw_fog, camera_pos);
  }
  else
  {
    std::ranges::fill(_lighting_ubo_data.MapLightRanges, glm::ivec4(0));
    updateLightingUniformBlockMinimap(minimap_render_settings);
  }

  // setup render settings for minimap
  if (render_settings.minimap_render)
  {
    _terrain_params_ubo_data.draw_shadows = minimap_render_settings->draw_shadows;
    _terrain_params_ubo_data.draw_lines = minimap_render_settings->draw_adt_grid;
    _terrain_params_ubo_data.draw_terrain_height_contour = minimap_render_settings->draw_elevation;
    _terrain_params_ubo_data.draw_hole_lines = false;
    _terrain_params_ubo_data.draw_impass_overlay = false;
    _terrain_params_ubo_data.draw_areaid_overlay = false;
    _terrain_params_ubo_data.draw_paintability_overlay = false;
    _terrain_params_ubo_data.draw_selection_overlay = false;
    _terrain_params_ubo_data.draw_wireframe = false;
    _terrain_params_ubo_data.draw_groundeffectid_overlay = false;
    _terrain_params_ubo_data.draw_groundeffect_layerid_overlay = false;
    _terrain_params_ubo_data.draw_noeffectdoodad_overlay = false;
    _terrain_params_ubo_data.draw_only_normals = minimap_render_settings->draw_only_normals;
    _terrain_params_ubo_data.point_normals_up = minimap_render_settings->point_normals_up;
    _need_terrain_params_ubo_update = true;
  }

  // The next pass must restore its own terrain shading after a diagnostic capture.
  bool const secondaryNormals = render_settings.secondary_view && render_settings.secondary_view->terrainNormals;
  if (!render_settings.minimap_render && bool(_terrain_params_ubo_data.draw_only_normals) != secondaryNormals) {
      _terrain_params_ubo_data.draw_only_normals = secondaryNormals;
      _need_terrain_params_ubo_update = true;
  }

  // Texture-layer overflow is a retail-only diagnostic for the main viewport:
  // minimap, assistant and model previews keep their regular terrain shading.
  bool const draw_layer_overflow = render_settings.draw_layer_overflow && retail_client
      && !render_settings.minimap_render && !render_settings.secondary_view;
  if (bool(_terrain_params_ubo_data.draw_layer_overflow_overlay) != draw_layer_overflow) {
      _terrain_params_ubo_data.draw_layer_overflow_overlay = draw_layer_overflow;
      _need_terrain_params_ubo_update = true;
  }

  // After coming out of minimap rendering mode and point_normals_up is still on, disable it.
  if (!render_settings.minimap_render && _terrain_params_ubo_data.point_normals_up) {
      _terrain_params_ubo_data.point_normals_up = false;
      _need_terrain_params_ubo_update = true;
  }

  if (_need_terrain_params_ubo_update)
    updateTerrainParamsUniformBlock();

  // Frustum culling
  _world->_n_loaded_tiles = 0;
  unsigned tile_counter = 0;

  bool modern_features = Noggit::Application::NoggitApplication::instance()->getConfiguration()->modern_features;

  auto collect_tile = [&](MapTile* tile)
  {
    tile->_was_rendered_last_frame = false;

    if (render_settings.minimap_render)
    {
      auto& tile_extents = tile->getCombinedExtents();
      tile->calcCamDist(camera_pos);
      tile->renderer()->setFrustumCulled(false);
      tile->renderer()->setObjectsFrustumCullTest(2);
      tile->renderer()->setOccluded(false);
      _world->_loaded_tiles_buffer[tile_counter] = std::make_pair(std::make_pair(static_cast<int>(tile->index.x), static_cast<int>(tile->index.z)), tile);

      tile_counter++;
      _world->_n_loaded_tiles++;
      return;
    }

    auto& tile_extents = tile->getCombinedExtents();
    if (frustum.intersects(tile_extents[1], tile_extents[0]) || tile->getChunkUpdateFlags())
    {
      tile->calcCamDist(camera_pos);
      _world->_loaded_tiles_buffer[tile_counter] = std::make_pair(std::make_pair(static_cast<int>(tile->index.x), static_cast<int>(tile->index.z)), tile);

      tile->renderer()->setObjectsFrustumCullTest(1);
      if (frustum.contains(tile_extents[0]) && frustum.contains(tile_extents[1]))
      {
        tile->renderer()->setObjectsFrustumCullTest( tile->renderer()->objectsFrustumCullTest() + 1);
      }

      if (!render_settings.secondary_view && tile->renderer()->isFrustumCulled())
      {
        tile->renderer()->setOverrideOcclusionCulling(true);
        tile->renderer()->discardTileOcclusionQuery();
        tile->renderer()->setOccluded(false);
      }

      if (!render_settings.secondary_view) tile->renderer()->setFrustumCulled(false);

      tile_counter++;
    }
    else
    {
      if (!render_settings.secondary_view) tile->renderer()->setFrustumCulled(true);
      tile->renderer()->setObjectsFrustumCullTest(0);
    }

    _world->_n_loaded_tiles++;
  };

  // A map texture covers its target and the neighbour used by the tilted
  // projection. Do not prepare/upload unrelated tiles or attach their objects.
  if (!terrain_tiles.empty())
  {
    for (MapTile* tile : terrain_tiles)
      if (tile) collect_tile(tile);
  }
  else
  {
    for (MapTile* tile : _world->mapIndex.loaded_tiles())
      collect_tile(tile);
  }

  auto buf_end = _world->_loaded_tiles_buffer.begin() + tile_counter;
  _world->_loaded_tiles_buffer[tile_counter] = std::make_pair<std::pair<int, int>, MapTile*>(std::make_pair<int, int>(0, 0), nullptr);


  // It is always import to sort tiles __front to back__.
  // Otherwise selection would not work. Overdraw overhead is gonna occur as well.
  // TODO: perhaps parallel sort?
  std::sort(_world->_loaded_tiles_buffer.begin(), buf_end,
            [](std::pair<std::pair<int, int>, MapTile*>& a, std::pair<std::pair<int, int>, MapTile*>& b) -> bool
            {
              if (!a.second)
              {
                return false;
              }

              if (!b.second)
              {
                return true;
              }

              return a.second->camDist() < b.second->camDist();
            });

  // Retail density fog has no legacy hard visibility limit. Keep geometry
  // available for the entire view, including the first frame after toggling fog.
  _cull_distance = render_settings.draw_fog && _skies->retailFog().range.w == 0.f
      ? _skies->fog_distance_end() : _view_distance;

  // only draw the sky in 3D
  if(!render_settings.minimap_render && render_settings.display_mode == display_mode::in_3D && render_settings.draw_sky)
  {
    ZoneScopedN("World::draw() : Draw skies");
    OpenGL::Scoped::use_program m2_shader {*_m2_program.get()};

    if (mainView) _skies->setWmoSkybox(0);
    bool hadSky = false;

    if (render_settings.draw_skybox && (render_settings.draw_wmo || (!render_settings.secondary_view && _world->mapIndex.hasAGlobalWMO())))
    {
      _world->_model_instance_storage.for_each_wmo_instance
          (
              [&] (WMOInstance& wmo)
              {
                if (render_settings.object_filter && !render_settings.object_filter->visible(wmo.uid)) return;
                if (wmo.wmo->finishedLoading() && wmo.wmo->skybox)
                {
                  if (wmo.getGroupExtents().empty())
                  {
                    wmo.recalcExtents();
                  }

                  hadSky = wmo.wmo->renderer()->drawSkybox(model_view
                      , camera_pos
                      , m2_shader
                      , frustum
                      , _cull_distance
                      , _world->animtime
                      , render_settings.draw_model_animations
                      , wmo.getExtents()[0]
                      , wmo.getExtents()[1]
                      , wmo.getGroupExtents()
                  );
                  if (hadSky && mainView) _skies->setWmoSkybox(wmo.uid);
                }

              }
              , [&] () { return hadSky; }
          );
    }

    if (!hadSky)
    {
      _skies->draw( model_view
          , projection
          , camera_pos
          , m2_shader
          , frustum
          , _cull_distance
          , _world->animtime
          , _world->time
          , render_settings.draw_skybox
          , _outdoor_light_stats
          , render_settings.draw_fog
      );
    }
  }


  // Draw verylowres heightmap
  timings.mark(0);
  bool const retailHorizon = retail_client && !render_settings.minimap_render &&
      render_settings.display_mode == display_mode::in_3D;
  bool const drawHorizon = !_world->mapIndex.hasAGlobalWMO() &&
      (retailHorizon || render_settings.draw_fog) && render_settings.draw_terrain;
  bool const drawDistantObjects = retailHorizon && mainView && !_world->mapIndex.hasAGlobalWMO()
      && (render_settings.draw_models || render_settings.draw_wmo);
  if (retailHorizon && (drawHorizon || drawDistantObjects))
  {
    gl.enable(GL_DEPTH_TEST);
    gl.depthMask(GL_TRUE);
    gl.depthFunc(GL_LEQUAL);
  }
  if (drawHorizon)
  {
    ZoneScopedN("World::draw() : Draw horizon");
    _horizon_render->draw (model_view, projection, 
      &_world->mapIndex, _skies->color_set[SKY_FOG_COLOR],
      _cull_distance,
      retailHorizon,
      camera_pos);
  }
  if (drawDistantObjects)
  {
    auto const farProjection = HorizonCoverage::projection(projection, HorizonCoverage::terrainReach(_cull_distance, TILESIZE));
    updateMVPUniformBlock(model_view, farProjection);
    _farObjects.draw(*_world, _world->_context, render_settings, model_view, farProjection,
        camera_pos, _cull_distance, *_m2_instanced_program, *_wmo_program, _skies->hasSkies(),
        compute_wmo_sidn_pulse(_world->time), frustum);
    updateMVPUniformBlock(model_view, projection);
  }
  // The distant pass shares a longer projection. Keep its color only.
  if (retailHorizon && (drawHorizon || drawDistantObjects))
  {
    gl.depthMask(GL_TRUE);
    gl.clear(GL_DEPTH_BUFFER_BIT);
  }

  auto const& sunDir = _lighting_ubo_data.LightDir_FogRate;
  auto shadowScope = _dynamicShadows.render(*_world, render_settings, camera_pos,
      glm::vec3(sunDir.z, -sunDir.y, sunDir.x));

  gl.enable(GL_DEPTH_TEST);
  gl.depthFunc(GL_LEQUAL); // less z-fighting artifacts this way, I think
  //gl.disable(GL_BLEND);
  gl.blendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  //gl.disable(GL_CULL_FACE);

  _world->_n_rendered_tiles = 0;
  _world->_n_rendered_objects = 0;

  if (render_settings.draw_terrain)
  {
    ZoneScopedN("World::draw() : Draw terrain");

    gl.disable(GL_BLEND);

    {
      OpenGL::Scoped::use_program mcnk_shader{ *_mcnk_program.get() };
      _dynamicShadows.bind(mcnk_shader);

      // Retail TEX0 explicitly supplies MHID/MTXP. The optional Mists
      // setting only controls height mapping on older clients.
      mcnk_shader.uniform("enable_mists_heightmapping", retail_client || modern_features);
      mcnk_shader.uniform("retail_terrain", retail_client);
      mcnk_shader.uniform("terrain_lod_bias", retail_client && !render_settings.minimap_render ? -0.5f : 0.f);
      static int const terrainDebug = std::clamp(qEnvironmentVariableIntValue("NOGGIT_TERRAIN_DEBUG"), 0, 24);
      if (terrainDebug) mcnk_shader.uniform("terrain_debug", retail_client && !render_settings.minimap_render ? terrainDebug : 0);
      mcnk_shader.uniform("camera", glm::vec3(camera_pos.x, camera_pos.y, camera_pos.z));
      mcnk_shader.uniform("animtime", static_cast<int>(_world->animtime));

      if (render_settings.cursor_type != CursorType::NONE)
      {
        mcnk_shader.uniform("draw_cursor_circle", static_cast<int>(render_settings.cursor_type));
        mcnk_shader.uniform("cursor_position", glm::vec3(cursor_pos.x, cursor_pos.y, cursor_pos.z));
        mcnk_shader.uniform("cursorRotation", render_settings.cursorRotation);
        mcnk_shader.uniform("outer_cursor_radius", render_settings.brush_radius);
        mcnk_shader.uniform("inner_cursor_ratio", render_settings.inner_radius_ratio);
        mcnk_shader.uniform("cursor_color", cursor_color);
      }
      else
      {
        mcnk_shader.uniform("draw_cursor_circle", 0);
      }

      gl.bindVertexArray(_mapchunk_vao);
      gl.bindBuffer(GL_ELEMENT_ARRAY_BUFFER, _mapchunk_index);

      int num_chunks_uploaded_alphamap = 0;
      static bool const multiBind = qEnvironmentVariableIntValue("NOGGIT_GL_MULTIBIND") == 1
                                 && qEnvironmentVariableIntValue("NOGGIT_GL_LEGACY") != 1
                                 && QSurfaceFormat::defaultFormat().version() >= qMakePair(4, 6);
      TerrainBindings bindings{multiBind ? OpenGL::modernFunctions(gl.getCurrentContext()) : nullptr};

      for (auto const& pair : _world->_loaded_tiles_buffer)
      {
        MapTile* tile = pair.second;

        if (!tile)
        {
          break;
        }

        if (render_settings.minimap_render)
          tile->renderer()->setOccluded(false);

        if (!render_settings.secondary_view && tile->renderer()->isOccluded() && !tile->getChunkUpdateFlags() && !tile->renderer()->isOverridingOcclusionCulling())
          continue;

        // skipping unfinished adts really improves performance so we don't have to reuplaod them every frame
        if (!tile->texturesFinishedLoading())
          continue;

        // Limit rate uploading alphamap data to avoid long frame times (causes freezes)
        // TODO make it dynamic based on target frame time and last frame times
        // A Retail export renders a single frame, so a skipped tile would be written empty.
        bool skip_updates = false;
        if (!(retail_client && render_settings.minimap_render) && num_chunks_uploaded_alphamap > _frame_max_chunk_updates)
          skip_updates = true;

        tile->renderer()->draw(
            mcnk_shader
            , camera_pos
            , render_settings.show_unpaintable_chunks
            , render_settings.draw_paintability_overlay
            , render_settings.editing_mode == editing_mode::minimap
              && minimap_render_settings->selected_tiles.at(64 * tile->index.x + tile->index.z)
            , skip_updates
            , &bindings
        );

        num_chunks_uploaded_alphamap += tile->renderer()->numUploadedChunkAlphamaps();
        if (!tile->renderer()->texturesReady()) continue;

        // if (tile->renderer()->alphamapUploadedLastFrame())
        //   num_tiles_uploaded_alphamap++;

        _world->_n_rendered_tiles++;
        tile->_was_rendered_last_frame = true;
        if (render_settings.secondary_view)
          render_settings.secondary_view->terrain.emplace_back(tile->index.x, tile->index.z);

      }

      gl.bindVertexArray(0);
      gl.bindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    }
  }

  if (render_settings.editing_mode == editing_mode::object && _world->has_multiple_model_selected())
  {
    ZoneScopedN("World::draw() : Draw pivot point");
    if (_world->_multi_select_pivot.has_value())
    {
      OpenGL::Scoped::bool_setter<GL_DEPTH_TEST, GL_FALSE> const disable_depth_test;

      float dist = glm::distance(camera_pos, _world->_multi_select_pivot.value());
      _sphere_render.draw(mvp, _world->_multi_select_pivot.value(), cursor_color, std::min(2.f, std::max(0.15f, dist * 0.02f)));
    }
    else
    {
      // assert(false);
    }
  }

  if (render_settings.use_ref_pos)
  {
    ZoneScopedN("World::draw() : Draw ref pos");
    _sphere_render.draw(mvp, ref_pos, cursor_color, 0.3f);
  }

  if (render_settings.editing_mode == editing_mode::ground && render_settings.ground_editing_brush == eTerrainType_Vertex)
  {
    ZoneScopedN("World::draw() : Draw vertex points");
    float size = glm::distance(_world->vertexCenter(), camera_pos);
    gl.pointSize(std::max(0.001f, 10.0f - (1.25f * size / CHUNKSIZE)));

    for (glm::vec3 const* pos : _world->_vertices_selected)
    {
      _sphere_render.draw(mvp, *pos, glm::vec4(1.f, 0.f, 0.f, 1.f), 0.5f);
    }

    _sphere_render.draw(mvp, _world->vertexCenter(), cursor_color, 2.f);
  }

  // visible placements with emitters: their per-instance sims are ticked and
  timings.mark(1);
  // drawn (one concatenated batch per emitter) after the m2 pass
  std::unordered_map<Model*, std::vector<ModelInstance*>> model_with_particles;
  bool const retailPreview = retail_client && !render_settings.minimap_render;
  GLint samples = 0;
  if (retailPreview) gl.getIntegerv(GL_SAMPLES, &samples);
  bool const alphaCoverage = samples > 1;
  auto const quality = MapPreviewQuality::resolve(retailPreview, render_settings.minimap_render,
      retailPreview ? _world->_settings->value("retail/model_preview_quality", 3).toInt() : 3,
      _cull_distance, _detail_doodad_distance,
      retailPreview ? _world->_settings->value("retail/model_preview_lod", 0).toInt() : 0);
  int const decalMode = surfaceDecalMode(retailPreview, render_settings.minimap_render,
      retailPreview ? _world->_settings->value("retail/model_preview_decals", 0).toInt() : 0);
  int animationMode = retailPreview ? _world->_settings->value("retail/model_preview_animation", 0).toInt() : 0;
  if (animationMode < 0 || animationMode > 2)
    animationMode = 0;
  int const modelAnimationTime = retailPreview
      ? _model_preview_clock.update(_world->animtime, animationMode, render_settings.draw_model_animations, quality.animationFps)
      : static_cast<int>(_world->animtime);
  _model_preview_time = modelAnimationTime;
  if (render_settings.secondary_view)
    render_settings.secondary_view->animate = retailPreview || render_settings.draw_model_animations;
  bool const advanceModelEffects = render_settings.draw_model_animations && (!retailPreview || animationMode == 0);
  bool const collect_fx = !render_settings.minimap_render && quality.particles
      && (retailPreview ? animationMode != 2 : render_settings.draw_model_animations);

  using ModelMatrices = std::vector<glm::mat4x4>;
  tsl::robin_map<Model*, ModelMatrices> models_to_draw;
  struct LitDoodads
  {
    wmo_doodad_instance const* source;
    ModelMatrices matrices;
  };
  std::vector<LitDoodads> litDoodads;
  std::vector<WMOInstance*> wmos_to_draw;
  std::vector<WmoLiquidDraw> wmo_liquids;
  WmoTransparency transparentWmo;
  std::unordered_map<Model*, std::size_t> model_boxes_to_draw;

  // placements whose asset (or its skin) failed to load: marked with a red
  // box instead of silently vanishing
  std::vector<glm::vec3> failed_model_markers;

  auto mark_failed_placement = [&] (glm::vec3 const& pos)
  {
    if (glm::distance(camera_pos, pos) < _cull_distance)
      failed_model_markers.push_back(pos);
  };

  // frame counter loop. pretty hacky but works
  // this is used to make sure no object is processed more than once within a frame
  static int frame = 0;

  if (frame == std::numeric_limits<int>::max())
  {
    frame = 0;
  }
  else
  {
    frame++;
  }

  // shared by the per-tile WMO branch and the global-WMO path, which
  // previously collected no doodads at all
  auto collect_wmo_doodads = [&] (WMOInstance* wmo_instance)
  {
    wmo_instance->visit_doodads(render_settings.draw_hidden_models, render_settings.draw_wmo_exterior,
        [&](wmo_doodad_instance& doodad, std::uint16_t)
    {
      if (doodad.frame == frame) return;
      doodad.frame = frame;
      if (doodad.model->loading_failed())
      {
        mark_failed_placement(doodad.world_pos);
        return;
      }
      if (doodad.model->skin_load_failed())
        mark_failed_placement(doodad.world_pos);

      if (!doodad.isInRenderDist(quality.doodadDistance, camera_pos, render_settings.display_mode))
        return;

      // Interior MODD records have per-placement illumination. Only identical
      // lighting may be instanced together. Box overlays need the original
      // single transform buffer containing every placement of a model.
      if (retailPreview && doodad.has_light_override() && !render_settings.draw_models_with_box
          && !doodad.model->is_hidden() && !doodad.model->use_fake_geometry())
      {
        auto matches = [&](wmo_doodad_instance const& other)
        {
          return other.model.get() == doodad.model.get() && other.light_color == doodad.light_color
              && other.light_direct == doodad.light_direct && other.light_direction == doodad.light_direction;
        };
        if (litDoodads.empty() || !matches(*litDoodads.back().source))
          litDoodads.push_back({&doodad, {}});
        litDoodads.back().matrices.emplace_back(doodad.transformMatrix());
      }
      else
        models_to_draw[doodad.model.get()].emplace_back(doodad.transformMatrix());
      if (collect_fx && doodad.model->finishedLoading() && doodad.model->has_emitters())
        model_with_particles[doodad.model.get()].push_back(&doodad);
    });
  };

  for (auto const& pair : _world->_loaded_tiles_buffer)
  {
    MapTile* tile = pair.second;

    if (!tile)
    {
      break;
    }

    if (render_settings.minimap_render)
      tile->renderer()->setOccluded(false);

    // tile occlusion queries are terrain-granularity and lag a frame; objects
    // poking above the occluder box would wrongly vanish with the tile, so
    // occlusion does not gate object collection

    // early dist check against the closest possible point of the tile instead
    // of its center, which is up to half a tile diagonal too strict
    if (tile->camDist() - static_cast<float>(TILE_RADIUS) / 2.f > _cull_distance)
      continue;


    // TODO: subject to potential generalization
    for (auto& pair : tile->getObjectInstances())
    {
      if (!pair.first->finishedLoading())
        continue;

      if (pair.second[0]->which() == eMODEL)
      {
        if (!render_settings.draw_models && !(render_settings.minimap_render && minimap_render_settings->use_filters))
        {
          // can optimize this with a tile.rendered_m2s_lastframe or just check if models are enabled
          for (auto& instance : pair.second)
          {
            instance->_rendered_last_frame = false;
          }
          continue;
        }

        auto& instances = models_to_draw[reinterpret_cast<Model*>(pair.first)];

        // memory allocation heuristic. all objects will pass if tile is entirely in frustum.
        // otherwise we only allocate for a half

        if (tile->renderer()->objectsFrustumCullTest() > 1)
        {
          instances.reserve(instances.size() + pair.second.size());
        }
        else
        {
          instances.reserve(instances.size() + pair.second.size() / 2);
        }


        for (auto& instance : pair.second)
        {
          if (render_settings.object_filter && !render_settings.object_filter->visible(instance->uid)) continue;
          instance->_rendered_last_frame = false;

          // do not render twice the cross-referenced objects twice
          if (instance->frame == frame)
          {
            instance->_rendered_last_frame = true;
            continue;
          }

          auto m2_instance = static_cast<ModelInstance*>(instance);

          if (!render_settings.draw_hidden_models && m2_instance->model->is_hidden())
            continue;

          instance->frame = frame;

          if (m2_instance->model->loading_failed())
          {
            mark_failed_placement(m2_instance->pos);
            continue;
          }

          if (m2_instance->model->skin_load_failed())
          {
            mark_failed_placement(m2_instance->pos);
          }

          bool render = false;
          // experimental : if camera and object haven't moved/changed since last frame, we don't need to do frustum culling again
          if (!retailPreview && !render_settings.camera_moved && !m2_instance->extentsDirty()/* && not_moved*/)
          {
            if (m2_instance->_rendered_last_frame)
            {
              render = true; // skip frustum check
            }
          }
          if (!render && m2_instance->isInRenderDist(
                quality.modelDistance,
                camera_pos, render_settings.display_mode)
            && (tile->renderer()->objectsFrustumCullTest() > 1
                || (gpuCull && quality.skinLod == 0 && !m2_instance->model->animated_mesh()
                    && MaterialBatch::enabled(GeometryPass::M2))
                || m2_instance->isInFrustum(frustum)))
          {
            render = true;
          }

          if (!render)
            continue;

          instances.emplace_back(m2_instance->transformMatrix());
          if (render_settings.secondary_view) render_settings.secondary_view->objects.push_back(m2_instance->uid);
          m2_instance->_rendered_last_frame = true;

          if (collect_fx && m2_instance->model->finishedLoading() && m2_instance->model->has_emitters())
          {
            model_with_particles[m2_instance->model.get()].push_back(m2_instance);
          }


          // if (render && !draw_models_with_box /* && !m2_instance->model->is_hidden()*/)
          // {
          //   // model box wasn't set in model draw(), add selection boxes
          //   if (_world->selected_uids.contains(m2_instance->uid))
          //     model_boxes_to_draw.emplace(m2_instance->model, instances.size());
          // }

        }

      }
      else if (pair.second[0]->which() == eWMO)
      {
        if (!render_settings.draw_wmo)
        {
          for (auto& instance : pair.second)
          {
            instance->_rendered_last_frame = false;
          }
          continue;
        }

        // memory allocation heuristic. all objects will pass if tile is entirely in frustum.
        // otherwise we only allocate for a half

        if (tile->renderer()->objectsFrustumCullTest() > 1)
        {
          wmos_to_draw.reserve(wmos_to_draw.size() + pair.second.size());
        }
        else
        {
          wmos_to_draw.reserve(wmos_to_draw.size() + pair.second.size() / 2);
        }

        for (auto& instance : pair.second)
        {
          if (render_settings.object_filter && !render_settings.object_filter->visible(instance->uid)) continue;
          instance->_rendered_last_frame = false;

          // do not render twice the cross-referenced objects twice
          if (instance->frame == frame)
          {
            instance->_rendered_last_frame = true;
            continue;
          }

          auto wmo_instance = static_cast<WMOInstance*>(instance);

          if (!render_settings.draw_hidden_models && wmo_instance->wmo->is_hidden())
            continue;

          instance->frame = frame;

          if (wmo_instance->wmo->loading_failed())
          {
            mark_failed_placement(wmo_instance->pos);
            continue;
          }

          // experimental : if camera and object haven't moved/changed since last frame, we don't need to do frustum culling again
          bool render = false;
          if (!render_settings.camera_moved && !wmo_instance->extentsDirty()/* && not_moved*/)
          {
            if (wmo_instance->_rendered_last_frame)
            {
              render = true; // skip visibility checks
            }
          }
          if (!render && tile->renderer()->objectsFrustumCullTest() > 1 || frustum.intersects(wmo_instance->getExtents()[1], wmo_instance->getExtents()[0]))
          {
            render = true;
          }

          if (render)
          {
            wmos_to_draw.emplace_back(wmo_instance);
            wmo_instance->_rendered_last_frame = true;

            if (render_settings.draw_wmo_doodads)
            {
              collect_wmo_doodads(wmo_instance);
            }
          }
        }
      }
    }
  }

  // ground effect detail doodads: client-matching placements per chunk, drawn
  // like the client (merged buffers, terrain normal, MCCV/MCSH colour, fade)
  if (_draw_detail_doodads && render_settings.draw_models && !render_settings.minimap_render
      && !(render_settings.object_filter && render_settings.object_filter->includeOnly))
  {
    ZoneScopedN("World::draw() : Detail doodads");

    if (!_detail_doodads_program)
    {
      _detail_doodads_program.reset
          ( new OpenGL::program
                { { GL_VERTEX_SHADER,   OpenGL::shader::src_from_qrc("detail_doodad_vs") }
                    , { GL_FRAGMENT_SHADER, lightShader(OpenGL::shader::src_from_qrc("detail_doodad_fs", {"NOGGIT_DYNAMIC_SHADOWS"})) }
                }
          );
      OpenGL::Scoped::use_program shader {*_detail_doodads_program.get()};
      shader.bind_uniform_block("matrices", 0);
      shader.bind_uniform_block("lighting", 1);
      shader.bind_uniform_block("overlay_params", 2);
      shader.uniform("tex", 0);
    }

    OpenGL::Scoped::use_program shader {*_detail_doodads_program.get()};
    _dynamicShadows.bind(shader);
    std::optional<OpenGL::Scoped::bool_setter<GL_SAMPLE_ALPHA_TO_COVERAGE, GL_TRUE>> coverage;
    if (alphaCoverage) coverage.emplace();
    shader.uniform("retail_materials", int(retailPreview));
    shader.uniform("alpha_to_coverage", int(alphaCoverage));
    shader.uniform("fade_dist", quality.detailDistance);

    // the client draws these without backface culling, depth-writing, alpha-keyed
    gl.disable(GL_CULL_FACE);
    gl.disable(GL_BLEND);
    gl.depthMask(GL_TRUE);

    for (auto const& pair : _world->_loaded_tiles_buffer)
    {
      MapTile* tile = pair.second;

      if (!tile)
      {
        break;
      }

      if (!tile->finishedLoading()
        || tile->camDist() - static_cast<float>(TILE_RADIUS) / 2.f > quality.detailDistance)
      {
        continue;
      }

      for (int cx = 0; cx < 16; ++cx)
      {
        for (int cz = 0; cz < 16; ++cz)
        {
          MapChunk* chunk = tile->getChunk(cx, cz);

          if (glm::distance(chunk->vcenter, camera_pos) > quality.detailDistance)
          {
            continue;
          }

          Noggit::ChunkDetailDoodads* cache = chunk->getDetailDoodads();

          if (cache->chunk_stamp != chunk->detailDoodadStamp()
            || cache->dbc_stamp != Noggit::DetailDoodads::dbcStamp()
            || cache->density != _detail_doodad_density)
          {
            Noggit::DetailDoodads::generate(chunk, _detail_doodad_density, _world->_context, *cache);
          }

          _detail_doodads.drawChunk(shader, chunk, cache, frame, frustum);
        }
      }
    }

    gl.enable(GL_CULL_FACE);
  }
  _detail_doodads.endFrame(frame);

  // WMOs / map objects
  timings.mark(2);
  if (render_settings.draw_wmo || (!render_settings.secondary_view && _world->mapIndex.hasAGlobalWMO()))
  {
    ZoneScopedN("World::draw() : Draw WMOs");
    {
      OpenGL::Scoped::use_program wmo_program{*_wmo_program.get()};
      _dynamicShadows.bind(wmo_program);

      wmo_program.uniform("preview_texture_lod_bias", quality.textureLodBias);
      wmo_program.uniform("camera", glm::vec3(camera_pos.x, camera_pos.y, camera_pos.z));
      wmo_program.uniform("sidn_intensity", compute_wmo_sidn_pulse(_world->time));

      // make this check per WMO or global WMO with tiles may not work
      bool disable_cull = false;

      // WDT wmo
      if (_world->mapIndex.hasAGlobalWMO() && wmos_to_draw.empty())
      {
          auto global_wmo = _world->_model_instance_storage.get_wmo_instance(_world->mWmoEntry.uniqueID);
          if (global_wmo.has_value() && (!render_settings.object_filter || render_settings.object_filter->visible(global_wmo.value()->uid)))
          {
            wmos_to_draw.push_back(global_wmo.value());
            disable_cull = true;

            // global-WMO maps have no tile loop pass, so their doodads have to
            // be collected here
            if (render_settings.draw_wmo_doodads)
            {
              collect_wmo_doodads(global_wmo.value());
            }
          }
      }
      // On Retail fog is a colour operation, not a second culling radius.
      // WDL proxies share UIDs with streamed models. Prefer the actual placement.
      if ((retailHorizon || render_settings.draw_fog) && !_world->horizon.lWMOInstances.empty())
      {
        std::unordered_set<uint32_t> submitted;
        if (retailHorizon)
          for (auto* object : wmos_to_draw)
            if (object->wmo->finishedLoading() && !object->wmo->loading_failed())
              submitted.insert(object->uid);
        for (auto const& instance : _world->horizon.lWMOInstances)
        {
          if (instance.nameID >= _world->horizon.wmos.size()) continue;
          if (render_settings.object_filter && !render_settings.object_filter->visible(instance.uniqueID)) continue;
          auto const pos = glm::vec3(instance.pos[0], instance.pos[1], instance.pos[2]);
          if (!HorizonCoverage::useProxy(glm::distance(camera_pos, pos), _view_distance,
              _cull_distance, retailHorizon, submitted.contains(instance.uniqueID))) continue;
          auto& model = _world->horizon.wmos[instance.nameID];
          if (!model->finishedLoading() || model->loading_failed() || model->is_hidden()) continue;
          if (retailHorizon) submitted.insert(instance.uniqueID);

          // calc transform everytime for now
          glm::mat4x4 matrix = glm::mat4x4(1.0f);

          matrix = glm::translate(matrix, pos);

          matrix *= glm::eulerAngleYZX(
            glm::radians(instance.rot[1] - math::degrees(90.0f)._),
            glm::radians(-instance.rot[0]),
            glm::radians(instance.rot[2])
          );

          float scale = instance.scale / 1024.0f;
          if (scale != 1.0f)
            matrix = glm::scale(matrix, glm::vec3(scale, scale, scale));

          wmo_program.uniform("transform", matrix);

          model->renderer()->draw(wmo_program
            , model_view
            , projection
            , matrix
            , false
            , frustum
            , _view_distance
            , camera_pos
            , false
            , render_settings.draw_fog
            , modelAnimationTime
            , _skies->hasSkies()
            , render_settings.display_mode
            , !render_settings.draw_wmo_exterior
            , false
            , false
          );

        }
      }

      // TODO setting
      bool constexpr draw_wdl_models = false;

      WmoLodFrame lodFrame(mainView && !disable_cull);
      if (mainView && retail_client) lodFrame.transparency = &transparentWmo;
      if (retail_client && render_settings.draw_water) lodFrame.liquids = &wmo_liquids;
      VisibilityScope visibility{!disable_cull && startVisibility(GeometryPass::WMO)};
      MaterialBatch wmoBatch(wmo_program, GeometryPass::WMO);
      for (auto& instance: wmos_to_draw)
      {
        bool is_hidden = instance->wmo->is_hidden();

        bool is_exclusion_filtered = false;

        // minimap render exclusion filters
        // per-model
        if (render_settings.minimap_render && minimap_render_settings->use_filters)
        {
          if (instance->instance_model()->file_key().hasFilepath())
          {
            for(int i = 0; i < minimap_render_settings->wmo_model_filter_exclude->count(); ++i)
            {
              auto item = reinterpret_cast<Ui::MinimapWMOModelFilterEntry*>(
                  minimap_render_settings->wmo_model_filter_exclude->itemWidget(
                  minimap_render_settings->wmo_model_filter_exclude->item(i)));

              if (item->getFileName().toStdString() == instance->instance_model()->file_key().filepath())
              {
                is_exclusion_filtered = true;
                break;
              }
            }
          }

          // per-instance
          for(int i = 0; i < minimap_render_settings->wmo_instance_filter_exclude->count(); ++i)
          {
            auto item = reinterpret_cast<Ui::MinimapInstanceFilterEntry*>(
                minimap_render_settings->wmo_instance_filter_exclude->itemWidget(
                minimap_render_settings->wmo_instance_filter_exclude->item(i)));

            if (item->getUid() == instance->uid)
            {
              is_exclusion_filtered = true;
              break;
            }
          }

          // skip model rendering if excluded by filter
          if (is_exclusion_filtered)
            continue;
        }

        if (render_settings.secondary_view) render_settings.secondary_view->objects.push_back(instance->uid);
        bool const is_selected = !render_settings.secondary_view && _world->selected_uids.contains(instance->uid);

        /*if (draw_hidden_models || !is_hidden)*/ // now checking when adding instances
        {
          lodFrame.instance(instance->uid);
          instance->draw(wmo_program
              , model_view
              , projection
              , frustum
              , _cull_distance
              , camera_pos
              , is_hidden
              , render_settings.draw_wmo_doodads
              , render_settings.draw_fog
              , is_selected
              , modelAnimationTime
              , _skies->hasSkies()
              , render_settings.display_mode
              , disable_cull
              , render_settings.draw_wmo_exterior
              , render_settings.render_select_wmo_aabb
              , render_settings.render_select_wmo_groups_bounds
              , draw_wdl_models // draw wdl model in render dist
          );
        }
      }
    }
  }


  // occlusion culling
  // terrain tiles act as occluders for each other, water and M2/WMOs.
  // occlusion culling is not performed on per model instance basis
  // rendering a little extra is cheaper than querying.
  // occlusion latency has 1-2 frames delay.

  if (!render_settings.secondary_view)
  {
    OpenGL::Scoped::use_program occluder_shader{ *_occluder_program.get() };
    gl.colorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    gl.depthMask(GL_FALSE);
    gl.bindVertexArray(_occluder_vao);
    gl.bindBuffer(GL_ELEMENT_ARRAY_BUFFER, _occluder_index);
    gl.disable(GL_CULL_FACE); // TODO: figure out why indices are bad and we need this

    for (auto const& pair : _world->_loaded_tiles_buffer)
    {
      MapTile* tile = pair.second;

      if (!tile)
      {
        break;
      }

      tile->renderer()->setOccluded(!tile->renderer()->getTileOcclusionQueryResult(camera_pos));
      tile->renderer()->doTileOcclusionQuery(occluder_shader);
    }

    gl.enable(GL_CULL_FACE);
    gl.colorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.depthMask(GL_TRUE);
    gl.bindVertexArray(0);
    gl.bindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
  }


  // draw occlusion AABBs
  if (render_settings.draw_occlusion_boxes)
  {

    for (auto const& pair : _world->_loaded_tiles_buffer)
    {
      MapTile* tile = pair.second;

      if (!tile)
      {
        break;
      }

      glm::mat4x4 identity_mtx = glm::mat4x4{1};
      auto& extents = tile->getCombinedExtents();
      Noggit::Rendering::Primitives::WireBox::getInstance(_world->_context).draw ( model_view
          , projection
          , identity_mtx
          , { 1.0f, 1.0f, 0.0f, 1.0f }
          , extents[0]
          , extents[1]
      );
    }
  }

  bool draw_doodads_wmo = render_settings.draw_wmo && render_settings.draw_wmo_doodads;
  timings.mark(3);
  // M2s / models
  if (render_settings.draw_models || draw_doodads_wmo || (render_settings.minimap_render && minimap_render_settings->use_filters))
  {
    ZoneScopedN("World::draw() : Draw M2s");
    ModelRender::beginPreviewFrame();

    if (retailPreview || render_settings.draw_model_animations)
    {
      ModelManager::resetAnim();
    }
    if (retailPreview)
    {
      static Noggit::FrameWorkers workers(static_cast<unsigned>(std::clamp(
          QSettings().value("retail/animation_workers", static_cast<int>(Noggit::FrameWorkers::defaultCount())).toInt(), 0, 16)));
      static bool reportedWorkers = false;
      if (!reportedWorkers)
      {
        Log << "[Performance] CPU animation workers=" << workers.size()
            << "; OpenGL, emitters and per-instance billboards stay on the render thread.\n";
        reportedWorkers = true;
      }
      std::vector<ModelRender*> jobs;
      jobs.reserve(models_to_draw.size());
      for (auto const& pair : models_to_draw)
        if (!pair.second.empty() && pair.first->renderer()->canPrepareAnimation())
          jobs.push_back(pair.first->renderer());
      workers.run(jobs.size(), [&](std::size_t index)
      {
        jobs[index]->prepareAnimation(model_view, modelAnimationTime, true);
      });
    }
    timings.mark(4);
    /*
    if (_world->need_model_updates)
    {
      _world->update_models_by_filename();
    }*/

    {
      if (render_settings.draw_models || draw_doodads_wmo || (render_settings.minimap_render && minimap_render_settings->use_filters))
      {
        OpenGL::Scoped::use_program m2_shader {*_m2_instanced_program.get()};
        _dynamicShadows.bind(m2_shader);
        m2_shader.uniform("alpha_to_coverage", int(alphaCoverage));

        OpenGL::M2RenderState model_render_state;
        model_render_state.alpha_to_coverage = alphaCoverage;
        model_render_state.tex_arrays = {0, 0};
        model_render_state.tex_indices = {0, 0};
        model_render_state.tex_unit_lookups = {0, 0};
        gl.blendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        gl.disable(GL_BLEND);
        gl.depthMask(GL_TRUE);
        gl.enable(GL_CULL_FACE);
        m2_shader.uniform("preview_texture_lod_bias", quality.textureLodBias);
        m2_shader.uniform("blend_mode", 0);
        m2_shader.uniform("unfogged", static_cast<int>(model_render_state.unfogged));
        m2_shader.uniform("unlit",  static_cast<int>(model_render_state.unlit));
        m2_shader.uniform("tex_unit_lookup_1", 0);
        m2_shader.uniform("tex_unit_lookup_2", 0);
        m2_shader.uniform("pixel_shader", 0);

        // Sort before the shared upload so both geometry paths agree.
        glm::vec3 const viewZ(model_view[0][2], model_view[1][2], model_view[2][2]);
        auto farther = [&](glm::mat4 const& a, glm::mat4 const& b)
        {
          return glm::dot(viewZ, glm::vec3(a[3])) < glm::dot(viewZ, glm::vec3(b[3]));
        };
        if (retailPreview)
        {
          for (auto it = models_to_draw.begin(); it != models_to_draw.end(); ++it)
          {
            auto* model = it.key();
            auto& matrices = it.value();
            if (matrices.size() < 2 || !model->finishedLoading()) continue;
            auto const& passes = model->renderer()->renderPasses();
            if (std::any_of(passes.begin(), passes.end(), [](auto const& pass)
                { return pass.blend_mode > 1; }))
              std::stable_sort(matrices.begin(), matrices.end(), farther);
          }
          for (auto& entry : model_with_particles)
          {
            auto& effects = entry.second;
            if (effects.size() < 2) continue;
            std::stable_sort(effects.begin(), effects.end(), [&](auto* a, auto* b)
            {
              return farther(a->transformMatrix(), b->transformMatrix());
            });
          }
        }
        geometryPass.uploadInstances(models_to_draw);
        VisibilityScope visibility{startVisibility(GeometryPass::M2)};
        MaterialBatch m2Batch(m2_shader, GeometryPass::M2, &model_render_state);
        using Phase = ModelRender::DrawPhase;
        struct ModelGroup
        {
          Model* model;
          ModelMatrices const* matrices;
          wmo_doodad_instance const* light = nullptr;
        };
        std::vector<ModelGroup> transparent;
        auto drawModel = [&](ModelGroup group, Phase phase)
        {
          if (auto* light = group.light)
          {
            m2_shader.uniform("doodad_ambient", glm::vec4(light->light_color, 1.f));
            m2_shader.uniform("doodad_direct", light->light_direct);
            m2_shader.uniform("doodad_direction", light->light_direction);
          }
          bool const deferred = group.model->renderer()->draw(model_view, *group.matrices, m2_shader, model_render_state,
              frustum, _cull_distance, camera_pos, modelAnimationTime, render_settings.draw_models_with_box,
              model_boxes_to_draw, render_settings.display_mode, false,
              retailPreview || render_settings.draw_model_animations,
              render_settings.editing_mode == editing_mode::object, true, quality.skinLod, retailPreview,
              decalMode, retailPreview && render_settings.draw_terrain ? _world : nullptr, phase);
          if (group.light) m2_shader.uniform("doodad_ambient", glm::vec4(0.f));
          if (deferred) transparent.push_back(group);
        };
        for (auto const& pair : models_to_draw)
        {
          if (retailPreview && pair.second.empty())
            continue;
          bool is_inclusion_filtered = false;

          // minimap render inclusion filters
          // per-model
          if (render_settings.minimap_render && minimap_render_settings->use_filters)
          {
            if (pair.first->file_key().hasFilepath())
            {
              for(int i = 0; i < minimap_render_settings->m2_model_filter_include->count(); ++i)
              {
                auto item = reinterpret_cast<Ui::MinimapM2ModelFilterEntry*>(
                    minimap_render_settings->m2_model_filter_include->itemWidget(
                    minimap_render_settings->m2_model_filter_include->item(i)));

                if (item->getFileName().toStdString() == pair.first->file_key().filepath())
                {
                  is_inclusion_filtered = true;
                  break;
                }
              }
            }

            // skip model rendering if excluded by filter
            if (!is_inclusion_filtered)
              continue;
          }

          drawModel({pair.first, &pair.second}, retailPreview ? Phase::Opaque : Phase::All);
          _world->_n_rendered_objects += pair.second.size();

          // Draw animated bounding boxes for small animated models that move
          if (/*render_settings.editing_mode == editing_mode::object*/
            (render_settings.draw_models_with_box || pair.first->is_hidden()) // same condition to draw bounding box in draw()
            /*&& render_settings.draw_model_animations*/
            && pair.first->animated_mesh()  && pair.first->mesh_bounds_ratio < 0.5f)
          {
            m2Batch.flush();
            auto animated_bb = pair.first->getAnimatedBoundingBox();
            for (auto const& instance_matrix : pair.second)
            {
              Noggit::Rendering::Primitives::WireBox::getInstance(_world->_context).draw(model_view
                , projection
                , instance_matrix
                , { 0.6f, 0.6f, 0.6f, 1.0f } // grey
                , animated_bb[0]
                , animated_bb[1]
              );
            }
          }

        }

        // Establish depth for every opaque and alpha-key submesh before
        // compositing the translucent groups. Keep each SKIN's layer order.
        m2Batch.flush();
        // Local-light batches intentionally use the ordinary instance VAO.
        // Their matrices are absent from the shared geometry upload above.
        for (auto& group : litDoodads)
        {
          if (group.matrices.size() > 1)
            std::stable_sort(group.matrices.begin(), group.matrices.end(), farther);
          drawModel({group.source->model.get(), &group.matrices, group.source}, Phase::Opaque);
          _world->_n_rendered_objects += group.matrices.size();
        }
        std::stable_sort(transparent.begin(), transparent.end(), [&](auto const& a, auto const& b)
        {
          return farther(a.matrices->front(), b.matrices->front());
        });
        for (auto const& group : transparent)
          drawModel(group, Phase::Transparent);

        /*
        if (draw_doodads_wmo)
        {
          _model_instance_storage.for_each_wmo_instance([&] (WMOInstance& wmo)
            {
              auto doodads = wmo.get_doodads(draw_hidden_models);

              if (!doodads)
                return;

              static std::vector<ModelInstance*> instance_temp = {nullptr};
              for (auto& pair : *doodads)
              {
                for (auto& doodad : pair.second)
                {
                  instance_temp[0] = &doodad;
                  doodad.model->draw( model_view
                    , instance_temp
                    , m2_shader
                    , model_render_state
                    , frustum
                    , culldistance
                    , camera_pos
                    , animtime
                    , draw_models_with_box
                    , model_boxes_to_draw
                    , display
                  );
                }

              }
            });
        }

                  */
      }

    }

    gl.disable(GL_BLEND);
    gl.enable(GL_CULL_FACE);
    gl.depthMask(GL_TRUE);


    // unsigned int wmos_todraw_count = wmos_to_draw.size();
    timings.mark(5);
    // unsigned int models_todraw_count = models_to_draw.size();
    _world->_n_rendered_objects += wmos_to_draw.size();

    models_to_draw.clear();
    wmos_to_draw.clear();

    // draw model boxes with m2 box shader
    // if(draw_models_with_box || (draw_hidden_models && !model_boxes_to_draw.empty()))
    if (!render_settings.minimap_render && !model_boxes_to_draw.empty())
    {
      OpenGL::Scoped::use_program m2_box_shader{ *_m2_box_program.get() };

      OpenGL::Scoped::bool_setter<GL_LINE_SMOOTH, GL_TRUE> const line_smooth;
      gl.hint (GL_LINE_SMOOTH_HINT, GL_NICEST);

      for (auto const& it : model_boxes_to_draw)
      {
        glm::vec4 color = it.first->is_hidden()
                          ? glm::vec4(0.f, 0.f, 1.f, 1.f)
                          : ( it.first->use_fake_geometry()
                              ? glm::vec4(1.f, 0.f, 0.f, 1.f)
                              : glm::vec4(0.75f, 0.75f, 0.75f, 1.f)
                          )
        ;

        m2_box_shader.uniform("color", color);
        it.first->renderer()->drawBox(m2_box_shader, it.second);
      }
    }
    model_boxes_to_draw.clear();

    // red markers on placements whose asset failed to load
    if (!render_settings.minimap_render && !failed_model_markers.empty())
    {
      for (glm::vec3 const& marker_pos : failed_model_markers)
      {
        Noggit::Rendering::Primitives::WireBox::getInstance(_world->_context).draw(model_view
            , projection
            , glm::mat4x4{1}
            , {1.f, 0.f, 0.f, 1.f}
            , marker_pos - glm::vec3(2.f)
            , marker_pos + glm::vec3(2.f)
        );
      }
    }

    // render m2 selection boxes.
    // TODO can try to move to m2 box shader but it requires some refactor
    if (!render_settings.minimap_render && !render_settings.secondary_view)
    {
      for (auto const& selection : _world->current_selection())
      {
        if (selection.index() == eEntry_Object)
        {
          auto const obj = std::get<selected_object_type>(selection);
      
          if (obj->which() != eMODEL)
            continue;
      
          ModelInstance* model = static_cast<ModelInstance*>(obj);

          // if (model->_rendered_last_frame)
          {
            // bool is_selected = false;
            bool is_selected = _world->is_selected(model->uid);

            bool draw_anim_bb = !(render_settings.draw_models_with_box || model->model->is_hidden());
      
            model->draw_box(model_view, projection, is_selected, render_settings.render_select_m2_collission_bbox
              , render_settings.render_select_m2_aabb, draw_anim_bb);
          }
        }
      }
    }
  }

  // render selection group boxes
  if (!render_settings.minimap_render && !render_settings.secondary_view)
  {
    for (auto const& selection_group : _world->_selection_groups)
    {
        if (!selection_group.isSelected())
            continue;

        glm::mat4x4 identity_mtx = glm::mat4x4{ 1 };
        auto const& extents = selection_group.getExtents();
        Noggit::Rendering::Primitives::WireBox::getInstance(_world->_context).draw(model_view
            , projection
            , identity_mtx
            , { 0.0f, 0.0f, 1.0f, 1.0f } // blue
            , extents[0]
            , extents[1]
        );
    }
  }

  if (transparentWmo.hasTerrain())
  {
    OpenGL::Scoped::use_program shader{*_wmo_program.get()};
    _dynamicShadows.bind(shader);
    transparentWmo.drawTerrain(shader);
  }
  LiquidDepth::View shoreline;
  if (retailPreview && render_settings.draw_water &&
      (!wmo_liquids.empty() || std::any_of(_world->_loaded_tiles_buffer.begin(), buf_end, [&](auto const& item) {
        auto* tile = item.second;
        return tile && (tile->Water.needsUpdate() || (tile->Water.hasData() &&
          (render_settings.secondary_view || !tile->renderer()->isOccluded() || tile->renderer()->isOverridingOcclusionCulling())));
      })))
    shoreline = LiquidDepth::capture(render_settings.water_optics != 0);

  if (!transparentWmo.empty())
  {
    OpenGL::Scoped::use_program shader{*_wmo_program.get()};
    _dynamicShadows.bind(shader);
    transparentWmo.draw(shader);
  }

  // set anim time only once per frame
  {
    OpenGL::Scoped::use_program water_shader {*_liquid_program.get()};
    water_shader.uniform("camera", glm::vec3(camera_pos.x, camera_pos.y, camera_pos.z));
    water_shader.uniform("animtime", _world->animtime);

    if (render_settings.draw_wmo || _world->mapIndex.hasAGlobalWMO())
    {
      water_shader.uniform("use_transform", 1);
    }
  }
  // per-instance FX clock: real elapsed time, advanced every frame so hidden
  // stretches don't accumulate into a catch-up burst (capped in updateEmitters)
  timings.mark(6);
  {
    auto const fx_now = std::chrono::steady_clock::now();
    float const fx_dt = std::chrono::duration<float>(fx_now - _last_fx_update).count();
    if (!render_settings.secondary_view) _last_fx_update = fx_now;

    if (collect_fx && !model_with_particles.empty())
    {
      // only instances that survived culling this frame tick their emitters
      for (auto& it : model_with_particles)
      {
        for (ModelInstance* instance : it.second)
        {
          if (advanceModelEffects && !render_settings.secondary_view)
            instance->updateEmitters(fx_dt);
        }
      }

    }
    timings.mark(7);
    if (collect_fx && !model_with_particles.empty())
    {
      OpenGL::Scoped::bool_setter<GL_CULL_FACE, GL_FALSE> const cull;
      OpenGL::Scoped::depth_mask_setter<GL_FALSE> const depth_mask;

      {
        OpenGL::Scoped::use_program particles_shader {*_m2_particles_program.get()};

        particles_shader.uniform("model_view_projection", mvp);

        for (auto& it : model_with_particles)
        {
          it.first->renderer()->drawParticles(model_view, particles_shader, it.second);
        }
      }

      timings.mark(8);
      {
        OpenGL::Scoped::use_program ribbon_shader {*_m2_ribbons_program.get()};

        ribbon_shader.uniform("model_view_projection", mvp);

        gl.enable(GL_BLEND);
        gl.blendFunc(GL_SRC_ALPHA, GL_ONE);

        for (auto& it : model_with_particles)
        {
          it.first->renderer()->drawRibbons(ribbon_shader, it.second);
        }
      }
    }
  }

  timings.mark(9);
  gl.enable(GL_BLEND);
  gl.blendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

  // render before the water and enable depth right 
  // so it's visible under water
  // the checker board pattern is used to see the water under it
  if (render_settings.angled_mode || render_settings.use_ref_pos)
  {
    ZoneScopedN("World::draw() : Draw angles");
    // OpenGL::Scoped::bool_setter<GL_CULL_FACE, GL_FALSE> cull;
    OpenGL::Scoped::depth_mask_setter<GL_TRUE> const depth_mask;

    math::degrees orient = math::degrees(render_settings.orientation);
    math::degrees incl = math::degrees(render_settings.angle);
    glm::vec4 color = cursor_color;
    // color.w = 0.5f;
    color.w = 0.75f;

    float radius = 1.2f * render_settings.brush_radius;

    if (render_settings.angled_mode && render_settings.editing_mode == editing_mode::flatten_blur)
    {
      if (render_settings.angle > 49.0f) // 0.855 radian
      {
        color.x = 1.f;
        color.y = 0.f;
        color.z = 0.f;
      }
    }

    if (render_settings.angled_mode && !render_settings.use_ref_pos)
    {
      glm::vec3 pos = cursor_pos;
      pos.y += 0.1f; // to avoid z-fighting with the ground
      _square_render.draw(mvp, pos, radius, incl, orient, color);
    }
    else if (render_settings.use_ref_pos)
    {
      if (render_settings.angled_mode)
      {
        glm::vec3 pos = cursor_pos;
        pos.y = misc::angledHeight(ref_pos, pos, incl, orient);
        pos.y += 0.1f;
        _square_render.draw(mvp, pos, radius, incl, orient, color);

        // display the plane when the cursor is far from ref_point
        if (misc::dist(pos.x, pos.z, ref_pos.x, ref_pos.z) > 10.f + radius)
        {
          glm::vec3 ref = ref_pos;
          ref.y += 0.1f;
          _square_render.draw(mvp, ref, 10.f, incl, orient, color);
        }
      }
      else
      {
        glm::vec3 pos = cursor_pos;
        pos.y = ref_pos.y + 0.1f;
        _square_render.draw(mvp, pos, radius, math::degrees(0.f), math::degrees(0.f), color);
      }
    }
  }

  if (render_settings.draw_water)
  {
    ZoneScopedN("World::draw() : Draw water");

    // draw the water on both sides
    OpenGL::Scoped::bool_setter<GL_CULL_FACE, GL_FALSE> const cull;

    OpenGL::Scoped::use_program water_shader{ *_liquid_program.get()};

    gl.bindVertexArray(_liquid_chunk_vao);

    water_shader.uniform ("use_transform", 0);
    water_shader.uniform("has_opaque_depth", shoreline.texture != 0);
    water_shader.uniform("water_optics", shoreline.color && shoreline.texture ? render_settings.water_optics : 0);
    water_shader.uniform("opaque_depth_origin", glm::vec2(shoreline.x, shoreline.y));
    GLint oldScene = 0, oldDepth = 0, oldActive = GL_TEXTURE0;
    gl.getIntegerv(GL_ACTIVE_TEXTURE, &oldActive);
    if (shoreline.color)
    {
      gl.activeTexture(GL_TEXTURE8);
      gl.getIntegerv(GL_TEXTURE_BINDING_2D, &oldScene);
      gl.bindTexture(GL_TEXTURE_2D, shoreline.color);
    }
    if (shoreline.texture)
    {
      gl.activeTexture(GL_TEXTURE1);
      gl.getIntegerv(GL_TEXTURE_BINDING_2D, &oldDepth);
      gl.bindTexture(GL_TEXTURE_2D, shoreline.texture);
    }
    gl.activeTexture(GL_TEXTURE0);
    auto const restoreScene = qScopeGuard([&] {
      if (shoreline.texture)
      {
        gl.activeTexture(GL_TEXTURE1);
        gl.bindTexture(GL_TEXTURE_2D, oldDepth);
      }
      if (shoreline.color)
      {
        gl.activeTexture(GL_TEXTURE8);
        gl.bindTexture(GL_TEXTURE_2D, oldScene);
      }
      gl.activeTexture(oldActive);
    });

    for (auto& pair : _world->_loaded_tiles_buffer)
    {
      MapTile* tile = pair.second;

      if (!tile)
        break;

      if (!render_settings.secondary_view && tile->renderer()->isOccluded() && !tile->Water.needsUpdate() && !tile->renderer()->isOverridingOcclusionCulling())
        continue;

      tile->Water.renderer()->draw(
          frustum
          , camera_pos
          , render_settings.camera_moved
          , water_shader
          , _world->animtime
          , render_settings.water_layer
          , render_settings.display_mode
          , &_liquid_texture_manager
      );
    }

    if (!wmo_liquids.empty())
    {
      water_shader.uniform("use_transform", 1);
      for (auto const& draw : wmo_liquids)
        draw.surface->draw(draw.transform, water_shader, _liquid_texture_manager);
      water_shader.uniform("use_transform", 0);
    }

    gl.bindVertexArray(0);
  }

  gl.enable(GL_BLEND);

  if (retailPreview && mainView && collect_fx)
    _particulates.draw(*_world, _world->_context, model_view, mvp, camera_pos,
        _skies->previewCondition(), modelAnimationTime);

  // draw last because of the transparency
  if (render_settings.draw_mfbo)
  {
    ZoneScopedN("World::draw() : Draw flight bounds");
    // don't write on the depth buffer
    OpenGL::Scoped::depth_mask_setter<GL_FALSE> const depth_mask;

    OpenGL::Scoped::use_program mfbo_shader {*_mfbo_program.get()};

    for (MapTile* tile : _world->mapIndex.loaded_tiles())
    {
      if (tile->hasFlightBounds())
      {
        tile->flightBoundsRenderer()->draw(mfbo_shader);
      }
    }
  }

  // test map occluders
  timings.mark(10);
  bool render_occluders = render_settings.draw_occlusion_boxes;
  if (render_occluders)
  {
    // for (auto entry : occluderLocs)
    for (auto const& occluder : _world->occluders.occludersWotlk)
    {
      std::vector<glm::vec3> occluderLocsClient;
      for (int point_id = 0; point_id < occluder.nodes.size(); point_id++)
      {    // convert server to client coords
        glm::vec3 const curr_point = occluder.nodes[point_id].location.position;
        // glm::vec3 const client_loc = glm::vec3((ZEROPOINT - curr_point.y), curr_point.z, (ZEROPOINT - curr_point.x)); // need to swap Z and Y for rendering
        occluderLocsClient.emplace_back(glm::vec3((ZEROPOINT - curr_point.y), curr_point.z, (ZEROPOINT - curr_point.x)));

        // Connect last point to the first
        if (point_id == (occluder.nodes.size() - 1))
        {
          occluderLocsClient.push_back(occluderLocsClient[0]);
        }

        // test render a sphere at each point
        // _sphere_render.draw(mvp, client_loc, glm::vec4(1.f, 0.f, 0.f, 1.f), 1.f, 32, 18, 0.9f, false, false);
      }
      _line_render.draw(mvp, occluderLocsClient, glm::vec4(1.f, 0.f, 0.f, 1.f), false); // red
      }
  }

  timings.mark(11);
  if (render_settings.editing_mode == editing_mode::light && render_settings.alpha_light_sphere > 0.0f)
  {
    glm::vec4 const selectionColor{0.12f, 1.f, 1.f, 1.f};
    if (_map_light_editor_active)
    {
      if (!previewMapLights) return;
      OpenGL::Scoped::depth_mask_setter<GL_FALSE> const depth_mask;
      glCullFace(GL_BACK);
      GLint viewport[4];
      glGetIntegerv(GL_VIEWPORT, viewport);
      float const verticalScale = glm::length(glm::vec3(mvp[0][1], mvp[1][1], mvp[2][1]));
      auto const hovered = mapLightCursor
          ? MapLightSelection::handleAt(_map_light_handles, mvp, *mapLightCursor, mapLightViewport)
          : std::nullopt;
      auto drawVolume = [&](Formats::RetailMapLights::PointLight const& light)
      {
        bool const selected = _selected_map_light == light.id;
        bool const focused = selected || hovered == light.id;
        glm::vec4 const tint{glm::vec3(light.color[0], light.color[1], light.color[2]) / 255.f, 1.f};
        float const alpha = render_settings.alpha_light_sphere;
        if (MapLightSelection::showRadius(light.id, showAllMapLightRadii, _selected_map_light, hovered)
            && light.attenuationEnd > 0.f && std::isfinite(light.attenuationEnd))
        {
          if (!render_settings.draw_wireframe_light_sphere)
            _sphere_render.draw(mvp, light.position, tint, light.attenuationEnd, 32, 18,
                                alpha * (selected ? .45f : .22f), false, false);
          glm::vec4 const outline = selected ? selectionColor
              : glm::vec4(glm::mix(glm::vec3(tint), glm::vec3(1.f), .25f), std::min(1.f, alpha * 2.f));
          _sphere_render.drawRings(mvp, light.position, outline, light.attenuationEnd);
          if (focused && light.attenuationStart > 0.f && light.attenuationStart < light.attenuationEnd)
            _sphere_render.drawRings(mvp, light.position, selectionColor, light.attenuationStart);
        }
        auto const clip = mvp * glm::vec4(light.position, 1.f);
        if (clip.w > 0.f && verticalScale > 0.f && viewport[3] > 0)
        {
          float const handleRadius = 10.f * clip.w / (static_cast<float>(viewport[3]) * verticalScale);
          _sphere_render.draw(mvp, light.position, selected ? selectionColor : tint, handleRadius,
                              32, 18, std::max(.6f, alpha), false, false);
        }
      };
      for (auto const& light : _map_light_handles) drawVolume(light);
      return;
    }

    if (!showAtmosphereVolumes)
    {
      if (inspectedShadowPosition)
      {
        if (auto* chunk = _world->getChunkAt(*inspectedShadowPosition))
        {
          std::vector<glm::vec3> outline;
          auto vertex = [&](int x, int z) { return chunk->mVertices[z * 17 + x] + glm::vec3(0.f, 0.1f, 0.f); };
          for (int i = 0; i < 8; ++i) outline.push_back(vertex(i, 0));
          for (int i = 0; i < 8; ++i) outline.push_back(vertex(8, i));
          for (int i = 8; i > 0; --i) outline.push_back(vertex(i, 8));
          for (int i = 8; i > 0; --i) outline.push_back(vertex(0, i));
          outline.push_back(outline.front());
          _line_render.draw(mvp, outline, glm::vec4{1.f, 0.85f, 0.2f, 1.f}, false);
        }
        // Outline the selected MCSH cell above the surface.
        auto const extent = CHUNKSIZE / 128.f;
        glm::vec3 const halfSize{extent, extent, extent};
        _wirebox_render.draw(model_view, projection, glm::mat4{1.f}, glm::vec4{1.f, 0.85f, 0.2f, 1.f},
                             *inspectedShadowPosition - halfSize, *inspectedShadowPosition + halfSize);
      }
      return;
    }

    // Sky* CurrentSky = skies()->findClosestSkyByDistance(camera_pos);
    // Sky* CurrentSky = skies()->findClosestSkyByWeight();
    // if (!CurrentSky)
    //     return;

    // bad design, there can be multiple current skies, this is only the highest one.
    // all skies we're inside of need to be drawn with front culling
    // int CurrentSkyID = CurrentSky->Id;
        
    const int MAX_TIME_VALUE_C = 2880;
    const int CurrenTime = static_cast<int>(_world->time) % MAX_TIME_VALUE_C;

    std::optional<OpenGL::Scoped::depth_mask_setter<GL_FALSE>> overlayDepthMask;
    if (_selected_atmosphere) overlayDepthMask.emplace();

    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    float const verticalScale = glm::length(glm::vec3(mvp[0][1], mvp[1][1], mvp[2][1]));

    // draw Light Zones
    for (auto const& zoneLight : skies()->zoneLightsWotlk)
    {
      Sky* light = skies()->findSkyById(zoneLight.lightId);

      if (!light) continue;
      bool const selected = _selected_atmosphere == light->Id;
      if (!selected && glm::distance(light->pos, camera_pos) > _cull_distance + light->r2)
        continue;
      if (zoneLight.points.size() < 3) continue;
      glm::vec4 const color = selected ? selectionColor
          : glm::vec4(light->colorFor(LIGHT_GLOBAL_DIFFUSE, CurrenTime), 1.f);
      std::vector<glm::vec3> outline;
      for (std::size_t i = 0; i < zoneLight.points.size(); ++i)
      {
        auto const& point = zoneLight.points[i];
        outline.emplace_back(point.x, light->pos.y, point.y);
        if (selected && verticalScale > 0.f && viewport[3] > 0)
        {
          auto const clip = mvp * glm::vec4(outline.back(), 1.f);
          if (clip.w <= 0.f) continue;
          bool const editing = selectedZoneLightVertex == ZoneLightVertex{zoneLight.id, zoneLight.pointIds[i]};
          float const radius = (editing ? 20.f : 14.f) * clip.w / (viewport[3] * verticalScale);
          glm::vec4 const fill = editing ? glm::vec4{1.f, .8f, .22f, 1.f} : selectionColor;
          _sphere_render.draw(mvp, outline.back(), fill, radius, 32, 18, 1.f, false, false);
        }
      }
      outline.push_back(outline.front());
      _line_render.draw(mvp, outline, color, false);
    }

    // Draw Sky/Light spheres
    glCullFace(GL_FRONT);
    if (!render_settings.draw_only_inside_light_sphere)
    {
      for (Sky const& sky : skies()->skies)
      {
        // we draw skies we're inside of later with glCullFace(GL_BACK);
        if (sky.weight > 0.0f || sky.global || _selected_atmosphere == sky.Id)
          continue;

        if (glm::distance(sky.pos, camera_pos) <= _cull_distance) // TODO: frustum cull here
        {
          glm::vec4 diffuse = { sky.colorFor(LIGHT_GLOBAL_DIFFUSE, CurrenTime), 1.0f };
          glm::vec4 ambient = { sky.colorFor(LIGHT_GLOBAL_AMBIENT, CurrenTime), 1.0f };

          _sphere_render.draw(mvp, sky.pos, ambient, sky.r1, 32, 18
            , render_settings.alpha_light_sphere, false, render_settings.draw_wireframe_light_sphere);
          _sphere_render.draw(mvp, sky.pos, diffuse, sky.r2, 32, 18
            , render_settings.alpha_light_sphere, false, render_settings.draw_wireframe_light_sphere);
        
          // special wirebox to highlight zone lights
          if (sky.zone_light)
          {
            glm::vec3 minExtent =  glm::vec3(sky.pos.x - sky.r2, sky.pos.y - sky.r2, sky.pos.z - sky.r2);
            glm::vec3 maxExtent = glm::vec3(sky.pos.x + sky.r2, sky.pos.y + sky.r2, sky.pos.z + sky.r2);

            _wirebox_render.draw(model_view, projection, glm::mat4x4{ 1 }, { 1.0f, 1.0f, 1.0f, 1.0f },
                        minExtent, maxExtent);
          }

          // TODO Those lines tank fps by 50%
          // std::vector<glm::vec3> linePoints;
          // linePoints.push_back(glm::vec3(sky.pos.x, sky.pos.y, sky.pos.z - sky.r2));
          // linePoints.push_back(glm::vec3(sky.pos.x, sky.pos.y, sky.pos.z + sky.r2));
          // _line_render.draw(mvp, linePoints, glm::vec4(1.f), false);
        }
      }
    }

    // now draw the current light (light that we're inside of)
    glCullFace(GL_BACK);
    for (Sky const& sky : skies()->skies)
    {
      if (sky.global || _selected_atmosphere == sky.Id)
        continue;
      if (/*CurrentSky->getId() == sky.Id ||*/ sky.weight > 0.0f)
      {
        glm::vec4 diffuse = { sky.colorFor(LIGHT_GLOBAL_DIFFUSE, CurrenTime), 1.0f };
        glm::vec4 ambient = { sky.colorFor(LIGHT_GLOBAL_AMBIENT, CurrenTime), 1.0f };

        // always render wireframe in the current light
        // need to render outer first or it gets culled
        _sphere_render.draw(mvp, sky.pos, diffuse, sky.r2, 32, 18
          , render_settings.alpha_light_sphere, true, false);
        _sphere_render.draw(mvp, sky.pos, ambient, sky.r1, 32, 18
          , render_settings.alpha_light_sphere, true, false);


        // std::vector<glm::vec3> linePoints;
        // linePoints.push_back(glm::vec3(CurrentSky->pos.x, CurrentSky->pos.z, CurrentSky->pos.y - CurrentSky->r2));
        // linePoints.push_back(glm::vec3(CurrentSky->pos.x, CurrentSky->pos.z, CurrentSky->pos.y + CurrentSky->r2));
        // _line_render.draw(mvp, linePoints, glm::vec4(1.f, 0.f, 0.f, 1.f), false);
      }
    }

    if (_selected_atmosphere)
    {
      auto const* sky = skies()->findSkyById(*_selected_atmosphere);
      if (sky && !sky->global)
      {
        _sphere_render.draw(mvp, sky->pos, selectionColor, sky->r2, 32, 18,
                            render_settings.alpha_light_sphere * .5f, false, false);
        _sphere_render.drawRings(mvp, sky->pos, selectionColor, sky->r2);
        if (sky->r1 > 0.f && sky->r1 != sky->r2)
          _sphere_render.drawRings(mvp, sky->pos, selectionColor, sky->r1);
        if (sky->zone_light)
          _wirebox_render.draw(model_view, projection, glm::mat4{1.f}, selectionColor,
                               sky->pos - sky->r2, sky->pos + sky->r2);
      }
    }
  }
}

namespace
{
  bool storageLights()
  {
    auto* ctx = QOpenGLContext::currentContext();
    if (!ctx || ctx->format().version() < qMakePair(4, 3)) return false;
    GLint blocks = 0;
    glGetIntegerv(GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS, &blocks);
    return blocks >= 2; // The material table also uses a fragment block.
  }

  std::string lightShader(std::string source)
  {
    if (storageLights())
    {
      auto const pos = source.find("#version");
      auto const end = source.find('\n', pos);
      if (source.compare(pos, 12, "#version 460") != 0)
        source.replace(pos, end - pos, "#version 430 core");
      source.insert(source.find('\n', pos) + 1, "#define STORAGE_LIGHTS\n");
    }
    return source;
  }

  std::string meshShader(int kind, char const* name, std::vector<std::string> defines = {}, bool fragment = false)
  {
    bool const shared = !fragment && GeometryPass::enabled(kind);
    bool const batch = MaterialBatch::enabled(kind);
    if (shared) defines.emplace_back("SHARED_GEOMETRY");
    auto source = OpenGL::shader::src_from_qrc(name, defines);
    if (shared || batch)
    {
      auto const pos = source.find("#version");
      source.replace(pos, source.find('\n', pos) - pos, std::string("#version 460 core") + (batch ? materialShaderPrefix : ""));
    }
    return fragment ? lightShader(std::move(source)) : source;
  }
}

void WorldRender::upload()
{
  ZoneScoped;

  if (_world->mapIndex.hasAGlobalWMO())
  {
    WMOInstance inst(_world->mWmoFilename, &_world->mWmoEntry, _world->_context);

    _world->_model_instance_storage.add_wmo_instance(std::move(inst), false, false);
  }
  else
  {
    _horizon_render = std::make_unique<Noggit::map_horizon::render>(_world->horizon);
  }

  if (_skies) initialPreviewCondition = _skies->previewCondition();
  _skies = std::make_unique<Skies>(_world->mapIndex._map_id, _world->_context);
  if (!_world->horizon.skyScenes().empty()) _skies->setSkyScenes(_world->horizon.skyScenes());
  _skies->setPreviewCondition(initialPreviewCondition);

  _outdoor_lighting = std::make_unique<OutdoorLighting>();

  _storage_lights = storageLights();
  _m2_program.reset
    ( new OpenGL::program
          { { GL_VERTEX_SHADER,   OpenGL::shader::src_from_qrc("m2_vs") }
              , { GL_FRAGMENT_SHADER, OpenGL::shader::src_from_qrc("m2_fs") }
          }
    );

  _m2_instanced_program.reset
      ( new OpenGL::program
            { { GL_VERTEX_SHADER,   meshShader(GeometryPass::M2, "m2_vs", {"instanced"}) }
                , { GL_FRAGMENT_SHADER, meshShader(GeometryPass::M2, "m2_fs", {"instanced", "NOGGIT_DYNAMIC_SHADOWS"}, true) }
            }
      );

  _m2_box_program.reset
      ( new OpenGL::program
            { { GL_VERTEX_SHADER,   OpenGL::shader::src_from_qrc("m2_box_vs") }
                , { GL_FRAGMENT_SHADER, OpenGL::shader::src_from_qrc("m2_box_fs") }
            }
      );

  _m2_ribbons_program.reset
      ( new OpenGL::program
            { { GL_VERTEX_SHADER,   OpenGL::shader::src_from_qrc("ribbon_vs") }
                , { GL_FRAGMENT_SHADER, OpenGL::shader::src_from_qrc("ribbon_fs") }
            }
      );

  _m2_particles_program.reset
      ( new OpenGL::program
            { { GL_VERTEX_SHADER,   OpenGL::shader::src_from_qrc("particle_vs") }
                , { GL_FRAGMENT_SHADER, OpenGL::shader::src_from_qrc("particle_fs") }
            }
      );

  GLint fragmentUnits = 0;
  gl.getIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &fragmentUnits);
  // GL 4.1 guarantees only 16 fragment samplers. Use the vertex stage for
  // the extra comparison sampler on devices with that limit.
  std::vector<std::string> terrainDefines;
  if (qEnvironmentVariableIntValue("NOGGIT_TERRAIN_DEBUG") > 0) terrainDefines.emplace_back("NOGGIT_TERRAIN_DEBUG");
  if (fragmentUnits <= 16) terrainDefines.emplace_back("NOGGIT_VERTEX_SHADOWS");
  auto const terrainVertex = OpenGL::shader::src_from_qrc("terrain_vs", terrainDefines);
  if (fragmentUnits > 16) terrainDefines.emplace_back("NOGGIT_DYNAMIC_SHADOWS");
  _mcnk_program.reset
      ( new OpenGL::program
            { { GL_VERTEX_SHADER,   terrainVertex }
                , { GL_FRAGMENT_SHADER, lightShader(OpenGL::shader::src_from_qrc("terrain_fs", terrainDefines)) }
            }
      );

  _mfbo_program.reset
      ( new OpenGL::program
            { { GL_VERTEX_SHADER,   OpenGL::shader::src_from_qrc("mfbo_vs") }
                , { GL_FRAGMENT_SHADER, OpenGL::shader::src_from_qrc("mfbo_fs") }
            }
      );

  _wmo_program.reset
      ( new OpenGL::program
            { { GL_VERTEX_SHADER,   meshShader(GeometryPass::WMO, "wmo_vs") }
                , { GL_FRAGMENT_SHADER, meshShader(GeometryPass::WMO, "wmo_fs", {"NOGGIT_DYNAMIC_SHADOWS"}, true) }
            }
      );

  _liquid_program.reset(
      new OpenGL::program
          { { GL_VERTEX_SHADER,   OpenGL::shader::src_from_qrc("liquid_vs") }
              , { GL_FRAGMENT_SHADER, OpenGL::shader::src_from_qrc("liquid_fs") }
          }
  );

  _occluder_program.reset(
      new OpenGL::program
          { { GL_VERTEX_SHADER,   OpenGL::shader::src_from_qrc("occluder_vs") }
              , { GL_FRAGMENT_SHADER, OpenGL::shader::src_from_qrc("occluder_fs") }
          }
  );

  _liquid_texture_manager.upload();

  _buffers.upload();
  _vertex_arrays.upload();

  setupOccluderBuffers();

  {
    OpenGL::Scoped::use_program m2_shader {*_m2_program.get()};
    m2_shader.uniform("bone_matrices", 0);
    m2_shader.uniform("tex1", 1);
    m2_shader.uniform("tex2", 2);
    m2_shader.uniform("tex3", 3);
    m2_shader.uniform("tex4", 4);

    m2_shader.bind_uniform_block("matrices", 0);
    gl.bindBuffer(GL_UNIFORM_BUFFER, _mvp_ubo);
    gl.bufferData(GL_UNIFORM_BUFFER, sizeof(OpenGL::MVPUniformBlock), NULL, GL_DYNAMIC_DRAW);
    gl.bindBufferRange(GL_UNIFORM_BUFFER, OpenGL::ubo_targets::MVP, _mvp_ubo, 0, sizeof(OpenGL::MVPUniformBlock));
    gl.bindBuffer(GL_UNIFORM_BUFFER, 0);

    m2_shader.bind_uniform_block("lighting", 1);
    gl.bindBuffer(GL_UNIFORM_BUFFER, _lighting_ubo);
    gl.bufferData(GL_UNIFORM_BUFFER, sizeof(OpenGL::LightingUniformBlock), NULL, GL_DYNAMIC_DRAW);
    gl.bindBufferRange(GL_UNIFORM_BUFFER, OpenGL::ubo_targets::LIGHTING, _lighting_ubo, 0, sizeof(OpenGL::LightingUniformBlock));
    gl.bindBuffer(GL_UNIFORM_BUFFER, 0);
  }

  {
    std::vector<int> samplers {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

    OpenGL::Scoped::use_program wmo_program {*_wmo_program.get()};
    wmo_program.uniform("render_batches_tex", 0);
    wmo_program.uniform("texture_samplers", samplers);
    wmo_program.bind_uniform_block("matrices", 0);
    wmo_program.bind_uniform_block("lighting", 1);
  }

  {
    OpenGL::Scoped::use_program mcnk_shader {*_mcnk_program.get()};

    setupChunkBuffers();
    setupChunkVAO(mcnk_shader);

    mcnk_shader.bind_uniform_block("matrices", 0);
    mcnk_shader.bind_uniform_block("lighting", 1);
    mcnk_shader.bind_uniform_block("overlay_params", 2);
    mcnk_shader.bind_uniform_block("chunk_instances", 3);
    mcnk_shader.bind_uniform_block("chunk_layer_ext", OpenGL::ubo_targets::CHUNK_LAYER_EXT);

    gl.bindBuffer(GL_UNIFORM_BUFFER, _terrain_params_ubo);
    gl.bufferData(GL_UNIFORM_BUFFER, sizeof(OpenGL::TerrainParamsUniformBlock), NULL, GL_STATIC_DRAW);
    gl.bindBufferRange(GL_UNIFORM_BUFFER, OpenGL::ubo_targets::TERRAIN_OVERLAYS, _terrain_params_ubo, 0, sizeof(OpenGL::TerrainParamsUniformBlock));
    gl.bindBuffer(GL_UNIFORM_BUFFER, 0);

    mcnk_shader.uniform("heightmap", 0);
    mcnk_shader.uniform("mccv", 1);
    mcnk_shader.uniform("shadowmap", 2);
    mcnk_shader.uniform("alphamap", 3);
    mcnk_shader.uniform("stamp_brush", 4);
    mcnk_shader.uniform("base_instance", 0);

    // Texture unit indices use the combined limit, not the fragment-stage
    // sampler count. Units 0 and 1 are used only by the vertex shader.
    std::vector<int> samplers {5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17};
    mcnk_shader.uniform("textures", samplers);

  }

  {
    OpenGL::Scoped::use_program m2_shader_instanced {*_m2_instanced_program.get()};
    m2_shader_instanced.bind_uniform_block("matrices", 0);
    m2_shader_instanced.bind_uniform_block("lighting", 1);
    m2_shader_instanced.uniform("bone_matrices", 0);
    m2_shader_instanced.uniform("tex1", 1);
    m2_shader_instanced.uniform("tex2", 2);
    m2_shader_instanced.uniform("tex3", 3);
    m2_shader_instanced.uniform("tex4", 4);
  }

  {
    OpenGL::Scoped::use_program particles_shader {*_m2_particles_program.get()};
    particles_shader.bind_uniform_block("lighting", 1);
    particles_shader.uniform("tex", 0);
  }

  {
    OpenGL::Scoped::use_program ribbon_shader {*_m2_ribbons_program.get()};
    ribbon_shader.bind_uniform_block("lighting", 1);
    ribbon_shader.uniform("tex", 0);
  }

  {
    OpenGL::Scoped::use_program liquid_render {*_liquid_program.get()};

    setupLiquidChunkBuffers();
    setupLiquidChunkVAO(liquid_render);

    static std::vector<int> samplers {2, 3, 4, 5, 6, 7};

    liquid_render.bind_uniform_block("matrices", 0);
    liquid_render.bind_uniform_block("lighting", 1);
    liquid_render.bind_uniform_block("liquid_layers_params", 4);
    liquid_render.uniform("vertex_data", 0);
    liquid_render.uniform("opaque_depth", 1);
    liquid_render.uniform("scene_color", 8);
    liquid_render.uniform("has_opaque_depth", false);
    liquid_render.uniform("texture_samplers", samplers);

  }

  {
    OpenGL::Scoped::use_program mfbo_shader {*_mfbo_program.get()};
    mfbo_shader.bind_uniform_block("matrices", 0);
  }

  {
    OpenGL::Scoped::use_program m2_box_shader {*_m2_box_program.get()};
    m2_box_shader.bind_uniform_block("matrices", 0);
  }

  {
    OpenGL::Scoped::use_program occluder_shader {*_occluder_program.get()};
    occluder_shader.bind_uniform_block("matrices", 0);
  }


}

void WorldRender::unloadPreviewEffects()
{
  LiquidDepth::unload();
  _dynamicShadows.unload();
}

void WorldRender::unload()
{
  ZoneScoped;
  GpuVisibility::unload();
  HiZ::unload();
  unloadPreviewEffects();
  _farObjects.unload();
  _particulates.unload();
  MaterialStream::unload();
  _mcnk_program.reset();
  _mfbo_program.reset();
  _m2_program.reset();
  _m2_instanced_program.reset();
  _m2_particles_program.reset();
  _m2_ribbons_program.reset();
  _m2_box_program.reset();
  _wmo_program.reset();
  _liquid_program.reset();
  _occluder_program.reset();
  _detail_doodads_program.reset();

  _detail_doodads.unload();
  _cursor_render.unload();
  _sphere_render.unload();
  _square_render.unload();
  _line_render.unload();
  _wirebox_render.unload();

  _horizon_render.reset();

  _liquid_texture_manager.unload();

  _skies->unload();

  _buffers.unload();
  _vertex_arrays.unload();

  Noggit::Rendering::Primitives::WireBox::getInstance(_world->_context).unload();
}


void WorldRender::updateMVPUniformBlock(const glm::mat4x4& model_view, const glm::mat4x4& projection)
{
  ZoneScoped;

  _mvp_ubo_data.model_view = model_view;
  _mvp_ubo_data.projection = projection;

  gl.bindBuffer(GL_UNIFORM_BUFFER, _mvp_ubo);
  gl.bufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(OpenGL::MVPUniformBlock), &_mvp_ubo_data);

}

void WorldRender::updateLightingUniformBlock(bool draw_fog, glm::vec3 const& camera_pos)
{
  ZoneScoped;

  _outdoor_light_stats = _outdoor_lighting->getLightStats(static_cast<int>(_world->time));

  glm::vec3 diffuse = _skies->color_set[LIGHT_GLOBAL_DIFFUSE];
  glm::vec3 ambient = _skies->color_set[LIGHT_GLOBAL_AMBIENT];
  glm::vec3 fog_color = _skies->color_set[SKY_FOG_COLOR];
  glm::vec3 ocean_color_light = _skies->color_set[OCEAN_COLOR_LIGHT];
  glm::vec3 ocean_color_dark = _skies->color_set[OCEAN_COLOR_DARK];
  glm::vec3 river_color_light = _skies->color_set[RIVER_COLOR_LIGHT];
  glm::vec3 river_color_dark = _skies->color_set[RIVER_COLOR_DARK];


  _lighting_ubo_data.DiffuseColor_FogStart = {diffuse.x,diffuse.y,diffuse.z, _skies->fog_distance_start()};
  _lighting_ubo_data.AmbientColor_FogEnd = {ambient.x,ambient.y,ambient.z, _skies->fog_distance_end()};
  auto const& fog = _skies->retailFog();
  _lighting_ubo_data.FogDensity_Height = fog.density;
  _lighting_ubo_data.FogRange_Weight = fog.range;
  _lighting_ubo_data.FogFar_CameraY = {fog.farColor, camera_pos.y};
  _lighting_ubo_data.FogGround = {fog.groundColor, camera_pos.x};
  _lighting_ubo_data.FogGroundFar = {fog.farGroundColor, camera_pos.z};
  _lighting_ubo_data.FogHeightCurve = fog.heightCurve;
  _lighting_ubo_data.FogMainCurve = fog.mainCurve;
  _lighting_ubo_data.FogDensityCurve = fog.densityCurve;
  _lighting_ubo_data.FogSun = fog.sun;
  _lighting_ubo_data.FogParams = fog.params;
  // FogScaler is relative to the far plane, excluding the ADT culling margin.
  float const farPlane = std::clamp(_view_distance - static_cast<float>(TILE_RADIUS), 0.f, 3000.f);
  _lighting_ubo_data.FogParams.w *= farPlane;
  // Convert the terrain lighting basis (-z,y,-x) to a world ray towards the sun.
  auto const& sun = _outdoor_light_stats.dayDir;
  _lighting_ubo_data.FogSunDir_Weight = {sun.z, -sun.y, sun.x, fog.curveWeight};
  _lighting_ubo_data.FogColor_FogOn = {fog_color.x,fog_color.y,fog_color.z, static_cast<float>(draw_fog)};

  if (directional_lightning)
    _lighting_ubo_data.LightDir_FogRate = { _outdoor_light_stats.dayDir.x, _outdoor_light_stats.dayDir.y, _outdoor_light_stats.dayDir.z, _skies->fogRate() };
  else
    _lighting_ubo_data.LightDir_FogRate = {0.0f, -1.0f, 0.0f, _skies->fogRate()};

  _lighting_ubo_data.OceanColorLight = { ocean_color_light.x,ocean_color_light.y,ocean_color_light.z, _skies->ocean_shallow_alpha()};
  _lighting_ubo_data.OceanColorDark = { ocean_color_dark.x,ocean_color_dark.y,ocean_color_dark.z, _skies->ocean_deep_alpha()};
  _lighting_ubo_data.RiverColorLight = { river_color_light.x,river_color_light.y,river_color_light.z, _skies->river_shallow_alpha()};
  _lighting_ubo_data.RiverColorDark = { river_color_dark.x,river_color_dark.y,river_color_dark.z, _skies->river_deep_alpha()};

  gl.bindBuffer(GL_UNIFORM_BUFFER, _lighting_ubo);
  gl.bufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(OpenGL::LightingUniformBlock), &_lighting_ubo_data);
}

void WorldRender::updateLightingUniformBlockMinimap(MinimapRenderSettings* settings)
{
  ZoneScoped;

  glm::vec3 diffuse = settings->diffuse_color;
  glm::vec3 ambient = settings->ambient_color;

  _lighting_ubo_data.FogColor_FogOn = { 0, 0, 0, 0 };
  if (settings->export_mode == MinimapGenMode::LOD_MAPTEXTURES) {
      _lighting_ubo_data.DiffuseColor_FogStart = { 0.5, 0.5, 0.5, 0 };
      _lighting_ubo_data.AmbientColor_FogEnd = { 0.5, 0.5, 0.5, 0 };
      _lighting_ubo_data.LightDir_FogRate = { 0.0, -1.0, 0.0, _skies->fogRate() };
  }
  else {
      _lighting_ubo_data.DiffuseColor_FogStart = { diffuse, 0 };
      _lighting_ubo_data.AmbientColor_FogEnd = { ambient, 0 };
      _lighting_ubo_data.LightDir_FogRate = { _outdoor_light_stats.dayDir.x, _outdoor_light_stats.dayDir.y, _outdoor_light_stats.dayDir.z, _skies->fogRate() };
  }
  _lighting_ubo_data.OceanColorLight = settings->ocean_color_light;
  _lighting_ubo_data.OceanColorDark = settings->ocean_color_dark;
  _lighting_ubo_data.RiverColorLight = settings->river_color_light;
  _lighting_ubo_data.RiverColorDark = settings->river_color_dark;

  gl.bindBuffer(GL_UNIFORM_BUFFER, _lighting_ubo);
  gl.bufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(OpenGL::LightingUniformBlock), &_lighting_ubo_data);
}

void WorldRender::updateTerrainParamsUniformBlock()
{
  ZoneScoped;
  gl.bindBuffer(GL_UNIFORM_BUFFER, _terrain_params_ubo);
  gl.bufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(OpenGL::TerrainParamsUniformBlock), &_terrain_params_ubo_data);
  _need_terrain_params_ubo_update = false;
}

void Noggit::Rendering::WorldRender::markTerrainParamsUniformBlockDirty()
{
  _need_terrain_params_ubo_update = true;
}

[[nodiscard]]
std::unique_ptr<Skies>& Noggit::Rendering::WorldRender::skies()
{
  return _skies;
}

float Noggit::Rendering::WorldRender::cullDistance() const
{
  return _cull_distance;
}

void WorldRender::setupChunkVAO(OpenGL::Scoped::use_program& mcnk_shader)
{
  ZoneScoped;
  OpenGL::Scoped::vao_binder const _ (_mapchunk_vao);

  {
    OpenGL::Scoped::buffer_binder<GL_ARRAY_BUFFER> const binder(_mapchunk_texcoord);
    mcnk_shader.attrib("texcoord", 2, GL_FLOAT, GL_FALSE, 0, 0);
  }

  {
    OpenGL::Scoped::buffer_binder<GL_ARRAY_BUFFER> const binder(_mapchunk_vertex);
    mcnk_shader.attrib("position", 2, GL_FLOAT, GL_FALSE, 0, 0);
  }
}

void WorldRender::setupChunkBuffers()
{
  ZoneScoped;

  // vertices

  glm::vec2 vertices[mapbufsize];
  glm::vec2 *ttv = vertices;

  for (int j = 0; j < 17; ++j)
  {
    bool is_lod = j % 2;
    for (int i = 0; i < (is_lod ? 8 : 9); ++i)
    {
      float xpos, zpos;
      xpos = i * UNITSIZE;
      zpos = j * 0.5f * UNITSIZE;

      if (is_lod)
      {
        xpos += UNITSIZE*0.5f;
      }

      auto v = glm::vec2(xpos, zpos);
      *ttv++ = v;
    }
  }

  gl.bufferData<GL_ARRAY_BUFFER>(_mapchunk_vertex, sizeof(vertices), vertices, GL_STATIC_DRAW);


  static constexpr std::array<std::uint16_t, 768 + 192> indices {

      9, 0, 17, 9, 17, 18, 9, 18, 1, 9, 1, 0, 26, 17, 34, 26,
      34, 35, 26, 35, 18, 26, 18, 17, 43, 34, 51, 43, 51, 52, 43, 52,
      35, 43, 35, 34, 60, 51, 68, 60, 68, 69, 60, 69, 52, 60, 52, 51,
      77, 68, 85, 77, 85, 86, 77, 86, 69, 77, 69, 68, 94, 85, 102, 94,
      102, 103, 94, 103, 86, 94, 86, 85, 111, 102, 119, 111, 119, 120, 111, 120,
      103, 111, 103, 102, 128, 119, 136, 128, 136, 137, 128, 137, 120, 128, 120, 119,
      10, 1, 18, 10, 18, 19, 10, 19, 2, 10, 2, 1, 27, 18, 35, 27,
      35, 36, 27, 36, 19, 27, 19, 18, 44, 35, 52, 44, 52, 53, 44, 53,
      36, 44, 36, 35, 61, 52, 69, 61, 69, 70, 61, 70, 53, 61, 53, 52,
      78, 69, 86, 78, 86, 87, 78, 87, 70, 78, 70, 69, 95, 86, 103, 95,
      103, 104, 95, 104, 87, 95, 87, 86, 112, 103, 120, 112, 120, 121, 112, 121,
      104, 112, 104, 103, 129, 120, 137, 129, 137, 138, 129, 138, 121, 129, 121, 120,
      11, 2, 19, 11, 19, 20, 11, 20, 3, 11, 3, 2, 28, 19, 36, 28,
      36, 37, 28, 37, 20, 28, 20, 19, 45, 36, 53, 45, 53, 54, 45, 54,
      37, 45, 37, 36, 62, 53, 70, 62, 70, 71, 62, 71, 54, 62, 54, 53,
      79, 70, 87, 79, 87, 88, 79, 88, 71, 79, 71, 70, 96, 87, 104, 96,
      104, 105, 96, 105, 88, 96, 88, 87, 113, 104, 121, 113, 121, 122, 113, 122,
      105, 113, 105, 104, 130, 121, 138, 130, 138, 139, 130, 139, 122, 130, 122, 121,
      12, 3, 20, 12, 20, 21, 12, 21, 4, 12, 4, 3, 29, 20, 37, 29,
      37, 38, 29, 38, 21, 29, 21, 20, 46, 37, 54, 46, 54, 55, 46, 55,
      38, 46, 38, 37, 63, 54, 71, 63, 71, 72, 63, 72, 55, 63, 55, 54,
      80, 71, 88, 80, 88, 89, 80, 89, 72, 80, 72, 71, 97, 88, 105, 97,
      105, 106, 97, 106, 89, 97, 89, 88, 114, 105, 122, 114, 122, 123, 114, 123,
      106, 114, 106, 105, 131, 122, 139, 131, 139, 140, 131, 140, 123, 131, 123, 122,
      13, 4, 21, 13, 21, 22, 13, 22, 5, 13, 5, 4, 30, 21, 38, 30,
      38, 39, 30, 39, 22, 30, 22, 21, 47, 38, 55, 47, 55, 56, 47, 56,
      39, 47, 39, 38, 64, 55, 72, 64, 72, 73, 64, 73, 56, 64, 56, 55,
      81, 72, 89, 81, 89, 90, 81, 90, 73, 81, 73, 72, 98, 89, 106, 98,
      106, 107, 98, 107, 90, 98, 90, 89, 115, 106, 123, 115, 123, 124, 115, 124,
      107, 115, 107, 106, 132, 123, 140, 132, 140, 141, 132, 141, 124, 132, 124, 123,
      14, 5, 22, 14, 22, 23, 14, 23, 6, 14, 6, 5, 31, 22, 39, 31,
      39, 40, 31, 40, 23, 31, 23, 22, 48, 39, 56, 48, 56, 57, 48, 57,
      40, 48, 40, 39, 65, 56, 73, 65, 73, 74, 65, 74, 57, 65, 57, 56,
      82, 73, 90, 82, 90, 91, 82, 91, 74, 82, 74, 73, 99, 90, 107, 99,
      107, 108, 99, 108, 91, 99, 91, 90, 116, 107, 124, 116, 124, 125, 116, 125,
      108, 116, 108, 107, 133, 124, 141, 133, 141, 142, 133, 142, 125, 133, 125, 124,
      15, 6, 23, 15, 23, 24, 15, 24, 7, 15, 7, 6, 32, 23, 40, 32,
      40, 41, 32, 41, 24, 32, 24, 23, 49, 40, 57, 49, 57, 58, 49, 58,
      41, 49, 41, 40, 66, 57, 74, 66, 74, 75, 66, 75, 58, 66, 58, 57,
      83, 74, 91, 83, 91, 92, 83, 92, 75, 83, 75, 74, 100, 91, 108, 100,
      108, 109, 100, 109, 92, 100, 92, 91, 117, 108, 125, 117, 125, 126, 117, 126,
      109, 117, 109, 108, 134, 125, 142, 134, 142, 143, 134, 143, 126, 134, 126, 125,
      16, 7, 24, 16, 24, 25, 16, 25, 8, 16, 8, 7, 33, 24, 41, 33,
      41, 42, 33, 42, 25, 33, 25, 24, 50, 41, 58, 50, 58, 59, 50, 59,
      42, 50, 42, 41, 67, 58, 75, 67, 75, 76, 67, 76, 59, 67, 59, 58,
      84, 75, 92, 84, 92, 93, 84, 93, 76, 84, 76, 75, 101, 92, 109, 101,
      109, 110, 101, 110, 93, 101, 93, 92, 118, 109, 126, 118, 126, 127, 118, 127,
      110, 118, 110, 109, 135, 126, 143, 135, 143, 144, 135, 144, 127, 135, 127, 126,

      // lod
      0, 34, 18, 18, 34, 36, 18, 36, 2, 18, 2, 0, 34, 68, 52, 52,
      68, 70, 52, 70, 36, 52, 36, 34, 68, 102, 86, 86, 102, 104, 86, 104,
      70, 86, 70, 68, 102, 136, 120, 120, 136, 138, 120, 138, 104, 120, 104, 102,
      2, 36, 20, 20, 36, 38, 20, 38, 4, 20, 4, 2, 36, 70, 54, 54,
      70, 72, 54, 72, 38, 54, 38, 36, 70, 104, 88, 88, 104, 106, 88, 106,
      72, 88, 72, 70, 104, 138, 122, 122, 138, 140, 122, 140, 106, 122, 106, 104,
      4, 38, 22, 22, 38, 40, 22, 40, 6, 22, 6, 4, 38, 72, 56, 56,
      72, 74, 56, 74, 40, 56, 40, 38, 72, 106, 90, 90, 106, 108, 90, 108,
      74, 90, 74, 72, 106, 140, 124, 124, 140, 142, 124, 142, 108, 124, 108, 106,
      6, 40, 24, 24, 40, 42, 24, 42, 8, 24, 8, 6, 40, 74, 58, 58,
      74, 76, 58, 76, 42, 58, 42, 40, 74, 108, 92, 92, 108, 110, 92, 110,
      76, 92, 76, 74, 108, 142, 126, 126, 142, 144, 126, 144, 110, 126, 110, 108};

  /*
  // indices
  std::uint16_t indices[768];
  int flat_index = 0;

  for (int x = 0; x<8; ++x)
  {
    for (int y = 0; y<8; ++y)
    {
      indices[flat_index++] = MapChunk::indexLoD(y, x); //9
      indices[flat_index++] = MapChunk::indexNoLoD(y, x); //0
      indices[flat_index++] = MapChunk::indexNoLoD(y + 1, x); //17
      indices[flat_index++] = MapChunk::indexLoD(y, x); //9
      indices[flat_index++] = MapChunk::indexNoLoD(y + 1, x); //17
      indices[flat_index++] = MapChunk::indexNoLoD(y + 1, x + 1); //18
      indices[flat_index++] = MapChunk::indexLoD(y, x); //9
      indices[flat_index++] = MapChunk::indexNoLoD(y + 1, x + 1); //18
      indices[flat_index++] = MapChunk::indexNoLoD(y, x + 1); //1
      indices[flat_index++] = MapChunk::indexLoD(y, x); //9
      indices[flat_index++] = MapChunk::indexNoLoD(y, x + 1); //1
      indices[flat_index++] = MapChunk::indexNoLoD(y, x); //0
    }
  }

   */

  {
    OpenGL::Scoped::buffer_binder<GL_ELEMENT_ARRAY_BUFFER> const _ (_mapchunk_index);
    gl.bufferData (GL_ELEMENT_ARRAY_BUFFER, (768 + 192) * sizeof(std::uint16_t), indices.data(), GL_STATIC_DRAW);
  }

  // tex coords
  glm::vec2 temp[mapbufsize], *vt;
  float tx, ty;

  // init texture coordinates for detail map:
  vt = temp;
  const float detail_half = 0.5f * detail_size / 8.0f;
  for (int j = 0; j < 17; ++j)
  {
    bool is_lod = j % 2;

    for (int i = 0; i< (is_lod ? 8 : 9); ++i)
    {
      tx = detail_size / 8.0f * i;
      ty = detail_size / 8.0f * j * 0.5f;

      if (is_lod)
        tx += detail_half;

      *vt++ = glm::vec2(tx, ty);
    }
  }

  gl.bufferData<GL_ARRAY_BUFFER> (_mapchunk_texcoord, sizeof(temp), temp, GL_STATIC_DRAW);

}

void WorldRender::setupLiquidChunkVAO(OpenGL::Scoped::use_program& water_shader)
{
  ZoneScoped;
  OpenGL::Scoped::vao_binder const _ (_liquid_chunk_vao);

  {
    OpenGL::Scoped::buffer_binder<GL_ARRAY_BUFFER> const binder(_liquid_chunk_vertex);
    water_shader.attrib("position", 2, GL_FLOAT, GL_FALSE, 0, 0);
  }
}

void WorldRender::setupLiquidChunkBuffers()
{
  ZoneScoped;

  // vertices
  glm::vec2 vertices[768 / 2];
  glm::vec2* vt = vertices;

  for (int z = 0; z < 8; ++z)
  {
    for (int x = 0; x < 8; ++x)
    {
      // first triangle
      *vt++ = glm::vec2(UNITSIZE * x, UNITSIZE * z);
      *vt++ = glm::vec2(UNITSIZE * x, UNITSIZE * (z + 1));
      *vt++ = glm::vec2(UNITSIZE * (x + 1), UNITSIZE * z);

      // second triangle
      *vt++ = glm::vec2(UNITSIZE * (x + 1), UNITSIZE * z);
      *vt++ = glm::vec2(UNITSIZE * x, UNITSIZE * (z + 1));
      *vt++ = glm::vec2(UNITSIZE * (x + 1), UNITSIZE * (z + 1));
    }
  }

  gl.bufferData<GL_ARRAY_BUFFER> (_liquid_chunk_vertex, sizeof(vertices), vertices, GL_STATIC_DRAW);

}



void WorldRender::setupOccluderBuffers()
{
  ZoneScoped;
  static constexpr std::array<std::uint16_t, 36> indices
      {
          /*Above ABC,BCD*/
          0,1,2,
          1,2,3,
          /*Following EFG,FGH*/
          4,5,6,
          5,6,7,
          /*Left ABF,AEF*/
          1,0,5,
          0,4,5,
          /*Right side CDH,CGH*/
          3,2,7,
          2,6,7,
          /*ACG,AEG*/
          2,0,6,
          0,4,6,
          /*Behind BFH,BDH*/
          5,1,7,
          1,3,7
      };

  {
    OpenGL::Scoped::buffer_binder<GL_ELEMENT_ARRAY_BUFFER> const _ (_occluder_index);
    gl.bufferData (GL_ELEMENT_ARRAY_BUFFER, 36 * sizeof(std::uint16_t), indices.data(), GL_STATIC_DRAW);
  }

}

void WorldRender::drawMinimap ( MapTile *tile
    , MapTile* north_tile
    , glm::mat4x4 const& model_view
    , glm::mat4x4 const& projection
    , glm::vec3 const& camera_pos
    , MinimapRenderSettings* settings
)
{
  ZoneScoped;

  bool const retail = Noggit::Application::NoggitApplication::instance()->clientData()->version()
      == BlizzardArchive::ClientVersion::RETAIL;
  bool const terrainOnly = retail && isMapTexture(*settings);
  // The tilted projection samples the north tile. Retail callers keep it
  // resident for the entire render and readback, including a possible retry.
  auto const target = TileIndex(camera_pos);
  const TileIndex north(target.x, target.z > 0 ? target.z - 1 : 64);
  if (!retail && north.is_valid())
  {
    north_tile = _world->mapIndex.loadTile(north);
    if (north_tile)
    {
      north_tile->wait_until_loaded();
      north_tile->waitForChildrenLoaded();
    }
  }

  WorldRenderParams renderParams{};

  renderParams.cursorRotation = 0.0f;
  renderParams.cursor_type = CursorType::NONE;
  renderParams.brush_radius = 0.f;
  renderParams.show_unpaintable_chunks = false;
  renderParams.draw_only_inside_light_sphere = false;
  renderParams.draw_wireframe_light_sphere = false;
  renderParams.alpha_light_sphere = false;
  renderParams.inner_radius_ratio = 0.3f;
  renderParams.angle = 0.0f;
  renderParams.orientation = 0.0f;
  renderParams.use_ref_pos = 0.0f;
  renderParams.angled_mode = 0.0f;
  renderParams.draw_paintability_overlay = false;
  renderParams.editing_mode = editing_mode::minimap;
  renderParams.camera_moved = true;
  renderParams.draw_mfbo = false;
  renderParams.draw_terrain = true;
  renderParams.draw_wmo = settings->draw_wmo;
  renderParams.draw_water = settings->draw_water;
  renderParams.draw_wmo_doodads = false;
  renderParams.draw_models = settings->draw_m2;
  renderParams.draw_model_animations = false;
  renderParams.draw_models_with_box = false;
  renderParams.draw_hidden_models = true;
  renderParams.draw_sky = false;
  renderParams.draw_skybox = false;
  renderParams.draw_fog = false;
  renderParams.ground_editing_brush = eTerrainType::eTerrainType_Linear;
  renderParams.water_layer = 0;
  renderParams.display_mode = display_mode::in_3D;
  renderParams.draw_occlusion_boxes = false;
  renderParams.minimap_render = true;
  renderParams.draw_wmo_exterior = true;

  std::array<MapTile*, 2> const export_tiles{tile, north_tile};
  // All export passes, including texture retries, share a temporary set of flags.
  auto const savedTerrain = _terrain_params_ubo_data;
  auto const restoreTerrain = qScopeGuard([&] {
    _terrain_params_ubo_data = savedTerrain;
    markTerrainParamsUniformBlockDirty();
  });
  auto const terrain_tiles = terrainOnly ? std::span<MapTile* const>(export_tiles)
                                       : std::span<MapTile* const>{};
  draw(model_view, projection, glm::vec3(), glm::vec4(),
  glm::vec3(), camera_pos, settings, renderParams, terrain_tiles);

  // A tile drawn for the first time uploads its textures during the draw and
  // skips itself in that pass; a skipped tile must not be exported as black.
  auto textures_ready = [&] {
    return terrainOnly
      ? std::all_of(export_tiles.begin(), export_tiles.end(), [](MapTile* candidate) {
          return !candidate || candidate->renderer()->texturesReady();
        })
      : tile->renderer()->texturesReady();
  };
  if (retail && !textures_ready())
  {
    gl.clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    draw(model_view, projection, glm::vec3(), glm::vec4(),
    glm::vec3(), camera_pos, settings, renderParams, terrain_tiles);
    if (!textures_ready())
    {
      auto* failed = tile;
      if (terrainOnly)
        for (auto* candidate : export_tiles)
          if (candidate && !candidate->renderer()->texturesReady()) { failed = candidate; break; }
      throw std::runtime_error("Terrain textures are not resident; tile "
        + std::to_string(failed->index.x) + "_" + std::to_string(failed->index.z) + " was not rendered.");
    }
  }

  if (!retail && north_tile && !_world->mapIndex.has_unsaved_changes(north))
  {
    _world->mapIndex.unloadTile(north);
  }
}

bool WorldRender::saveMinimap(TileIndex const& tile_idx, MinimapRenderSettings* settings,
    std::optional<QImage>& combined_image, QByteArray* encodedBlp)
{
  bool const retail = Noggit::Application::NoggitApplication::instance()->clientData()->version()
      == BlizzardArchive::ClientVersion::RETAIL;
  bool const isBlp = settings->file_format == ".blp (DXT1)" || settings->file_format == ".blp (DXT5)";
  if (encodedBlp)
  {
    encodedBlp->clear();
    if (!retail || !isMapTexture(*settings) || !isBlp)
      throw std::invalid_argument("In-memory BLP output is only supported for Retail map textures.");
  }
  if (!retail)
    return saveMinimapLegacy(tile_idx, settings, combined_image);
  ZoneScoped;

  QElapsedTimer textureTimer;
  if (encodedBlp) textureTimer.start();
  // The render timer covers this BLP only. Pair publication has its own timer.
  auto const traceTexture = [&](char const* phase, char const* result = "begin")
  {
    if (!encodedBlp) return;
    Log << "Map texture pair: map=" << _world->basename << " tile=" << tile_idx.x << '_' << tile_idx.z
        << " kind=" << (settings->export_mode == LOD_MAPTEXTURES_N ? "normal" : "diffuse")
        << " phase=" << phase << " result=" << result << " render_elapsed_ms=" << textureTimer.elapsed() << std::endl;
  };
  traceTexture("prepare-render");
  QOpenGLFramebufferObjectFormat fmt;
  fmt.setSamples(0);
  fmt.setInternalTextureFormat(GL_RGBA8);
  fmt.setAttachment(QOpenGLFramebufferObject::Depth);

  QOpenGLFramebufferObject pixel_buffer(settings->resolution, settings->resolution, fmt);
  if (!pixel_buffer.isValid() || !pixel_buffer.bind())
    return false;

  gl.viewport(0, 0, settings->resolution, settings->resolution);
  gl.clearColor(.0f, .0f, .0f, 1.f);
  gl.clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

  bool unload = !_world->mapIndex.has_unsaved_changes(tile_idx)
      && !_world->mapIndex.tileLoaded(tile_idx) && !_world->mapIndex.tileAwaitingLoading(tile_idx);

  MapTile* mTile = _world->mapIndex.loadTile(tile_idx, false, !isMapTexture(*settings));
  auto release_tile = [&, unload](MapTile*) { if (unload) _world->mapIndex.unloadTile(tile_idx); pixel_buffer.release(); };
  std::unique_ptr<MapTile, decltype(release_tile)> tile_cleanup(mTile, release_tile);
  if (!mTile)
    return false;
  mTile->wait_until_loaded();
  if (mTile->loading_failed())
    return false;
  const TileIndex north(tile_idx.x, tile_idx.z > 0 ? tile_idx.z - 1 : 64);
  auto& map_index = _world->mapIndex;
  const bool unload_north = north.is_valid() && !map_index.has_unsaved_changes(north)
      && !map_index.tileLoaded(north) && !map_index.tileAwaitingLoading(north);
  auto const north_cleanup = qScopeGuard([&] {
    if (unload_north && map_index.getTile(north) && !map_index.has_unsaved_changes(north))
      map_index.unloadTile(north);
  });
  auto* north_tile = north.is_valid() ? map_index.loadTile(north, false, !isMapTexture(*settings)) : nullptr;
  if (north_tile)
  {
    north_tile->wait_until_loaded();
    if (isMapTexture(*settings))
      requireTerrainTextures(north_tile);
    else
      north_tile->waitForChildrenLoaded();
  }
  if (!isMapTexture(*settings))
  {
    _world->wait_for_all_tile_updates();
    mTile->waitForChildrenLoaded();
  }

  if (mTile)
  {
    unsigned counter = 0;
    constexpr unsigned TIMEOUT = 5000;

    // Map textures only depend on this tile and its terrain textures. Other
    // scene/model loads must not time out an otherwise ready terrain export.
    while (!isMapTexture(*settings) && AsyncLoader::instance->is_loading())
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      counter++;

      if (counter >= TIMEOUT)
        return false;
    }
    if (isMapTexture(*settings))
      requireTerrainTextures(mTile);

    float max_height = std::max(_world->getMaxTileHeight(tile_idx), 200.f);

    // setup view matrices
    auto projection = glm::ortho( -TILESIZE / 2.0f,TILESIZE / 2.0f,-TILESIZE / 2.0f,TILESIZE / 2.0f,0.f,100000.0f);

    auto eye = glm::vec3(TILESIZE * tile_idx.x + TILESIZE / 2.0f, max_height + 10.0f, TILESIZE * tile_idx.z + TILESIZE / 2.0f);
    auto center = glm::vec3(TILESIZE * tile_idx.x + TILESIZE / 2.0f, max_height + 5.0f, TILESIZE * tile_idx.z + TILESIZE / 2.0 - 0.005f);
    auto up = glm::vec3(0.f, 1.f, 0.f);

    glm::vec3 const z = glm::normalize(eye - center);
    glm::vec3 const x = glm::normalize(glm::cross(up, z));
    glm::vec3 const y = glm::normalize(glm::cross(z, x));

    auto look_at = glm::transpose(glm::mat4x4(x.x, x.y, x.z, glm::dot(x, glm::vec3(-eye.x, -eye.y, -eye.z))
        , y.x, y.y, y.z, glm::dot(y, glm::vec3(-eye.x, -eye.y, -eye.z))
        , z.x, z.y, z.z, glm::dot(z, glm::vec3(-eye.x, -eye.y, -eye.z))
        , 0.f, 0.f, 0.f, 1.f
    ));

    auto const render_image = [&]
    {
      traceTexture("render");
      gl.viewport(0, 0, settings->resolution, settings->resolution);
      gl.clearColor(.0f, .0f, .0f, 1.f);
      gl.clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
      glFinish();
      drawMinimap(mTile, north_tile
          , look_at
          , projection
          , glm::vec3(TILESIZE * tile_idx.x + TILESIZE / 2.0f
              , max_height + 15.0f, TILESIZE * tile_idx.z + TILESIZE / 2.0f)
          , settings);

      // Draw helpers may bind their own framebuffers. Read from the export FBO
      // with a CPU destination and a tightly packed row layout.
      if (!pixel_buffer.bind())
        throw std::runtime_error("Could not bind the minimap framebuffer after drawing.");
      auto* functions = QOpenGLContext::currentContext()->functions();
      if (functions->glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        throw std::runtime_error("Minimap read framebuffer is incomplete.");

      // Clearing alpha from image
      gl.colorMask(false, false, false, true);
      gl.clearColor(0.0f, 0.0f, 0.0f, 1.0f);
      gl.clear(GL_COLOR_BUFFER_BIT);
      gl.colorMask(true, true, true, true);

      OpenGL::Scoped::buffer_binder<GL_PIXEL_PACK_BUFFER> const cpu_destination(0);
      constexpr std::array<GLenum, 4> pack_fields{
        GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS};
      std::array<GLint, pack_fields.size()> old_pack{};
      for (std::size_t i = 0; i < pack_fields.size(); ++i)
      {
        functions->glGetIntegerv(pack_fields[i], &old_pack[i]);
        functions->glPixelStorei(pack_fields[i], i == 0 ? 4 : 0);
      }
      auto const restore_pack = qScopeGuard([&] {
        for (std::size_t i = 0; i < pack_fields.size(); ++i)
          functions->glPixelStorei(pack_fields[i], old_pack[i]);
      });
      traceTexture("readback");
      const auto readback = QString("Minimap readback: map=%1 tile=%2_%3 resolution=%4")
          .arg(QString::fromStdString(_world->basename))
          .arg(tile_idx.x).arg(tile_idx.z).arg(settings->resolution);
      if (!isMapTexture(*settings)) LogTerrainExport(readback + " result=begin");
      auto image = pixel_buffer.toImage().convertToFormat(QImage::Format_RGBA8888);
      if (!isMapTexture(*settings)) LogTerrainExport(readback + (image.isNull() ? " result=failed" : " result=completed"));
      if (image.isNull())
        throw std::runtime_error("Could not read the minimap framebuffer.");
      return image;
    };

    QImage image = render_image();

    // Terrain always has colour and its normals are never zero, so an empty
    // frame means nothing was rendered and must not replace a map texture.
    if (isMapTexture(*settings) && isBlankImage(image))
    {
      LogError << "[Map texture] Blank render for tile " << tile_idx.x << "_" << tile_idx.z
               << " mode=" << static_cast<int>(settings->export_mode)
               << " textures_ready=" << mTile->renderer()->texturesReady()
               << "; retrying once." << std::endl;
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      image = render_image();
      if (isBlankImage(image))
      {
        LogError << "[Map texture] Tile " << tile_idx.x << "_" << tile_idx.z
                 << " rendered blank twice; the existing map texture was kept." << std::endl;
        return false;
      }
    }

    QString str = QString(Noggit::Project::CurrentProject::get()->ProjectPath.c_str());
    if (!(str.endsWith('\\') || str.endsWith('/')))
    {
      str += "/";
    }

    // Map textures are listfile paths (lowercase); minimap names keep the
    // map's internal name as used by md5translate.
    std::string const map_name = isMapTexture(*settings)
      ? BlizzardArchive::ClientData::normalizeFilenameInternal(_world->basename) : _world->basename;

    QString target_dir = QString("/textures/minimap/");
    if (isMapTexture(*settings))
	{
	  target_dir = QString::fromStdString("/world/maptextures/" + map_name + "/");
	}

    QDir dir(str + target_dir);
    if (!encodedBlp && !dir.exists() && !dir.mkpath("."))
      return false;

    std::string tex_name = std::string(map_name + "_" + std::to_string(tile_idx.x) + "_" + std::to_string(tile_idx.z) + ".blp");
    if (settings->export_mode == MinimapGenMode::LOD_MAPTEXTURES_N)
    {
        tex_name = std::string(map_name + "_" + std::to_string(tile_idx.x) + "_" + std::to_string(tile_idx.z) + "_n.blp");
    }

    if (settings->file_format == ".png")
    {
      QSaveFile file(dir.filePath(std::string(map_name + "_" + std::to_string(tile_idx.x) + "_" + std::to_string(tile_idx.z) + ".png").c_str()));
      file.setDirectWriteFallback(false);
      if (!file.open(QIODevice::WriteOnly) || !image.save(&file, "PNG") || !file.commit())
        return false;
    }
    else if (isBlp)
    {
      traceTexture("encode-blp");
      auto blp = Png2Blp();
      blp.loadRgba(image.constBits(), image.sizeInBytes(), image.width(), image.height(), image.bytesPerLine());

      uint32_t file_size;
      void* blp_image = blp.createBlpDxtInMemory(settings->generate_mipmaps || settings->file_format == ".blp (DXT5)",
          settings->file_format == ".blp (DXT5)" ? FORMAT_DXT5 : FORMAT_DXT1, file_size);
      std::unique_ptr<void, decltype(&std::free)> blp_cleanup(blp_image, &std::free);
      if (!blp_image || !file_size)
        return false;
      if (isMapTexture(*settings))
        Noggit::Formats::finalizeRetailMapTexture(blp_image, file_size);

      if (encodedBlp)
      {
        if (file_size > static_cast<uint32_t>(std::numeric_limits<int>::max()))
          return false;
        *encodedBlp = QByteArray(reinterpret_cast<char const*>(blp_image), static_cast<int>(file_size));
        traceTexture("encode-blp", "ok");
        return true;
      }

      QSaveFile file(dir.filePath(tex_name.c_str()));
      file.setDirectWriteFallback(false);
      if (!file.open(QIODevice::WriteOnly)
          || file.write(reinterpret_cast<const char*>(blp_image), file_size) != file_size
          || !file.commit())
        return false;
    }

    // Write combined file
    if (settings->combined_minimap && combined_image.has_value())
    {
      QImage scaled_image = image.scaled(128, 128,  Qt::KeepAspectRatio);

      for (int i = 0; i < 128; ++i)
      {
        for (int j = 0; j < 128; ++j)
        {
          combined_image->setPixelColor(static_cast<int>(tile_idx.x) * 128 + j, static_cast<int>(tile_idx.z) * 128 + i, scaled_image.pixelColor(j, i));
        }
      }

    }

    // Map textures are not minimaps and must not overwrite minimap lookup entries.
    if (settings->export_mode != LOD_MAPTEXTURES && settings->export_mode != LOD_MAPTEXTURES_N)
    try
    {
        std::string map_name = gMapDB.getByID(_world->mapIndex._map_id).getString(MapDB::InternalName);
        auto sstream = std::stringstream();
        sstream << map_name << "\\map" << tile_idx.x << "_" << std::setfill('0') << std::setw(2) << tile_idx.z << ".blp";
        std::string tilename_left = sstream.str();
        auto& minimap_md5translate = Noggit::Application::NoggitApplication::instance()->clientData()->_minimap_md5translate;
        minimap_md5translate[map_name][tilename_left] = tex_name;
    }
    catch(MapDB::NotFound)
    {
        LogError << "SaveMinimap : Couldn't find entry " << _world->mapIndex._map_id << std::endl;
        assert(false);
    }

  }

  pixel_buffer.release();

  return true;
}

bool WorldRender::saveMinimapLegacy(TileIndex const& tile_idx, MinimapRenderSettings* settings, std::optional<QImage>& combined_image)
{
  ZoneScoped;
  // Setup framebuffer
  QOpenGLFramebufferObjectFormat fmt;
  fmt.setSamples(0);
  fmt.setInternalTextureFormat(GL_RGBA8);
  fmt.setAttachment(QOpenGLFramebufferObject::Depth);

  QOpenGLFramebufferObject pixel_buffer(settings->resolution, settings->resolution, fmt);
  pixel_buffer.bind();

  gl.viewport(0, 0, settings->resolution, settings->resolution);
  gl.clearColor(.0f, .0f, .0f, 1.f);
  gl.clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

  // Load tile
  bool unload = !_world->mapIndex.has_unsaved_changes(tile_idx);

  if (!_world->mapIndex.tileLoaded(tile_idx) && !_world->mapIndex.tileAwaitingLoading(tile_idx))
  {
    MapTile* tile = _world->mapIndex.loadTile(tile_idx);
    tile->wait_until_loaded();
    _world->wait_for_all_tile_updates();
    tile->waitForChildrenLoaded();
  }

  MapTile* mTile = _world->mapIndex.getTile(tile_idx);

  if (mTile)
  {
    unsigned counter = 0;
    constexpr unsigned TIMEOUT = 5000;

    while (AsyncLoader::instance->is_loading() || !mTile->finishedLoading())
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      counter++;

      if (counter >= TIMEOUT)
        break;
    }

    float max_height = std::max(_world->getMaxTileHeight(tile_idx), 200.f);

    // setup view matrices
    auto projection = glm::ortho( -TILESIZE / 2.0f,TILESIZE / 2.0f,-TILESIZE / 2.0f,TILESIZE / 2.0f,0.f,100000.0f);

    auto eye = glm::vec3(TILESIZE * tile_idx.x + TILESIZE / 2.0f, max_height + 10.0f, TILESIZE * tile_idx.z + TILESIZE / 2.0f);
    auto center = glm::vec3(TILESIZE * tile_idx.x + TILESIZE / 2.0f, max_height + 5.0f, TILESIZE * tile_idx.z + TILESIZE / 2.0 - 0.005f);
    auto up = glm::vec3(0.f, 1.f, 0.f);

    glm::vec3 const z = glm::normalize(eye - center);
    glm::vec3 const x = glm::normalize(glm::cross(up, z));
    glm::vec3 const y = glm::normalize(glm::cross(z, x));

    auto look_at = glm::transpose(glm::mat4x4(x.x, x.y, x.z, glm::dot(x, glm::vec3(-eye.x, -eye.y, -eye.z))
        , y.x, y.y, y.z, glm::dot(y, glm::vec3(-eye.x, -eye.y, -eye.z))
        , z.x, z.y, z.z, glm::dot(z, glm::vec3(-eye.x, -eye.y, -eye.z))
        , 0.f, 0.f, 0.f, 1.f
    ));

    glFinish();

    drawMinimap(mTile, nullptr
        , look_at
        , projection
        , glm::vec3(TILESIZE * tile_idx.x + TILESIZE / 2.0f
            , max_height + 15.0f, TILESIZE * tile_idx.z + TILESIZE / 2.0f)
        , settings);

    // Clearing alpha from image
    gl.colorMask(false, false, false, true);
    gl.clearColor(0.0f, 0.0f, 0.0f, 1.0f);
    gl.clear(GL_COLOR_BUFFER_BIT);
    gl.colorMask(true, true, true, true);

    assert(pixel_buffer.isValid() && pixel_buffer.isBound());

    QImage image = pixel_buffer.toImage();

    image = image.convertToFormat(QImage::Format_RGBA8888);

    QString str = QString(Noggit::Project::CurrentProject::get()->ProjectPath.c_str());
    if (!(str.endsWith('\\') || str.endsWith('/')))
    {
      str += "/";
    }

    QString target_dir = QString("/textures/minimap/");
    if(settings->export_mode == MinimapGenMode::LOD_MAPTEXTURES || settings->export_mode == MinimapGenMode::LOD_MAPTEXTURES_N)
	{
	  target_dir = QString("/textures/maptextures/");
	}

    QDir dir(str + target_dir);
    if (!dir.exists())
      dir.mkpath(".");

    std::string tex_name = std::string(_world->basename + "_" + std::to_string(tile_idx.x) + "_" + std::to_string(tile_idx.z) + ".blp");
    if (settings->export_mode == MinimapGenMode::LOD_MAPTEXTURES_N)
    {
        tex_name = std::string(_world->basename + "_" + std::to_string(tile_idx.x) + "_" + std::to_string(tile_idx.z) + "_n.blp");
    }

    if (settings->file_format == ".png")
    {
      image.save(dir.filePath(std::string(_world->basename + "_" + std::to_string(tile_idx.x) + "_" + std::to_string(tile_idx.z) + ".png").c_str()));
    }
    else if (settings->file_format == ".blp (DXT1)" || settings->file_format == ".blp (DXT5)")
    {
      QByteArray bytes;
      QBuffer buffer( &bytes );
      buffer.open( QIODevice::WriteOnly );

      image.save( &buffer, "PNG" );

      auto blp = Png2Blp();
      blp.load(reinterpret_cast<const void*>(bytes.constData()), bytes.size());

      uint32_t file_size;
      // void* blp_image = blp.createBlpDxtInMemory(true, FORMAT_DXT5, file_size);
      // this mirrors blizzards : dxt1, no mipmap
      void* blp_image = blp.createBlpDxtInMemory(settings->file_format == ".blp (DXT5)" ? true : false, settings->file_format == ".blp (DXT5)" ? FORMAT_DXT5 : FORMAT_DXT1, file_size);

      // converts the texture name to an md5 hash like blizzard, this is used to avoid duplicates textures for ocean
      // downside is that if the file gets updated regularly there will be a lot of duplicates in the project folder
      // probably should be a patching option when deploying
      bool use_md5 = false;
      if (use_md5)
      {
          QCryptographicHash md5_hash(QCryptographicHash::Md5);
          // md5_hash.addData(reinterpret_cast<char*>(blp_image), file_size);
          QByteArray data(reinterpret_cast<const char*>(blp_image), file_size);
          md5_hash.addData(data);
          auto resulthex = md5_hash.result().toHex().toStdString() + ".blp";
          tex_name = resulthex;
      }

      QFile file(dir.filePath(tex_name.c_str()));
      file.open(QIODevice::WriteOnly);

      QDataStream out(&file);
      out.writeRawData(reinterpret_cast<char*>(blp_image), file_size);

      file.close();
    }

    // Write combined file
    if (settings->combined_minimap && combined_image.has_value())
    {
      QImage scaled_image = image.scaled(128, 128,  Qt::KeepAspectRatio);

      for (int i = 0; i < 128; ++i)
      {
        for (int j = 0; j < 128; ++j)
        {
          combined_image->setPixelColor(static_cast<int>(tile_idx.x) * 128 + j, static_cast<int>(tile_idx.z) * 128 + i, scaled_image.pixelColor(j, i));
        }
      }

    }

    // Register in md5translate.trs
    try
    {
        std::string map_name = gMapDB.getByID(_world->mapIndex._map_id).getString(MapDB::InternalName);
        auto sstream = std::stringstream();
        sstream << map_name << "\\map" << tile_idx.x << "_" << std::setfill('0') << std::setw(2) << tile_idx.z << ".blp";
        std::string tilename_left = sstream.str();
        auto& minimap_md5translate = Noggit::Application::NoggitApplication::instance()->clientData()->_minimap_md5translate;
        minimap_md5translate[map_name][tilename_left] = tex_name;
    }
    catch(MapDB::NotFound)
    {
        LogError << "SaveMinimap : Couldn't find entry " << _world->mapIndex._map_id << std::endl;
        assert(false);
    }

    if (unload)
    {
      _world->mapIndex.unloadTile(tile_idx);
    }

  }

  pixel_buffer.release();

  return true;
}

[[nodiscard]]
OpenGL::TerrainParamsUniformBlock* Noggit::Rendering::WorldRender::getTerrainParamsUniformBlock()
{
  return &_terrain_params_ubo_data;
}
