// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 410 core

const float TILESIZE = 533.33333f;
const float CHUNKSIZE = ((TILESIZE) / 16.0f);
const float UNITSIZE = (CHUNKSIZE / 8.0f);
in vec3 position;
in vec2 tex_coord;
in float depth;
uniform int first_chunk;
uniform vec3 camera;

struct LiquidChunkInstanceDataUniformBlock
{
  uint texture_array;
  uint type;
  float xbase;
  float zbase;
  float anim_u;
  float anim_v;
  uint subchunks_1;
  uint subchunks_2;
  uint n_tex_frames;
  uint _pad1;
  uint _pad2;
  uint _pad3;
  uint _pad4;
  uint _pad5;
  uint _pad6;
  uint _pad7;
};

layout (std140) uniform matrices
{
  mat4 model_view;
  mat4 projection;
};

layout (std140) uniform liquid_layers_params
{
  LiquidChunkInstanceDataUniformBlock[256] layer_params;
};

uniform sampler2DArray vertex_data;

uniform mat4 transform;

uniform int use_transform;


out float depth_;
out vec2 tex_coord_;
out float dist_from_camera_;
out vec3 to_camera;
out vec2 surface_uv;

bool hasSubchunk(uint x, uint z, uint subchunks_first, uint subchunks_second)
{
  return bool(((subchunks_second * uint(z >= 4) + subchunks_first * uint(z < 4)) >> (z * 8 + x - 32 * uint(z >= 4))) & 1u);
}

void main()
{
  vec4 final_pos;
  if (use_transform == 1)
  {
    final_pos = transform * vec4(position, 1.0);
    depth_ = depth;
    tex_coord_ = tex_coord;
    surface_uv = tex_coord;
  }
  else
  {
    int index = first_chunk + gl_InstanceID;
    LiquidChunkInstanceDataUniformBlock params = layer_params[index];
    uint cell = uint(gl_VertexID) / 6u;
    if (!hasSubchunk(cell % 8u, cell / 8u, params.subchunks_1, params.subchunks_2))
    {
      // Clip all six vertices of an absent MH2O cell without generating NaNs.
      gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
      return;
    }
    ivec2 vertex = ivec2(round(position.xy / UNITSIZE));
    vec4 data = texelFetch(vertex_data, ivec3(vertex, index), 0);
    final_pos = vec4(position.x + params.xbase, data.r, position.y + params.zbase, 1.0);
    depth_ = data.g;
    tex_coord_ = data.ba;
    // Use a continuous coordinate across the ADT grid even for rotated layers.
    surface_uv = final_pos.xz / (4.0 * UNITSIZE);
  }

  to_camera = camera - final_pos.xyz;
  dist_from_camera_ = length(to_camera);
  gl_Position = projection * model_view * final_pos;
}
