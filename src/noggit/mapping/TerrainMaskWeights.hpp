// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/Alphamap.hpp>
#include <algorithm>
#include <array>
#include <numeric>
#include <stdexcept>

namespace Noggit::Mapping
{
  using Weights = std::array<int, MAX_TEXTURE_LAYERS>;

  // A negative mask channel means the mask does not own that material.
  inline Weights overlayMaskWeights(Weights const& before, Weights const& mask)
  {
    int coverage = 0, native = 0;
    bool matches = true;
    for (std::size_t i = 0; i < before.size(); ++i)
    {
      if (mask[i] < 0)
        native += before[i];
      else
      {
        coverage += mask[i];
        matches = matches && mask[i] == before[i];
      }
    }
    if (coverage > 255) throw std::runtime_error("Mask weights exceed 255.");
    if (coverage == 0 || matches) return before;
    if (native == 0 && coverage < 255)
      throw std::runtime_error("Mask leaves a remainder where the target has no native texture weight.");

    int remainder = 255 - coverage;
    Weights result{}, fractions{};
    for (std::size_t i = 0; i < before.size(); ++i)
    {
      if (mask[i] >= 0)
      {
        result[i] = mask[i];
        fractions[i] = -1;
      }
      else if (native)
      {
        auto scaled = before[i] * (255 - coverage);
        result[i] = scaled / native;
        fractions[i] = scaled % native;
        remainder -= result[i];
      }
    }
    while (remainder > 0)
    {
      auto best = std::max_element(fractions.begin(), fractions.end());
      ++result[best - fractions.begin()];
      *best = -1;
      --remainder;
    }
    return result;
  }
}
