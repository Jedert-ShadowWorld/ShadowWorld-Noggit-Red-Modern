// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#ifdef STORAGE_LIGHTS
layout(std430, binding = 7) readonly buffer MapLightData { vec4 lightData[]; };
#endif
vec3 map_point_lighting(vec3 position, vec3 normal, float wmoGain)
{
  vec3 light = vec3(0.0);
  vec2 uv = (gl_FragCoord.xy - MapLightViewport.xy) * MapLightViewport.zw;
  ivec2 tile = clamp(ivec2(uv * vec2(7, 4)), ivec2(0), ivec2(6, 3));
  int cell = tile.y * 7 + tile.x;
  ivec2 range = MapLightRanges[cell].xy;
#ifdef STORAGE_LIGHTS
  if (range.y == 0) return light;
  int slice = int(min(3.0 * inversesqrt(gl_FragCoord.w), 191.0));
  range = ivec2(lightData[cell * 192 + slice].xy);
#endif
  for (int slot = 0; slot < range.y; ++slot)
  {
    int link = range.x + slot;
#ifdef STORAGE_LIGHTS
    int i = int(lightData[link / 4][link % 4]);
    vec4 emitter = lightData[i];
#else
    vec4 emitter = MapLightPosition_Outer[link];
#endif
    vec3 offset = emitter.xyz - position;
    float distance_squared = dot(offset, offset);
    if (distance_squared > 0.0 && distance_squared < emitter.w * emitter.w)
    {
#ifdef STORAGE_LIGHTS
      vec4 color_inner = lightData[i + 1];
#else
      vec4 color_inner = MapLightColor_Inner[link];
#endif
      float distance_to_light = sqrt(distance_squared);
      float gain = emitter.w < 0.0 ? wmoGain : 1.0;
      emitter.w = abs(emitter.w);
      float angular = 1.0;
      if (color_inner.w < 0.0)
      {
        int meta = int(-1.0 - color_inner.w);
#ifdef STORAGE_LIGHTS
        vec4 cone = lightData[meta];
        vec4 outer = lightData[meta + 1];
        vec4 shape = lightData[meta + 2];
#else
        vec4 cone = MapLightPosition_Outer[meta];
        vec4 outer = MapLightColor_Inner[meta];
        vec4 shape = MapLightPosition_Outer[meta + 1];
#endif
        color_inner.w = shape.x;
        if (shape.y >= 0.0 && shape.z > shape.y)
          color_inner.rgb = mix(color_inner.rgb, outer.rgb, clamp((distance_to_light - shape.y) / (shape.z - shape.y), 0.0, 1.0));
        if (outer.w > cone.w)
        {
          float cosine = clamp(-dot(cone.xyz, offset) / distance_to_light, -1.0, 1.0);
          float t = clamp((cosine - cone.w) / (outer.w - cone.w), 0.0, 1.0);
          angular = pow(t, max(shape.w, 1.0));
          if (shape.y < 0.0)
          {
            // Radius on the projection plane in units of the outer cone.
            float radius = sqrt(max(1.0 - cosine*cosine, 0.0) / max(1.0 - cone.w*cone.w, 0.00001))
                         * max(cone.w, 0.0) / max(cosine, 0.00001);
            float mask = mix(outer.r, outer.g, smoothstep(0.35, 0.79, radius));
            angular *= mix(mask, outer.b, smoothstep(0.79, 1.06, radius));
          }
        }
      }
      float attenuation = clamp((emitter.w - distance_to_light) / max(emitter.w - color_inner.w, 0.0001), 0.0, 1.0);
      // The upload contains RGB * intensity. Convert each attenuated source
      // to energy before accumulation. Lambert's cosine belongs outside the square.
      vec3 attenuated = color_inner.rgb * (attenuation * angular * gain);
      light += attenuated * attenuated * max(dot(normal, offset) / distance_to_light, 0.0);
    }
  }
  return light;
}

vec3 map_point_lighting(vec3 position, vec3 normal)
{
  return map_point_lighting(position, normal, 1.0);
}

// Exterior/vertex diffuse and albedo are gamma encoded. Combine the diffuse
// terms in linear space, keeping specular and self illumination independent.
vec3 apply_map_lighting(vec3 material, vec3 worldDiffuse, vec3 localEnergy, vec3 emission)
{
  vec3 baseLight = clamp(worldDiffuse + emission, 0.0, 1.0);
  if (all(equal(localEnergy, vec3(0.0)))) return baseLight;

  vec3 lit = sqrt(worldDiffuse * worldDiffuse + material * material * localEnergy);
  vec3 added = max(lit - worldDiffuse, vec3(0.0));
  // Compress only the local increment near the LDR ceiling.
  vec3 knee = 0.5 * (1.0 - baseLight);
  vec3 excess = max(added - knee, vec3(0.0));
  return baseLight + min(added, knee) + knee * excess / (knee + excess + 1e-6);
}
