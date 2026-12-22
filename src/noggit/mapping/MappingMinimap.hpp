#pragma once

#include <QJsonObject>

class MapView;

namespace Noggit::Mapping
{
  class SideView;
  QJsonObject getMinimap(MapView& view, SideView& assistant, QJsonObject const& args);
}
