// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 330 core
uniform sampler2DArray tex;
uniform int slice;
uniform vec4 tint, atlas;
in vec2 uv;
flat in vec2 cell;
in float opacity;
in vec4 fx_fog;
out vec4 out_color;

void main()
{
  // Keep the mip footprint within a single frame, even for distant motes.
  vec2 size = vec2(textureSize(tex, 0).xy);
  vec2 dx = dFdx(uv) * size;
  vec2 dy = dFdy(uv) * size;
  float lod = 0.5 * log2(max(1.0, max(dot(dx, dx), dot(dy, dy))));
  lod = min(lod, floor(log2(max(1.0, min(size.x / atlas.x, size.y / atlas.y)))));
  vec2 margin = (0.5 * exp2(ceil(lod))) / size;
  vec2 coord = clamp(uv, cell / atlas.xy + margin, (cell + 1.0) / atlas.xy - margin);
  vec4 c = textureLod(tex, vec3(coord, slice), lod) * tint;
  out_color = vec4(mix(c.rgb, fx_fog.rgb, fx_fog.a), c.a * opacity);
}
