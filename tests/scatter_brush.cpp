// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/mapping/MappingObjectOps.hpp>

#include <iostream>
#include <set>
#include <stdexcept>

namespace Scatter = Noggit::Mapping::Scatter;

void require(bool ok, char const* message)
{
  if (!ok) throw std::runtime_error(message);
}

int main()
try
{
  Scatter::Spacing spacing(5.f);
  spacing.add(-2.f, 1.f);
  require(spacing.blocked(-2.f, 1.f), "A second stamp overlaps an occupied anchor");
  require(spacing.blocked(0.f, 5.f), "Spacing was not measured in the XZ plane");
  require(!spacing.blocked(1.f, 5.f), "An exact spacing boundary is legal");
  Scatter::Spacing disabled(0.f);
  disabled.add(1.f, 1.f);
  require(!disabled.blocked(1.f, 1.f), "Zero spacing must remain optional");

  for (auto seed : {0u, 42u, 0xffffffffu})
  {
    Scatter::Sampler palette(seed);
    for (int size : {2, 5, Scatter::maxAssets})
      for (int cycle = 0; cycle < 4; ++cycle)
      {
        std::set<int> picks;
        for (int i = 0; i < size; ++i) picks.insert(palette.variant(size));
        require(int(picks.size()) == size && *picks.begin() == 0 && *picks.rbegin() == size - 1,
                "A complete palette cycle must include every model exactly once");
      }
    Scatter::Sampler preview(seed), apply(seed);
    std::mt19937 old(seed);
    auto unit = [&] { return double(old()) / 4294967296.0; };
    std::set<int> seen;
    for (int i = 0; i < 2048; ++i)
    {
      auto const [x, z] = preview.offset(10.f);
      auto const offset = apply.offset(10.f);
      require(x == offset.first && z == offset.second, "Position changed on apply");
      require(x*x + z*z <= 100.001f, "Placement outside the disk");
      float const r = 10.f * float(std::sqrt(unit()));
      double const angle = 2.0 * std::numbers::pi * unit();
      require(std::abs(x - r * float(std::cos(angle))) < 0.0001f &&
              std::abs(z - r * float(std::sin(angle))) < 0.0001f, "Legacy seed changed");
      if (i % 5 == 0) continue; // Terrain rejection consumes no material or transform draws.
      bool const rotate = (i % 3) != 0;
      float const yaw = preview.yaw(rotate);
      require(yaw == apply.yaw(rotate) && yaw == (rotate ? float(360.0 * unit()) : 0.f),
              "Yaw stream changed");
      float const scale = preview.scale(.5f, 1.5f);
      require(scale == apply.scale(.5f, 1.5f) && scale == .5f + float(unit()), "Scale stream changed");
      int const index = preview.variant(Scatter::maxAssets);
      require(index >= 0 && index < Scatter::maxAssets && index == apply.variant(Scatter::maxAssets),
              "Material index changed on apply");
      seen.insert(index);
      require(preview.variant(1) == 0, "Invalid single asset index");
    }
    require(seen.size() == Scatter::maxAssets, "Unreachable palette asset");
  }
  std::cout << "PASS: Scatter spacing, palette, preview/apply and legacy seed compatibility.\n";
  return 0;
}
catch (std::exception const& error)
{
  std::cerr << "FAIL: " << error.what() << '\n';
  return 1;
}
