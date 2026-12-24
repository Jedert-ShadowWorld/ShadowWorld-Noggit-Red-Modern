// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 330 core

in vec2 f_uv;
in vec4 f_color;
flat in vec2 f_tile;
in vec4 f_detail_uv;

out vec4 out_color;

uniform sampler2DArray tex;
uniform int tex_index;

uniform float alpha_test;
uniform int fx_blend;
in vec4 fx_fog;
uniform int particle_mode;
uniform sampler2DArray detail1;
uniform sampler2DArray detail2;
uniform int detail1_index;
uniform int detail2_index;
uniform vec2 atlas;

vec4 silhouette()
{
  vec2 size = vec2(textureSize(tex, 0).xy);
  vec2 cell = size / atlas;
  // Keep the entire bilinear footprint inside the frame at both sampled
  // mip levels. Coarser levels that merge adjacent frames are unusable.
  float shortest = min(cell.x, cell.y);
  if (shortest < 1.0 || all(equal(atlas, vec2(1.0))))
    return texture(tex, vec3(f_uv, tex_index));
  vec2 dx = dFdx(f_uv) * size;
  vec2 dy = dFdy(f_uv) * size;
  float lod = min(0.5 * log2(max(1.0, max(dot(dx, dx), dot(dy, dy)))), floor(log2(shortest)));
  vec2 margin = (0.5 * exp2(ceil(lod))) / size;
  vec2 uv = clamp(f_uv, f_tile / atlas + margin, (f_tile + 1.0) / atlas - margin);
  return textureLod(tex, vec3(uv, tex_index), lod);
}

vec4 detailSample(sampler2DArray layer, int index, vec2 uv)
{
  // Take derivatives before wrapping to avoid a coarse mip at the seam.
  return textureGrad(layer, vec3(fract(uv), index), dFdx(uv), dFdy(uv));
}

void main()
{
  bool blend_add = fx_blend == 7;
  bool layered = particle_mode >= 2;
  vec4 t = layered ? silhouette() : texture(tex, vec3(f_uv, tex_index));
  if (particle_mode == 1)
    t = vec4(vec3(1.0), t.r * t.a);
  else if (layered)
  {
    // Both layers can reference the same BLP with distinct authored motion.
    vec4 a = detailSample(detail1, detail1_index, f_detail_uv.xy);
    vec4 b = detailSample(detail2, detail2_index, f_detail_uv.zw);
    if (blend_add)
    {
      // Mode 3 has its own RGB fade. Add both detail contributions
      // (two mid-gray layers give unit gain) and average absorption.
      // Other tints fade with the particle's opacity.
      vec3 emission = (a.rgb + b.rgb) * (particle_mode == 3 ? 1.0 : 0.5 * f_color.a);
      t = vec4(t.r * emission, t.a * (a.a + b.a) * 0.5);
    }
    else
    {
      // Alpha-blended atlases can have white RGB even in fully transparent
      // texels. Both detail masks modulate the authored alpha silhouette.
      float coverage = fx_blend == 2 ? t.a : t.r;
      t = vec4(mix(a.rgb, b.rgb, 0.5), coverage * a.a * b.a);
    }
  }
  vec4 c = f_color * t;

  if(c.a < alpha_test)
  {
    discard;
  }

  if (blend_add && !layered)
    c.rgb *= c.a;
  // BlendAdd already carries premultiplied absorption. A transparent
  // texel must never acquire a rectangular fog-colored background.
  c.rgb = mix(c.rgb, fx_fog.rgb * (blend_add ? c.a : 1.0), fx_fog.a);
  out_color = c;
}
