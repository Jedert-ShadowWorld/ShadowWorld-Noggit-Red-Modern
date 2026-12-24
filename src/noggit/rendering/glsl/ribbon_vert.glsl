// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 330 core

in vec4 position;
in vec2 uv;

out vec2 f_uv;

uniform mat4 model_view_projection;

#define FX_VERTEX
#include "fog.glsl"

void main()
{
  fx_fog = effectFog(position.xyz);
  f_uv = uv;
  gl_Position = model_view_projection * position;
}
