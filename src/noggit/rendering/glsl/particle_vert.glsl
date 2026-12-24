// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 330 core

in vec4 position;
in vec3 offset;
in vec3 uv; // atlas coordinates and the current frame for multi-texture emitters
in vec4 detail_offset;
in vec4 color;

out vec2 f_uv;
out vec4 f_color;
flat out vec2 f_tile;
out vec4 f_detail_uv;

uniform mat4 model_view_projection;
uniform vec2 atlas;
uniform vec2 detail_scale;
uniform int particle_mode;

#define FX_VERTEX
#include "fog.glsl"

void main()
{
  fx_fog = effectFog(position.xyz + offset);
  f_uv = uv.xy;
  if (particle_mode >= 2)
  {
    f_tile = vec2(mod(uv.z, atlas.x), floor(uv.z / atlas.x));
    vec2 local = uv.xy * atlas - f_tile;
    f_detail_uv = local.xyxy * detail_scale.xxyy + detail_offset;
  }
  f_color = color;
  gl_Position = model_view_projection * vec4(position.xyz + offset, 1.0);
}
