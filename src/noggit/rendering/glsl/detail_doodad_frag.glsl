// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 330 core

in vec2 f_uv;
in vec4 f_color;
in vec3 f_normal;
in float camera_dist;
in vec3 world_position;

out vec4 out_color;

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

// Prefix of the terrain overlay UBO. Toggling baked shadows reuses the VAO.
layout (std140) uniform overlay_params
{
    int draw_shadows;
};

uniform sampler2DArray tex;
uniform int tex_index;
uniform float fade_dist;
uniform bool retail_materials;
uniform int alpha_to_coverage;
uniform int detail_blend;

#include "fog.glsl"
#include "map_lighting.glsl"
#include "dynamic_shadows.glsl"

void main()
{
  vec4 t = texture(tex, vec3(f_uv, tex_index));

  // the client is fully opaque up to 0.85 * groundEffectDist, then ramps to zero
  float fade = clamp((fade_dist - camera_dist) / max(0.15 * fade_dist, 0.0001), 0.0, 1.0);
  float alpha = t.a * fade;
  const float cutoff = 128.0 / 255.0;
  float coverage = 1.0;
  if (detail_blend == 2 || detail_blend == 4)
  {
    // M2 Alpha and Add use the opacity map once, via GL_SRC_ALPHA.
    if (alpha <= 0.0) discard;
    coverage = alpha;
  }
  else if (alpha_to_coverage != 0)
  {
    float width = max(fwidth(alpha), 1.0 / 255.0);
    if (alpha <= 0.0) discard;
    if (alpha < 1.0)
      coverage = clamp((alpha - cutoff) / width + 0.5, 0.0, 1.0);
    if (coverage <= 0.0) discard;
  }
  else if (alpha < cutoff) discard;

  // The facet normal is already in world space. Retail uses the same
  // MCNR-to-world light conversion for ground cover, M2 and WMO.
  vec4 color = vec4(t.rgb * f_color.rgb, coverage);
  vec3 normal = normalize(f_normal);
  vec3 light_dir = retail_materials
      ? vec3(-LightDir_FogRate.z, LightDir_FogRate.y, -LightDir_FogRate.x)
      : vec3(-LightDir_FogRate.x, LightDir_FogRate.z, -LightDir_FogRate.y);
  float nDotL = clamp(dot(normal, -normalize(light_dir)), 0.0, 1.0);

  vec3 ambientColor = AmbientColor_FogEnd.xyz;
  vec3 skyColor = (ambientColor * 1.10000002);
  vec3 groundColor = (ambientColor * 0.699999988);
  vec3 currColor = mix(groundColor, skyColor, 0.5 + (0.5 * nDotL));
  vec3 lDiffuse = DiffuseColor_FogStart.xyz * nDotL;

  float bakedVisibility = draw_shadows != 0 ? 1.0 - f_color.a : 1.0;
  float sunVisibility = min(bakedVisibility, dynamicShadow(world_position, nDotL));
  vec3 worldDiffuse = color.rgb * (currColor + lDiffuse * sunVisibility);
  vec3 localLight = retail_materials ? map_point_lighting(world_position, normal) : vec3(0.0);
  color.rgb = apply_map_lighting(color.rgb, worldDiffuse, localLight, vec3(0.0));

  if (FogColor_FogOn.w != 0)
  {
    // Both endpoints are world distances, including in the preview UBO.
    vec4 haze = sampleFog(camera_dist, world_position - fogEye());

    color.rgb = mix(color.rgb, detail_blend == 4 ? vec3(0.0) : haze.rgb, haze.a);
  }

  out_color = color;
}
