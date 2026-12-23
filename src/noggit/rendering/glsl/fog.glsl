// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#if defined(FX_VERTEX) || defined(HORIZON_VERTEX)
layout(std140) uniform lighting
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
};
#endif
#ifdef FX_VERTEX
uniform int fx_blend;
out vec4 fx_fog;
#endif

vec3 fogEye()
{
  return vec3(FogGround.w, FogFar_CameraY.w, FogGroundFar.w);
}

// DB2 order is constant through cubic.
float fogCurve(vec4 c, float x)
{
  return clamp(c.x + x * (c.y + x * (c.z + x * c.w)), 0.0, 1.0);
}

// rgb = fog tint, a = obscured fraction. Ray points from eye to surface in world units.
vec4 sampleFog(float dist, vec3 ray)
{
  vec4 legacy = vec4(0.0);
  if (FogRange_Weight.w < 1.0)
  {
    float end = max(AmbientColor_FogEnd.w, 0.0);
    float span = max(end - max(DiffuseColor_FogStart.w, 0.0), 0.001);
    float visible = clamp((end - dist) / span, 0.0, 1.0);
    legacy = vec4(FogColor_FogOn.rgb, 1.0 - pow(visible, max(LightDir_FogRate.w, 0.001)));
    if (FogRange_Weight.w <= 0.0) return legacy;
  }

  // The height plane selects a second atmosphere above FogHeight. A high
  // eye must not pull the low layer off the valley floor or water surface.
  float altitude = FogFar_CameraY.w + ray.y - FogDensity_Height.z;
  float h = clamp(altitude * FogDensity_Height.w, 0.0, 1.0);
  float upper = 1.0 - fogCurve(FogHeightCurve, 1.0 - h);

  float depth = dist;
  if (FogParams.y > 0.0 && ray.y != 0.0)
  {
    float z = max(abs(ray.y) - FogParams.y, 0.0);
    depth = sqrt(dot(ray.xz, ray.xz) + z*z);
  }

  // Distances of an authored density curve do not bound exponential fog.
  // Interpolate transmittance rather than adding the two densities.
  float path = max(depth - FogParams.w, 0.0);
  vec2 visibility = exp(-0.0005 * path * max(FogDensity_Height.xy, vec2(0.0)));
  float opacity = 1.0 - mix(visibility.x, visibility.y, upper);
  if (FogSunDir_Weight.w > 0.0 && FogRange_Weight.y > FogRange_Weight.x)
  {
    float t = clamp((depth - FogRange_Weight.x) / (FogRange_Weight.y - FogRange_Weight.x), 0.0, 1.0);
    float authored = mix(fogCurve(FogMainCurve, t), fogCurve(FogDensityCurve, t), upper);
    opacity = mix(opacity, authored, FogSunDir_Weight.w);
  }

  // FogStartOffset delays the color transition, independently of visibility.
  float t = FogRange_Weight.z > 0.0 ? clamp((dist - FogParams.x) / FogRange_Weight.z, 0.0, 1.0) : 0.0;
  vec3 low = mix(FogColor_FogOn.rgb, FogFar_CameraY.rgb, t*t*t);
  vec3 high = mix(FogGround.rgb, FogGroundFar.rgb, t);
  vec3 tint = mix(low, high, upper);
  if (FogSun.w > 0.0 && FogParams.z < 1.0 && dist > 0.0)
  {
    float alignment = dot(ray, FogSunDir_Weight.xyz) / dist;
    float cone = clamp((alignment - FogParams.z) / (1.0 - FogParams.z), 0.0, 1.0);
    tint = mix(tint, FogSun.rgb, clamp(FogSun.w * cone*cone*cone, 0.0, 1.0));
  }
  return mix(legacy, vec4(tint, opacity), FogRange_Weight.w);
}

#ifdef FX_VERTEX
// Evaluate at the corners of the billboard or ribbon, before overdraw.
// Fade additive and multiplicative blends towards their neutral source.
vec4 effectFog(vec3 pos)
{
  if (FogColor_FogOn.w == 0.0 || FogRange_Weight.w == 0.0) return vec4(0.0);
  vec3 ray = pos - fogEye();
  vec4 fog = sampleFog(length(ray), ray);
  if (fx_blend == 3 || fx_blend == 4) fog.rgb = vec3(0.0);
  if (fx_blend == 5) fog.rgb = vec3(1.0);
  if (fx_blend == 6) fog.rgb = vec3(0.5);
  return fog;
}
#endif
