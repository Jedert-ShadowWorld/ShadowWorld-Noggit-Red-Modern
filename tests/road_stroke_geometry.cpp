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
  using Noggit::Road::Branch;
  using Noggit::Road::rounded;
  Branch bend{{{{0,0,0}}, {{10,1,0},8}, {{10,2,10}}}};
  std::vector<std::size_t> incoming;
  auto curve = rounded({bend}, 0, 4, 4, &incoming).vertices;
  if (curve.size() <= 3 || curve.front().position != bend.vertices.front().position
      || curve.back().position != bend.vertices.back().position || incoming.size() != curve.size()) return 5;
  if (!near(curve[1].position.x, 6) || !near(curve[1].width, 6.4f)
      || incoming[1] != 1 || incoming[curve.size()-2] != 2) return 6;
  bend.vertices[1].rounding = 0;
  if (rounded({bend}, 0, 4, 4).vertices.size() != 3) return 7;
  bend.vertices[1].rounding = -1;
  Branch spur{{bend.vertices[1], {{20,0,0}}}};
  if (rounded({bend, spur}, 0, 4, 4).vertices.size() != 3) return 8;
  bend.closed = true;
  auto loop = rounded({bend}, 0, 4, 80, &incoming).vertices;
  if (loop.front().position != loop.back().position || incoming.back() != 3 || bend.vertices.size() != 3) return 9;
  for (std::size_t i = 1; i < loop.size(); ++i)
    if (!incoming[i] || incoming[i] > 3 || !std::isfinite(loop[i].position.x)
        || glm::distance(loop[i-1].position, loop[i].position) < .01f) return 10;

  Noggit::Road::Spray spray{.85f, 2.5f, 4.f, 1};
  auto other = spray;
  ++other.seed;
  bool varies = false;
  for (int j = 0; j < 80; ++j)
  {
    float x = .25f*j;
    if (coverage({x,0}, {uphill}, 1, 3, spray).surface < .8f) return 11;
    glm::vec2 p(x, 2.f + x*.1f);
    auto plain = coverage(p, {uphill}, 1, 3);
    auto first = coverage(p, {uphill}, 1, 3, spray);
    auto twice = coverage(p, {uphill, uphill}, 1, 3, spray);
    if (first.surface != twice.surface || first.footprint != twice.footprint
        || first.grade != plain.grade || first.height != plain.height) return 12;
    if (first.surface < 0 || first.surface > first.footprint || first.footprint > 1) return 13;
    if (first.surface != coverage(p, {uphill}, 1, 3, other).surface) varies = true;
    if (coverage({x,11}, {uphill}, 1, 3, spray).footprint != 0) return 14;
  }
  if (!varies) return 15;

  Noggit::Road::PaintFootprint saved{1, 3, 1, spray, 0, 7, {uphill}};
  auto updated = saved;
  if (!(saved == updated)) return 16;
  updated.segments.front().end.position.z += .01f;
  if (updated == saved) return 17;
  updated = saved;
  updated.segments.front().start.width += .01f;
  if (updated == saved) return 18;
  updated = saved;
  updated.spray.seed++;
  if (updated == saved) return 19;
  updated = saved;
  updated.stamp++;
  if (updated == saved) return 20;
  updated = saved;
  updated.holes = 1;
  if (updated == saved) return 21;
  updated = saved;
  updated.segments.push_back(branch);
  if (updated == saved) return 22;
  updated = saved;
  updated.opacity = .9f;
  if (updated == saved) return 23;
  return 0;
}
