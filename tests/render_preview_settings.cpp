// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/rendering/RenderPreviewSettings.hpp>

#include <QTemporaryDir>

#include <iostream>
#include <stdexcept>

using Noggit::Rendering::RenderPreviewSettings;

namespace
{
  void require(bool condition, char const* message)
  {
    if (!condition)
      throw std::runtime_error(message);
  }
}

int main()
try
{
  QTemporaryDir directory;
  require(directory.isValid(), "Cannot create isolated preview settings");
  auto const path = directory.filePath("render.ini");
  auto reload = [&]
  {
    QSettings settings(path, QSettings::IniFormat);
    return RenderPreviewSettings::load(settings);
  };
  auto const defaults = reload();
  require(!defaults.bakedShadows && !defaults.dynamicShadows && defaults.waterOptics == 0,
          "Unexpected first-run preview settings");

  for (int shadows = 0; shadows < 4; ++shadows)
  {
    bool const baked = (shadows & 1) != 0;
    bool const dynamic = (shadows & 2) != 0;
    for (int mode = 0; mode < 4; ++mode)
    {
      {
        QSettings settings(path, QSettings::IniFormat);
        RenderPreviewSettings::saveBakedShadows(settings, baked);
        RenderPreviewSettings::saveDynamicShadows(settings, dynamic);
        RenderPreviewSettings::saveWaterOptics(settings, mode);
        settings.sync();
        require(settings.status() == QSettings::NoError, "Cannot persist preview settings");
      }
      auto const saved = reload();
      require(saved.bakedShadows == baked && saved.dynamicShadows == dynamic && saved.waterOptics == mode,
              "Changing one preview option changed another");
      require(RenderPreviewSettings::opticsForFrame(saved.waterOptics, false) == 0,
              "Hidden water requested an optical pass");
      require(RenderPreviewSettings::opticsForFrame(saved.waterOptics, true) == mode,
              "Showing water lost the selected mode");
    }
  }

  QSettings settings(path, QSettings::IniFormat);
  RenderPreviewSettings::saveBakedShadows(settings, false);
  auto const withoutBaked = RenderPreviewSettings::load(settings);
  require(!withoutBaked.bakedShadows && withoutBaked.dynamicShadows && withoutBaked.waterOptics == 3,
          "Shift+F4 changed dynamic shadows or water");
  RenderPreviewSettings::saveBakedShadows(settings, true);
  RenderPreviewSettings::saveDynamicShadows(settings, false);
  auto const withoutDynamic = RenderPreviewSettings::load(settings);
  require(withoutDynamic.bakedShadows && !withoutDynamic.dynamicShadows && withoutDynamic.waterOptics == 3,
          "Dynamic shadows changed baked shadows or water");
  RenderPreviewSettings::saveDynamicShadows(settings, true);
  for (int mode : {-1, 4, 255})
  {
    settings.setValue("render/water_optics", mode);
    auto const saved = RenderPreviewSettings::load(settings);
    require(saved.waterOptics == 0 && saved.bakedShadows && saved.dynamicShadows,
            "Invalid optics must fall back to basic water and preserve both shadow flags");
  }
  return 0;
}
catch (std::exception const& error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
