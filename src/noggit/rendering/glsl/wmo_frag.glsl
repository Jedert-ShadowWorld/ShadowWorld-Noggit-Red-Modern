// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 410 core

// flags
#define eWMOBatch_ExteriorLit 0x1u
#define eWMOBatch_HasMOCV 0x2u
#define eWMOBatch_Unlit 0x4u
#define eWMOBatch_Unfogged 0x8u
#define eWMOBatch_SIDN 0x20u
#define eWMOBatch_RetailMaterials 0x40u
#define eWMOBatch_NoEnvironment 0x80u
#define eWMOBatch_OutdoorTransition 0x20000u
#define eWMOBatch_TerrainTransition 0x40000u
// Bits 8..16 identify authored zero FileDataIDs, not failed texture loads.
#define eWMOBatch_MissingTextureShift 8u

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

uniform vec3 camera;
uniform sampler2DArray texture_samplers[15];
uniform vec3 ambient_color;
uniform vec3 ambient_horizon_color;
uniform vec3 ambient_ground_color;
uniform float sidn_intensity;
// Preview sampling only; terrain and water use their own shaders.
uniform float preview_texture_lod_bias;
#ifdef MATERIAL_BATCH
flat in int materialId;
#define ambient_color (materialId >= 0 ? records[materialId].color.xyz : ambient_color)
#define ambient_horizon_color (materialId >= 0 ? records[materialId].horizon.xyz : ambient_horizon_color)
#define ambient_ground_color (materialId >= 0 ? records[materialId].ground.xyz : ambient_ground_color)
#endif

in vec3 f_position;
in vec3 f_normal;
in vec2 f_texcoord;
in vec2 f_texcoord_2;
in vec2 f_texcoord_3;
in vec2 f_texcoord_4;
in vec4 f_material_weights;
in vec2 f_env_texcoord;
in vec4 f_vertex_color;
in float f_material_blend_alpha;

flat in uint flags;
flat in uint shader;
flat in uint tex_array0;
flat in uint tex_array1;
flat in uint tex0;
flat in uint tex1;
flat in uint alpha_test_mode;
flat in uint sidn_color;
flat in uvec2 extra_textures[7];

out vec4 out_color;

// A single draw can mix materials and array pages. Take derivatives while
// all lanes are active, before material, optional-slot and sampler branches.
// Each MOTV has its own footprint, even when two layers share the same BLP.
struct WmoUV
{
  vec2 coord;
  vec2 dx;
  vec2 dy;
};

WmoUV wmo_uv(vec2 coord, float scale)
{
  return WmoUV(coord, dFdx(coord) * scale, dFdy(coord) * scale);
}

vec4 get_tex_color(WmoUV uv, uint tex_sampler, int array_index)
{
  vec3 coord = vec3(uv.coord, array_index);
  // GLSL 4.1 requires a dynamically uniform sampler index.
  switch (tex_sampler)
  {
    case 0u: return textureGrad(texture_samplers[0], coord, uv.dx, uv.dy);
    case 1u: return textureGrad(texture_samplers[1], coord, uv.dx, uv.dy);
    case 2u: return textureGrad(texture_samplers[2], coord, uv.dx, uv.dy);
    case 3u: return textureGrad(texture_samplers[3], coord, uv.dx, uv.dy);
    case 4u: return textureGrad(texture_samplers[4], coord, uv.dx, uv.dy);
    case 5u: return textureGrad(texture_samplers[5], coord, uv.dx, uv.dy);
    case 6u: return textureGrad(texture_samplers[6], coord, uv.dx, uv.dy);
    case 7u: return textureGrad(texture_samplers[7], coord, uv.dx, uv.dy);
    case 8u: return textureGrad(texture_samplers[8], coord, uv.dx, uv.dy);
    case 9u: return textureGrad(texture_samplers[9], coord, uv.dx, uv.dy);
    case 10u: return textureGrad(texture_samplers[10], coord, uv.dx, uv.dy);
    case 11u: return textureGrad(texture_samplers[11], coord, uv.dx, uv.dy);
    case 12u: return textureGrad(texture_samplers[12], coord, uv.dx, uv.dy);
    case 13u: return textureGrad(texture_samplers[13], coord, uv.dx, uv.dy);
    case 14u: return textureGrad(texture_samplers[14], coord, uv.dx, uv.dy);
  }
  return vec4(0.0);
}

vec3 unpack_rgb(uint value)
{
    return vec3(
        float((value >> 16u) & 0xFFu),
        float((value >> 8u) & 0xFFu),
        float((value >> 0u) & 0xFFu)
    ) / 255.0;
}

vec4 get_optional_tex_color(WmoUV uv, uint sampler_index, int layer, uint slot, vec4 absent)
{
  if (bool(flags & eWMOBatch_RetailMaterials) &&
      bool(flags & (1u << (eWMOBatch_MissingTextureShift + slot))))
    return absent;
  return get_tex_color(uv, sampler_index, layer);
}

#include "map_lighting.glsl"
#include "dynamic_shadows.glsl"

vec3 apply_lighting(vec3 material, float ambient_visibility)
{
  if (bool(flags & eWMOBatch_Unlit))
    return material;

  bool retail = bool(flags & eWMOBatch_RetailMaterials);
  bool exterior = bool(flags & eWMOBatch_ExteriorLit);
  vec3 normal = normalize(f_normal);
  vec3 vertex_color = bool(flags & eWMOBatch_HasMOCV) ? f_vertex_color.rgb : vec3(0.0);
  float wmoGain = 1.0;
  float outdoors = exterior ? 1.0 : 0.0;
  vec3 illumination = vec3(0.0);

  if (retail && !exterior)
  {
    // MAVG/MAVD already encode directional ambient. Neither this nor baked
    // MOCV lighting should turn with the outdoor sun inside the room.
    float up = clamp(normal.y, -1.0, 1.0);
    vec3 indoor = mix(ambient_horizon_color,
        up >= 0.0 ? ambient_color : ambient_ground_color, abs(up));
    if (bool(flags & eWMOBatch_OutdoorTransition))
      outdoors = clamp(f_vertex_color.a, 0.0, 1.0);
    // Use the shadowed end of the exterior ambient ramp. Authored vertex
    // lighting is independent of both sun exposure and ambient visibility.
    illumination = (0.9 * indoor * ambient_visibility + vertex_color) * (1.0 - outdoors);
    // Fade the MNLD correction out at portals. MPL3 stays independent.
    if (bool(flags & eWMOBatch_HasMOCV))
    {
      // The stronger the baked contribution, the less headroom remains for
      // the same indoor fixture. Do not attenuate independent map lights.
      float baked = clamp(max(max(vertex_color.r, vertex_color.g), vertex_color.b), 0.0, 1.0);
      wmoGain = mix(0.5 * (1.0 - baked), 1.0, outdoors);
    }
  }

  if (!retail || outdoors > 0.0)
  {
    // Terrain stores MCNR normals in (-world.z, world.y, -world.x).
    vec3 light_dir = retail
        ? vec3(-LightDir_FogRate.z, LightDir_FogRate.y, -LightDir_FogRate.x)
        : vec3(-LightDir_FogRate.x, LightDir_FogRate.z, -LightDir_FogRate.y);
    float nDotL = clamp(dot(normal, -normalize(light_dir)), 0.0, 1.0);
    // Legacy interiors retain their single ambient color and shading.
    vec3 ambient = !retail && !exterior ? ambient_color : AmbientColor_FogEnd.xyz;
    illumination += (ambient * ambient_visibility + vertex_color)
        * (0.9 + 0.2 * nDotL) * (retail ? outdoors : 1.0);
    if (outdoors > 0.0 && nDotL > 0.0)
      illumination += DiffuseColor_FogStart.xyz * (outdoors * nDotL * dynamicShadow(f_position, nDotL));
  }

  vec3 localLight = map_point_lighting(f_position, normal, wmoGain);
  return apply_map_lighting(material, material * illumination, localLight, vec3(0.0));
}

vec3 apply_lighting(vec3 material)
{
  return apply_lighting(material, 1.0);
}

#include "fog.glsl"

void main()
{

  float dist_from_camera = distance(camera, f_position);
  bool fog = FogColor_FogOn.w != 0 && !bool(flags & eWMOBatch_Unfogged);

  float uv_scale = exp2(preview_texture_lod_bias);
  WmoUV uv[4] = WmoUV[4](wmo_uv(f_texcoord, uv_scale), wmo_uv(f_texcoord_2, uv_scale),
                          wmo_uv(f_texcoord_3, uv_scale), wmo_uv(f_texcoord_4, uv_scale));
  WmoUV env_uv = wmo_uv(f_env_texcoord, uv_scale);

  bool layered = shader == 23u && bool(flags & eWMOBatch_RetailMaterials);
  vec4 tex = vec4(0.0), tex_2 = vec4(0.0);
  if (!layered)
  {
    tex = get_tex_color(uv[0], tex_array0, int(tex0));
    // An authored zero secondary FDID binds transparent black. Primary
    // diffuse and failed nonzero references retain their diagnostics.
    tex_2 = get_optional_tex_color(uv[1], tex_array1, int(tex1), 1u, vec4(0.0));
    if (bool(flags & eWMOBatch_RetailMaterials) && bool(flags & eWMOBatch_NoEnvironment) &&
        (shader == 3u || shader == 5u || shader == 12u))
      tex_2 = vec4(0.0);
  }

  float alpha_test = !bool(alpha_test_mode) ? -1.f : (alpha_test_mode < 2 ? 0.878431372 : 0.003921568);

  if (!bool(flags & eWMOBatch_RetailMaterials) && tex.a < alpha_test)
  {
    discard;
  }

  vec4 vertex_color = vec4(0., 0., 0., 1.f);
  vec3 light_color = vec3(1.);

  if(bool(flags & eWMOBatch_HasMOCV))
  {
    vertex_color = f_vertex_color;
  }


  // see: https://github.com/Deamon87/WebWowViewerCpp/blob/master/wowViewerLib/src/glsl/wmoShader.glsl
  float blend_alpha = bool(flags & eWMOBatch_RetailMaterials) ? f_material_blend_alpha : vertex_color.a;
  if(shader == 3) // Env
  {
    vec3 env = tex_2.rgb * (bool(flags & eWMOBatch_RetailMaterials) ? vec3(tex.a) : tex.rgb);
    out_color = vec4(apply_lighting(tex.rgb) + env, 1.);
  }
  else if(shader == 5) // EnvMetal
  {
    vec3 env = tex_2.rgb * tex.rgb * tex.a;
    out_color = vec4(apply_lighting(tex.rgb) + env, 1.);
  }
  else if(shader == 6) // TwoLayerDiffuse
  {
    vec3 layer2 = mix(tex.rgb, tex_2.rgb, tex_2.a);
    out_color = vec4(apply_lighting(mix(layer2, tex.rgb, blend_alpha)), 1.);
  }
  else if (shader == 7 && bool(flags & eWMOBatch_RetailMaterials))
  {
    vec4 environment = bool(flags & eWMOBatch_NoEnvironment) ? vec4(0.0) :
        get_optional_tex_color(env_uv, extra_textures[0].x, int(extra_textures[0].y), 2u, vec4(0.0));
    vec4 mixed = mix(tex, tex_2, 1.0 - blend_alpha);
    out_color = vec4(apply_lighting(mixed.rgb) + mixed.rgb * mixed.a * environment.rgb, 1.0);
  }
  else if (bool(flags & eWMOBatch_RetailMaterials) &&
      (shader == 8u || shader == 11u || shader == 12u || shader == 15u ||
       shader == 17u || shader == 18u || shader == 19u || shader == 20u))
  {
    vec4 third = get_tex_color(uv[2], extra_textures[0].x, int(extra_textures[0].y));
    if (shader == 12u)
      third = get_optional_tex_color(uv[2], extra_textures[0].x, int(extra_textures[0].y), 2u, vec4(0.0));
    vec3 diffuse = tex.rgb;
    vec3 emission = vec3(0.0);
    if (shader == 8u) diffuse = mix(tex_2.rgb, tex.rgb, blend_alpha);
    else if (shader == 11u)
      diffuse = mix(mix(tex.rgb * tex_2.rgb * 2.0, third.rgb, clamp(third.a * blend_alpha, 0.0, 1.0)), tex.rgb, tex.a);
    else if (shader == 12u)
      emission = tex.rgb * tex.a * tex_2.rgb + third.rgb * third.a * blend_alpha;
    else if (shader == 15u)
    {
      diffuse = mix(tex_2.rgb * (1.0 - tex_2.a), tex.rgb, blend_alpha);
      emission = tex_2.rgb * tex_2.a * (1.0 - blend_alpha);
    }
    else if (shader == 17u)
      diffuse = mix(tex.rgb * tex_2.rgb * 2.0 + third.rgb * clamp(third.a * blend_alpha, 0.0, 1.0), tex.rgb, tex.a);
    else if (shader == 18u)
      diffuse = mix(mix(tex.rgb, tex_2.rgb, tex_2.a), tex.rgb, blend_alpha) * third.rgb * 2.0;
    else if (shader == 19u) diffuse = mix(tex.rgb, tex.rgb * tex_2.rgb * 2.0, blend_alpha);
    else if (shader == 20u)
      diffuse = mix(mix(tex.rgb, tex_2.rgb, tex_2.a), tex.rgb, third.a) * third.rgb * 2.0;
    out_color = vec4(apply_lighting(diffuse) + emission, shader == 17u ? 1.0 : tex.a);
  }
  else if (shader == 9 && bool(flags & eWMOBatch_RetailMaterials))
  {
    // DiffuseEmissive: the second texture emits light independently of the sun.
    out_color = vec4(apply_lighting(tex.rgb) + tex_2.rgb * tex_2.a * blend_alpha, tex.a);
  }
  else if (shader == 13 && bool(flags & eWMOBatch_RetailMaterials))
  {
    // TwoLayerDiffuseOpaque uses the material-blend stream, not lighting alpha
    // or either texture's alpha (the same stream as the other two-layer modes).
    out_color = vec4(apply_lighting(mix(tex_2.rgb, tex.rgb, blend_alpha)), 1.0);
  }
  else if (layered)
  {
    // MOMT 23: environment, four diffuse layers, then four height/normal maps.
    // MOC2 is decoded from BGRA into RGBA on load; RGB are the first three weights.
    vec4 layers[4];
    layers[0] = get_tex_color(uv[0], tex_array1, int(tex1));
    for (int i = 1; i < 4; ++i)
      layers[i] = get_tex_color(uv[i], extra_textures[i - 1].x, int(extra_textures[i - 1].y));
    vec4 weights = vec4(clamp(f_material_weights.rgb, 0.0, 1.0),
        1.0 - clamp(dot(f_material_weights.rgb, vec3(1.0)), 0.0, 1.0));
    // MOC2 can reference empty diffuse slots on a single-layer material.
    // Exclude their weights before height blending. If none of the painted
    // layers exist, retain the first authored layer, including its gloss.
    uint missing = (flags >> (eWMOBatch_MissingTextureShift + 1u)) & 15u;
    if (missing != 0u && missing != 15u)
    {
      int first = -1;
      for (int i = 0; i < 4; ++i)
      {
        if ((missing & (1u << uint(i))) != 0u) weights[i] = 0.0;
        else if (first < 0) first = i;
      }
      float coverage = dot(weights, vec4(1.0));
      if (coverage > 0.0) weights /= coverage;
      else weights[first] = 1.0;
    }
    vec4 heights;
    for (int i = 0; i < 4; ++i)
      heights[i] = max(get_optional_tex_color(uv[i], extra_textures[i + 3].x,
          int(extra_textures[i + 3].y), uint(i + 5), vec4(0.0, 0.0, 0.0, 1.0)).a, 0.004);
    vec4 weighted = weights * heights;
    float peak = max(max(weighted.x, weighted.y), max(weighted.z, weighted.w));
    weighted *= 1.0 - clamp(vec4(peak) - weighted, 0.0, 1.0);
    weighted /= max(dot(weighted, vec4(1.0)), 0.000001);
    vec4 mixed = layers[0] * weighted.x + layers[1] * weighted.y + layers[2] * weighted.z + layers[3] * weighted.w;
    vec3 environment = bool(flags & eWMOBatch_NoEnvironment) ? vec3(0.0) :
        get_optional_tex_color(env_uv, tex_array0, int(tex0), 0u, vec4(0.0)).rgb;
    // Preview approximation: treat MOC2 alpha as ambient occlusion, preserving
    // direct light, authored vertex lighting, emission and unlit materials.
    float ambient_visibility = 1.0 - clamp(f_material_weights.a, 0.0, 1.0);
    out_color = vec4(apply_lighting(mixed.rgb, ambient_visibility) + mixed.rgb * mixed.a * environment, alpha_test_mode == 0u ? 1.0 : mixed.a);
  }
  else if (shader == 21 && bool(flags & eWMOBatch_RetailMaterials))
  {
    // Retail LOD materials store diffuse in texture 1; texture 2 is a light map.
    out_color = vec4(apply_lighting(tex.rgb), 1.);
  }
  else if (shader == 21 || shader == 23)
  {
    out_color = vec4(apply_lighting(tex_2.rgb), 1.);
  }
  else // default shader, used for shader 0,1,2,4 (Diffuse, Specular, Metal, Opaque)
  {
    out_color = vec4(apply_lighting(tex.rgb), 1.);
  }

  // MOMT opaque variants have fixed opacity; other supported variants retain
  // texture alpha for the material's blend state. Shader 23 uses its mixed alpha.
  if (bool(flags & eWMOBatch_TerrainTransition))
  {
    // Exterior MOMT 16 uses the material MOCV, independent of vertex lighting
    // and diffuse alpha. Completely uncovered fragments must leave ADT depth.
    out_color.a = clamp(f_material_blend_alpha, 0.0, 1.0);
    if (out_color.a <= 0.0) discard;
  }
  else if (bool(flags & eWMOBatch_RetailMaterials) && shader != 23u)
    out_color.a = shader == 3u || shader == 4u || shader == 5u || shader == 13u || shader == 17u ? 1.0 : tex.a;

  if (bool(flags & eWMOBatch_SIDN))
  {
    vec3 sidn_rgb = unpack_rgb(sidn_color);
    out_color.rgb = clamp(out_color.rgb + sidn_rgb * sidn_intensity, 0.0, 1.0);
  }

  // Exterior haze reaches indoor transition vertices in proportion to
  // their outdoor exposure. Fully enclosed groups have no outdoor path.
  float exposure = 1.0;
  if (bool(flags & eWMOBatch_RetailMaterials) && !bool(flags & eWMOBatch_ExteriorLit))
    exposure = bool(flags & eWMOBatch_OutdoorTransition) ? clamp(f_vertex_color.a, 0.0, 1.0) : 0.0;
  if (fog && exposure > 0.0)
  {
    // Both endpoints are world distances, including in the preview UBO.
    vec4 haze = sampleFog(dist_from_camera, f_position - fogEye());

    out_color.rgb = mix(out_color.rgb, haze.rgb, haze.a * exposure);
  }

  if(out_color.a < alpha_test)
  {
    discard;
  }
}
