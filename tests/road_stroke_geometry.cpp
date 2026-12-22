#include <noggit/RoadStrokeGeometry.hpp>
#include <cmath>

int main()
{
  using Noggit::Road::Segment;
  using Noggit::Road::coverage;
  auto near = [](float a, float b) { return std::abs(a - b) < .001f; };

  Segment uphill{{{0, 10, 0}, 4}, {{20, 20, 0}, 8}};
  auto middle = coverage({10, 0}, {uphill}, 1, 3);
  if (!near(middle.height, 15) || !near(middle.surface, 1) || !near(middle.grade, 1)) return 1;
  if (!near(coverage({10, -4}, {uphill}, 1, 3).footprint, 0)) return 2;
  auto right = coverage({10, 4}, {uphill}, 1, 3);
  if (!(right.footprint > 0 && right.footprint < 1) || !near(right.surface, 0)) return 3;

  Segment branch{{{10, 15, 0}, 4}, {{10, 15, 10}, 4}};
  auto mainOnly = coverage({12.7f, 3.6f}, {uphill}, 1, 3);
  auto branchOnly = coverage({12.7f, 3.6f}, {branch}, 1, 3);
  auto joined = coverage({12.7f, 3.6f}, {uphill, branch, branch}, 1, 3);
  if (!near(joined.footprint, std::max(mainOnly.footprint, branchOnly.footprint))
      || !near(joined.surface, std::max(mainOnly.surface, branchOnly.surface))) return 4;
  return 0;
}
