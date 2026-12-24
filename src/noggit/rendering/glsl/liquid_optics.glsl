// This file is part of Noggit3, licensed under GNU General Public License (version 3).
// Both snapshots cover exactly the current viewport, before water and editor overlays.
uniform int water_optics; // 1 refraction, 2 reflection
uniform sampler2D scene_color;

float water_edge_weight(vec2 uv, vec2 size)
{
  vec2 edge = min(uv, 1.0 - uv) * size;
  return smoothstep(1.0, 1.0 + 0.02 * min(size.x, size.y), min(edge.x, edge.y));
}

// Perspective eye distance along the optical axis, in world units.
float water_scene_w(float z)
{
  return -projection[3][2] / max((2.0 * z - 1.0) * projection[2][3] - projection[2][2], 1e-8);
}

vec3 water_refraction(vec4 base, vec3 normal, vec3 view, float pathLength,
                      vec4 clip, vec2 uv, vec2 size)
{
  // Only the ripple relative to the undisturbed surface should move the image.
  // Snell's law, air to water. A flat normal gives the original camera ray.
  vec3 bend = refract(-view, normal, 0.75) - refract(-view, vec3(0, 1, 0), 0.75);
  vec4 ray = projection * vec4(mat3(model_view) * (bend - view), 0.0);
  vec4 end = clip + pathLength * ray;
  if (end.w <= 0.0 || abs(end.z) >= end.w) return base.rgb;
  vec2 offset = (end.xy / end.w * 0.5 + 0.5 - uv) * size;
  float pixels = length(offset);
  if (pixels < 0.01) return base.rgb;
  offset *= min(1.0, 0.012 * size.y / pixels);
  vec2 shifted = uv + offset / size;
  float weight = water_edge_weight(shifted, size) * water_edge_weight(uv, size);
  if (weight <= 0.0) return base.rgb;

  // Check all four taps of the filtered color. Reject sky, foreground objects
  // and dry parts of a pier even when they are farther away than this fragment.
  vec4 depths = textureGather(opaque_depth, shifted, 0);
  if (any(greaterThanEqual(depths, vec4(1.0)))) return base.rgb;
  float nearest = min(min(depths.x, depths.y), min(depths.z, depths.w));
  if (nearest <= gl_FragCoord.z) return base.rgb;
  vec2 dy = 2.0 * model_view[1].xy / (size * vec2(projection[0][0], projection[1][1]));
  float highestRayY = -to_camera.y / clip.w + dot(dy, offset) + abs(dy.x) + abs(dy.y);
  float submerged = -to_camera.y - highestRayY * water_scene_w(nearest);
  weight *= smoothstep(0.0, 0.15, submerged);

  // The framebuffer still blends the undistorted background with (1-alpha).
  // Replace only its refracted contribution, keeping the client's alpha intact.
  vec3 original = texelFetch(scene_color, ivec2(uv * size), 0).rgb;
  vec3 bent = textureLod(scene_color, shifted, 0.0).rgb;
  // Carry extinction with the displaced sample across a submerged wall.
  // Otherwise the old, perfectly straight depth step survives the ripple.
  float path = (water_scene_w(nearest) / clip.w - 1.0) * length(to_camera);
  float alpha = refracted_opacity(base.a, path);
  vec3 delta = (bent - original) * (1.0 - base.a) + (base.rgb - bent) * (alpha - base.a);
  return clamp(base.rgb + weight * delta / base.a, 0.0, 1.0);
}

// Return zero confidence for off-screen, occluded or unresolved reflection rays.
// The material's own highlights then provide the fallback.
vec4 water_reflection(vec4 clip, vec3 reflected, vec2 size)
{
  vec4 ray = projection * vec4(mat3(model_view) * reflected, 0.0);
  float stride = clamp(0.0075 * clip.w, 0.125, 0.75);
  float low = 0.0;
  for (int i = 1; i <= 16; ++i)
  {
    float high = stride * float(i * i);
    vec4 hit = clip + ray * high;
    if (any(greaterThanEqual(abs(hit.xyz), vec3(hit.w)))) break;
    vec2 uv = hit.xy / hit.w * 0.5 + 0.5;
    float z = texelFetch(opaque_depth, ivec2(uv * size), 0).r;
    if (z < 1.0 && hit.z >= (2.0 * z - 1.0) * hit.w)
    {
      // Seek the first crossing and discard depth jumps at object silhouettes.
      for (int j = 0; j < 5; ++j)
      {
        float mid = 0.5 * (low + high);
        vec4 p = clip + ray * mid;
        vec2 st = p.xy / p.w * 0.5 + 0.5;
        float surface = texelFetch(opaque_depth, ivec2(st * size), 0).r;
        if (surface < 1.0 && p.z >= (2.0 * surface - 1.0) * p.w)
        {
          high = mid;
          hit = p;
          uv = st;
          z = surface;
        }
        else low = mid;
      }
      float gap = abs(hit.w - water_scene_w(z));
      float tolerance = clamp(0.02 * hit.w, 0.15, 1.5);
      float weight = water_edge_weight(uv, size) * (1.0 - smoothstep(0.5 * tolerance, tolerance, gap));
      weight *= smoothstep(0.0, 0.1, high * reflected.y);
      // Long rays skip thin shoreline silhouettes between march steps.
      // Fade uncertain hits towards the surface lighting at that range.
      weight *= 1.0 - smoothstep(12.0, 85.0, high);
      return vec4(texelFetch(scene_color, ivec2(uv * size), 0).rgb, weight);
    }
    low = high;
  }
  return vec4(0.0);
}

vec4 apply_water_optics(vec4 base, vec3 normal, float coverage, float pathLength, vec3 view)
{
  if (water_optics == 0 || !has_opaque_depth || projection[2][3] == 0.0 ||
      to_camera.y <= 0.0 || coverage <= 0.0 || base.a <= 0.001) return base;
  ivec2 dimensions = textureSize(opaque_depth, 0);
  if (any(lessThan(dimensions, ivec2(2))) || any(notEqual(textureSize(scene_color, 0), dimensions)))
    return base;
  vec2 size = vec2(dimensions);
  vec2 uv = (gl_FragCoord.xy - opaque_depth_origin) / size;
  if (water_edge_weight(uv, size) <= 0.0) return base;
  vec4 clip = vec4(vec3(uv, gl_FragCoord.z) * 2.0 - 1.0, 1.0) / gl_FragCoord.w;
  float incidence = clamp(dot(view, normal), 0.0, 1.0);
  if (incidence <= 0.0) return base;
  if ((water_optics & 1) != 0 && pathLength > 0.0 && base.a < 1.0)
    base.rgb = water_refraction(base, normal, view, pathLength, clip, uv, size);
  if ((water_optics & 2) != 0)
  {
    // A small change in slope can send adjacent grazing rays to unrelated
    // objects. Filter the reflection direction only, leaving refraction intact.
    normal.xz *= mix(0.25, 1.0, smoothstep(0.08, 0.45, view.y));
    vec3 reflected = reflect(-view, normalize(normal));
    if (reflected.y > 0.0)
    {
      vec4 hit = water_reflection(clip, reflected, size);
      float fresnel = 0.02 + 0.98 * pow(1.0 - incidence, 5.0);
      base.rgb = mix(base.rgb, hit.rgb, hit.a * fresnel * coverage * water_edge_weight(uv, size));
    }
  }
  return base;
}
