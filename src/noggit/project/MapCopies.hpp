// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

class QWidget;

namespace Noggit::Project::MapCopies
{
  void createTerrainIndex(std::string const& directory, std::uint32_t flags,
                          std::vector<std::uint32_t> const& tiles);
  bool supported();
  void open(QWidget* parent, int sourceId, void (*created)(void*, int), void* context);
  int onSave(std::uint32_t sourceId);
}
