// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 330 core

invariant gl_Position;

in vec4 pos;
in vec3 normal;
in vec2 texcoord1;
in vec3 texcoord2; // UV2.xy or projected decal (offset, absolute chunk XZ).
in uvec4 bones_weight;
in uvec4 bones_indices;

#ifdef instanced
  in mat4 transform;
#else
  uniform mat4 transform;
#endif

uniform samplerBuffer bone_matrices;

out vec2 uv1;
out vec2 uv2;
out vec2 uv3;
out vec2 uv4;
out float edge_fade;
out vec3 view_position;
out vec3 norm;
out vec3 world_position;
#ifdef instanced
uniform bool rigid_billboard;
uniform vec3 billboard_pivot;
uniform bool projected_decal;
out vec3 decal_domain;
#endif

layout (std140) uniform matrices
{
  mat4 model_view;
  mat4 projection;
};

uniform int tex_unit_lookup_1;
uniform int tex_unit_lookup_2;
uniform int tex_unit_lookup_3;
uniform bool retail_materials;
uniform bool retail_edge_fade;

uniform mat4 tex_matrix_1;
uniform mat4 tex_matrix_2;
uniform mat4 tex_matrix_3;
uniform mat4 tex_matrix_4;

uniform bool anim_bones;

// code from https://wowdev.wiki/M2/.skin#Environment_mapping
vec2 sphere_map(vec3 vert, vec3 norm)
{
  vec3 normPos = -(normalize(vert));
  vec3 temp = (normPos - (norm * (2.0 * dot(normPos, norm))));
  temp = vec3(temp.x, temp.y, temp.z + 1.0);
 
  return ((normalize(temp).xy * 0.5) + vec2(0.5));
}


#ifdef SHARED_GEOMETRY
layout(std430, binding = 0) readonly buffer MeshPage { uvec4 geometry[]; };
uniform int geometryBase = -1; // offset in 16-byte words, or use ordinary VAO
#ifdef MATERIAL_BATCH
flat out int materialId;
layout(std430, binding = 3) readonly buffer VisibleInstances { uint visibleIds[]; };
uniform bool useVisibleIds = false;
#define geometryBase (materialId >= 0 ? records[materialId].info.x : geometryBase)
#define anim_bones (materialId >= 0 ? false : anim_bones)
#define retail_materials (materialId >= 0 ? true : retail_materials)
#define retail_edge_fade (materialId >= 0 ? false : retail_edge_fade)
#define tex_unit_lookup_1 (materialId >= 0 ? records[materialId].info.w : tex_unit_lookup_1)
#define tex_matrix_1 (materialId >= 0 ? mat4(1.0) : tex_matrix_1)
#endif
#endif

#ifdef SHARED_GEOMETRY
layout(std430, binding = 1) readonly buffer InstanceMatrices { mat4 transforms[]; };
uvec4 unpackBytes(uint value)
{
  return (uvec4(value) >> uvec4(0, 8, 16, 24)) & uvec4(255);
}
#endif

vec2 uvSource1, uvSource2;
vec2 get_texture_uv(int tex_unit_lookup, vec3 vert, vec3 norm)
{
  if(tex_unit_lookup == 0)
  {
    return sphere_map(vert, norm);
  }
  else if(tex_unit_lookup == 1)
  {
    return (tex_matrix_1 * vec4(uvSource1, 0.0, 1.0)).xy;
  }
  else if(tex_unit_lookup == 2)
  {
    return (tex_matrix_2 * vec4(uvSource2, 0.0, 1.0)).xy;
  }
  else
  {
    return vec2(0.0);
  }
}

// Retail animation matrices belong to texture stages, not to the selected UV set.
vec2 retail_texture_uv(int source, mat4 stage_matrix, vec3 vertex, vec3 normal_view)
{
  vec2 uv = source == 0 ? sphere_map(vertex, normal_view)
      : source == 1 ? uvSource1 : source == 2 ? uvSource2 : vec2(0.0);
  return (stage_matrix * vec4(uv, 0.0, 1.0)).xy;
}

mat4 get_bone_matrix(uint bone_index)
{
  mat4 matrix;
  int pixel_start = int(bone_index) * 4;
  matrix[0] = texelFetch(bone_matrices, pixel_start).rgba;
  matrix[1] = texelFetch(bone_matrices, pixel_start + 1).rgba;
  matrix[2] = texelFetch(bone_matrices, pixel_start + 2).rgba;
  matrix[3] = texelFetch(bone_matrices, pixel_start + 3).rgba;

  return matrix;
}

void renderVertex(vec4 pos, vec3 normal, uvec4 bones_weight, uvec4 bones_indices, mat4 transform)
{
  mat4 boneTransformMat = mat4(0);

#ifdef instanced
  bool billboard = anim_bones && rigid_billboard;
#else
  const bool billboard = false;
#endif
  if (anim_bones && !billboard)
  {
    boneTransformMat += (float(bones_weight.x) / 255.0) * get_bone_matrix(bones_indices.x);
    boneTransformMat += (float(bones_weight.y) / 255.0) * get_bone_matrix(bones_indices.y);
    boneTransformMat += (float(bones_weight.z) / 255.0) * get_bone_matrix(bones_indices.z);
    boneTransformMat += (float(bones_weight.w) / 255.0) * get_bone_matrix(bones_indices.w);
  }
  else
  {
    boneTransformMat = mat4(1);
  }

  mat4 worldTransform = transform * boneTransformMat;
#ifdef instanced
  if (billboard)
  {
    // A shared bone matrix cannot cancel a different MODD rotation for each
    // instance. Face the local +X normal towards the eye at the authored pivot.
    mat3 facing = transpose(mat3(model_view)) *
        mat3(vec3(0,0,1), vec3(0,1,0), vec3(-1,0,0));
    mat3 basis = facing * length(transform[0].xyz);
    vec3 anchor = (transform * vec4(billboard_pivot, 1.0)).xyz;
    worldTransform = mat4(basis);
    worldTransform[3] = vec4(anchor - basis * billboard_pivot, 1.0);
  }
#endif
  mat3 normMatrix = mat3(worldTransform);

  vec4 vertex = model_view * worldTransform * pos;
  world_position = (worldTransform * pos).xyz;

  // important to normalize because of the scaling !!
  norm = normalize(normMatrix * normal);

  edge_fade = 1.0;
  uv3 = vec2(0.0);
  uv4 = vec2(0.0);
  if (retail_materials)
  {
    vec3 normal_view = normalize(mat3(model_view) * norm);
    uv1 = retail_texture_uv(tex_unit_lookup_1, tex_matrix_1, vertex.xyz, normal_view);
    uv2 = retail_texture_uv(tex_unit_lookup_2, tex_matrix_2, vertex.xyz, normal_view);
    uv3 = retail_texture_uv(tex_unit_lookup_3, tex_matrix_3, vertex.xyz, normal_view);
    uv4 = retail_texture_uv(2, tex_matrix_4, vertex.xyz, normal_view);
    if (retail_edge_fade)
    {
      float incidence = abs(dot(normal_view, normalize(-vertex.xyz)));
      edge_fade = clamp(incidence * incidence, 0.0, 1.0);
    }
  }
  else
  {
    uv1 = get_texture_uv(tex_unit_lookup_1, vertex.xyz, norm);
    uv2 = get_texture_uv(tex_unit_lookup_2, vertex.xyz, norm);
  }

  view_position = vertex.xyz;
  gl_Position = projection * vertex;
}

void main()
{
#ifdef MATERIAL_BATCH
  materialId = recordBase < 0 ? -1 : recordBase + gl_DrawID;
#endif
#ifdef instanced
  decal_domain = vec3(0.5, 0.5, 0.0);
  if (projected_decal)
  {
    decal_domain = vec3(texcoord1, texcoord2.x);
    uvSource1 = uvSource2 = texcoord1;
    // Reproduce terrain_vert's tile + chunk + local vertex calculation on
    // the same GPU. Rounding world positions on the CPU can split coplanar faces.
    const float TILESIZE = 533.33333;
    const float CHUNKSIZE = 533.33333 / 16.0;
    vec2 tile = floor(texcoord2.yz / 16.0);
    vec2 chunk = texcoord2.yz - 16.0 * tile;
    vec2 xz = tile * TILESIZE + chunk * CHUNKSIZE + pos.xz;
    world_position = vec3(xz.x, pos.y, xz.y);
    vec4 projected = vec4(world_position, 1.0);
    view_position = (model_view * projected).xyz;
    norm = vec3(0, 1, 0);
    edge_fade = 1.0;
    uv1 = retail_texture_uv(tex_unit_lookup_1, tex_matrix_1, view_position, norm);
    uv2 = retail_texture_uv(tex_unit_lookup_2, tex_matrix_2, view_position, norm);
    uv3 = retail_texture_uv(tex_unit_lookup_3, tex_matrix_3, view_position, norm);
    uv4 = vec2(0.0);
    gl_Position = projection * model_view * projected;
    return;
  }
#endif
#ifdef SHARED_GEOMETRY
  if (geometryBase >= 0)
  {
    // ModelVertex is 48 bytes, including two packed sets of four bytes.
    int i = geometryBase + 3 * gl_VertexID;
    uvec4 a = geometry[i], b = geometry[i + 1];
    vec4 uv = uintBitsToFloat(geometry[i + 2]);
    uvSource1 = uv.xy;
    uvSource2 = uv.zw;
    int transformId = gl_BaseInstance + gl_InstanceID;
#ifdef MATERIAL_BATCH
    if (useVisibleIds) transformId = int(visibleIds[transformId]);
#endif
    renderVertex(vec4(uintBitsToFloat(a.xyz), 1.0), uintBitsToFloat(b.yzw),
                 unpackBytes(a.w), unpackBytes(b.x), transforms[transformId]);
    return;
  }
#endif
  uvSource1 = texcoord1;
  uvSource2 = texcoord2.xy;
  renderVertex(pos, normal, bones_weight, bones_indices, transform);
}
