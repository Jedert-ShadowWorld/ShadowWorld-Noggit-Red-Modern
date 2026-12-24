// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/RetailGroundEffects.hpp>
#include <noggit/rendering/RetailClutter.hpp>
#include <noggit/rendering/DetailDoodadBounds.hpp>
#include <noggit/GroundEffectAsset.hpp>

#include <limits>
#include <stdexcept>

namespace
{
  using namespace Noggit::DetailDoodads;

  void check(bool passed, char const* message)
  {
    if (!passed) throw std::runtime_error(message);
  }

  void distribution(std::array<int, 4> weights)
  {
    DoodadChoices choices;
    choices.build(weights, true);
    std::array<int, 4> counts{};
    for (unsigned i = 0; i < choices.cycle.size(); ++i)
    {
      ++counts.at(choices.slot(0, i, 1));
      check(choices.slot(1, i, 1) == choices.slot(0, i + 1, 1), "choice depends on traversal order");
    }
    check(counts == weights, "Retail variant dropped or weight changed");
  }
}

int main()
{
  math::frustum const view(glm::mat4(1.f));
  for (int axis = 0; axis < 3; ++axis)
    for (float sign : {-1.f, 1.f})
    {
      Noggit::Rendering::DetailDoodadBounds bounds;
      glm::vec3 v(0.f);
      v[axis] = 3.f * sign;
      bounds.include(v);
      check(!bounds.visible(view), "off-screen batch submitted");
      v[axis] = sign;
      bounds.include(v);
      check(bounds.visible(view), "edge geometry rejected");
      bounds.include(-3.f * v);
      check(bounds.visible(view), "spanning batch rejected");
    }
  Noggit::Rendering::RetailClutter cvars;
  cvars.readSetting("SET groundEffectDensity \"96\"\r\n");
  cvars.readSetting("SET groundEffectDist 260");
  cvars.readSetting("SET groundEffectDist 2501");
  cvars.readSetting("SET groundEffectDensity 32junk");
  cvars.readSetting("SET groundEffectDensityOverride 72");
  check(cvars.density == 96 && cvars.distance == 260, "preview CVar parsing");
  cvars.readSetting("SET groundEffectDist \"0\"");
  check(cvars.distance == 0, "deliberately disabled ground details");
  using namespace Noggit::DetailDoodads;
  std::uint8_t shadow[64 * 64]{};
  shadow[0] = 85;
  shadow[63 * 64] = 53;
  shadow[63] = 11;
  check(sampleShadow(shadow, 0.f, 0.f) == 85, "MCSH top-left edge sampled a neighbor");
  check(sampleShadow(shadow, 8.f, 0.f) == 11 && sampleShadow(shadow, 0.f, 8.f) == 53,
        "MCSH row/column or clamp mismatch");
  check(sampleShadow(shadow, 0.0625f, 0.0625f) == 85, "MCSH texel center");
  check(sampleShadow(shadow, 0.125f, 0.0625f) == 43, "MCSH horizontal edge interpolation");
  check(sampleShadow(shadow, 0.125f, 0.125f) == 21, "MCSH bilinear interpolation");
  check(sampleShadow(shadow, 8.f, 8.f) == 0, "clear MCSH texel darkened");
  // GroundEffectTexture D93D5678, GroundEffectDoodad CFD94A21.
  distribution({5, 74, 4, 17});    // 204795
  distribution({25, 30, 25, 20});  // 200883, variants 2 and 3 share ID 4823
  distribution({80, 4, 10, 6});    // 198329
  distribution({1, 1, 8, 90});     // 197391, beach detail
  distribution({0, 0, 0, 100});
  distribution({0, 5, 3, 5});
  DoodadChoices choices;
  choices.build({0, 0, 0, 0}, true);
  check(choices.cycle.size() == 16 && choices.slot(0, 1, 8) == 1, "empty weight fallback");
  choices.build({5, 74, 4, 17}, true);
  std::array<int, 4> selected{};
  for (unsigned i = 0; i < 16; ++i)
    for (unsigned j = 0; j < 7; ++j)
      ++selected.at(choices.slot(i, j, 7));
  check(*std::min_element(selected.begin(), selected.end()) > 0, "204795 variant starvation");
  choices.build({25, 30, 25, 20}, false);
  for (unsigned i = 0; i < 16; ++i)
    check(choices.slot(i, 0, 10) == 3, "legacy stride-13 overwrite changed");
  choices.build({4, 4, 4, 4}, false);
  auto const legacy = choices.cycle;
  choices.build({4, 4, 4, 4}, true);
  check(legacy == choices.cycle, "16-weight sequence changed");

  check(fileDataId("filedataid:6758817", true) == 6758817, "4821 file mapping");
  auto const tall = Variation::fromRow(1.f, 1.5f, 0.f, 360.f);
  check(tall.scale(-1.f) == 1.f && tall.scale(1.f) == 1.5f, "4821/4822 scale");
  auto const small = Variation::fromRow(0.5f, 0.9f, 0.f, 360.f);
  check(std::abs(small.scale(0.f) - 0.7f) < 1.e-6f, "4740 scale");
  auto const limited = Variation::fromRow(0.67f, 1.33f, 280.f, 360.f);
  check(std::abs(limited.angle(-1.f) - 4.886922f) < 1.e-5f, "3977 rotation units");
  auto const fixed = Variation::fromRow(1.f, 1.f, 0.f, 0.f);
  check(fixed.scale(1.f) == 1.f && fixed.angle(1.f) == 0.f, "fixed transform");
  auto const invalid = Variation::fromRow(-1.f, 0.f, std::numeric_limits<float>::quiet_NaN(), 1.f);
  check(invalid.scale(0.f) == 1.f && invalid.angle(1.f) > 6.f, "invalid transform fallback");

  // The G02 sets together reference five distinct TXIDs.
  int textures[5]{};
  DrawGroups sand{true, 1024}, legacySand{false, 1024};
  for (auto mode : {4, 2, 1, 4, 1})
  {
    check(sand.add(&textures[0], mode, 4, 6, mode), "Retail sand material rejected");
    check(legacySand.add(&textures[0], mode, 4, 6, mode), "legacy sand rejected");
  }
  sand.orderMaterials();
  check(sand.groups.size() == 3 && sand.groups[0].blend == 1 && sand.groups[1].blend == 2
        && sand.groups[2].blend == 4 && sand.groups[0].members.size() == 2
        && sand.groups[2].members.size() == 2, "mixed or reordered sand materials");
  check(legacySand.groups.size() == 1 && legacySand.groups.front().blend == 1,
        "non-Retail details changed blending");
  DrawGroups modern{true, 1024}, old{false, 1024};
  for (unsigned i = 0; i < 5; ++i)
  {
    check(modern.add(&textures[i], i, 16, 24), "fifth Retail texture lost");
    check(old.add(&textures[i], i, 16, 24) == (i < 4), "legacy cap changed");
  }
  check(modern.add(&textures[0], 5, 16, 24) && modern.groups.size() == 5, "unnecessary split");
  check(modern.add(&textures[0], 6, 48, 978) && modern.groups.size() == 6, "index overflow dropped");
  check(modern.vertexCount == 144 && modern.indexCount == 1122, "wrong merged ranges");
  std::vector<std::uint16_t> indices(65536);
  indices.insert(indices.end(), {7, 4, 12});
  auto const span = vertexSpan(indices, 13, 65536, 3);
  check(span.start == 4 && span.count == 9, "skin lookup offset truncated");
  check(!vertexSpan(indices, 12, 65536, 3).count, "invalid vertex accepted");
  check(!vertexSpan(indices, 13, 65536, 6).count, "truncated indices accepted");
}
