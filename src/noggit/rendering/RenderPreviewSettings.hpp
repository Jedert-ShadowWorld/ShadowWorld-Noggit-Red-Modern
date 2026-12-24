// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <QtCore/QSettings>

namespace Noggit::Rendering
{
  // Only the viewport persists these choices. Map files and minimap exports have their own settings.
  struct RenderPreviewSettings
  {
    bool bakedShadows;
    bool dynamicShadows;
    int waterOptics;

    static int opticsForFrame(int mode, bool waterVisible)
    {
      return waterVisible && mode >= 0 && mode <= 3 ? mode : 0;
    }

    static RenderPreviewSettings load(QSettings const& settings)
    {
      return {settings.value("render/baked_shadows", false).toBool(),
              settings.value("render/dynamic_shadows", false).toBool(),
              opticsForFrame(settings.value("render/water_optics", 0).toInt(), true)};
    }

    static void saveBakedShadows(QSettings& settings, bool enabled)
    {
      settings.setValue("render/baked_shadows", enabled);
    }

    static void saveDynamicShadows(QSettings& settings, bool enabled)
    {
      settings.setValue("render/dynamic_shadows", enabled);
    }

    static void saveWaterOptics(QSettings& settings, int mode)
    {
      settings.setValue("render/water_optics", opticsForFrame(mode, true));
    }
  };
}
