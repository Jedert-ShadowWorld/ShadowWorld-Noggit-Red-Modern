#include <noggit/mapping/TerrainMaskWeights.hpp>
#include <algorithm>
#include <iostream>
#include <numeric>

int main()
{
  using Noggit::Mapping::Weights;
  using Noggit::Mapping::overlayMaskWeights;
  Weights source{127, 79, 49};
  Weights mask;
  mask.fill(-1);
  mask[3] = 0;
  if (overlayMaskWeights(source, mask) != source) return 1;

  mask[3] = 144;
  mask[4] = 65;
  auto blended = overlayMaskWeights(source, mask);
  if (blended[0] != 23 || blended[1] != 14 || blended[2] != 9 || blended[3] != 144 || blended[4] != 65
      || std::accumulate(blended.begin(), blended.end(), 0) != 255) return 2;
  if (overlayMaskWeights(blended, mask) != blended) return 3;

  mask[3] = 255;
  mask[4] = 0;
  auto replaced = overlayMaskWeights(source, mask);
  if (replaced[3] != 255 || std::count(replaced.begin(), replaced.end(), 0) != 15) return 4;
  mask[4] = 1;
  try { overlayMaskWeights(source, mask); }
  catch (std::runtime_error const&) { return 0; }
  std::cerr << "Invalid mask coverage was accepted\n";
  return 5;
}
