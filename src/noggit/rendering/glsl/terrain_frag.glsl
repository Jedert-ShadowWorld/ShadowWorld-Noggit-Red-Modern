// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 410 core

layout (std140) uniform lighting
{
  vec4 DiffuseColor_FogStart;
  vec4 AmbientColor_FogEnd;
  vec4 FogColor_FogOn;
  vec4 LightDir_FogRate;
  vec4 OceanColorLight;
  vec4 OceanColorDark;
  vec4 RiverColorLight;
  vec4 RiverColorDark;
  vec4 FogDensity_Height;
  vec4 FogRange_Weight;
  vec4 FogFar_CameraY;
  vec4 FogGround;
  vec4 FogGroundFar;
  vec4 FogHeightCurve;
  vec4 FogMainCurve;
  vec4 FogDensityCurve;
  vec4 FogSun;
  vec4 FogParams;
  vec4 FogSunDir_Weight;
  vec4 MapLightPosition_Outer[448];
  vec4 MapLightColor_Inner[448];
  ivec4 MapLightRanges[28];
  vec4 MapLightViewport;
};

layout (std140) uniform overlay_params
{
  int draw_shadows;
  int draw_lines;
  int draw_hole_lines;
  int draw_areaid_overlay;
  int draw_terrain_height_contour;
  int draw_wireframe;
  int wireframe_type;
  float wireframe_radius;
  float wireframe_width;
  int draw_impass_overlay;
  int draw_paintability_overlay;
  int draw_selection_overlay;
  vec4 wireframe_color;
  int draw_impassible_climb;
  int climb_use_output_angle;
  int climb_use_smooth_interpolation;
  float climb_value;
  int draw_vertex_color;
  int draw_groundeffectid_overlay;
  int draw_groundeffect_layerid_overlay;
  int draw_noeffectdoodad_overlay;
  int draw_only_normals;
  int point_normals_up;
  int draw_layer_overflow_overlay;
  int overlay_padding; // Match the 112-byte CPU block on drivers reporting the last field end.
};

struct ChunkInstanceData
{
  ivec4 ChunkTextureSamplers;
  ivec4 ChunkTextureArrayIDs;
  ivec4 ChunkHoles_DrawImpass_TexLayerCount_CantPaint;
  ivec4 ChunkTexDoAnim;
  ivec4 ChunkTexAnimSpeed;
  ivec4 AreaIDColor_Pad2_DrawSelection;
  ivec4 ChunkXZ_TileXZ;
  ivec4 ChunkTexAnimDir;

  // Mists Heightmapping

  ivec4 ChunkHeightTextureSamplers;
  ivec4 ChunkHeightTextureArrayIDs;
  ivec4 ChunkTextureUVScale;
  vec4 ChunkTextureHeightScale;
  vec4 ChunkTextureHeightOffset;

  vec4 ChunkGroundEffectColor;
  // pack 8x8 bools in two ints. Simplified ChunksLayerEnabled to a bool instead of 2 bits id.
  // If those modes are mutually exclusive, we can do it in ChunkGroundEffectColor for now.
  ivec4 ChunkDoodadsEnabled2_ChunksLayerEnabled2;
};

layout (std140) uniform chunk_instances
{
  ChunkInstanceData instances[256];
};

struct ChunkExtLayerParams
{
  int params_packed; // bits 0-3: sampler id, bit 4: anim enabled,
                     // bits 5-7: anim speed, bits 8-10: anim rotation,
                     // bits 11-14: UV scale, bits 15-18: height sampler,
                     // bits 19-26: height array index
  int array_index;   // negative = layer texture has no specular map
  float height_scale;
  float height_offset;
};

// texture layers 5+ of each chunk; the first 4 layers come from ChunkInstanceData
layout (std140) uniform chunk_layer_ext
{
  ChunkExtLayerParams ext_layers[3072]; // 256 chunks * 12 layers
};

uniform sampler2DArray shadowmap;
uniform sampler2DArray alphamap;
uniform sampler2D stamp_brush;
uniform sampler2DArray textures[13];
uniform vec3 camera;

uniform int draw_cursor_circle;
uniform vec3 cursor_position;
uniform float cursorRotation;
uniform float outer_cursor_radius;
uniform float inner_cursor_ratio;
uniform vec4 cursor_color;
uniform bool enable_mists_heightmapping;
uniform bool retail_terrain;
uniform float terrain_lod_bias;
// 1..8 diffuse layer, 9..16 final weight, 17..24 nominal mip, 25 unlit blend,
// 26 vertex tint, 27 ambient, 28 direct + ambient, 29 full lighting, 30 normal.
#ifdef NOGGIT_TERRAIN_DEBUG
uniform int terrain_debug;
#else
const int terrain_debug = 0;
#endif
uniform int animtime;

in vec3 vary_position;
in vec2 vary_texcoord;
in vec2 vary_t0_uv;
in vec2 vary_t1_uv;
in vec2 vary_t2_uv;
in vec2 vary_t3_uv;
in vec3 vary_normal;
in vec3 vary_mccv;
flat in int instanceID;
flat in vec3 triangle_normal;

out vec4 out_color;

const float TILESIZE  = 533.33333;
const float CHUNKSIZE = TILESIZE / 16.0;
const float HOLESIZE  = CHUNKSIZE * 0.25;
const float UNITSIZE = HOLESIZE * 0.5;
const float PI = 3.14159265358979323846;
const int RETAIL_CLIENT_TEXTURE_LAYERS = 8;

vec3 random_color(float areaID)
{
  float r = fract(sin(dot(vec2(areaID), vec2(12.9898, 78.233))) * 43758.5453);
  float g = fract(sin(dot(vec2(areaID), vec2(11.5591, 70.233))) * 43569.5451);
  float b = fract(sin(dot(vec2(areaID), vec2(13.1234, 76.234))) * 43765.5452);

  return vec3(r, g, b);
}

// Keep the texture indices constant for GLSL 4.1. Retail supplies the UV
// derivatives from before the per-chunk layer loop and sampler selection.
vec4 sample_terrain(sampler2DArray page, vec3 uv, vec2 dx, vec2 dy)
{
#ifdef NOGGIT_TERRAIN_DEBUG
  if (retail_terrain && terrain_debug > 16 && terrain_debug <= 24)
  {
    // Nominal isotropic mip before anisotropy, in steps of 1/16.
    vec2 resolution = vec2(textureSize(page, 0).xy);
    float footprint = max(length(dx * resolution), length(dy * resolution));
    return vec4(vec3(clamp(log2(max(footprint, 1.0)) / 16.0, 0.0, 1.0)), 1.0);
  }
#endif
  return textureGrad(page, uv, dx, dy);
}

vec4 get_tex_color(vec2 tex_coord, int tex_sampler, int array_index, vec2 dx, vec2 dy)
{
  vec3 uv = vec3(tex_coord, array_index);
  switch (tex_sampler)
  {
    case 0: return sample_terrain(textures[0], uv, dx, dy);
    case 1: return sample_terrain(textures[1], uv, dx, dy);
    case 2: return sample_terrain(textures[2], uv, dx, dy);
    case 3: return sample_terrain(textures[3], uv, dx, dy);
    case 4: return sample_terrain(textures[4], uv, dx, dy);
    case 5: return sample_terrain(textures[5], uv, dx, dy);
    case 6: return sample_terrain(textures[6], uv, dx, dy);
    case 7: return sample_terrain(textures[7], uv, dx, dy);
    case 8: return sample_terrain(textures[8], uv, dx, dy);
    case 9: return sample_terrain(textures[9], uv, dx, dy);
    case 10: return sample_terrain(textures[10], uv, dx, dy);
    case 11: return sample_terrain(textures[11], uv, dx, dy);
    case 12: return sample_terrain(textures[12], uv, dx, dy);
    default: return vec4(0.0);
  }
}

vec4 get_tex_color(vec2 tex_coord, int tex_sampler, int array_index)
{
  return get_tex_color(tex_coord, tex_sampler, array_index, dFdx(tex_coord), dFdy(tex_coord));
}

int diffuse_array_index(int encoded_index)
{
  // Negative values encode non-specular slices as -(slice + 1), including zero.
  return encoded_index < 0 ? -encoded_index - 1 : encoded_index;
}

const int numChunks = 16;
const int numTiles = 64;

vec2 getAdjustedUV(vec2 uv, int textureScale) {
    vec2 worldOffset = (numChunks * instances[instanceID].ChunkXZ_TileXZ.zw) + instances[instanceID].ChunkXZ_TileXZ.xy;

    float repeats = 8.0 / float(1 << textureScale);
    // Let the repeating sampler wrap the varying coordinate. Applying fract
    // to it here breaks implicit mip gradients across each texture repeat.
    if (retail_terrain)
      return uv * repeats + fract(worldOffset * repeats);
    return fract((uv + worldOffset) * repeats);
}

// mirrors animUVOffset() in the vertex shader, which feeds layers 1-4
vec2 ext_anim_uv_offset(int do_animate, int spd, int dir)
{
  if (do_animate == 0 || spd <= 0 || spd > 7 || dir < 0 || dir > 7)
    return vec2(0.0);

  const float texanimxtab[8] = float[8]( 0, 1, 1, 1, 0, -1, -1, -1 );
  const float texanimytab[8] = float[8]( 1, 1, 0, -1, -1, -1, 0, 1 );
  float fdx = -texanimxtab[dir];
  float fdy = texanimytab[dir];
  int animspd = int(200 * 8.0);
  float f = float((int(animtime*(spd / 7.0f))) % animspd) / float(animspd);

  return vec2(f * fdx, f * fdy);
}

// Legacy alpha blending for texture layers 5+. Their alphamaps live in the
// extension slices appended after the 256 base slices, packed 3 layers
// per RGB slice.
vec4 ext_texture_blend(int layer_count, out float ext_weight_sum)
{
  vec4 color = vec4(0.0);
  ext_weight_sum = 0.0;

  for (int ext_slice = 0; ext_slice < 4; ++ext_slice)
  {
    int first_layer = 4 + ext_slice * 3;

    if (layer_count <= first_layer)
      break;

    vec3 slice_alpha = texture(alphamap, vec3(vary_texcoord / 8.0, 256 + instanceID * 4 + ext_slice)).rgb;

    for (int channel = 0; channel < 3; ++channel)
    {
      int layer = first_layer + channel;

      if (layer_count <= layer)
        break;

      ChunkExtLayerParams params = ext_layers[instanceID * 12 + (layer - 4)];

      vec2 uv = vary_texcoord + ext_anim_uv_offset((params.params_packed >> 4) & 0x1,
                                                (params.params_packed >> 5) & 0x7,
                                                (params.params_packed >> 8) & 0x7);
      vec4 t = get_tex_color(uv, params.params_packed & 0xF, diffuse_array_index(params.array_index));
      t.a = mix(t.a, 0.f, int(params.array_index < 0));

      color += t * slice_alpha[channel];
      ext_weight_sum += slice_alpha[channel];
    }
  }

  return color;
}

// Non-Retail projects retain the original four-layer Mists height blend.
vec4 mists_texture_blend()
{
  vec3 alpha = texture(alphamap, vec3(vary_texcoord / 8.0, instanceID)).rgb;

  int layer_count = instances[instanceID].ChunkHoles_DrawImpass_TexLayerCount_CantPaint.b;
  alpha.r = mix(alpha.r, 0.0, float(layer_count < 2));
  alpha.g = mix(alpha.g, 0.0, float(layer_count < 3));
  alpha.b = mix(alpha.b, 0.0, float(layer_count < 4));


  vec2 worldScaled_vary_t0_uv = getAdjustedUV(vary_t0_uv/8.0, instances[instanceID].ChunkTextureUVScale.x);
  vec2 worldScaled_vary_t1_uv = getAdjustedUV(vary_t1_uv/8.0, instances[instanceID].ChunkTextureUVScale.y);
  vec2 worldScaled_vary_t2_uv = getAdjustedUV(vary_t2_uv/8.0, instances[instanceID].ChunkTextureUVScale.z);
  vec2 worldScaled_vary_t3_uv = getAdjustedUV(vary_t3_uv/8.0, instances[instanceID].ChunkTextureUVScale.w);

  // Mists HeightMapping: Multi Layer Blending.
  vec4 layer_weights = vec4(1.0 - clamp(dot(vec3(1.0),alpha), 0, 1), alpha);

  vec4 t0h = get_tex_color(worldScaled_vary_t0_uv, instances[instanceID].ChunkHeightTextureSamplers.x, instances[instanceID].ChunkHeightTextureArrayIDs.x);
  vec4 t1h = get_tex_color(worldScaled_vary_t1_uv, instances[instanceID].ChunkHeightTextureSamplers.y, instances[instanceID].ChunkHeightTextureArrayIDs.y);
  vec4 t2h = get_tex_color(worldScaled_vary_t2_uv, instances[instanceID].ChunkHeightTextureSamplers.z, instances[instanceID].ChunkHeightTextureArrayIDs.z);
  vec4 t3h = get_tex_color(worldScaled_vary_t3_uv, instances[instanceID].ChunkHeightTextureSamplers.w, instances[instanceID].ChunkHeightTextureArrayIDs.w);

  vec4 layer_pct = vec4 ( layer_weights.x * ( t0h.a * instances[instanceID].ChunkTextureHeightScale.x + instances[instanceID].ChunkTextureHeightOffset.x)
					 , layer_weights.y * ( t1h.a * instances[instanceID].ChunkTextureHeightScale.y + instances[instanceID].ChunkTextureHeightOffset.y)
					 , layer_weights.z * ( t2h.a * instances[instanceID].ChunkTextureHeightScale.z + instances[instanceID].ChunkTextureHeightOffset.z)
					 , layer_weights.w * ( t3h.a * instances[instanceID].ChunkTextureHeightScale.w + instances[instanceID].ChunkTextureHeightOffset.w)
					 );
  if (all(equal(instances[instanceID].ChunkTextureHeightScale, vec4(0.0)))
      && all(equal(instances[instanceID].ChunkTextureHeightOffset, vec4(1.0))))
  {
    layer_pct = layer_weights;
  }
  else
  {
    vec4 layer_pct_max = vec4(max(max(layer_pct.x, layer_pct.y), max(layer_pct.z, layer_pct.w)));
    layer_pct = layer_pct * (vec4(1.0) - clamp(layer_pct_max - layer_pct, 0, 1));
    float total = dot(vec4(1.0), layer_pct);
    layer_pct = total > 0.00001 ? layer_pct / total : layer_weights;
  }

  vec4 t0 = get_tex_color(worldScaled_vary_t0_uv, instances[instanceID].ChunkTextureSamplers.x,
                          diffuse_array_index(instances[instanceID].ChunkTextureArrayIDs.x)) * layer_pct.x;
  t0.a = mix(t0.a, 0.f, int(instances[instanceID].ChunkTextureArrayIDs.x < 0));

  vec4 t1 = get_tex_color(worldScaled_vary_t1_uv, instances[instanceID].ChunkTextureSamplers.y,
                        diffuse_array_index(instances[instanceID].ChunkTextureArrayIDs.y)) * layer_pct.y;
  t1.a = mix(t1.a, 0.f, int(instances[instanceID].ChunkTextureArrayIDs.y < 0));

  vec4 t2 = get_tex_color(worldScaled_vary_t2_uv, instances[instanceID].ChunkTextureSamplers.z,
                        diffuse_array_index(instances[instanceID].ChunkTextureArrayIDs.z)) * layer_pct.z;
  t2.a = mix(t2.a, 0.f, int(instances[instanceID].ChunkTextureArrayIDs.z < 0));

  vec4 t3 =get_tex_color(worldScaled_vary_t3_uv, instances[instanceID].ChunkTextureSamplers.w,
                         diffuse_array_index(instances[instanceID].ChunkTextureArrayIDs.w)) * layer_pct.w;
  t3.a = mix(t3.a, 0.f, int(instances[instanceID].ChunkTextureArrayIDs.w < 0));

  vec4 color = t0 + t1 + t2 + t3;

  // heightmapping only covers the first 4 layers, layers 5+ are
  // composited on top with regular alpha blending
  if (layer_count > 4)
  {
    float ext_weight_sum = 0.0;
    vec4 ext_color = ext_texture_blend(layer_count, ext_weight_sum);
    color = color * (1.0 - ext_weight_sum) + ext_color;
  }

  return color;
}

// Retail materials compete across all supported terrain layers.
vec4 retail_texture_blend()
{
  // Only translation (animation and tile phase) varies across layers. Use
  // one continuous footprint for diffuse and height, including slots 4..7.
  vec2 dx = dFdx(vary_texcoord) * exp2(terrain_lod_bias);
  vec2 dy = dFdy(vary_texcoord) * exp2(terrain_lod_bias);
  int layer_count = clamp(instances[instanceID].ChunkHoles_DrawImpass_TexLayerCount_CantPaint.b, 1, RETAIL_CLIENT_TEXTURE_LAYERS);
  bool layer_debug = terrain_debug > 0 && terrain_debug <= 24;
  int debug_layer = (terrain_debug - 1) & 7;
  if (layer_debug && debug_layer >= layer_count) return vec4(0.0);
  bool inspect_texture = layer_debug && (terrain_debug <= 8 || terrain_debug > 16);
  float weights[RETAIL_CLIENT_TEXTURE_LAYERS];
  float scores[RETAIL_CLIENT_TEXTURE_LAYERS];
  vec4 colors[RETAIL_CLIENT_TEXTURE_LAYERS];
  vec3 alpha = texture(alphamap, vec3(vary_texcoord / 8.0, instanceID)).rgb;
  float alpha_sum = 0.0;
  for (int layer = 1; layer < layer_count; ++layer)
  {
    // Three absolute MCAL weights per slice; slot zero is the remainder.
    if (layer >= 4 && (layer - 4) % 3 == 0)
      alpha = texture(alphamap, vec3(vary_texcoord / 8.0, 256 + instanceID * 4 + (layer - 4) / 3)).rgb;
    weights[layer] = alpha[(layer - 1) % 3];
    alpha_sum += weights[layer];
  }
  weights[0] = 1.0 - clamp(alpha_sum, 0.0, 1.0);

  vec2 base_uv[4] = vec2[4](vary_t0_uv, vary_t1_uv, vary_t2_uv, vary_t3_uv);
  vec4 color = vec4(0.0);
  bool neutral_heights = true;
  float max_score = 0.0;
  for (int layer = 0; layer < layer_count; ++layer)
  {
    // MCAL is sparse inside a chunk. A zero-weight layer contributes no
    // samples and must not enable height competition for neutral layers.
    // Gradients were taken above the divergent branch for both BLPs.
    if (weights[layer] == 0.0 && !(inspect_texture && layer == debug_layer))
    {
      colors[layer] = vec4(0.0);
      scores[layer] = 0.0;
      continue;
    }
    vec2 uv;
    int scale, diffuse_sampler, diffuse_index, height_sampler, height_index;
    float height_scale, height_offset;
    if (layer < 4)
    {
      scale = instances[instanceID].ChunkTextureUVScale[layer];
      uv = getAdjustedUV(base_uv[layer] / 8.0, scale);
      diffuse_sampler = instances[instanceID].ChunkTextureSamplers[layer];
      diffuse_index = instances[instanceID].ChunkTextureArrayIDs[layer];
      height_sampler = instances[instanceID].ChunkHeightTextureSamplers[layer];
      height_index = instances[instanceID].ChunkHeightTextureArrayIDs[layer];
      height_scale = instances[instanceID].ChunkTextureHeightScale[layer];
      height_offset = instances[instanceID].ChunkTextureHeightOffset[layer];
    }
    else
    {
      ChunkExtLayerParams params = ext_layers[instanceID * 12 + layer - 4];
      uv = vary_texcoord + ext_anim_uv_offset((params.params_packed >> 4) & 1,
                                              (params.params_packed >> 5) & 7,
                                              (params.params_packed >> 8) & 7);
      scale = (params.params_packed >> 11) & 15;
      uv = getAdjustedUV(uv / 8.0, scale);
      diffuse_sampler = params.params_packed & 15;
      diffuse_index = params.array_index;
      height_sampler = (params.params_packed >> 15) & 15;
      height_index = (params.params_packed >> 19) & 255;
      height_scale = params.height_scale;
      height_offset = params.height_offset;
    }
    float uv_scale = 1.0 / float(1 << scale);
    colors[layer] = get_tex_color(uv, diffuse_sampler, diffuse_array_index(diffuse_index), dx * uv_scale, dy * uv_scale);
    if (inspect_texture && layer == debug_layer)
      return colors[layer];
    colors[layer].a = mix(colors[layer].a, 0.0, float(diffuse_index < 0));
    if (!enable_mists_heightmapping)
    {
      color += colors[layer] * weights[layer];
      continue;
    }
    float height = height_scale != 0.0 ? get_tex_color(uv, height_sampler, height_index, dx * uv_scale, dy * uv_scale).a : 0.0;
    // MTXP offsets can lower a surface below zero. Keep the resulting
    // blend convex so a recessed texel cannot amplify its neighbours.
    scores[layer] = weights[layer] * max(height * height_scale + height_offset, 0.0);
    max_score = max(max_score, scores[layer]);
    neutral_heights = neutral_heights && height_scale == 0.0 && height_offset == 1.0;
  }

  if (!enable_mists_heightmapping)
    return layer_debug ? vec4(vec3(weights[debug_layer]), 1.0) : color;

  // Height competition and normalization must include every layer. Splitting
  // at slot four makes identical materials differ across adjacent chunks.
  float total = 0.0;
  for (int layer = 0; layer < layer_count; ++layer)
  {
    scores[layer] *= 1.0 - clamp(max_score - scores[layer], 0.0, 1.0);
    total += scores[layer];
  }
  bool use_height = !neutral_heights && total > 0.00001 && !isinf(total);
  if (layer_debug)
    return vec4(vec3(use_height ? scores[debug_layer] / total : weights[debug_layer]), 1.0);
  for (int layer = 0; layer < layer_count; ++layer)
    color += colors[layer] * (use_height ? scores[layer] / total : weights[layer]);
  return color;
}

vec4 texture_blend()
{
  vec3 alpha = texture(alphamap, vec3(vary_texcoord / 8.0, instanceID)).rgb;

  int layer_count = instances[instanceID].ChunkHoles_DrawImpass_TexLayerCount_CantPaint.b;
  alpha.r = mix(alpha.r, 0.0, float(layer_count < 2));
  alpha.g = mix(alpha.g, 0.0, float(layer_count < 3));
  alpha.b = mix(alpha.b, 0.0, float(layer_count < 4));

  float a0 = alpha.r;
  float a1 = alpha.g;
  float a2 = alpha.b;

  vec4 t0 = get_tex_color(vary_t0_uv, instances[instanceID].ChunkTextureSamplers.x, diffuse_array_index(instances[instanceID].ChunkTextureArrayIDs.x));
  t0.a = mix(t0.a, 0.f, int(instances[instanceID].ChunkTextureArrayIDs.x < 0));

  vec4 t1 = get_tex_color(vary_t1_uv, instances[instanceID].ChunkTextureSamplers.y, diffuse_array_index(instances[instanceID].ChunkTextureArrayIDs.y));
  t1.a = mix(t1.a, 0.f, int(instances[instanceID].ChunkTextureArrayIDs.y < 0));

  vec4 t2 = get_tex_color(vary_t2_uv, instances[instanceID].ChunkTextureSamplers.z, diffuse_array_index(instances[instanceID].ChunkTextureArrayIDs.z));
  t2.a = mix(t2.a, 0.f, int(instances[instanceID].ChunkTextureArrayIDs.z < 0));

  vec4 t3 = get_tex_color(vary_t3_uv, instances[instanceID].ChunkTextureSamplers.w, diffuse_array_index(instances[instanceID].ChunkTextureArrayIDs.w));
  t3.a = mix(t3.a, 0.f, int(instances[instanceID].ChunkTextureArrayIDs.w < 0));

  float ext_weight_sum = 0.0;
  vec4 ext_color = vec4(0.0);

  if (layer_count > 4)
  {
    ext_color = ext_texture_blend(layer_count, ext_weight_sum);
  }

  return vec4 (t0 * (1.0 - (a0 + a1 + a2 + ext_weight_sum)) + t1 * a0 + t2 * a1 + t3 * a2 + ext_color);
}

// Keep project format separate from the optional modern-features setting.
vec4 terrain_texture_blend()
{
  if (retail_terrain)
    return retail_texture_blend();
  return enable_mists_heightmapping ? mists_texture_blend() : texture_blend();
}

float contour_alpha(float unit_size, float pos, float line_width)
{
  float f = abs(fract((pos + unit_size*0.5) / unit_size) - 0.5);
  float df = abs(line_width / unit_size);
  return smoothstep(0.0, df, f);
}

float contour_alpha(float unit_size, vec2 pos, vec2 line_width)
{
  return 1.0 - min( contour_alpha(unit_size, pos.x, line_width.x)
                  , contour_alpha(unit_size, pos.y, line_width.y)
                  );
}

#include "map_lighting.glsl"

#ifdef NOGGIT_VERTEX_SHADOWS
in float vary_sun_visibility;
#else
#include "dynamic_shadows.glsl"
#endif

#include "fog.glsl"

// Until the first terrain hit the tool may have no usable brush. This
// overlay runs after fog, so a non-finite ring distance can hide the tile.
bool has_terrain_cursor()
{
  vec4 brush = vec4(cursor_position.xz, outer_cursor_radius,
                    draw_cursor_circle == 1 ? inner_cursor_ratio : cursorRotation);
  return outer_cursor_radius > 0.0 && !any(isnan(brush)) && !any(isinf(brush));
}

vec3 apply_circle_cursor(vec3 color, vec2 position, vec2 fw)
{
  if (!has_terrain_cursor()) return color;
  float dist = length(position - cursor_position.xz);
  float diff = min(abs(dist - outer_cursor_radius), abs(dist - outer_cursor_radius * inner_cursor_ratio));
  float alpha = smoothstep(0.0, max(length(fw), 1e-6), diff);
  return mix(cursor_color.rgb, color, alpha);
}

// Unanimated detail UVs span 0..8 in each MCNK. At a shared edge the
// interpolated coordinate can reach 8. Stay on the emitting chunk's side.
uint ground_effect_index()
{
  uvec2 cell = uvec2(clamp(floor(vary_texcoord), vec2(0.0), vec2(7.0)));
  return cell.y * 8u + cell.x;
}

bool ground_effect_bit(ivec2 rows)
{
  uint bit = ground_effect_index();
  return (uint(rows[bit / 32u]) & (1u << (bit % 32u))) != 0u;
}

bool skipped_grass_cell(vec4 rows)
{
  uint bit = ground_effect_index();
  return (uint(rows[bit / 16u]) & (1u << (bit % 16u))) != 0u;
}

vec3 grass_overlay(vec3 base, int flags, ivec2 exclusions, vec4 skipped)
{
  if ((flags & 2) != 0)
  {
    bool blocked = ground_effect_bit(exclusions);
    if (blocked)
      base = mix(base, vec3(1.0, 0.06, 0.10), 0.56);
    else if (skipped_grass_cell(skipped))
      base = mix(base, vec3(1.0, 0.53, 0.04), 0.65);
    else
      base = mix(base, vec3(0.06, 0.86, 0.36), 0.28);
  }
  if ((flags & 4) != 0)
  {
    // Same chunk-local coordinates as the ADT mask. Fade subpixel cells.
    vec2 width = max(fwidth(vary_texcoord), vec2(0.00001));
    vec2 edge = abs(fract(vary_texcoord + 0.5) - 0.5) / width;
    vec2 line = (1.0 - smoothstep(vec2(0.15), vec2(1.1), edge))
              * (1.0 - smoothstep(vec2(0.08), vec2(0.25), width));
    base = mix(base, vec3(0.95, 0.98, 1.0), 0.86 * max(line.x, line.y));
  }
  return base;
}

void main()
{
  float dist_from_camera = distance(camera, vary_position);

  vec3 fw = fwidth(vary_position.xyz);

  // calc world lighting
  vec3 currColor;
  vec3 lDiffuse = vec3(0.0, 0.0, 0.0);
  vec3 localLight = vec3(0.0);
  // vec3 accumlatedLight = vec3(1.0, 1.0, 1.0);

  vec3 normalized_normal = normalize(vary_normal);
  if(point_normals_up == 1)
  {
    normalized_normal = vec3(0, 1, 0);
  }
  float nDotL = clamp(dot(normalized_normal, -normalize(LightDir_FogRate.xyz)), 0.0, 1.0); // default LightDir = -0.6

  vec3 skyColor = (AmbientColor_FogEnd.xyz * 1.10000002);
  vec3 groundColor = (AmbientColor_FogEnd.xyz * 0.699999988);

  currColor = mix(groundColor, skyColor, 0.5 + (0.5 * nDotL));
  // MCSH and the live depth map can describe the same obstruction. Keep
  // the darker visibility once, before adding ambient and local light.
#ifdef NOGGIT_VERTEX_SHADOWS
  float sunVisibility = vary_sun_visibility;
#else
  float sunVisibility = dynamicShadow(vary_position, nDotL);
#endif
  if (draw_shadows != 0)
    sunVisibility = min(sunVisibility, 1.0 - texture(shadowmap, vec3(vary_texcoord / 8.0, instanceID)).r);
  lDiffuse = DiffuseColor_FogStart.xyz * nDotL * sunVisibility;
  // The point positions use world axes, while MCNR normals use (-z, y, -x).
  localLight = map_point_lighting(vary_position, vec3(-normalized_normal.z, normalized_normal.y, -normalized_normal.x));

  vec3 reflection = normalize(normalized_normal - (-LightDir_FogRate.xyz));
  float specularFactor = max(dot(reflection, normalize(camera - vary_position)), 0.0);

  // blend textures
  out_color = mix(vec4(1.0, 1.0, 1.0, 0.0), terrain_texture_blend(),
                  int(instances[instanceID].ChunkHoles_DrawImpass_TexLayerCount_CantPaint.b > 0));
  if (retail_terrain && terrain_debug > 0 && terrain_debug <= 25)
  {
    out_color.a = 1.0;
    return;
  }

  vec3 spc = out_color.a * out_color.rgb * pow(specularFactor, 8) * sunVisibility;
  out_color.a = 1.0;

  // apply vertex color
  if (draw_vertex_color != 0)
  {
    out_color.rgb *= vary_mccv;
  }

  if (retail_terrain && terrain_debug >= 26 && terrain_debug <= 28)
  {
    if (terrain_debug == 27) out_color.rgb *= currColor;
    if (terrain_debug == 28) out_color.rgb *= currColor + lDiffuse;
    return;
  }

  // apply world lighting
  out_color.rgb = apply_map_lighting(out_color.rgb, out_color.rgb * (currColor + lDiffuse),
                                     localLight, out_color.rgb * spc);
  if (retail_terrain && terrain_debug == 29) return;

  // apply overlays
  if(draw_paintability_overlay != 0 && instances[instanceID].ChunkHoles_DrawImpass_TexLayerCount_CantPaint.a != 0)
  {
    out_color *= vec4(1.0, 0.0, 0.0, 1.0);
  }

  if(draw_areaid_overlay != 0)
  {
    out_color.rgb = out_color.rgb * 0.3 + random_color(instances[instanceID].AreaIDColor_Pad2_DrawSelection.r);
  }



  if(draw_groundeffectid_overlay != 0)
  {
    out_color.rgb = out_color.rgb * 0.3 + instances[instanceID].ChunkGroundEffectColor.rgb;
  }

  if(draw_groundeffect_layerid_overlay != 0)
  {
    // if chuck does not have our texture it is set as black color
    if (instances[instanceID].ChunkGroundEffectColor.rgb == vec3(0.0, 0.0, 0.0))
    {
      out_color.rgb = out_color.rgb * 0.3 + instances[instanceID].ChunkGroundEffectColor.rgb;
    }
    else
    {
      if (ground_effect_bit(instances[instanceID].ChunkDoodadsEnabled2_ChunksLayerEnabled2.ba))
      {
        // if set, draw chunk in green
        out_color.rgb = mix(vec3(0.0, 1.0, 0.0), out_color.rgb, 0.7);
      }
      else
      {
        // else, draw in red
        out_color.rgb = mix(vec3(1.0, 0.0, 0.0), out_color.rgb, 0.7);
      }
    }
  }

  if (draw_noeffectdoodad_overlay == 1)
  {
    bool blocked = ground_effect_bit(instances[instanceID].ChunkDoodadsEnabled2_ChunksLayerEnabled2.rg);
    out_color.rgb = mix(out_color.rgb, vec3(float(blocked)), 0.5);
  }
  else if (draw_noeffectdoodad_overlay != 0)
  {
    out_color.rgb = grass_overlay(out_color.rgb, draw_noeffectdoodad_overlay,
        instances[instanceID].ChunkDoodadsEnabled2_ChunksLayerEnabled2.rg,
        instances[instanceID].ChunkGroundEffectColor);
  }

  if(draw_impass_overlay != 0 && instances[instanceID].ChunkHoles_DrawImpass_TexLayerCount_CantPaint.g != 0)
  {
    out_color.rgb = mix(vec3(1.0), out_color.rgb, 0.5);
  }

  if(draw_selection_overlay != 0 && instances[instanceID].AreaIDColor_Pad2_DrawSelection.a != 0)
  {
   out_color.rgb = mix(vec3(1.0), out_color.rgb, 0.5);
  }

  if (draw_terrain_height_contour != 0)
  {
    out_color = vec4(out_color.rgb * contour_alpha(4.0, vary_position.y+0.1, fw.y), 1.0);
  }

  bool lines_drawn = false;
  if(draw_lines != 0)
  {
    vec4 color = vec4(0.0, 0.0, 0.0, 0.0);

    color.a = contour_alpha(TILESIZE, vary_position.xz, fw.xz * 1.5);
    color.g = color.a > 0.0 ? 0.8 : 0.0;

    if(color.a == 0.0)
    {
      color.a = contour_alpha(CHUNKSIZE, vary_position.xz, fw.xz);
      color.r = color.a > 0.0 ? 0.8 : 0.0;
    }
    if(draw_hole_lines != 0 && color.a == 0.0)
    {
      color.a = contour_alpha(HOLESIZE, vary_position.xz, fw.xz * 0.75);
      color.b = 0.8;
    }

    lines_drawn = color.a > 0.0;
    out_color.rgb = mix(out_color.rgb, color.rgb, color.a);
  }


  if(FogColor_FogOn.w != 0)
  {
    // Both endpoints are world distances, including in the preview UBO.
    vec4 haze = sampleFog(dist_from_camera, vary_position - fogEye());

    out_color.rgb = mix(out_color.rgb, haze.rgb, haze.a);
  }

  // Chunks with more texture layers than the Retail client supports are saved
  // intact. Only the first eight are rendered. Highlight overflow with a
  // bright red chunk border and a faint red tint, independent of the grid.
  if (draw_layer_overflow_overlay != 0
      && instances[instanceID].ChunkHoles_DrawImpass_TexLayerCount_CantPaint.b > RETAIL_CLIENT_TEXTURE_LAYERS)
  {
    float overflow_border = contour_alpha(CHUNKSIZE, vary_position.xz, fw.xz * 1.5);
    out_color.rgb = mix(out_color.rgb, vec3(1.0, 0.0, 0.0), max(overflow_border, 0.06));
  }

  if(draw_wireframe != 0 && !lines_drawn)
  {
    // true by default => type 0
	  bool draw_wire = true;
      float real_wireframe_radius = max(outer_cursor_radius * wireframe_radius, 2.0 * UNITSIZE);

	  if(wireframe_type == 1)
	  {
		  draw_wire = (length(vary_position.xz - cursor_position.xz) < real_wireframe_radius);
	  }

	  if(draw_wire)
	  {
		  float alpha = contour_alpha(UNITSIZE, vary_position.xz, fw.xz * wireframe_width);
		  float xmod = mod(vary_position.x, UNITSIZE);
		  float zmod = mod(vary_position.z, UNITSIZE);
		  float d = length(fw.xz) * wireframe_width;
		  float diff = min( min(abs(xmod - zmod), abs(xmod - UNITSIZE + zmod))
                      , min(abs(zmod - xmod), abs(zmod + UNITSIZE - zmod))
                      );

		  alpha = max(alpha, 1.0 - smoothstep(0.0, d, diff));
          out_color.rgb = mix(out_color.rgb, wireframe_color.rgb, wireframe_color.a *alpha);
	  }
  }

  if (draw_impassible_climb != 0)
  {
      vec4 color = vec4(out_color.r, out_color.g, out_color.b, 0.5);
      vec3 use_normal;

      if (climb_use_smooth_interpolation != 0)
      {
          use_normal = vary_normal;
      }
      else
      {
          use_normal = triangle_normal;
      }

      float d1 = use_normal.y;
      float d2 = sqrt(use_normal.x * use_normal.x +
                      use_normal.y * use_normal.y +
                      use_normal.z * use_normal.z);

      if (d2 > 0.0)
      {
          float normal_angle = acos(d1/d2);

          if (climb_use_output_angle != 0)
          {
              color.r = normal_angle;
          }
          else
          {
              if (normal_angle > climb_value)
              {
                  color.r = 1.0;
              }
          }
      }


      out_color.rgb = mix(out_color.rgb, color.rgb, color.a);
  }

  if(draw_cursor_circle == 1)
  {
    out_color.rgb = apply_circle_cursor(out_color.rgb, vary_position.xz, fw.xz);
  }
  else if(draw_cursor_circle == 2 && has_terrain_cursor())
  {
    float angle = cursorRotation * 2.0 * PI;
    vec2 topleft = cursor_position.xz;
    topleft.x -= outer_cursor_radius;
    topleft.y -= outer_cursor_radius;
    vec2 texcoord = (vary_position.xz - topleft) / outer_cursor_radius * 0.5 - 0.5;
    vec2 rotatedTexcoord;
    rotatedTexcoord.x = texcoord.x * cos(angle) + texcoord.y * sin(angle) + 0.5;
    rotatedTexcoord.y = texcoord.y * cos(angle) - texcoord.x * sin(angle) + 0.5;
    /*out_color.rgb = mix(out_color.rgb, texture(stampBrush, rotatedTexcoord).rgb
    , 1.0 * (int(length(vary_position.xz - cursor_position.xz) / outer_cursor_radius < 1.0))
    * (1.0 - length(vary_position.xz - cursor_position.xz) / outer_cursor_radius));*/
    out_color.rgb = mix(out_color.rgb, cursor_color.rgb, texture(stamp_brush, rotatedTexcoord).r
    * int(abs(vary_position.x - cursor_position.x) <= outer_cursor_radius
    && abs(vary_position.z - cursor_position.z) <= outer_cursor_radius));
    /*vec2 posRel = vary_position.xz - cursor_position.xz;
    float pos_x = posRel.x * sin(angle) - posRel.y * cos(angle);
    float pos_z = posRel.y * sin(angle) + posRel.x * cos(angle);
    float diff_x = abs(pos_x);
    float diff_z = abs(pos_z);
    float inner_radius = outer_cursor_radius * inner_cursor_ratio;
    float d = length(fw);
    float alpha = 1.0 * (1 - int((diff_x < outer_cursor_radius && diff_z < outer_cursor_radius
    && (outer_cursor_radius - diff_x <= d || outer_cursor_radius - diff_z <= d)) || (diff_x < inner_radius
    && diff_z < inner_radius && (inner_radius - diff_x <= d || inner_radius - diff_z <= d))));
    out_color.rgb = mix(cursor_color.rgb, out_color.rgb, alpha);*/
  }

  if(draw_only_normals != 0)
  {
    out_color.rgb = vec3(vary_normal.z * -1, vary_normal.y, vary_normal.x * -1) * 0.5 + 0.5;
  }

}
