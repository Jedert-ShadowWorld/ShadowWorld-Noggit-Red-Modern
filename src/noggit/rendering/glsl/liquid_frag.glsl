// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 410 core

const uint RETAIL_ATMOSPHERE_FLAG = 8u;

layout (std140) uniform matrices
{
  mat4 model_view;
  mat4 projection;
};

uniform sampler2D opaque_depth;
uniform bool has_opaque_depth;
uniform vec2 opaque_depth_origin;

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
};

uniform float animtime;
uniform sampler2DArray texture_samplers[6];

in float depth_;
in vec2 tex_coord_;
in float dist_from_camera_;
in vec3 to_camera;
in vec2 surface_uv;
uniform int liquid_material;
uniform int liquid_kind;
uniform int liquid_id;
uniform int use_transform;
uniform int liquid_debug;
uniform vec2 liquid_anim;
uniform int liquid_counts[6];
// Colors, depth darkening, then Float[0..15] from the active LiquidType.
uniform vec4 liquid_values[8];

out vec4 out_color;

vec4 get_tex_color(vec2 tex_coord, uint tex_sampler, int array_index)
{
  if (tex_sampler == 0)
  {
    return texture(texture_samplers[0], vec3(tex_coord, array_index)).rgba;
  }
  else if (tex_sampler == 1)
  {
    return texture(texture_samplers[1], vec3(tex_coord, array_index)).rgba;
  }
  else if (tex_sampler == 2)
  {
    return texture(texture_samplers[2], vec3(tex_coord, array_index)).rgba;
  }
  else if (tex_sampler == 3)
  {
    return texture(texture_samplers[3], vec3(tex_coord, array_index)).rgba;
  }
  else if (tex_sampler == 4)
  {
    return texture(texture_samplers[4], vec3(tex_coord, array_index)).rgba;
  }
  else if (tex_sampler == 5)
  {
    return texture(texture_samplers[5], vec3(tex_coord, array_index)).rgba;
  }
  return vec4(0);
}

vec2 rot2(vec2 p, float degree)
{
  float a = radians(degree);
  return mat2(cos(a), -sin(a), sin(a), cos(a))*p;
}

vec4 sample_layer(int layer, vec2 uv)
{
  int count = liquid_counts[layer];
  if (count < 1) return vec4(0.0);
  int frame = int(floor(animtime / 60.0)) % count;
  return get_tex_color(uv, uint(layer), frame);
}

vec2 flowing_uv(vec2 uv, vec3 params)
{
  return rot2(uv * params.x, params.y) + vec2(animtime * 0.001 * params.z, 0.0);
}

struct WaterColumn
{
  float coverage;
  float pathLength;
  float incidence;
};

// Keep normalized MH2O/MLIQ depth distinct from the world-space path through
// the water. Preserve authored values if no depth snapshot is available.
WaterColumn water_column()
{
  WaterColumn fallback = WaterColumn(1.0, 0.0, 1.0);
  if (!has_opaque_depth || to_camera.y <= 0.0) return fallback;
  ivec2 pixel = ivec2(floor(gl_FragCoord.xy - opaque_depth_origin));
  if (any(lessThan(pixel, ivec2(0))) || any(greaterThanEqual(pixel, textureSize(opaque_depth, 0))))
    return fallback;
  float scene = texelFetch(opaque_depth, pixel, 0).r;
  if (scene >= 1.0)
  {
    // At the streamed edge the depth buffer can contain the sky. Open
    // ocean continues past it; exposing the sky here creates a bright seam.
    if (liquid_kind == 5 && liquid_values[3].x > 0.0 && liquid_values[3].w > 0.0)
      return WaterColumn(1.0, 0.0, -1.0);
    return fallback;
  }

  // Subtract in window space before unprojecting to retain near-shore precision.
  // deltaViewZ = deltaNDC * waterClipW / (sceneNDC * P[2][3] - P[2][2]).
  // For perspective rays, the vertical component is to_camera.y / waterClipW.
  float denom = (2.0 * scene - 1.0) * projection[2][3] - projection[2][2];
  if (denom <= 0.0) return fallback;
  bool ortho = projection[2][3] == 0.0;
  float distanceToSurface = ortho ? 1.0 : length(to_camera);
  float incidence = ortho ? abs(model_view[1][2]) : to_camera.y / max(distanceToSurface, 0.001);
  float pathLength = 2.0 * max(scene - gl_FragCoord.z, 0.0) * distanceToSurface / denom;
  // Refine sub-cell intersections in the last vertical yard. A nearly
  // horizontal ray can hit a remote object unrelated to the local shore.
  float coverage = mix(1.0, smoothstep(0.0, 1.0, pathLength * incidence),
                       smoothstep(0.025, 0.12, incidence));
  return WaterColumn(coverage, pathLength, incidence);
}

// The depth byte already spans the shallow/deep profile. MaxDarkenDepth
// applies only to the independently reconstructed distance, in yards.
float water_depth(float authored, WaterColumn column)
{
  float limit = liquid_values[3].x;
  if (limit > 0.0)
  {
    if (column.incidence < 0.0) return 1.0;
    float travel = column.pathLength / limit;
    float extinction = clamp(liquid_values[3].w, 0.0, 1.0);
    // Approximate extinction over successive depth intervals. Retain the
    // normalized floor under the pier instead of cutting it off at limit.
    if (liquid_kind == 5 && extinction > 0.0 && travel > 0.0)
      return max(authored, 1.0 - pow(1.0 - extinction, travel));
    return max(authored, min(travel, 1.0));
  }

  // River and WMO profiles commonly omit an absolute darkening distance.
  // Approximate transmission along the ray by projecting the normalized
  // vertical transmission. Avoid extrapolating at a grazing angle.
  if (column.pathLength <= 0.0) return authored;
  float projected = 1.0 - pow(1.0 - authored, 1.0 / max(column.incidence, 0.025));
  return mix(authored, projected, smoothstep(0.025, 0.12, column.incidence));
}

// A lit floor is seen through the water twice. For an outdoor river without
// a darkening distance, approximate its vertical transmission from the two
// LightParams endpoints. Project that transmission along the incoming light
// and outgoing eye rays. The diffuse sky has a mean secant of two, so use
// that for low sun rather than allowing an infinite path at the horizon.
vec4 river_column(vec4 water, float authored, WaterColumn column, vec3 sun)
{
  if (column.pathLength <= 0.0 || RiverColorDark.a <= RiverColorLight.a) return water;
  float verticalAlpha = mix(RiverColorLight.a, RiverColorDark.a, authored);
  float path = 1.0 / max(column.incidence, 0.025) + 1.0 / max(sun.y, 0.5);
  float opacity = 1.0 - pow(clamp(1.0 - verticalAlpha, 0.0, 1.0), path);
  // Keep the existing sub-cell bank and grazing fallback. No floor means
  // no extra absorption. Never exceed the active profile's deep opacity.
  float weight = smoothstep(0.025, 0.12, column.incidence)
               * smoothstep(0.0, 1.0, column.pathLength * column.incidence);
  water.a = mix(water.a, clamp(opacity, water.a, RiverColorDark.a), weight);
  // The return ray already selected the tint above. Include the same
  // incoming leg as for transmission, bounded by the two client colours.
  float tint = 1.0 - pow(1.0 - authored, path);
  water.rgb = mix(water.rgb, mix(RiverColorLight.rgb, RiverColorDark.rgb, tint), weight);

  // Tint scattered light with the local illuminant, retaining the brightness
  // already authored into RiverCloseColor and RiverFarColor. Neutral light
  // leaves the profile untouched and the correction fades out in darkness.
  vec3 illumination = AmbientColor_FogEnd.rgb + DiffuseColor_FogStart.rgb * max(sun.y, 0.0);
  float intensity = dot(illumination, vec3(0.2126, 0.7152, 0.0722));
  vec3 chroma = (illumination - intensity) / max(1.0, intensity);
  water.rgb *= 1.0 + chroma * (water.a * weight);
  // The return ray and the light reaching the floor both lose energy.
  // Attenuate only the submerged colour, leaving banks, glints and the
  // client opacity untouched. Retain a quarter of the tint in darkness.
  if (liquid_counts[0] > 1 && liquid_counts[2] > 0)
  {
    float absorption = 0.5 * (1.0 - clamp(intensity, 0.0, 1.0)) * weight * water.a;
    water.rgb *= (1.0 - absorption) * (1.0 - absorption);
  }
  return water;
}

// Estimate the distance to the intersection line on the water plane.
// The screen gradient alone would make the strip change with zoom and tilt.
float shore_foam(WaterColumn column, vec2 waterUV, float repeats)
{
  if (liquid_counts[3] < 1) return 0.0;
  float height = column.pathLength * max(column.incidence, 0.0);
  vec2 dx = dFdx(to_camera.xz), dy = dFdy(to_camera.xz);
  vec2 gradient = dFdx(height) * dy - dFdy(height) * dx;
  float area = abs(dx.x * dy.y - dx.y * dy.x);
  float slope = area > 1e-8 ? length(gradient) / area : 0.0;
  // Flat shallows and level pool floors have no breaking wave. Limit the
  // band both vertically at walls and horizontally over gently sloping sand.
  float band = clamp(slope * 1.75, 0.025, 0.35);
  float t = smoothstep(0.0, band, height);
  float edge = 4.0 * t * (1.0 - t) * smoothstep(0.015, 0.10, slope);
  edge *= smoothstep(0.025, 0.12, column.incidence);
  vec2 foamUV = waterUV * max(1.0, repeats) * 2.0;
  // Compute derivatives before the divergent return. Most fragments are
  // outside the contact band and need no foam texture fetch.
  vec2 du = dFdx(foamUV), dv = dFdy(foamUV);
  if (edge <= 0.0) return 0.0;
  int frame = int(floor(animtime / 60.0)) % liquid_counts[3];
  float mask = textureGrad(texture_samplers[3], vec3(foamUV, frame), du, dv).r;
  return edge * mask * 0.32;
}

// Array layers are discrete. Interpolate the painted crests across the
// 60 ms animation steps, including the wrap from the last frame to the first.
vec4 water_crests(vec2 uv, float facing)
{
  int count = liquid_counts[0];
  if (count < 1) return vec4(0.0);
  float overhead = smoothstep(0.42, 0.90, facing);
  // Screen-space derivatives already filter the projected footprint. Fade
  // out the additional horizon blur as soon as the waves become resolvable.
  bool outdoorOcean = liquid_kind == 5 && use_transform == 0;
  float resolved = smoothstep(0.10, 0.75, facing);
  float bias = liquid_kind == 5 ? (outdoorOcean ? 1.25 * (1.0 - resolved)
                                              : mix(2.5, 1.2, overhead)) : 0.0;
  float phase = animtime / 60.0;
  int frame = int(floor(phase)) % count;
  vec4 crest = texture(texture_samplers[0], vec3(uv, frame), bias);
  if (count > 1)
  {
    vec4 following = texture(texture_samplers[0], vec3(uv, (frame + 1) % count), bias);
    crest = mix(crest, following, fract(phase));
  }
  if (liquid_kind == 5)
  {
    // Keep the map's mean light and alpha. Blurring the whole frame alone
    // turns its bright texels into large moving patches in shallow water.
    // Sample the coarsest available mip of a fixed frame for a stable baseline.
    ivec2 size = textureSize(texture_samplers[0], 0).xy;
    float lastMip = floor(log2(float(max(size.x, size.y))));
    vec4 mean = textureLod(texture_samplers[0], vec3(uv, 0), lastMip);
    float detail = outdoorOcean ? mix(0.25, 0.55, resolved) : mix(0.10, 0.35, overhead);
    crest = mix(mean, crest, detail);
  }
  return crest;
}

vec4 client_water(float authored, WaterColumn column, vec3 view, out vec3 normal)
{
  vec4 shallow = liquid_kind == 5 ? OceanColorLight : RiverColorLight;
  vec4 deep = liquid_kind == 5 ? OceanColorDark : RiverColorDark;
  // Extinction is along the eye ray. The ocean tint, on the other hand,
  // is painted at the surface: it must stay continuous where a ray misses
  // the streamed seabed, or crosses the silhouette of a submerged object.
  float depth = water_depth(authored, column) * column.coverage;
  vec4 darken = liquid_values[3];
  float tint = depth;
  if (liquid_kind == 5)
  {
    // Approximate scattering using the client's fog darkening coefficient.
    // Keep this curve dependent only on the vertical MH2O depth.
    float transmission = 1.0 - authored;
    tint = (1.0 - pow(transmission, 1.0 + 4.0 * clamp(darken.w, 0.0, 1.0))) * column.coverage;
  }
  vec4 water = vec4(mix(shallow.rgb, deep.rgb, tint), mix(shallow.a, deep.a, depth));
  vec3 sun = vec3(LightDir_FogRate.z, -LightDir_FogRate.y, LightDir_FogRate.x);
  // A WMO basin uses a separate procedural depth profile, often indoors.
  if (liquid_kind == 4 && use_transform == 0 && darken.x <= 0.0)
    water = river_column(water, authored, column, sun);
  vec4 a = liquid_values[4], b = liquid_values[5];
  // WMO water uses grid coordinates, MH2O already supplies four-cell UVs.
  vec2 waterUV = use_transform == 1 ? surface_uv * 0.25 : surface_uv;
  vec2 uv = rot2(waterUV * a.x, a.y);
  float facing = abs(view.y);
  vec4 ripple = water_crests(uv, facing);
  vec3 highlights = ripple.rgb * ripple.a;
  normal = vec3(0.0, 1.0, 0.0);
  if (liquid_counts[2] > 0)
  {
    // Outdoor lake frames already animate the surface. Keep their secondary
    // normal drift slow so the reflected and refracted images stay coherent.
    bool lake = liquid_kind == 4 && use_transform == 0 && liquid_counts[0] > 1;
    vec2 drift = vec2(animtime * (lake ? 0.000004 : 0.00001), 0.0);
    vec2 bumpUV = rot2(waterUV * b.x, b.y) + drift;
    int bumpFrame = int(floor(animtime / 60.0)) % liquid_counts[2];
    float detailBias = liquid_kind == 5 ? 0.6 : 0.0;
    vec2 bump = texture(texture_samplers[2], vec3(bumpUV, bumpFrame), detailBias).rg * 2.0 - 1.0;
    bump = rot2(bump, -b.y);
    // On MH2O layer a broader swell under the fine bump. Stretch the ocean
    // wave fronts along the painted texture's local V axis, keeping both
    // scales anchored to the same grid across chunk boundaries.
    if (use_transform == 0 && liquid_counts[0] > 0 && a.x > 0.0 && b.x > a.x)
    {
      // The short waves are minified first towards the horizon. Keep
      // the larger-scale normal there instead of averaging it with grey.
      float distant = 0.0;
      vec2 swell = texture(texture_samplers[2], vec3(uv + drift, bumpFrame)).rg * 2.0 - 1.0;
      if (liquid_kind == 5)
      {
        distant = 1.0 - smoothstep(0.12, 0.45, facing);
        // Scale the drift with the UVs so the swell doesn't travel four
        // times faster than the smaller waves in world space.
        const vec2 scale = vec2(0.25, 0.09375);
        vec2 longUV = (uv + drift) * scale;
        vec2 longWave = texture(texture_samplers[2], vec3(longUV, bumpFrame)).rg * 2.0 - 1.0;
        // Stretching the wave front also flattens the slope along it.
        longWave.y *= scale.y / scale.x;
        swell = mix(swell, longWave, mix(0.30, 0.80, distant));
      }
      bump = mix(bump, rot2(swell, -a.y), 0.5 + 0.5 * distant);
    }
    normal = normalize(vec3(bump.x, 1.0, bump.y));
    float incidence = clamp(abs(dot(view, normal)), 0.0, 1.0);
    // The sky is a broad light source. Only part of the local slope should
    // modulate its brightness. Keep the full normal for nearby reflections.
    float skyAngle = mix(facing, incidence, 0.88);
    float grazing = pow(1.0 - skyAngle, 4.0);
    if (liquid_kind == 5)
    {
      float horizon = 1.0 - smoothstep(0.08, 0.32, facing);
      grazing = mix(grazing, 1.0 - smoothstep(0.08, 0.30, skyAngle), horizon * 0.75);
      float direct = max(0.0, dot(normal, sun));
      vec3 light = DiffuseColor_FogStart.rgb * direct;
      // First-order backscatter. The sun-facing and opposite views receive
      // different amounts of the same scattered light. Keep it independent
      // of the reflection pass and bound the response by the DB2 profile.
      float phase = clamp(darken.w, 0.0, 1.0) * dot(view, sun);
      vec3 incident = mix(light, AmbientColor_FogEnd.rgb * direct, clamp(darken.z, 0.0, 1.0));
      light = max(vec3(0.0), light + phase * incident);
      float scatter = 1.0 - darken.y * smoothstep(0.5, 1.0, facing);
      highlights = ripple.rgb + light * (0.25 + 0.5 * ripple.a) * clamp(scatter, 0.0, 1.0)
                 + FogColor_FogOn.rgb * grazing * 0.40;
    }
    else
    {
      // At grazing angles most of the visible highlight is reflected light.
      // Fade the additional painted crest without fading the water itself.
      if (lake) highlights *= mix(0.25, 1.0, facing);
      highlights += FogColor_FogOn.rgb * grazing * (use_transform == 0 ? 0.06 : 0.12);
    }
  }
  if (darken.x > 0.0)
    highlights *= 1.0 - tint * clamp(mix(darken.y, darken.z, 0.5), 0.0, 1.0);

  float foam = shore_foam(column, waterUV, b.x);
  vec3 foamLight = clamp(AmbientColor_FogEnd.rgb + DiffuseColor_FogStart.rgb, 0.0, 1.0);
  float alpha = water.a * column.coverage;
  float combined = mix(alpha, 1.0, foam);
  vec3 rgb = mix(water.rgb + highlights, foamLight, foam / max(combined, 0.00001));
  if (liquid_debug == 5) rgb = normal * 0.5 + 0.5;
  if (liquid_debug == 6) rgb = highlights;
  if (liquid_debug == 7) rgb = vec3(foam);
  return vec4(rgb, combined);
}

// Approximate the other client material families using their own map slots.
vec4 client_liquid(float depth)
{
  vec4 a = liquid_values[4], b = liquid_values[5], c = liquid_values[6];
  vec4 d = liquid_values[7];
  float seconds = animtime * 0.001;
  if (liquid_material == 2)
    return sample_layer(0, tex_coord_ + a.xy * seconds);
  if (liquid_material == 4)
  {
    vec2 flow = a.xy * seconds;
    vec3 lava = sample_layer(0, tex_coord_ + flow).rgb * a.z
              + sample_layer(1, tex_coord_ - flow.yx).rgb * a.w
              + sample_layer(2, tex_coord_ - flow).rgb * b.x;
    return vec4(lava, 1.0);
  }
  if (liquid_material == 10)
  {
    // A colored density layer is neither a water surface nor a reflection.
    vec2 uv = rot2(surface_uv * b.x, b.y);
    vec4 density = sample_layer(0, uv + vec2(c.y, c.z) * seconds);
    vec4 tint = liquid_values[0];
    return vec4(tint.rgb, tint.a * depth * density.r * density.a);
  }

  vec2 uv0 = flowing_uv(surface_uv, a.xyz);
  vec2 uv1 = flowing_uv(surface_uv, vec3(a.w, b.xy));
  vec2 uv2 = flowing_uv(surface_uv, vec3(b.zw, c.x));
  if (liquid_material == 12)
  {
    vec2 wobble = vec2(0.0);
    if (liquid_counts[3] > 0)
      wobble = (sample_layer(3, flowing_uv(surface_uv, vec3(c.zw, d.x))).rg * 2.0 - 1.0) * c.y;
    vec4 detail0 = sample_layer(0, uv0 + wobble);
    vec4 detail1 = sample_layer(1, uv1 - wobble);
    vec3 base = sample_layer(2, uv2 + wobble).rgb;
    vec3 tint = mix(liquid_values[0].rgb, liquid_values[1].rgb, depth);
    vec3 detail = detail0.rgb * detail0.a + detail1.rgb * detail1.a;
    vec3 shore = sample_layer(4, uv0 - wobble).rgb;
    vec3 rgb = base + detail * tint + shore * (1.0 - depth);
    return vec4(rgb, depth * mix(liquid_values[0].a, liquid_values[1].a, depth));
  }

  vec3 layer0 = sample_layer(0, uv0).rgb;
  vec3 layer1 = sample_layer(1, uv1).rgb;
  vec3 layer2 = sample_layer(2, uv2).rgb;
  if (liquid_material == 14)
  {
    vec3 color = mix(mix(layer0, layer1, min(2.0 * depth, 1.0)), layer2, max(2.0 * depth - 1.0, 0.0));
    return vec4(color + sample_layer(3, uv0).rgb * (1.0 - depth) + sample_layer(4, uv1).rgb, depth);
  }

  vec3 animated = sample_layer(5, uv2).rgb;
  if (liquid_material == 18)
    return vec4(mix(layer1, layer0, depth) + layer2 * animated + sample_layer(4, uv0).rgb * (1.0 - depth), depth);

  // Fel / sludge: deep, shallow, specular, shore, emissive and animated maps.
  vec3 color = mix(layer1, layer0, depth) + layer2 * animated;
  color += sample_layer(3, uv0).rgb * (1.0 - depth) + sample_layer(4, uv1).rgb;
  return vec4(color, depth);
}

#include "fog.glsl"

// Evaluate the floor seen along the displaced ray. This only changes the
// colour contribution of submerged geometry, never shoreline coverage.
float refracted_opacity(float original, float pathLength)
{
  if (liquid_kind != 5 || use_transform != 0 || liquid_values[3].x <= 0.0) return original;
  float depth = water_depth(clamp(depth_, 0.0, 1.0), WaterColumn(1.0, pathLength, 1.0));
  return mix(OceanColorLight.a, OceanColorDark.a, depth);
}

#include "liquid_optics.glsl"

void main()
{
  uint liquid_type_flags = uint(liquid_kind);
  vec2 anim_uv = liquid_anim;
  uint tex_array = 0u;
  // Only basic Retail ADT water is tagged by LiquidRender.
  bool retail_atmosphere = liquid_type_flags == (4u | RETAIL_ATMOSPHERE_FLAG)
    || liquid_type_flags == (5u | RETAIL_ATMOSPHERE_FLAG);
  uint type = retail_atmosphere ? liquid_type_flags & ~RETAIL_ATMOSPHERE_FLAG : liquid_type_flags;
  float frame_interval = (type == 4u || type == 5u) ? 240.0 : 60.0;
  int tex_frame = int(floor(animtime / frame_interval)) % max(liquid_counts[0], 1);
  bool regularWater = liquid_material == 1 || liquid_material == 3 || liquid_material == 5;
  WaterColumn column = WaterColumn(1.0, 0.0, 1.0);
  vec3 normal = vec3(0.0, 1.0, 0.0);
  vec3 view = to_camera / max(length(to_camera), 0.001);
  if (regularWater)
  {
    column = water_column();
    out_color = clamp(client_water(clamp(depth_, 0.0, 1.0), column, view, normal), 0.0, 1.0);
  }
  else if (liquid_material != 0)
    out_color = clamp(client_liquid(clamp(depth_, 0.0, 1.0)), 0.0, 1.0);
  else if(type == 2 || type == 3)
  {
    out_color = get_tex_color(tex_coord_ + vec2(anim_uv.x*animtime / 2880.0, anim_uv.y*animtime / 2880.0), tex_array, tex_frame);
  }
  else
  {
    vec2 uv = rot2(tex_coord_ * anim_uv.x, anim_uv.y);
    vec4 texel = get_tex_color(uv, tex_array, tex_frame);

    // Compatibility path for modern MH2O when legacy River/Ocean color rows
    // are missing or resolve to nearly black.  Use the scene's ambient/diffuse
    // lighting to obtain the same muddy/tinted WoW-style water appearance as
    // ordinary legacy maps, while retaining depth darkening and ripple detail.
    if (type == 4 || type == 5)
    {
      float depth = clamp(depth_, 0.0, 1.0);
      vec3 scene_light = clamp(
          AmbientColor_FogEnd.rgb * 0.72 + DiffuseColor_FogStart.rgb * 0.28,
          0.0, 1.0);

      // A restrained neutral base prevents black water in zones whose modern
      // liquid color metadata is unavailable. River/lake is slightly warmer;
      // ocean is slightly cooler and darker.
      vec3 neutral = (type == 5)
                   ? vec3(0.070, 0.085, 0.095)
                   : vec3(0.105, 0.090, 0.075);

      vec3 shallow = mix(neutral, scene_light, (type == 5) ? 0.42 : 0.56);
      vec3 deep = mix(neutral * 0.72, scene_light * 0.42, (type == 5) ? 0.32 : 0.40);
      vec3 water_rgb = mix(shallow, deep, depth);
      // Fallback profiles have no authored opacity curve. Preserve
      // shallow MH2O coverage (e.g. a pool overlapping a waterfall).
      float alpha = depth * ((type == 5) ? 0.88 : 0.82);
      if (retail_atmosphere)
      {
        vec4 close_color = type == 5 ? OceanColorLight : RiverColorLight;
        vec4 far_color = type == 5 ? OceanColorDark : RiverColorDark;
        vec4 water_profile = mix(close_color, far_color, depth);
        if (max(dot(close_color.rgb, close_color.rgb), dot(far_color.rgb, far_color.rgb)) > 0.0)
          water_rgb = water_profile.rgb;
        alpha = clamp(water_profile.a, 0.0, 1.0);
      }

      // The procedural texture is deliberately low-energy; use it as a ripple
      // highlight rather than as the main color source.
      water_rgb += texel.rgb * 0.70;

      out_color = vec4(clamp(water_rgb, 0.0, 1.0), alpha);
    }
    else
    {
      vec4 lerp = (type == 1)
                ? mix (OceanColorLight, OceanColorDark, depth_)
                : mix (RiverColorLight, RiverColorDark, depth_)
                ;

      //clamp shouldn't be needed
      out_color = vec4 (clamp(texel + lerp, 0.0, 1.0).rgb, lerp.a);
    }
  }

  // NOGGIT_LIQUID_DEBUG bypasses blending, haze and optics. View 4 packs
  // the LiquidType in R/G (little endian) and the material in B, bit 7 = WMO.
  if (liquid_debug != 0)
  {
    if (liquid_debug == 1) out_color.rgb = vec3(depth_);
    if (liquid_debug == 2) out_color.rgb = vec3(column.pathLength / 64.0);
    if (liquid_debug == 3) out_color.rgb = vec3(out_color.a);
    if (liquid_debug == 4)
      out_color.rgb = vec3(liquid_id & 255, (liquid_id >> 8) & 255,
                           liquid_material | (use_transform << 7)) / 255.0;
    if (liquid_debug >= 5 && !regularWater) out_color.rgb = vec3(0.0);
    out_color.a = 1.0;
    return;
  }

  if (FogColor_FogOn.w != 0)
  {
    // Both endpoints are world distances, including in the preview UBO.
    vec4 haze = sampleFog(dist_from_camera_, -to_camera);

    out_color.rgb = mix(out_color.rgb, haze.rgb, haze.a);
  }

  if (regularWater)
    out_color = apply_water_optics(out_color, normal, column.coverage, column.pathLength, view);
}
