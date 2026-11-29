#pragma once
#include <functional>
#include <QStringList>
class MapView;
class QMenu;
namespace Noggit::Scripting { class scripting_tool; }

namespace Noggit::Mapping
{
  void addMenu(MapView& view, QMenu& menu, Scripting::scripting_tool* scripts,
               std::function<bool()> ready, std::function<bool(QStringList&)> save);
}
