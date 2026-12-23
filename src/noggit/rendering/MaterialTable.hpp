#pragma once

#include <algorithm>
#include <array>
#include <span>

namespace Noggit::Rendering
{
  // CPU Record and GLSL DrawData have a 208-byte std430 stride.
  inline constexpr char materialShaderPrefix[] = R"(
#define MATERIAL_BATCH
struct DrawData {
  mat4 transformMatrix;
  vec4 color, horizon, ground;
  ivec4 info, layer;
  uvec4 remap[4];
};
layout(std430, binding = 2) readonly buffer DrawRecords { DrawData records[]; };
uniform int recordBase = -1;
)";

  struct MaterialTable
  {
    std::array<unsigned, 15> names{};
    unsigned count = 0;

    // Roll back a partially filled table when a draw needs a new batch.
    bool map(std::span<int const> textures, unsigned limit, std::array<unsigned, 16>& remap)
    {
      auto const initial = count;
      for (unsigned i = 0; i < textures.size(); ++i)
      {
        auto end = names.begin() + count;
        auto slot = std::find(names.begin(), end, unsigned(textures[i]));
        if (slot == end)
        {
          if (count == limit)
          {
            count = initial;
            return false;
          }
          names[count++] = textures[i];
        }
        remap[i] = static_cast<unsigned>(slot - names.begin());
      }
      return true;
    }
  };
}
