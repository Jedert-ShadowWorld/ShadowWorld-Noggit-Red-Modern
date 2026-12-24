// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
#include <charconv>
#include <string_view>

namespace Noggit::Rendering
{
  struct RetailClutter
  {
    // When the editing client has no graphics preferences, preview at high
    // density and keep the existing editor visibility radius.
    int density = 128;
    int distance = 300;

    void readSetting(std::string_view line)
    {
      if (!line.starts_with("SET ")) return;
      line.remove_prefix(4);
      auto const split = line.find_first_of(" \t");
      if (split == line.npos) return;
      auto const name = line.substr(0, split);
      if (name != "groundEffectDensity" && name != "groundEffectDist") return;
      auto const first = line.find_first_not_of(" \t", split);
      if (first == line.npos) return;
      line.remove_prefix(first);
      line = line.substr(0, line.find_first_of(" \t\r\n"));
      if (line.size() >= 2 && line.front() == '"' && line.back() == '"')
        line = line.substr(1, line.size() - 2);
      int value = 0;
      auto const end = line.data() + line.size();
      auto const [ptr, error] = std::from_chars(line.data(), end, value);
      if (error != std::errc{} || ptr != end) return;
      if (name == "groundEffectDensity")
      {
        if (value >= 16 && value <= 256) density = value;
      }
      else if (value >= 0 && value <= 2000) distance = value;
    }
  };
}
