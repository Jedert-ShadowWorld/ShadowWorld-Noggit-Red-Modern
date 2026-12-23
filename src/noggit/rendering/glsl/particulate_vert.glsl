// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#version 330 core
#define FX_VERTEX
#include "fog.glsl"

uniform mat4 mvp;
uniform vec3 camera, retailEye, rightAxis, upAxis;
uniform vec3 lowerBound, upperBound;
uniform int planeCount;
uniform vec4 planes[64];
uniform int seed;
uniform float seconds;
uniform vec3 group; // side length, edge fade, near fade
uniform vec3 velocity, variation, wander, rotation;
uniform vec4 dimensions;
uniform vec4 atlas; // columns, rows, frame count, frames per second
out vec2 uv;
flat out vec2 cell;
out float opacity;

// Hash the stable instance index. Looking away and back must not change
// particle positions or animation phase, even on the first frame.
float randomValue(inout uint state)
{
  state = state * 747796405u + 2891336453u;
  uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return float((word >> 22u) ^ word) * (1.0 / 4294967296.0);
}

vec3 randomPoint(inout uint state)
{
  float x = randomValue(state);
  float y = randomValue(state);
  float z = randomValue(state);
  return vec3(x, y, z);
}

void main()
{
  uint state = uint(gl_InstanceID) ^ (uint(seed) * 2654435761u);
  vec3 start = randomPoint(state);
  vec3 dir = randomPoint(state) * 2.0 - 1.0;
  vec3 motion = (velocity + variation * dir) * seconds;
  motion.xy += wander.yz * sin(wander.x * seconds + dir.xy * 3.14159265);

  // The moving cube wraps in world axes. Camera rotation affects only
  // the billboard basis. Clip against the map volume before projecting.
  float radius = 0.5 * group.x;
  vec3 delta = mod(start * group.x + motion - retailEye + radius, group.x) - radius;
  vec3 point = retailEye + delta;
  bool inside = all(greaterThanEqual(point, lowerBound)) && all(lessThanEqual(point, upperBound));
  for (int i = 0; i < planeCount && inside; ++i)
    inside = dot(vec4(point, 1.0), planes[i]) >= 0.0;
  if (!inside)
  {
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    return;
  }

  float edge = radius - max(max(abs(delta.x), abs(delta.y)), abs(delta.z));
  opacity = clamp(edge / max(0.001, group.y), 0.0, 1.0)
          * clamp(length(delta) / max(0.001, group.z), 0.0, 1.0);
  float frame = floor(mod(randomValue(state) * atlas.z + seconds * atlas.w, atlas.z));
  cell = vec2(mod(frame, atlas.x), floor(frame / atlas.x));
  vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1);
  uv = (cell + vec2(corner.x, 1.0 - corner.y)) / atlas.xy;
  vec2 size = max(vec2(0.0), dimensions.xy + dimensions.zw * (randomValue(state) * 2.0 - 1.0));
  vec2 offset = (corner - 0.5) * size;
  float speed = rotation.x + (randomValue(state) * 2.0 - 1.0) * rotation.y;
  float angle = 6.28318531 * randomValue(state) * rotation.z + seconds * speed;
  float c = cos(angle), s = sin(angle);
  offset = mat2(c, s, -s, c) * offset;
  vec3 center = camera + vec3(-delta.y, delta.z, -delta.x);
  fx_fog = effectFog(center);
  gl_Position = mvp * vec4(center + rightAxis * offset.x + upAxis * offset.y, 1.0);
}
