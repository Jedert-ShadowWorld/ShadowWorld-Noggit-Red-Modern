// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace Noggit::Mapping::PathLayout
{
  enum Role { Section, Start, Between, End, Roles };
  struct Node
  {
    glm::vec3 point;
    bool joint = true;
  };

  struct Part
  {
    glm::vec3 low{}, high{};
    float scale = 1.f;
    int turns = 0; // quarter turns after aligning the longest axis
    bool enabled = false;
    float embed = 0.f; // how far the adjoining sections enter a support, in yards

    bool alongX() const { return high.x - low.x >= high.z - low.z; }
    float length() const { return alongX() != bool(turns % 2) ? high.x - low.x : high.z - low.z; }
    float width() const { return alongX() != bool(turns % 2) ? high.z - low.z : high.x - low.x; }
  };

  // Some fences already include the entire post mesh at one end. Compare
  // local vertices, including height, so a separate tower with a similar
  // bounding box is never inferred from its name or dimensions alone.
  template<class Vertices>
  inline int sharedPost(Part const& rail, Part const& post, Vertices const& sections, Vertices const& posts)
  {
    if (sections.empty() || posts.empty() || posts.size() > 512 || sections.size() > 20000 ||
        sections.size() <= posts.size() || post.length() > rail.length() * .45f) return 0;
    int axis = rail.alongX() ? 0 : 2;
    float const tolerance = std::clamp(.004f * (post.high.y - post.low.y),.001f,.02f);
    int end = std::abs(rail.high[axis] - post.high[axis]) <= tolerance ? 1 :
              std::abs(rail.low[axis] - post.low[axis]) <= tolerance ? -1 : 0;
    if (!end || post.high.y - post.low.y < .6f * (rail.high.y - rail.low.y)) return 0;
    std::vector<glm::vec3> seen;
    for (auto const& vertex : posts)
    {
      auto same = [&](glm::vec3 p) {
        return glm::all(glm::lessThanEqual(glm::abs(p - vertex.position), glm::vec3(tolerance)));
      };
      if (std::any_of(seen.begin(), seen.end(), same)) continue;
      if (std::none_of(sections.begin(), sections.end(), [&](auto const& v){ return same(v.position); }))
        return 0;
      seen.push_back(vertex.position);
    }
    return seen.size() >= 6 ? end : 0;
  }

  inline bool joinBuiltInPost(Part& wall, Part const& post, int end)
  {
    if (!end || wall.turns % 2 || !post.enabled) return false;
    int axis = wall.alongX() ? 0 : 2;
    // Clip only the contact footprint. Keep the entire mesh and adjust the
    // pivot via the shortened bounds, placing the post center at the seam.
    (end > 0 ? wall.high : wall.low)[axis] = .5f * (post.high[axis] + post.low[axis]);
    return true;
  }

  struct Options
  {
    std::array<Part, Roles> parts;
    int every = 0;
    float gap = 0.f;
    bool fit = false;
  };

  struct Copy
  {
    Role role;
    glm::vec3 origin;
    float yaw, scale;
    glm::vec2 center, direction, half;
  };

  inline glm::vec2 horizontal(glm::vec3 p) { return {p.x, p.z}; }

  // At a bend the line enters the tower through a side, not necessarily
  // through a corner. Intersect the center ray with the oriented rectangle.
  inline float inset(Part const& part, glm::vec2 forward, glm::vec2 axis)
  {
    float depth = std::abs(glm::dot(forward, axis));
    float side = std::abs(forward.x * axis.y - forward.y * axis.x);
    return .5f * part.scale * std::min(part.length() / std::max(.000001f, depth),
                                      part.width() / std::max(.000001f, side)) - part.embed;
  }

  inline std::vector<Copy> layout(std::vector<Node> const& nodes, Options const& options,
                                  std::vector<glm::vec3>* fittedNodes = nullptr)
  {
    auto const& parts = options.parts;
    auto const& wall = parts[Section];
    if (!wall.enabled || nodes.size() < 2 || nodes.size() > 201 || options.every < 0 ||
        !std::isfinite(options.gap)) throw std::invalid_argument("Choose a section and draw a path.");
    for (auto const& part : parts)
      if (part.enabled && (!(part.scale > 0) || !(part.length() > .001f) || !(part.width() > .001f)
          || !std::isfinite(part.embed) || !std::isfinite(part.scale * (part.length() + part.width()))))
        throw std::invalid_argument("A model has no usable horizontal bounds.");
    for (auto const& node : nodes)
      if (!std::isfinite(node.point.y)) throw std::invalid_argument("Invalid height at a path node.");
    std::vector<glm::vec2> axes;
    for (size_t i = 1; i < nodes.size(); ++i)
    {
      auto delta = horizontal(nodes[i].point - nodes[i - 1].point);
      if (!(glm::length(delta) >= .02f) || !std::isfinite(glm::length(delta)))
        throw std::invalid_argument("Move adjacent nodes farther apart.");
      axes.push_back(glm::normalize(delta));
    }
    auto joint = [&](size_t i) {
      auto role = i == 0 ? Start : i == nodes.size()-1 ? End : Between;
      return parts[role].enabled && (role != Between || nodes[i].joint) ? role : Roles;
    };
    auto direction = [&](size_t i, glm::vec2 current) {
      if (i == axes.size()) return current;
      auto turn = current + axes[i];
      if (glm::length(turn) < .001f) throw std::invalid_argument("A path cannot double back at a node.");
      return glm::normalize(turn);
    };

    std::vector<Copy> result;
    auto emitCopy = [&](Role role, glm::vec3 point, glm::vec2 axis, float scale) {
      if (result.size() >= 200) throw std::length_error("Limit of 200 objects. Shorten the path or increase section size.");
      auto const& part = parts[role];
      float yaw = std::atan2(axis.x, axis.y) + glm::radians((part.alongX() ? 0.f : 90.f) + 90.f * part.turns);
      // Noggit rotates the model's +X to +Z at yaw zero. Center the actual
      // bounds on the path even when the asset's origin is at one end.
      glm::vec2 x(std::sin(yaw), std::cos(yaw)), z(-x.y, x.x);
      auto center = horizontal(point);
      auto pivot = center - .5f * scale * ((part.low.x + part.high.x) * x + (part.low.z + part.high.z) * z);
      result.push_back({role, {pivot.x, point.y, pivot.y}, std::remainder(glm::degrees(yaw), 360.f),
                        scale, center, axis, .5f * scale * glm::vec2(part.length(), part.width())});
    };

    glm::vec3 start = nodes.front().point;
    if (fittedNodes) *fittedNodes = {start};
    auto front = axes.front();
    if (joint(0) == Start) emitCopy(Start, start, axes.front(), parts[Start].scale);
    for (size_t i = 0; i < axes.size(); ++i)
    {
      // Fixed-size runs snap to whole sections. Aim at the next requested
      // point from the actual previous joint, so rounding cannot accumulate.
      auto delta = horizontal(nodes[i+1].point - start);
      float distance = glm::length(delta);
      if (distance < .02f || (!options.fit && glm::dot(delta, axes[i]) <= 0))
        throw std::invalid_argument("Nodes too close for fixed size. Move the next node farther away.");
      auto axis = delta / distance;
      auto left = joint(i), right = joint(i+1);
      auto back = direction(i+1, axis);
      float gap = options.gap;
      float from = left == Roles ? 0 : inset(parts[left], front, axis) + gap;
      float to = right == Roles ? 0 : inset(parts[right], back, axis) + gap;
      float space = distance - from - to;
      int every = parts[Between].enabled ? options.every : 0;
      float middle = every ? parts[Between].length() * parts[Between].scale - 2.f * parts[Between].embed : 0;
      if (from < 0 || to < 0 || (every && middle <= .001f))
        throw std::invalid_argument("Joint depth is too large. Reduce Inset or increase the gap.");
      float unit = wall.length() * wall.scale;
      if (space <= .001f || unit + gap <= .001f || (every && middle + gap <= .001f))
        throw std::invalid_argument("Segment " + std::to_string(i + 1) + " is too short. Move the nodes apart or reduce the gap.");
      // Count only interior repeat joints. A tower on a node is emitted once.
      // Choose the closest full pattern, then distribute the residual evenly
      // over sections only. Towers always retain their own scale.
      float best = std::numeric_limits<float>::max();
      int count = 0;
      float length = unit;
      for (int n = 1; n <= 201; ++n)
      {
        int inserts = every ? (n - 1) / every : 0;
        float extras = inserts * middle + (n + inserts - 1) * gap;
        float error = std::abs(space - (n * unit + extras));
        float fit = (space - extras) / n;
        if (error < best && (!options.fit || (fit > .001f && fit + gap > .001f)))
        {
          best = error;
          count = n;
          if (options.fit) length = fit;
        }
        if (n * unit + extras >= space) break;
      }
      if (!count) throw std::invalid_argument("Cannot fit a section. Reduce the gap.");
      if (count > 200) throw std::length_error("Limit of 200 objects. Shorten the path or increase section size.");
      float cursor = from;
      int joints = every ? (count - 1) / every : 0;
      float run = from + count * length + joints * middle + (count + joints - 1) * gap + to;
      if (!(run > .001f) || !std::isfinite(run) || (left != Roles && from <= 0) || (right != Roles && to <= 0) ||
          gap <= -.5f * length || (every && gap <= -.5f * middle))
        throw std::invalid_argument("Too much overlap. Increase the edge gap.");
      auto at = [&](float offset) {
        return glm::vec3(start.x + axis.x * offset, glm::mix(start.y, nodes[i+1].point.y, offset / run),
                         start.z + axis.y * offset);
      };
      for (int k = 0; k < count; ++k)
      {
        if (every && k && k % every == 0)
        {
          emitCopy(Between, at(cursor + .5f * middle), axis, parts[Between].scale);
          cursor += middle + gap;
        }
        emitCopy(Section, at(cursor + .5f * length), axis, options.fit ? length / wall.length() : wall.scale);
        cursor += length + gap;
      }
      start = options.fit ? nodes[i+1].point : at(run);
      if (fittedNodes) fittedNodes->push_back(start);
      front = back;
      if (right != Roles) emitCopy(right, start, back, parts[right].scale);
    }
    return result;
  }
}

