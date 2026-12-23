// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#ifndef NOGGIT_WORLDRENDER_HPP
#define NOGGIT_WORLDRENDER_HPP

#include <noggit/rendering/BaseRender.hpp>
#include <noggit/rendering/MapPreviewQuality.hpp>
#include <noggit/formats/wdt/RetailMapLights.hpp>
#include <noggit/rendering/MapLightGrid.hpp>

#include <external/glm/glm.hpp>

#include <noggit/tool_enums.hpp>
#include <noggit/rendering/CursorRender.hpp>
#include <noggit/rendering/DetailDoodadRender.hpp>
#include <noggit/rendering/DynamicShadows.hpp>
#include <noggit/rendering/FarObjects.hpp>
#include <noggit/rendering/RetailParticulateRender.hpp>
#include <noggit/rendering/LiquidTextureManager.hpp>
#include <noggit/map_horizon.h>
#include <noggit/Sky.h>

#include <noggit/rendering/Primitives.hpp>

#include <chrono>
#include <array>
#include <memory>
#include <optional>
#include <span>
#include <unordered_set>
#include <QByteArray>
#include <QString>

namespace OpenGL
{
  struct program;
}

struct TileIndex;
class MapTile;
class World;
struct MinimapRenderSettings;

// Geometry submitted for a secondary view. Keep IDs, never pointers into streamed tiles.
struct WorldRenderCoverage
{
  std::vector<std::pair<int, int>> terrain;
  std::vector<std::uint32_t> objects;
  bool animate = false;
  bool terrainNormals = false;
};

struct WorldObjectFilter
{
  std::unordered_set<std::uint32_t> uids;
  bool includeOnly = false;

  bool visible(std::uint32_t uid) const { return uids.contains(uid) == includeOnly; }
};

namespace math { class frustum; }
namespace Noggit::ClientData { class RetailMapLightFile; }

struct WorldRenderParams 
{
  float cursorRotation;
  CursorType cursor_type;
  float brush_radius;
  bool show_unpaintable_chunks;
  bool draw_only_inside_light_sphere;
  bool draw_wireframe_light_sphere;
  float alpha_light_sphere;
  float inner_radius_ratio;
  float angle;
  float orientation;
  bool use_ref_pos;
  bool angled_mode;
  bool draw_paintability_overlay;
  editing_mode editing_mode;
  bool camera_moved;
  bool draw_mfbo;
  bool draw_terrain;
  bool draw_wmo;
  bool draw_water;
  bool draw_wmo_doodads;
  bool draw_models;
  bool draw_model_animations;
  bool draw_models_with_box;
  bool draw_hidden_models;
  bool draw_sky;
  bool draw_skybox;
  bool draw_fog;
  eTerrainType ground_editing_brush;
  int water_layer;
  display_mode display_mode;
  bool draw_occlusion_boxes;
  bool minimap_render;
  // Highlight chunks that use more texture layers than the Retail client shows.
  // Defaults to false so minimap/assistant/model previews stay clean.
  bool draw_layer_overflow = false;
  bool draw_wmo_exterior;

  bool render_select_m2_aabb;
  bool render_select_m2_collission_bbox;
  bool render_select_wmo_aabb;
  bool render_select_wmo_groups_bounds;
  WorldRenderCoverage* secondary_view = nullptr;
  WorldObjectFilter const* object_filter = nullptr;
  bool draw_dynamic_shadows = false;
  int water_optics = 0; // 1 refraction, 2 reflection. Base transparency and shores are unconditional.
};

namespace Noggit::Rendering
{
  class WorldRender : public BaseRender
  {
  public:
    int modelPreviewTime() const { return _model_preview_time; }
    WorldRender(World* world);
    ~WorldRender();

    void upload() override;
    void unload() override;
    void unloadPreviewEffects();

    void draw (glm::mat4x4 const& model_view
        , glm::mat4x4 const& projection
        , glm::vec3 const& cursor_pos
        , glm::vec4 const& cursor_color
        , glm::vec3 const& ref_pos
        , glm::vec3 const& camera_pos
        , MinimapRenderSettings* minimap_render_settings
        , WorldRenderParams const& render_settings
        , std::span<MapTile* const> terrain_tiles = {}
    );

    bool saveMinimap (TileIndex const& tile_idx
                      , MinimapRenderSettings* settings
                      , std::optional<QImage>& combined_image
                      , QByteArray* encodedBlp = nullptr);

    [[nodiscard]]
    OpenGL::TerrainParamsUniformBlock* getTerrainParamsUniformBlock();;

    void updateTerrainParamsUniformBlock();
    void markTerrainParamsUniformBlockDirty();;

    [[nodiscard]] std::unique_ptr<Skies>& skies();;
    ClientData::RetailMapLightFile* mapLights();
    bool hasUnsavedMapLights() const;
    void setMapLightEditorActive(bool active) { _map_light_editor_active = active; }
    bool showAtmosphereVolumes = true;
    std::optional<glm::vec3> inspectedShadowPosition;
    bool mapLightEditorActive() const { return _map_light_editor_active; }
    void selectMapLight(std::optional<std::uint32_t> id) { _selected_map_light = id; }
    void selectAtmosphereLight(std::optional<int> id) { _selected_atmosphere = id; selectedZoneLightVertex.reset(); }
    std::optional<int> selectedAtmosphereLight() const { return _selected_atmosphere; }
    std::optional<ZoneLightVertex> selectedZoneLightVertex;
    std::optional<std::uint32_t> pickMapLight(glm::vec2 mouse, glm::vec2 viewport,
        glm::mat4 const& viewProjection, std::optional<glm::vec3> terrainHit,
        glm::vec3 terrainNormal = {0.f, 1.f, 0.f}) const;

    float _view_distance;
    float cullDistance() const;

    unsigned int _frame_max_chunk_updates = 256;

    // in-editor preview of ground effect detail doodads (client algorithm)
    bool _draw_detail_doodads = true;
    int _detail_doodad_density = 16;         // client CVar groundEffectDensity, 16..256
    float _detail_doodad_distance = 300.f;

    bool directional_lightning;
    bool local_lightning;
    bool previewMapLights = true;
    bool previewSelectedMapLightOnly = false;
    bool showAllMapLightRadii = false;
    std::optional<glm::vec2> mapLightCursor;
    glm::vec2 mapLightViewport{0.f};
    bool previewLocalDb2Lights = true;
    unsigned initialPreviewCondition = 0;

  private:

    bool saveMinimapLegacy(TileIndex const& tile_idx, MinimapRenderSettings* settings,
                           std::optional<QImage>& combined_image);

    void drawMinimap ( MapTile *tile
        , MapTile* north_tile
        , glm::mat4x4 const& model_view
        , glm::mat4x4 const& projection
        , glm::vec3 const& camera_pos
        , MinimapRenderSettings* settings
    );

    void updateMVPUniformBlock(const glm::mat4x4& model_view, const glm::mat4x4& projection);
    void updateLightingUniformBlock(bool draw_fog, glm::vec3 const& camera_pos);
    void updateLightingUniformBlockMinimap(MinimapRenderSettings* settings);
    void updateMapLightPreview(glm::vec3 const& camera_pos, glm::mat4 const& mvp, math::frustum const& frustum, bool enabled, WorldRenderParams const& settings);

    void setupChunkVAO(OpenGL::Scoped::use_program& mcnk_shader);
    void setupLiquidChunkVAO(OpenGL::Scoped::use_program& water_shader);
    void setupOccluderBuffers();
    void setupChunkBuffers();
    void setupLiquidChunkBuffers();

    World* _world;
    float _cull_distance;

    // clock for the per-instance particle/ribbon sims (real elapsed time)
    ModelPreviewClock _model_preview_clock;
    int _model_preview_time = 0;
    std::chrono::steady_clock::time_point _last_fx_update = std::chrono::steady_clock::now();

    DynamicShadows _dynamicShadows;
    FarObjects _farObjects;
    RetailParticulateRender _particulates;

    // shaders
    std::unique_ptr<OpenGL::program> _mcnk_program;;
    std::unique_ptr<OpenGL::program> _mfbo_program;
    std::unique_ptr<OpenGL::program> _m2_program;
    std::unique_ptr<OpenGL::program> _m2_instanced_program;
    std::unique_ptr<OpenGL::program> _m2_particles_program;
    std::unique_ptr<OpenGL::program> _m2_ribbons_program;
    std::unique_ptr<OpenGL::program> _detail_doodads_program;
    DetailDoodadRender _detail_doodads;
    std::unique_ptr<OpenGL::program> _m2_box_program;
    std::unique_ptr<OpenGL::program> _wmo_program;
    std::unique_ptr<OpenGL::program> _liquid_program;
    std::unique_ptr<OpenGL::program> _occluder_program;

    // horizon && skies && lighting
    std::unique_ptr<Noggit::map_horizon::render> _horizon_render;
    std::unique_ptr<OutdoorLighting> _outdoor_lighting;
    OutdoorLightStats _outdoor_light_stats;
    std::unique_ptr<Skies> _skies;
    std::unique_ptr<ClientData::RetailMapLightFile> _map_lights;
    bool _map_light_editor_active = false;
    std::optional<std::uint32_t> _selected_map_light;
    std::optional<int> _selected_atmosphere;
    bool _storage_lights = false;
    MapLightGrid::Layout _light_grid;
    std::vector<glm::vec4> _light_upload;
    std::vector<Formats::RetailMapLights::PointLight> _map_light_preview;
    std::vector<Formats::RetailMapLights::PointLight> _map_light_handles;

    // cursor
    Noggit::CursorRender _cursor_render;
    Noggit::Rendering::Primitives::Sphere _sphere_render;
    Noggit::Rendering::Primitives::Square _square_render;
    Noggit::Rendering::Primitives::Line _line_render;
    Noggit::Rendering::Primitives::WireBox _wirebox_render;

    // buffers
    OpenGL::Scoped::deferred_upload_buffers<9> _buffers;
    GLuint const& _light_storage = _buffers[8];
    GLuint const& _mvp_ubo = _buffers[0];
    GLuint const& _lighting_ubo = _buffers[1];
    GLuint const& _terrain_params_ubo = _buffers[2];
    GLuint const& _mapchunk_vertex = _buffers[3];
    GLuint const& _mapchunk_index = _buffers[4];
    GLuint const& _mapchunk_texcoord = _buffers[5];
    GLuint const& _liquid_chunk_vertex = _buffers[6];
    GLuint const& _occluder_index = _buffers[7];

    // uniform blocks
    OpenGL::MVPUniformBlock _mvp_ubo_data;
    OpenGL::LightingUniformBlock _lighting_ubo_data;
    OpenGL::TerrainParamsUniformBlock _terrain_params_ubo_data;

    // VAOs
    OpenGL::Scoped::deferred_upload_vertex_arrays<3> _vertex_arrays;
    GLuint const& _mapchunk_vao = _vertex_arrays[0];
    GLuint const& _liquid_chunk_vao = _vertex_arrays[1];
    GLuint const& _occluder_vao = _vertex_arrays[2];

    LiquidTextureManager _liquid_texture_manager;

    bool _need_terrain_params_ubo_update = false;
  };
}

#endif //NOGGIT_WORLDRENDER_HPP
