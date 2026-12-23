// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/mapping/PathLayout.hpp>

#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
  using namespace Noggit::Mapping::PathLayout;

  void require(bool ok, char const* message)
  {
    if (!ok) throw std::runtime_error(message);
  }

  bool near(float a, float b) { return std::abs(a - b) < .0001f; }
  bool near(glm::vec2 a, glm::vec2 b) { return near(glm::distance(a, b), 0.f); }

  Part box(float length, float width, float scale = 1.f)
  {
    return {{-.5f * length, 0, -.5f * width}, {.5f * length, 2, .5f * width}, scale, 0, true};
  }

  Options road()
  {
    Options options;
    options.fit = true;
    options.parts[Section] = box(4, 2);
    return options;
  }

  std::vector<Node> straight(float length)
  {
    return {{{0, 0, 0}}, {{length, 0, 0}}};
  }

  void alignment()
  {
    // Both models have an off-center pivot at a local displacement of (-4, +2).
    // At zero yaw local X points down +Z, while local Z points down -X.
    for (bool longX : {false, true})
    {
      auto options = road();
      auto& part = options.parts[Section];
      part = longX ? box(4, 2, 1.5f) : box(2, 4, 1.5f);
      part.low += glm::vec3(4, 0, -2);
      part.high += glm::vec3(4, 0, -2);
      for (int turns = 0; turns < 4; ++turns)
      {
        part.turns = turns;
        float length = turns % 2 ? 3.f : 6.f;
        for (auto axis : {glm::vec2(1, 0), glm::vec2(-1, 0), glm::vec2(0, 1), glm::vec2(0, -1)})
        {
          glm::vec3 start(20, 7, 30);
          auto copies = layout({{start}, {start + length * glm::vec3(axis.x, 0, axis.y)}}, options);
          require(copies.size() == 1, "Expected exactly one aligned section");
          auto const& c = copies.front();
          auto center = glm::vec2(20, 30) + .5f * length * axis;
          require(near(c.center, center) && near(c.direction, axis) && near(c.scale, 1.5f),
                  "Section failed to follow the selected direction");
          require(near(2 * c.half.x, length) && near(2 * c.half.y, 9.f - length),
                  "Quarter turn did not swap the footprint dimensions");
          auto x = axis;
          for (int i = 0; i < turns + (longX ? 0 : 1); ++i) x = glm::vec2(x.y, -x.x);
          glm::vec2 z(-x.y, x.x);
          auto yaw = glm::radians(c.yaw);
          require(near({std::sin(yaw), std::cos(yaw)}, x), "Model heading or quarter turn reversed");
          require(near(horizontal(c.origin) + c.scale * (4.f * x - 2.f * z), center) && near(c.origin.y, 7),
                  "Off-center model pivot did not compensate for yaw and scale");
        }
      }
    }
  }

  void fittedAndFixed()
  {
    auto options = road();
    options.parts[Start] = box(2, 2, 2);
    options.parts[End] = box(2, 2);
    options.gap = .5f;
    std::vector<Node> nodes{{{0, 1, 0}}, {{14.5f, 30, 0}}};
    for (bool fit : {true, false})
    {
      options.fit = fit;
      auto copies = layout(nodes, options);
      require(copies.size() == 4 && copies[0].role == Start && copies[1].role == Section &&
              copies[2].role == Section && copies[3].role == End, "Incorrect start or end tower");
      require(near(copies[0].scale, 2) && near(copies[3].scale, 1), "Fitting resized a tower");
      require(near(copies[1].scale, fit ? 1.25f : 1.f) && near(copies[2].scale, copies[1].scale),
              "Incorrect fitted or fixed section length");
      for (std::size_t i = 1; i < copies.size(); ++i)
      {
        auto const& a = copies[i - 1];
        auto const& b = copies[i];
        require(near(b.center.x - b.half.x - a.center.x - a.half.x, options.gap),
                "Gap changed at a section or tower seam");
      }
      float run = fit ? 14.5f : 12.5f;
      require(near(copies.front().center, {0, 0}) && near(copies.back().center, {run, 0}),
              "Incorrect terminal tower position");
      for (auto const& c : copies)
        require(near(c.origin.y, 1.f + 29.f * c.center.x / run), "Height does not follow the actual run");
    }
  }

  void joints()
  {
    {
      auto s = road();
      s.parts[End] = box(2,2);
      auto copies = layout(straight(13),s);
      require(copies.size() == 4 && copies[0].role == Section && copies[3].role == End &&
              near(copies[0].center.x,2.f) && near(copies[3].center.x,13.f),
              "An end tower must leave the start open");
    }
    {
      auto s = road();
      s.parts[Start] = s.parts[Between] = s.parts[End] = box(4,4);
      for (auto role : {Start,Between,End}) s.parts[role].embed = .5f;
      s.every = 1;
      auto copies = layout(straight(14),s);
      require(copies.size() == 5 && near(copies[1].scale,1.f) && near(copies[3].scale,1.f),
              "Tower overlap must not change the tower or wall size");
      for (int i = 1; i < 5; ++i)
        require(near(copies[i].center.x - copies[i-1].center.x,3.5f),"Wrong joint inset");
    }
    auto options = road();
    options.parts[Between] = box(6, 2);
    // A tower straddling a right angle intersects both center lines at its
    // narrow sides, sqrt(2) units from the pivot, even though its length is 6.
    float corner = 8.f + std::sqrt(2.f);
    auto bend = layout({{{0, 0, 0}}, {{corner, 0, 0}}, {{corner, 0, corner}}}, options);
    require(bend.size() == 5 && bend[2].role == Between && near(bend[2].center, {corner, 0}) &&
            near(bend[2].yaw, 45), "Expected one bisecting tower at the bend");
    require(near(bend[1].center, {6, 0}) && near(bend[3].center, {corner, std::sqrt(2.f) + 2}) &&
            near(bend[1].scale, 1) && near(bend[3].scale, 1), "Sections missed the tower sides");

    options.parts[Between] = box(2, 2);
    auto selected = layout({{{0, 0, 0}}, {{4, 0, 0}, false}, {{9, 0, 0}, true}, {{14, 0, 0}}}, options);
    require(selected.size() == 4 && selected[0].role == Section && selected[1].role == Section &&
            selected[2].role == Between && selected[3].role == Section && near(selected[2].center, {9, 0}),
            "A manual tower must appear only at the selected node");

    options.parts[Start] = options.parts[End] = box(2, 2);
    options.every = 2;
    auto repeated = layout(straight(30), options);
    std::array<Role, 10> roles{Start, Section, Section, Between, Section, Section, Between, Section, Section, End};
    std::array<float, 10> centers{0, 3, 7, 10, 13, 17, 20, 23, 27, 30};
    require(repeated.size() == roles.size(), "Unexpected repeat count or double terminal tower");
    for (std::size_t i = 0; i < repeated.size(); ++i)
      require(repeated[i].role == roles[i] && near(repeated[i].center.x, centers[i]),
              "Tower repeat interval must count sections only");
  }

  void lockedJoints()
  {
    auto options = road();
    options.fit = Options{}.fit;
    require(!options.fit, "New paths must default to fixed scale");
    std::vector<glm::vec3> snapped;
    auto copies = layout({{{0,0,0}},{{5.8f,0,0}},{{11.6f,0,0}},{{17.4f,0,0}}}, options, &snapped);
    require(copies.size() == 4 && snapped.size() == 4 && near(snapped.back().x,16),
            "Length rounding accumulated across multiple segments");
    for (size_t i = 0; i < copies.size(); ++i)
      require(near(copies[i].scale,1) && near(copies[i].center.x,i*4.f + 2), "Locked row drift or resize");

    auto scaled = options;
    scaled.parts[Section] = box(4.137f,.2f,1123.f/1024.f);
    auto fixed = layout(straight(23),scaled);
    for (auto const& c : fixed)
      require(c.scale == scaled.parts[Section].scale,"Locked placement must preserve an exact ADT scale");

    // A standalone post with the same geometry is already part of the fence
    // at its positive X end. Bounds extend half a post past the contact plane.
    struct Vertex { glm::vec3 position; };
    std::vector<Vertex> fence, post;
    auto& rail = options.parts[Section];
    rail.low = {-4,0,-.1f};
    rail.high = {.1f,2,.1f};
    Part joint = box(.2f,.2f);
    for (float x : {-.1f,.1f}) for (float y : {0.f,2.f}) for (float z : {-.1f,.1f})
      post.push_back({{x,y,z}});
    fence = post;
    fence.push_back({{-4,1,0}});
    int end = sharedPost(rail,joint,fence,post);
    require(end == 1, "Built-in post missed");
    post[0].position.y += .2f;
    require(!sharedPost(rail,joint,fence,post), "Another mesh with equal bounds lost its Between object");
    rail.turns = 1;
    require(!joinBuiltInPost(rail,joint,end), "Incorrect contact after a quarter turn");
    rail.turns = 0;
    require(joinBuiltInPost(rail,joint,end) && near(rail.length(),4), "Wrong post contact");
    copies = layout({{{0,0,0}},{{8,0,0}},{{8,0,4}}},options);
    require(copies.size() == 3 && near(horizontal(copies[1].origin),{8,0})
         && near(horizontal(copies[2].origin),{8,4}),"Fence pivot did not meet the post at the bend");

    options = road();
    options.fit = false;
    options.every = 1;
    options.parts[Between] = box(1,1);
    copies = layout({{{0,0,0}},{{9.5f,0,0}},{{19,0,0}}},options);
    require(copies.size() == 7 && copies[3].role == Between, "Extra post at a repeat boundary");
    for (size_t i = 0; i < copies.size(); ++i)
      require(near(copies[i].scale,1) && copies[i].role == (i % 2 ? Between : Section),
              "Repeated tower doubled at a fixed joint");
  }

  template<class Error = std::invalid_argument>
  void rejects(std::vector<Node> const& nodes, Options const& options, char const* message)
  {
    try { layout(nodes, options); }
    catch (Error const&) { return; }
    throw std::runtime_error(message);
  }

  void limits()
  {
    auto options = road();
    require(layout(straight(800), options).size() == 200, "The 200th copy must be allowed");
    rejects<std::length_error>(straight(804), options, "Accepted 201 sections");
    options.parts[End] = box(2, 2);
    rejects<std::length_error>(straight(801), options, "Tower bypassed the total object limit");
    rejects(straight(1), options, "No space remains for sections after the tower");
    rejects({}, options, "Accepted empty path");
    auto invalidHeight = straight(4);
    invalidHeight.back().point.y = std::numeric_limits<float>::quiet_NaN();
    rejects(invalidHeight, options, "Accepted a non-finite elevation");
    rejects({{{0, 0, 0}}, {{0, 1, 0}}}, options, "Accepted vertical path");
    rejects({{{0, 0, 0}}, {{4, 0, 0}}, {{0, 0, 0}}}, options, "Accepted a U-turn");
    rejects(straight(4), Options{}, "Accepted missing section");
    options = road();
    options.parts[Section].high.z = options.parts[Section].low.z;
    rejects(straight(4), options, "Accepted zero-width bounds");
    options = road();
    options.every = -1;
    rejects(straight(4), options, "Accepted negative repeat interval");
    options = road();
    options.fit = false;
    options.parts[Start] = options.parts[End] = box(1, 1);
    options.gap = -2.5f;
    rejects(straight(.1f), options, "Tower overlap collapsed the fixed run to zero");
    options.gap = -.5f;
    rejects(straight(4), options, "Gap consumed half the tower length");
    options.gap = -.25f;
    require(layout(straight(4.5f), options).size() == 3, "Small intentional overlap must remain valid");
    options = road();
    options.gap = -4;
    rejects(straight(4), options, "Accepted zero pitch");
    options.gap = std::numeric_limits<float>::infinity();
    rejects(straight(4), options, "Accepted infinite gap");
  }
}

int main()
try
{
  alignment();
  fittedAndFixed();
  joints();
  lockedJoints();
  limits();
}
catch (std::exception const& error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
