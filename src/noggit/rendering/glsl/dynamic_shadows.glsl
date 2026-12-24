// This file is part of Noggit3, licensed under GNU General Public License (version 3).

// Preview and export shader variants need no depth sampler. In the terrain
// fallback this file is included in the vertex stage to stay within 16 FS units.
#if defined(NOGGIT_DYNAMIC_SHADOWS) || defined(NOGGIT_VERTEX_SHADOWS)
uniform sampler2DShadow dynamic_shadow_map;
uniform mat4 dynamic_shadow_matrix; // World space to orthographic light clip space.
uniform vec4 dynamic_shadow_params; // Enabled, inverse size, texel/depth span, strength.

float dynamicShadow(vec3 worldPosition, float nDotL)
{
  if (dynamic_shadow_params.x == 0.0) return 1.0;

  vec3 clip = (dynamic_shadow_matrix * vec4(worldPosition, 1.0)).xyz;
  float edge = max(max(abs(clip.x), abs(clip.y)), abs(clip.z));
  if (edge >= 1.0) return 1.0;

  vec3 coord = clip * 0.5 + 0.5;
  // Slope bias in light-space texels. Bound the displacement at grazing angles
  // to keep shadows attached at the foot of a wall.
  float slope = sqrt(max(1.0 - nDotL * nDotL, 0.0)) / max(nDotL, 0.2);
  coord.z -= dynamic_shadow_params.z * (0.25 + min(1.4 * slope, 3.0));

  // The comparison sampler linearly filters each tap. Explicit LOD also works
  // at silhouette discontinuities where neighbouring fragments skipped lookup.
  vec2 stepUV = vec2(0.5, -0.5) * dynamic_shadow_params.y;
  float light = 0.25 * (
      textureLod(dynamic_shadow_map, coord + vec3(stepUV.xx, 0.0), 0.0) +
      textureLod(dynamic_shadow_map, coord + vec3(stepUV.xy, 0.0), 0.0) +
      textureLod(dynamic_shadow_map, coord + vec3(stepUV.yx, 0.0), 0.0) +
      textureLod(dynamic_shadow_map, coord + vec3(stepUV.yy, 0.0), 0.0));
  // PCF averages linear light coverage. Receivers multiply gamma-encoded
  // direct light, so convert transmission once, after filtering and fading.
  float blocked = dynamic_shadow_params.w * (1.0 - light) * (1.0 - smoothstep(0.90, 1.0, edge));
  return sqrt(max(1.0 - blocked, 0.0));
}
#else
float dynamicShadow(vec3 worldPosition, float nDotL) { return 1.0; }
#endif
