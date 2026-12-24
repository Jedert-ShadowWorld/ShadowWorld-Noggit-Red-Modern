// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 330 core

in vec3 horizon;

out vec4 out_color;

void main()
{
  out_color = vec4(horizon, 1.0);
}
