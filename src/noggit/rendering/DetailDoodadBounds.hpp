// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#pragma once

#include <math/frustum.hpp>
#include <glm/common.hpp>
#include <limits>

namespace Noggit::Rendering
{
  // Bounds of the baked world-space vertices, including geometry extending
  // outside its chunk. The detail shader does not displace vertices.
  struct DetailDoodadBounds
  {
    glm::vec3 low{std::numeric_limits<float>::max()};
    glm::vec3 high{std::numeric_limits<float>::lowest()};

    void include(glm::vec3 const& position)
    {
      low = glm::min(low, position);
      high = glm::max(high, position);
    }

    bool visible(math::frustum const& view) const
    {
      // intersects expects the positive support corner first. Allow for
      // rounding between CPU extraction and separate GPU view/projection.
      return view.intersects(high + 0.125f, low - 0.125f);
    }
  };
}
