// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <string>
#include <unordered_map>

namespace Noggit::ClientData
{
  // The legacy DBC projection can store only the primary model. Keep the
  // original IDs even if a model cannot be resolved in the active listfile.
  struct RetailSky
  {
    unsigned id = 0, flags = 0, base = 0, celestial = 0;
    std::string celestialPath;
  };
  inline std::unordered_map<unsigned, RetailSky> retailSkiesByParam;
}
