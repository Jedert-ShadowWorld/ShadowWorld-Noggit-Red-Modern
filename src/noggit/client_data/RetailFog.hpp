// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
#include <glm/glm.hpp>
#include <algorithm>
#include <unordered_map>
#include <vector>

namespace Noggit::ClientData
{
  struct RetailFog
  {
    glm::vec4 density{}; // main, height layer, reference altitude, inverse height scale
    glm::vec4 range{};   // main start, main end, color transition distance, Retail weight
    glm::vec3 farColor{}, groundColor{}, farGroundColor{}; // ground fields carry FogHeightColor / EndFogHeightColor
    // LightData stores the constant term first. Missing height curves use x^3.
    glm::vec4 heightCurve{0.f, 0.f, 0.f, 1.f};
    glm::vec4 mainCurve{}, densityCurve{};
    glm::vec4 sun{};    // SunFogColor and strength
    glm::vec4 params{}; // FogStartOffset, FogZScalar, SunFogAngle, FogScaler
    float curveWeight = 0.f;

    static RetailFog blend(RetailFog const& a, RetailFog const& b, float t)
    {
      // Fade to legacy once. A missing track has no meaningful density or color.
      float const weight = glm::mix(a.range.w, b.range.w, t);
      if (weight <= 0.f) return {};
      float const f = t * b.range.w / weight;
      float const curves = glm::mix(a.curveWeight, b.curveWeight, f);
      float const c = curves > 0.f ? f * b.curveWeight / curves : f;
      return {glm::mix(a.density, b.density, f),
              {glm::mix(a.range.x, b.range.x, c), glm::mix(a.range.y, b.range.y, c),
               glm::mix(a.range.z, b.range.z, f), weight},
              glm::mix(a.farColor, b.farColor, f), glm::mix(a.groundColor, b.groundColor, f),
              glm::mix(a.farGroundColor, b.farGroundColor, f),
              glm::mix(a.heightCurve, b.heightCurve, f),
              glm::mix(a.mainCurve, b.mainCurve, c), glm::mix(a.densityCurve, b.densityCurve, c),
              glm::mix(a.sun, b.sun, f), glm::mix(a.params, b.params, f), curves};
    }
  };

  struct FogKey { int time; RetailFog value; };
  using FogTracks = std::unordered_map<unsigned, std::vector<FogKey>>;
  // Replaced with the other client light tables on project load. Preview only.
  inline FogTracks retailFogTracks;

  inline RetailFog sampleFog(FogTracks const& tracks, unsigned id, int time)
  {
    auto entry = tracks.find(id);
    if (entry == tracks.end() || entry->second.empty()) return {};
    auto const& keys = entry->second;
    if (keys.size() == 1) return keys.front().value;
    constexpr int day = 2880;
    time = (time % day + day) % day;
    auto it = std::upper_bound(keys.begin(), keys.end(), time,
        [](int t, FogKey const& key) { return t < key.time; });
    auto const& a = it == keys.begin() ? keys.back() : *(it - 1);
    auto const& b = it == keys.end() ? keys.front() : *it;
    int const start = a.time - (it == keys.begin() ? day : 0);
    int const end = b.time + (it == keys.end() ? day : 0);
    if (end <= start) return a.value;
    return RetailFog::blend(a.value, b.value, float(time - start) / float(end - start));
  }
}
