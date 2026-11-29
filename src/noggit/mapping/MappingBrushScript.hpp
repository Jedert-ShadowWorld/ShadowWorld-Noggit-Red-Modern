// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace Noggit::Mapping
{
  // Qt 5.15 QJsonObject::take can modify a shared string/array before detaching.
  // A preview must leave the caller's brush and the returned plan intact.
  inline QJsonValue takeField(QJsonObject& object, QString const& key)
  {
    auto value = object.value(key);
    object.remove(key);
    return value;
  }

  // An empty origin checks the factory without running the returned brush.
  QJsonArray planBrushScript(QString const& source, QJsonArray const& origin = {},
                             double radius = 1, int stroke = 1);

  constexpr int maxPatternDabs = 2048;
  // Returns ordered world positions in the horizontal terrain plane:
  //   polyline, ellipse, ring and square/rect dabs are [x, height, z];
  //   gradient_line dabs are [x, height, z, pressure] with pressure in [0, 1],
  // so a stroke can fade without being split into several requests.
  // Ring/square centers and gradient endpoints also accept [x, z] (height 0).
  QJsonArray planTextureStroke(QJsonObject const& args, double radius);
}
