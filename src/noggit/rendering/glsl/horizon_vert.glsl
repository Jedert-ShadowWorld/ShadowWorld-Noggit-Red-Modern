// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 330 core

#define HORIZON_VERTEX
#include "fog.glsl"
in vec4 position;
uniform vec3 color;
uniform bool retail;
out vec3 horizon;

uniform mat4 model_view;
uniform mat4 projection;

void main()
{
  vec4 view = model_view * position;
  gl_Position = projection * view;
  horizon = color;
  if (retail)
  {
    vec4 fog = sampleFog(length(view.xyz), position.xyz - fogEye());
    horizon = mix(AmbientColor_FogEnd.rgb, fog.rgb, FogColor_FogOn.w * fog.a);
  }
}
