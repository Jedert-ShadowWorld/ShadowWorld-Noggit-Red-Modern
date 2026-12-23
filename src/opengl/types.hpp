// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#pragma once

#include <QtGui/QOpenGLContext>
#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>
#include <cstddef>
#include <cstdint>
#include <array>

namespace OpenGL
{
  typedef GLuint light;

  enum ubo_targets
  {
    MVP,
    LIGHTING,
    TERRAIN_OVERLAYS,
    CHUNK_INSTANCE_DATA,
    CHUNK_LIQUID_INSTANCE_INDEX,
    CHUNK_LAYER_EXT
  };

  struct MVPUniformBlock
  {
  	glm::mat4x4 model_view;
    glm::mat4x4 projection;
  };

  inline constexpr int MapLightSlots = 448; // Shared between 7 x 4 screen tiles

  struct LightingUniformBlock
  {
    glm::vec4 DiffuseColor_FogStart;
    glm::vec4 AmbientColor_FogEnd;
    glm::vec4 FogColor_FogOn;
    glm::vec4 LightDir_FogRate;
    glm::vec4 OceanColorLight;
    glm::vec4 OceanColorDark;
    glm::vec4 RiverColorLight;
    glm::vec4 RiverColorDark;
    glm::vec4 FogDensity_Height{};
    glm::vec4 FogRange_Weight{};
    glm::vec4 FogFar_CameraY{};
    glm::vec4 FogGround{};
    glm::vec4 FogGroundFar{};
    glm::vec4 FogHeightCurve{};
    glm::vec4 FogMainCurve{};
    glm::vec4 FogDensityCurve{};
    glm::vec4 FogSun{};
    glm::vec4 FogParams{};
    glm::vec4 FogSunDir_Weight{};
    glm::vec4 MapLightPosition_Outer[MapLightSlots]{};
    glm::vec4 MapLightColor_Inner[MapLightSlots]{};
    glm::ivec4 MapLightRanges[28]{}; // first slot and count for each screen tile
    glm::vec4 MapLightViewport{}; // origin.xy, reciprocal dimensions.zw
  };

  static_assert(offsetof(LightingUniformBlock, MapLightPosition_Outer) == 19 * 16);
  static_assert(offsetof(LightingUniformBlock, MapLightColor_Inner) == (19 + MapLightSlots) * 16);
  static_assert(offsetof(LightingUniformBlock, MapLightRanges) == (19 + 2 * MapLightSlots) * 16);
  static_assert(sizeof(LightingUniformBlock) == (48 + 2 * MapLightSlots) * 16);
  static_assert(sizeof(LightingUniformBlock) <= 16384);

  // std140 aligns this block to 16 bytes, so the CPU struct must be padded to
  // the same size as GL_UNIFORM_BLOCK_DATA_SIZE (112).
  struct alignas(16) TerrainParamsUniformBlock
  {
    int draw_shadows = false;
    int draw_lines = false;
    int draw_hole_lines = false;
    int draw_areaid_overlay = false;
    int draw_terrain_height_contour = false;
    int draw_wireframe = false;
    int wireframe_type;
    float wireframe_radius;
    float wireframe_width;
    int draw_impass_overlay = false;
    int draw_paintability_overlay = false;
    int draw_selection_overlay = false;
    glm::vec4 wireframe_color;
    int draw_impassible_climb = false;
    int climb_use_output_angle = false;
    int climb_use_smooth_interpolation = false;
    float climb_value;
    int draw_vertex_color = true;
    int draw_groundeffectid_overlay = false;
    int draw_groundeffect_layerid_overlay = false;
    int draw_noeffectdoodad_overlay = false;
    int draw_only_normals = false;
    int point_normals_up = false;
    int draw_layer_overflow_overlay = false;
  };

  static_assert(sizeof(TerrainParamsUniformBlock) == 112);

  struct ChunkInstanceDataUniformBlock
  {
    int ChunkTextureSamplers[4];
    int ChunkTextureArrayIDs[4];
    int ChunkHoles_DrawImpass_TexLayerCount_CantPaint[4];
    int ChunkTexDoAnim[4];
    int ChunkTexAnimSpeed[4];
    int AreaIDColor_Pad2_DrawSelection[4]; // y/z: Retail 8x8 hole mask, low/high words.
    int ChunkXZ_TileXZ[4];
    int ChunkTexAnimDir[4];

    // Mists Heightmapping
    int ChunkHeightTextureSamplers[4];
    int ChunkHeightTextureArrayIDs[4];
    int ChunkTextureUVScale[4];
    float ChunkTextureHeightScale[4];
    float ChunkTextureHeightOffset[4];

    float ChunkGroundEffectColor[4];
    int ChunkDoodadsEnabled2_ChunksLayerEnabled2[4];
  };

  // per-layer data for texture layers 5+ of a chunk; the first 4 layers live
  // in ChunkInstanceDataUniformBlock. Layout mirrors the std140 struct in
  // terrain_frag.glsl (16 bytes).
  struct ChunkExtLayerParams
  {
    // bits 0-3: diffuse sampler, 4: animation enabled, 5-7: speed,
    // 8-10: direction, 11-14: UV scale, 15-18: height sampler,
    // 19-26: height array slice. Keep this record at 16 bytes so the
    // 256 * 12 extended layers fit the existing uniform block.
    int params_packed = 0;
    // Diffuse array slice; -(slice + 1) means no specular map, including slice 0.
    int array_index = -1;
    float height_scale = 0.0f;
    float height_offset = 1.0f;
  };

  static_assert(sizeof(ChunkExtLayerParams) == 16);

  struct LiquidChunkInstanceDataUniformBlock
  {
    unsigned texture_array;
    unsigned type;
    float xbase;
    float zbase;
    float anim_u;
    float anim_v;
    unsigned subchunks_1;
    unsigned subchunks_2;
    unsigned n_texture_frames;
    unsigned _pad1;
    unsigned _pad2;
    unsigned _pad3;
    unsigned _pad4;
    unsigned _pad5;
    unsigned _pad6;
    unsigned _pad7;
  };

  struct M2RenderState
  {
    std::uint16_t blend = 0;
    bool alpha_to_coverage = false;
    bool backface_cull = true;
    bool z_buffered = false;
    bool unfogged = false;
    bool unlit = false;
    std::array<GLuint, 2> tex_arrays;
    std::array<GLuint, 3> tex_indices;
    std::array<GLint, 2> tex_unit_lookups;
    GLint pixel_shader = 0;

  };


}
