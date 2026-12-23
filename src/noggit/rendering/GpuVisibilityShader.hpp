// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

namespace Noggit::Rendering
{
  inline constexpr char visibilityCompute[] = R"glsl(#version 460 core
layout(local_size_x = 64) in;

struct Job {
  vec4 lo, hi;
  uvec4 range; // first draw, draw count, packed ID offset, source instance base
};
struct Command {
  uint count, instances, firstIndex, baseVertex, baseInstance;
};

layout(std430, binding = 1) readonly buffer Matrices { mat4 transforms[]; };
// The material stream stores records and indexed commands in the same buffer.
layout(std430, binding = 2) readonly buffer Source { uint words[]; };
layout(std430, binding = 3) writeonly buffer Remap { uint ids[]; };
layout(std430, binding = 4) readonly buffer Work { Job jobs[]; };
layout(std430, binding = 5) writeonly buffer Output { Command commands[]; };
layout(std430, binding = 6) buffer Counters {
  uint frustumRejected, depthRejected, submitted, triangles;
};
layout(binding = 16) uniform sampler2D pyramid;
layout(location = 0) uniform mat4 mvp;
layout(location = 1) uniform bool hasDepth;
layout(location = 2) uniform bool isModel;
layout(location = 3) uniform uint commandWord;
layout(location = 4) uniform uint firstRecord;
layout(location = 5) uniform uint jobCount;
layout(location = 6) uniform bool measure;

// 0 = visible, 1 = outside one clip plane, 2 = fully occluded.
uint classify(Job job, mat4 model) {
  if (any(greaterThan(job.lo.xyz, job.hi.xyz))) return 0u;
  vec3 positive = vec3(-1e30), negative = vec3(-1e30);
  vec3 low = vec3(1), high = vec3(-1);
  bool nearPlane = false;
  for (int i = 0; i < 8; ++i) {
    vec3 p = mix(job.lo.xyz, job.hi.xyz, notEqual(ivec3(i) & ivec3(1,2,4), ivec3(0)));
    vec4 clip = mvp * (model * vec4(p, 1));
    if (any(isnan(clip)) || any(isinf(clip))) return 0u;
    positive = max(positive, clip.www + clip.xyz);
    negative = max(negative, clip.www - clip.xyz);
    if (clip.w <= 0.02 || clip.z + clip.w <= 0.02) nearPlane = true;
    else if (hasDepth) {
      vec3 ndc = clip.xyz / clip.w;
      low = min(low, ndc);
      high = max(high, ndc);
    }
  }
  // Allow for cancellation at large world coordinates in projection * view.
  if (any(lessThan(min(positive, negative), vec3(-0.02)))) return 1u;
  if (!hasDepth || nearPlane) return 0u;

  vec2 size = vec2(textureSize(pyramid, 0));
  vec2 a = clamp(low.xy * 0.5 + 0.5 - 1.0 / size, 0.0, 1.0);
  vec2 b = clamp(high.xy * 0.5 + 0.5 + 1.0 / size, 0.0, 1.0);
  vec2 pixels = (b - a) * size;
  int level = min(textureQueryLevels(pyramid) - 1,
                  int(ceil(log2(max(1.0, max(pixels.x, pixels.y))))));
  ivec2 extent = textureSize(pyramid, level);
  ivec2 start = min(ivec2(a * extent), extent - 1);
  ivec2 last = min(ivec2(b * extent), extent - 1);
  if (any(greaterThan(last - start, ivec2(2)))) return 0u;
  // Normal GL_LEQUAL depth. All covered texels must be strictly nearer.
  float nearest = low.z * 0.5 + 0.5 - 0.000002;
  for (int y = start.y; y <= last.y; ++y)
    for (int x = start.x; x <= last.x; ++x)
      if (!(nearest > texelFetch(pyramid, ivec2(x, y), level).r)) return 0u;
  return 2u;
}

void recordResult(uint result) {
  if (!measure) return;
  if (result == 1u) atomicAdd(frustumRejected, 1u);
  else if (result == 2u) atomicAdd(depthRejected, 1u);
  else atomicAdd(submitted, 1u);
}

void emitCommand(uint draw, uint count, uint base) {
  uint i = commandWord + 5u * draw;
  commands[draw] = Command(words[i], count, words[i+2u], words[i+3u], base);
  if (measure) atomicAdd(triangles, words[i] / 3u * count);
}

vec4 columnAt(uint index) {
  return uintBitsToFloat(uvec4(words[index], words[index+1u], words[index+2u], words[index+3u]));
}

shared uint scan[64];
shared uint total;
void main() {
  if (!isModel) {
    uint draw = gl_GlobalInvocationID.x;
    if (draw >= jobCount) return;
    uint i = (firstRecord + draw) * 52u; // MaterialRecord starts with mat4
    mat4 transform = mat4(columnAt(i), columnAt(i+4u), columnAt(i+8u), columnAt(i+12u));
    uint result = classify(jobs[draw], transform);
    recordResult(result);
    // Keep gl_DrawID and material indices stable even for invisible groups.
    emitCommand(draw, result == 0u ? 1u : 0u, 0u);
    return;
  }

  // One workgroup handles all consecutive material passes of an M2. A
  // workgroup scan retains the original instance order even across blocks.
  Job job = jobs[gl_WorkGroupID.x];
  uint lane = gl_LocalInvocationID.x;
  uint n = words[commandWord + 5u * job.range.x + 1u];
  if (lane == 0u) total = 0u;
  barrier();
  for (uint block = 0u; block < n; block += 64u) {
    uint item = block + lane;
    uint visible = 0u;
    if (item < n) {
      uint result = classify(job, transforms[job.range.w + item]);
      recordResult(result);
      visible = result == 0u ? 1u : 0u;
    }
    scan[lane] = visible;
    barrier();
    for (uint stepSize = 1u; stepSize < 64u; stepSize *= 2u) {
      uint previous = lane >= stepSize ? scan[lane - stepSize] : 0u;
      barrier();
      scan[lane] += previous;
      barrier();
    }
    if (visible != 0u) ids[job.range.z + total + scan[lane] - 1u] = job.range.w + item;
    barrier();
    if (lane == 0u) total += scan[63];
    barrier();
  }
  for (uint i = lane; i < job.range.y; i += 64u)
    emitCommand(job.range.x + i, total, job.range.z);
}
)glsl";
}
