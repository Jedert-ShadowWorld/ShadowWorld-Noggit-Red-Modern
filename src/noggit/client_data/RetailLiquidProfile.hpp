// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <algorithm>
#include <array>
#include <compare>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace Noggit::ClientData::Liquid
{
  struct Texture
  {
    std::string pattern;
    unsigned frames = 0;
  };

  struct Reference
  {
    std::uint32_t fileId = 0;
    int type = -1; // -1 is a file, 0/1/2 are procedural depth textures.
  };

  struct Profile
  {
    unsigned material = 0;
    std::array<Texture, 6> textures;
    std::array<std::uint32_t, 3> colors{};
    std::array<float, 38> parameters{};
    float maxDarkenDepth = 0, fogDarken = 0, ambientDarken = 0, directDarken = 0;
    std::map<unsigned, Reference> references;

    // OrderIndex is a flat sequence, not a layer number. A static texture
    // can declare zero frames. Procedural entries consume an index too.
    unsigned firstFrame(unsigned slot) const
    {
      unsigned index = 0;
      for (unsigned i = 0; i < slot; ++i)
        if (!textures[i].pattern.empty())
          index += std::max(1u, textures[i].frames);
      return index;
    }

    bool ocean() const
    {
      // Some procedural water rows have no animated sequence in front
      // of the depth slot. Trust the relation regardless of its position.
      for (auto const& [index, ref] : references)
        if (!ref.fileId && ref.type >= 0)
          return ref.type == 0;
      return std::any_of(textures.begin(), textures.end(), [](Texture const& texture) {
        return texture.pattern == "proceduralOceanDepthTex";
      });
    }
  };

  // Replaced with the active project's native tables alongside the MH2O layouts.
  inline std::map<unsigned, Profile> profiles;

  struct Frame
  {
    std::uint32_t fileId;
    std::string path;
    auto operator<=>(Frame const&) const = default;
  };

  // Never send an arbitrary DB2 string to printf. The client tables use
  // one-based %d sequences. Prefer explicit IDs, including unlisted assets.
  template<class Exists>
  std::vector<Frame> resolve(Profile const& profile, unsigned slot, Exists exists)
  {
    auto const& texture = profile.textures.at(slot);
    if (texture.pattern.empty() || texture.frames > 255) return {};
    auto const count = std::max(1u, texture.frames);
    auto const start = profile.firstFrame(slot);
    auto const placeholder = texture.pattern.find("%d");
    std::vector<Frame> result;
    for (unsigned i = 0; i < count; ++i)
    {
      auto const ref = profile.references.find(start + i);
      if (ref != profile.references.end())
      {
        if (ref->second.type >= 0 && !ref->second.fileId) return {};
        Frame byId{ref->second.fileId, {}};
        if (byId.fileId && exists(byId))
        {
          result.push_back(byId);
          continue;
        }
      }

      Frame byPath{0, texture.pattern};
      if (placeholder != std::string::npos)
        byPath.path.replace(placeholder, 2, std::to_string(i + 1));
      else if (count > 1)
        return {};
      if (byPath.path.find('%') != std::string::npos || !exists(byPath)) return {};
      result.push_back(std::move(byPath));
    }
    return result;
  }
}
