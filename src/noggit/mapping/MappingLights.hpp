#pragma once

#include <QJsonObject>

class MapView;

namespace Noggit::Mapping
{
  QJsonObject lightCommand(MapView& view, QString const& name, QJsonObject const& args);
}
