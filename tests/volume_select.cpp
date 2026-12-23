// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/ui/VolumeRegion.hpp>
#include <limits>

int main()
{
  using Noggit::Ui::VolumeRegion;
  VolumeRegion region{{32.f, 14.f, 40.f}, 5.f, .5f, 3.f, true, false};
  if (!region.contains({35.f, 13.5f, 44.f}, false)) return 1;
  if (!region.contains({32.f, 17.f, 40.f}, false)) return 2;
  if (region.contains({35.f, 15.f, 44.01f}, false)) return 3;
  if (region.contains({32.f, 13.49f, 40.f}, false)) return 4;
  if (region.contains({32.f, 17.01f, 40.f}, false)) return 5;
  if (region.contains(region.center, true)) return 6;
  region.models = false;
  region.buildings = true;
  if (region.contains(region.center, false) || !region.contains(region.center, true)) return 7;
  if (region.contains({32.f, std::numeric_limits<float>::quiet_NaN(), 40.f}, true)) return 8;
  std::vector<std::uint32_t> ids{91u, 42u, 80u, 42u, 91u};
  VolumeRegion::normalize(ids);
  if (ids != std::vector<std::uint32_t>{42u, 80u, 91u}) return 9;
  return 0;
}
