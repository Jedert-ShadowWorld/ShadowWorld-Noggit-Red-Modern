// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 410 core

in vec2 texcoord;
uniform sampler2DArray diffuse;
uniform vec2 cutout; // texture layer and alpha threshold, zero for opaque geometry

void main()
{
  if (cutout.y > 0.0 && texture(diffuse, vec3(texcoord, cutout.x)).a < cutout.y)
    discard;
}
