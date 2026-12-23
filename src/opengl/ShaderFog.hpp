// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once
#include <QFile>
#include <QFileInfo>
#include <stdexcept>

namespace OpenGL
{
  // Resolve the shared GLSL routines identically in Qt resources and disk-based GL tests.
  inline QByteArray expandFog(QByteArray source, QFile const& shader)
  {
    auto expand = [&](char const* directive, QString const& name)
    {
      if (!source.contains(directive)) return;
      QFile include(QFileInfo(shader).path() + "/" + name);
      if (!include.open(QIODevice::ReadOnly | QIODevice::Text))
        throw std::runtime_error("Cannot read " + name.toStdString());
      source.replace(directive, include.readAll());
    };
    expand("#include \"fog.glsl\"", QStringLiteral("fog.glsl"));
    expand("#include \"dynamic_shadows.glsl\"", QStringLiteral("dynamic_shadows.glsl"));
    expand("#include \"map_lighting.glsl\"", QStringLiteral("map_lighting.glsl"));
    expand("#include \"liquid_optics.glsl\"", QStringLiteral("liquid_optics.glsl"));
    return source;
  }
}
