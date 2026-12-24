// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 330 core

in vec2 f_uv;

out vec4 out_color;

uniform sampler2DArray tex;
uniform int tex_index;
uniform vec4 color;
uniform float alpha_test;
uniform int fx_blend;
in vec4 fx_fog;

void main()
{
  vec4 t = texture(tex, vec3(f_uv, tex_index));
  out_color = color * t;
  if (fx_blend == 7)
    out_color.rgb *= out_color.a;

  if (out_color.a < alpha_test)
  {
    discard;
  }
  out_color.rgb = mix(out_color.rgb, fx_fog.rgb * (fx_blend == 7 ? out_color.a : 1.0), fx_fog.a);
}
