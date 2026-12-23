// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 410 core

layout(location = 0) in vec3 position;
layout(location = 1) in vec2 uv;
layout(location = 2) in uvec4 weights;
layout(location = 3) in uvec4 indices;
layout(location = 4) in mat4 instance;
uniform samplerBuffer bones;
uniform bool animated;
uniform bool instanced;
uniform mat4 light_matrix;
uniform mat4 placement;
uniform mat4 uv_matrix;
out vec2 texcoord;

void main()
{
  vec4 p = vec4(position, 1.0);
  if (animated)
  {
    mat4 skin = mat4(0.0);
    for (int i = 0; i < 4; ++i)
    {
      if (weights[i] == 0u) continue;
      int start = int(indices[i]) * 4;
      skin += (float(weights[i]) / 255.0) * mat4(
          texelFetch(bones, start), texelFetch(bones, start + 1),
          texelFetch(bones, start + 2), texelFetch(bones, start + 3));
    }
    p = skin * p;
  }
  gl_Position = light_matrix * (instanced ? instance : placement) * p;
  texcoord = (uv_matrix * vec4(uv, 0.0, 1.0)).xy;
}
