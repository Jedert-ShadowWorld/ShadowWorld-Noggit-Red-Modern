#pragma once

#include "ModernMapDB2Writer.hpp"
#include <core/Table.h>
#include <QByteArray>

#include <map>
#include <set>
#include <string>
#include <vector>

namespace Noggit::ClientData
{
  struct LightingSqlTable
  {
    std::string name;
    std::uint32_t tableHash = 0;
    std::uint32_t layoutHash = 0;
    dbc::Table data;
    std::map<std::uint32_t, std::string> operations;
  };

  struct LightingSqlOutput
  {
    QByteArray sql;
    RetailLightingExportResult result;
  };

  LightingSqlOutput makeRetailLightingHotfixSql(std::vector<LightingSqlTable> const& tables,
    RetailLightingExportOptions const& options, std::uint32_t build);
}
