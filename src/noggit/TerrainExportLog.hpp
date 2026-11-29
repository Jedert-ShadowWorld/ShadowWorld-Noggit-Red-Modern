// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#pragma once

#include <source_location>

class QString;

void LogTerrainExport(QString const& message,
                      std::source_location caller = std::source_location::current());
