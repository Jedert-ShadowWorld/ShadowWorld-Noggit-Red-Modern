// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/formats/WmoPlaneGroup.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace Noggit::Format
{
  // MODR is a visibility link. Each WMO placement owns just one runtime
  // instance (including particle and ribbon state) for a selected MODD.
  template<class Instance>
  class WmoDoodads
  {
  public:
    template<class Groups, class Sets>
    void reset(std::vector<Instance> const& models, Groups const& groups, Sets const& sets,
               std::span<std::uint16_t const> selected, bool retail)
    {
      _instances.clear();
      _refs.clear();
      _byGroup.clear();
      _seen.clear();
      if (models.empty() || sets.empty()) return;

      // Only MODD indices addressable by a 16-bit MODR need a slot.
      constexpr std::uint32_t missing = 65536;
      std::vector<std::uint32_t> lookup(std::min<std::size_t>(models.size(), missing), missing);
      auto included = [&](std::uint16_t ref)
      {
        auto contains = [&](std::uint16_t set)
        {
          if (set >= sets.size()) return false;
          auto const& range = sets[set];
          return range.start >= 0 && ref >= range.start && ref - range.start < range.size;
        };
        // Set_$DefaultGlobal is active alongside every MODF / Retail set.
        return contains(0) || std::any_of(selected.begin(), selected.end(), contains);
      };
      _byGroup.resize(groups.size());
      for (std::size_t i = 0; i < groups.size(); ++i)
      {
        auto const& group = groups[i];
        if (isWmoHelperGroup(retail, group.groupFlags())) continue;
        for (auto ref : group.doodad_ref())
        {
          if (ref >= lookup.size()) continue;
          auto& slot = lookup[ref];
          if (slot == missing)
          {
            if (!included(ref)) continue;
            slot = static_cast<std::uint32_t>(_refs.size());
            _refs.push_back(ref);
          }
          _byGroup[i].push_back(slot);
        }
      }
      _instances.reserve(_refs.size());
      for (auto ref : _refs) _instances.emplace_back(models[ref]);
      _seen.resize(_refs.size());
    }

    template<class Visit>
    void forEach(Visit visit)
    {
      for (std::size_t i = 0; i < _instances.size(); ++i)
        visit(_instances[i], _refs[i]);
    }

    template<class Visible, class Visit>
    void forEachVisible(Visible visible, Visit visit)
    {
      // Mark the union before visiting to keep submission order stable
      // across group boundaries and to avoid allocations on each frame.
      std::fill(_seen.begin(), _seen.end(), 0);
      for (std::size_t i = 0; i < _byGroup.size(); ++i)
        if (!_byGroup[i].empty() && visible(i))
          for (auto slot : _byGroup[i]) _seen[slot] = 1;
      for (std::size_t i = 0; i < _instances.size(); ++i)
        if (_seen[i]) visit(_instances[i], _refs[i]);
    }

  private:
    std::vector<Instance> _instances;
    std::vector<std::uint16_t> _refs;
    std::vector<std::vector<std::uint32_t>> _byGroup;
    std::vector<std::uint8_t> _seen;
  };
}
