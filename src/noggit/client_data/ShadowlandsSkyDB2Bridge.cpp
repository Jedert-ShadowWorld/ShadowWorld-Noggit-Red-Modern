// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <noggit/client_data/ShadowlandsSkyDB2Bridge.hpp>
#include <noggit/client_data/ModernMapDB2Writer.hpp>
#include <noggit/client_data/RetailLightCoordinates.hpp>
#include <noggit/client_data/RetailFog.hpp>
#include <noggit/client_data/RetailSky.hpp>
#include <cmath>

#include <noggit/DBC.h>
#include <noggit/Log.h>
#include <noggit/project/CurrentProject.hpp>

#include <blizzard-archive-library/include/ClientFile.hpp>
#include <blizzard-database-library/include/BlizzardDatabase.h>
#include <blizzard-database-library/include/stream/StreamReader.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
  constexpr float legacy_sky_coordinate_scale = 36.0f;
  constexpr std::size_t modern_color_count = 18;
  constexpr std::size_t modern_float_count = 6;
  constexpr std::size_t max_band_entries = 16;

  struct TimedColor
  {
    int time = 0;
    std::uint32_t value = 0;
  };

  struct TimedFloat
  {
    int time = 0;
    float value = 0.0f;
  };

  struct ModernParamData
  {
    std::uint32_t id = 0;
    std::uint32_t skybox_id = 0;
    std::uint32_t cloud_type_id = 0;
    std::uint32_t flags = 0;
    bool highlight_sky = false;
    float glow = 0.5f;
    float water_shallow_alpha = 0.5f;
    float water_deep_alpha = 1.0f;
    float ocean_shallow_alpha = 0.75f;
    float ocean_deep_alpha = 1.0f;
    std::array<std::vector<TimedColor>, modern_color_count> colors;
    std::array<std::vector<TimedFloat>, modern_float_count> floats;
  };

  std::uint32_t uint_value(BlizzardDatabaseLib::Structures::BlizzardDatabaseRow const& row,
                           std::string const& field)
  {
    auto const found = row.Columns.find(field);
    if (found == row.Columns.end() || found->second.Value.empty())
      throw std::runtime_error("Modern DB2 row is missing numeric field " + field + ".");

    return static_cast<std::uint32_t>(std::stoul(found->second.Value));
  }

  std::uint32_t uint_value_or(BlizzardDatabaseLib::Structures::BlizzardDatabaseRow const& row,
                              std::string const& field,
                              std::uint32_t fallback = 0)
  {
    auto const found = row.Columns.find(field);
    if (found == row.Columns.end() || found->second.Value.empty())
      return fallback;

    try
    {
      return static_cast<std::uint32_t>(std::stoul(found->second.Value));
    }
    catch (...)
    {
      return fallback;
    }
  }

  std::uint32_t row_id(BlizzardDatabaseLib::Structures::BlizzardDatabaseRow const& row)
  {
    if (row.RecordId >= 0)
      return static_cast<std::uint32_t>(row.RecordId);
    return uint_value(row, "ID");
  }

  std::uint32_t relation_id(BlizzardDatabaseLib::Structures::BlizzardDatabaseRow const& row,
                            std::string const& field)
  {
    auto const found = row.Columns.find(field);
    if (found == row.Columns.end())
      throw std::runtime_error("Modern DB2 row is missing relation field " + field + ".");
    if (!found->second.Value.empty())
      return static_cast<std::uint32_t>(std::stoul(found->second.Value));
    if (found->second.ReferenceId >= 0)
      return static_cast<std::uint32_t>(found->second.ReferenceId);
    throw std::runtime_error("Modern DB2 relation field " + field + " has no value.");
  }

  std::vector<float> float_array(BlizzardDatabaseLib::Structures::BlizzardDatabaseRow const& row,
                                 std::string const& field)
  {
    auto const found = row.Columns.find(field);
    if (found == row.Columns.end())
      throw std::runtime_error("Modern DB2 row is missing array field " + field + ".");
    std::vector<float> values;
    values.reserve(found->second.Values.size());
    for (auto const& value : found->second.Values)
      values.push_back(std::stof(value));
    return values;
  }

  std::vector<std::uint32_t> uint_array(BlizzardDatabaseLib::Structures::BlizzardDatabaseRow const& row,
                                        std::string const& field)
  {
    auto const found = row.Columns.find(field);
    if (found == row.Columns.end())
      throw std::runtime_error("Modern DB2 row is missing array field " + field + ".");
    std::vector<std::uint32_t> values;
    values.reserve(found->second.Values.size());
    for (auto const& value : found->second.Values)
      values.push_back(static_cast<std::uint32_t>(std::stoul(value)));
    return values;
  }

  std::shared_ptr<BlizzardDatabaseLib::Stream::IMemStream> open_db2_from_casc(
      std::shared_ptr<BlizzardArchive::ClientData> const& client_data,
      std::string const& filename)
  {
    BlizzardArchive::ClientFile file(filename, client_data.get());
    if (file.isEof() || file.getSize() == 0)
      throw std::runtime_error("Could not open modern DB2 from CASC: " + filename);
    return std::make_shared<BlizzardDatabaseLib::Stream::IMemStream>(file.getBuffer(), file.getSize());
  }

  // Keep the compatibility renderer's row access, but use the layout-aware
  // Retail reader, including WDC copy records and relationship fields.
  std::vector<BlizzardDatabaseLib::Structures::BlizzardDatabaseRow> sky_rows(
      std::string const& name, std::vector<std::string> const& columns,
      std::shared_ptr<BlizzardArchive::ClientData> const& client_data)
  {
    std::vector<BlizzardDatabaseLib::Structures::BlizzardDatabaseRow> rows;
    auto project = Noggit::Project::CurrentProject::get();
    if (project->projectVersion != Noggit::Project::ProjectVersion::RETAIL)
    {
      auto& table = project->ClientDatabase->LoadTable(name, [&client_data](std::string const& filename)
      { return open_db2_from_casc(client_data, filename); });
      for (std::uint32_t i = 0; i < table.RecordCount(); ++i)
        rows.push_back(table.RecordByPosition(i));
      return rows;
    }

    for (auto const& values : Noggit::ClientData::supplementalRows(name, {}, columns))
    {
      BlizzardDatabaseLib::Structures::BlizzardDatabaseRow row;
      for (std::size_t i = 0; i < columns.size(); ++i)
      {
        auto const& field = columns[i];
        auto const bracket = field.find('[');
        auto value = values.at(static_cast<int>(i)).toStdString();
        if (bracket == std::string::npos)
          row.Columns[field].Value = std::move(value);
        else
          row.Columns[field.substr(0, bracket)].Values.push_back(std::move(value));
      }
      rows.push_back(std::move(row));
    }
    return rows;
  }

  void append_color(ModernParamData& param, std::size_t index, int time, std::uint32_t value)
  {
    if (index < param.colors.size())
      param.colors[index].push_back({time, value});
  }

  void append_float(ModernParamData& param, std::size_t index, int time, float value)
  {
    if (index < param.floats.size())
      param.floats[index].push_back({time, value});
  }

  void write_legacy_color_band(DBCFile::Record record,
                               std::vector<TimedColor> const& values)
  {
    auto const count = std::min(values.size(), max_band_entries);
    record.write(LightIntBandDB::Entries, static_cast<std::uint32_t>(count));
    for (std::size_t i = 0; i < max_band_entries; ++i)
    {
      record.write(LightIntBandDB::Times + i, i < count ? static_cast<std::uint32_t>(values[i].time) : 0u);
      record.write(LightIntBandDB::Values + i, i < count ? values[i].value : 0u);
    }
  }

  void write_legacy_float_band(DBCFile::Record record,
                               std::vector<TimedFloat> const& values)
  {
    auto const count = std::min(values.size(), max_band_entries);
    record.write(LightFloatBandDB::Entries, static_cast<std::uint32_t>(count));
    for (std::size_t i = 0; i < max_band_entries; ++i)
    {
      record.write(LightFloatBandDB::Times + i, i < count ? static_cast<std::uint32_t>(values[i].time) : 0u);
      record.write(LightFloatBandDB::Values + i, i < count ? values[i].value : 0.0f);
    }
  }
}

namespace Noggit::ClientData
{
  bool loadShadowlandsSkyDB2Bridge(std::shared_ptr<BlizzardArchive::ClientData> const& client_data)
  {
    try
    {
      auto const project = Noggit::Project::CurrentProject::get();
      if (!project || !project->ClientDatabase)
        throw std::runtime_error("Modern sky DB2 bridge has no active project client database.");

      retailFogTracks.clear();
      retailSkiesByParam.clear();
      bool const retail = project->projectVersion == Noggit::Project::ProjectVersion::RETAIL;
      auto const light_table = sky_rows("Light", {"ID", "ContinentID",
          "GameCoords[0]", "GameCoords[1]", "GameCoords[2]", "GameFalloffStart", "GameFalloffEnd",
          "LightParamsID[0]", "LightParamsID[1]", "LightParamsID[2]", "LightParamsID[3]",
          "LightParamsID[4]", "LightParamsID[5]", "LightParamsID[6]", "LightParamsID[7]"}, client_data);
      auto const params_table = sky_rows("LightParams", {"ID", "LightSkyboxID", "CloudTypeID",
          "Flags", "HighlightSky", "Glow", "WaterShallowAlpha", "WaterDeepAlpha",
          "OceanShallowAlpha", "OceanDeepAlpha"}, client_data);
      std::vector<std::string> columns{"ID", "LightParamID", "Time", "DirectColor",
          "AmbientColor", "SkyTopColor", "SkyMiddleColor", "SkyBand1Color", "SkyBand2Color",
          "SkySmogColor", "SkyFogColor", "ShadowOpacity", "SunColor", "CloudSunColor",
          "CloudEmissiveColor", "CloudLayer1AmbientColor", "CloudLayer2AmbientColor",
          "OceanCloseColor", "OceanFarColor", "RiverCloseColor", "RiverFarColor",
          "FogEnd", "FogScaler", "CloudDensity"};
      auto const legacyCount = columns.size();
      if (retail)
        columns.insert(columns.end(), {"FogDensity", "FogHeight", "FogHeightScaler", "FogHeightDensity",
            "MainFogStartDist", "MainFogEndDist", "EndFogColorDistance", "EndFogColor",
            "FogHeightColor", "EndFogHeightColor"});
      auto const densityCount = columns.size();
      if (retail)
        columns.insert(columns.end(), {"FogStartOffset", "FogZScalar", "SunFogAngle", "SunFogColor", "SunFogStrength",
            "FogHeightCoefficients[0]", "FogHeightCoefficients[1]", "FogHeightCoefficients[2]", "FogHeightCoefficients[3]",
            "MainFogCoefficients[0]", "MainFogCoefficients[1]", "MainFogCoefficients[2]", "MainFogCoefficients[3]",
            "HeightDensityFogCoeff[0]", "HeightDensityFogCoeff[1]", "HeightDensityFogCoeff[2]", "HeightDensityFogCoeff[3]"});
      auto const data_table = [&] {
        if (retail)
        {
          try { return sky_rows("LightData", columns, client_data); }
          catch (std::exception const& e)
          {
            LogError << "[ModernDB2][Sky] Fog curves unavailable, using density fields: " << e.what() << std::endl;
            columns.resize(densityCount);
          }
        }
        try { return sky_rows("LightData", columns, client_data); }
        catch (std::exception const& e)
        {
          if (!retail) throw;
          LogError << "[ModernDB2][Sky] Extended fog unavailable, using legacy fields: " << e.what() << std::endl;
          columns.resize(legacyCount);
          return sky_rows("LightData", columns, client_data);
        }
      }();
      FogTracks fogTracks;
      auto const skybox_table = sky_rows("LightSkybox", {"ID", "SkyboxFileDataID",
          "CelestialSkyboxFileDataID", "Flags"}, client_data);

      std::map<std::uint32_t, std::pair<std::string, std::uint32_t>> skyboxes;
      std::unordered_map<unsigned, RetailSky> skyModels;
      for (auto const& row : skybox_table)
      {
        auto const id = row_id(row);
        auto const primary_fdid = uint_value_or(row, "SkyboxFileDataID");
        auto const celestial_fdid = uint_value_or(row, "CelestialSkyboxFileDataID");
        if (retail && id)
        {
          RetailSky sky{id, uint_value_or(row, "Flags"), primary_fdid, celestial_fdid};
          if (celestial_fdid && celestial_fdid != primary_fdid)
            sky.celestialPath = client_data->listfile()->getPath(celestial_fdid);
          skyModels.emplace(id, std::move(sky));
        }
        // A celestial overlay is not a replacement for an absent base skybox.
        auto const fdid = retail ? primary_fdid : (primary_fdid != 0 ? primary_fdid : celestial_fdid);
        if (id == 0 || fdid == 0)
          continue;

        auto path = client_data->listfile()->getPath(fdid);
        if (path.empty())
          continue;

        skyboxes.emplace(id, std::make_pair(std::move(path), uint_value_or(row, "Flags")));
      }

      std::map<std::uint32_t, ModernParamData> params;
      for (auto const& row : params_table)
      {
        ModernParamData param;
        param.id = row_id(row);
        param.skybox_id = uint_value_or(row, "LightSkyboxID");
        param.cloud_type_id = uint_value_or(row, "CloudTypeID");
        param.flags = uint_value_or(row, "Flags");
        param.highlight_sky = uint_value(row, "HighlightSky") != 0;
        param.glow = row.getFloat("Glow");
        param.water_shallow_alpha = row.getFloat("WaterShallowAlpha");
        param.water_deep_alpha = row.getFloat("WaterDeepAlpha");
        param.ocean_shallow_alpha = row.getFloat("OceanShallowAlpha");
        param.ocean_deep_alpha = row.getFloat("OceanDeepAlpha");
        params.emplace(param.id, std::move(param));
      }

      for (auto const& row : data_table)
      {
        auto const param_id = relation_id(row, "LightParamID");
        auto found = params.find(param_id);
        if (found == params.end())
          continue;

        auto& param = found->second;
        int const time = static_cast<int>(uint_value(row, "Time"));
        if (columns.size() != legacyCount && row.Columns.contains("FogDensity"))
        {
          auto scalar = [&](char const* field) {
            float const v = row.getFloat(field);
            return std::isfinite(v) ? v : 0.f;
          };
          auto color = [&](char const* field, glm::vec3 fallback) {
            auto const rgb = uint_value_or(row, field);
            return rgb ? glm::vec3((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255) / 255.f : fallback;
          };
          RetailFog fog;
          fog.density = {scalar("FogDensity"), scalar("FogHeightDensity"), scalar("FogHeight"), scalar("FogHeightScaler")};
          fog.range = {scalar("MainFogStartDist"), scalar("MainFogEndDist"), scalar("EndFogColorDistance"), 1.f};
          fog.farColor = color("EndFogColor", color("SkyFogColor", glm::vec3(0.f)));
          fog.groundColor = color("FogHeightColor", color("SkyFogColor", glm::vec3(0.f)));
          fog.farGroundColor = color("EndFogHeightColor", fog.farColor);
          fog.params.w = scalar("FogScaler");
          if (columns.size() > densityCount)
          {
            auto curve = [&](char const* field) {
              auto const values = float_array(row, field);
              glm::vec4 result(0.f);
              for (int i = 0; i < 4 && i < static_cast<int>(values.size()); ++i)
                if (std::isfinite(values[i])) result[i] = values[i];
              return result;
            };
            auto const height = curve("FogHeightCoefficients");
            if (glm::dot(height, height) > 0.f) fog.heightCurve = height;
            fog.mainCurve = curve("MainFogCoefficients");
            fog.densityCurve = curve("HeightDensityFogCoeff");
            if (fog.range.y > fog.range.x &&
                (glm::dot(fog.mainCurve, fog.mainCurve) > 0.f || glm::dot(fog.densityCurve, fog.densityCurve) > 0.f))
              fog.curveWeight = 1.f;
            fog.params.x = scalar("FogStartOffset");
            fog.params.y = scalar("FogZScalar");
            fog.params.z = scalar("SunFogAngle");
            if (uint_value_or(row, "SunFogColor"))
              fog.sun = {color("SunFogColor", glm::vec3(0.f)), scalar("SunFogStrength")};
          }
          fogTracks[param_id].push_back({time, fog});
        }
        append_color(param, 0, time, uint_value(row, "DirectColor"));
        append_color(param, 1, time, uint_value(row, "AmbientColor"));
        append_color(param, 2, time, uint_value(row, "SkyTopColor"));
        append_color(param, 3, time, uint_value(row, "SkyMiddleColor"));
        append_color(param, 4, time, uint_value(row, "SkyBand1Color"));
        append_color(param, 5, time, uint_value(row, "SkyBand2Color"));
        append_color(param, 6, time, uint_value(row, "SkySmogColor"));
        append_color(param, 7, time, uint_value(row, "SkyFogColor"));
        append_color(param, 8, time, uint_value(row, "ShadowOpacity"));
        append_color(param, 9, time, uint_value(row, "SunColor"));
        append_color(param, 10, time, uint_value(row, "CloudSunColor"));
        append_color(param, 11, time, uint_value(row, "CloudEmissiveColor"));
        append_color(param, 12, time, uint_value(row, "CloudLayer1AmbientColor"));
        append_color(param, 13, time, uint_value(row, "CloudLayer2AmbientColor"));
        append_color(param, 14, time, uint_value(row, "OceanCloseColor"));
        append_color(param, 15, time, uint_value(row, "OceanFarColor"));
        append_color(param, 16, time, uint_value(row, "RiverCloseColor"));
        append_color(param, 17, time, uint_value(row, "RiverFarColor"));
        append_float(param, 0, time, row.getFloat("FogEnd"));
        append_float(param, 1, time, row.getFloat("FogScaler"));
        append_float(param, 3, time, row.getFloat("CloudDensity"));
      }

      for (auto& [id, param] : params)
      {
        for (auto& values : param.colors)
          std::sort(values.begin(), values.end(), [](auto const& lhs, auto const& rhs) { return lhs.time < rhs.time; });
        for (auto& values : param.floats)
          std::sort(values.begin(), values.end(), [](auto const& lhs, auto const& rhs) { return lhs.time < rhs.time; });
      }

      auto light_dbc = DBCFile::createNew("DBFilesClient\\Light.dbc", 15, 15 * sizeof(std::uint32_t));
      auto params_dbc = DBCFile::createNew("DBFilesClient\\LightParams.dbc", 10, 10 * sizeof(std::uint32_t));
      // Materialized copies greatly increase the number of profiles. Allocate
      // their bands once instead of scanning all prior rows on each addRecord.
      std::vector<unsigned int> color_ids, float_ids;
      for (auto const& [id, param] : params)
      {
        if (!id) continue;
        for (std::size_t i = 0; i < modern_color_count; ++i)
          color_ids.push_back(static_cast<unsigned int>(id * modern_color_count - (modern_color_count - 1) + i));
        for (std::size_t i = 0; i < modern_float_count; ++i)
          float_ids.push_back(static_cast<unsigned int>(id * modern_float_count - (modern_float_count - 1) + i));
      }
      auto int_band_dbc = DBCFile::createNewWithIds("DBFilesClient\\LightIntBand.dbc", 34, 34 * sizeof(std::uint32_t), color_ids);
      auto float_band_dbc = DBCFile::createNewWithIds("DBFilesClient\\LightFloatBand.dbc", 34, 34 * sizeof(std::uint32_t), float_ids);
      auto skybox_dbc = DBCFile::createNew("DBFilesClient\\LightSkybox.dbc", 3, 3 * sizeof(std::uint32_t));

      std::size_t param_index = 0;
      for (auto const& [id, param] : params)
      {
        if (id == 0)
          continue;

        auto record = params_dbc.addRecord(id);
        record.write(LightParamsDB::highlightSky, static_cast<std::uint32_t>(param.highlight_sky));
        record.write(LightParamsDB::skybox, skyboxes.contains(param.skybox_id) ? param.skybox_id : 0u);
        record.write(LightParamsDB::cloudTypeID, param.cloud_type_id);
        record.write(LightParamsDB::glow, param.glow);
        record.write(LightParamsDB::water_shallow_alpha, param.water_shallow_alpha);
        record.write(LightParamsDB::water_deep_alpha, param.water_deep_alpha);
        record.write(LightParamsDB::ocean_shallow_alpha, param.ocean_shallow_alpha);
        record.write(LightParamsDB::ocean_deep_alpha, param.ocean_deep_alpha);
        record.write(LightParamsDB::flags, param.flags);

        for (std::size_t band = 0; band < modern_color_count; ++band)
          write_legacy_color_band(int_band_dbc.getRecord(param_index * modern_color_count + band), param.colors[band]);

        for (std::size_t band = 0; band < modern_float_count; ++band)
          write_legacy_float_band(float_band_dbc.getRecord(param_index * modern_float_count + band), param.floats[band]);
        ++param_index;
      }

      for (auto const& [id, skybox] : skyboxes)
      {
        auto record = skybox_dbc.addRecord(id);
        record.writeString(LightSkyboxDB::filename, skybox.first);
        record.write(LightSkyboxDB::flags, skybox.second);
      }

      std::size_t loaded_lights = 0;
      std::size_t unresolved_param_refs = 0;
      std::size_t lights_without_primary_params = 0;
      for (auto const& row : light_table)
      {
        auto const coords = float_array(row, "GameCoords");
        auto const param_ids = uint_array(row, "LightParamsID");
        if (coords.size() < 3)
          continue;

        std::array<std::uint32_t, 8> resolved_params{};
        for (std::size_t param = 0; param < resolved_params.size(); ++param)
        {
          if (param >= param_ids.size() || param_ids[param] == 0)
            continue;

          if (params.contains(param_ids[param]))
            resolved_params[param] = param_ids[param];
          else
            ++unresolved_param_refs;
        }

        // Slots are states (clear, underwater, storm, death...), not fallbacks.
        // Missing clear lighting must never activate a conditional skybox.
        if (resolved_params[0] == 0)
          ++lights_without_primary_params;

        auto position = glm::vec3(coords[0], coords[1], coords[2]);
        if (retail) position = retailLightToEditor(position);
        auto record = light_dbc.addRecord(row_id(row));
        record.write(LightDB::Map, uint_value(row, "ContinentID"));
        record.write(LightDB::PositionX, position.x * legacy_sky_coordinate_scale);
        record.write(LightDB::PositionY, position.y * legacy_sky_coordinate_scale);
        record.write(LightDB::PositionZ, position.z * legacy_sky_coordinate_scale);
        record.write(LightDB::RadiusInner, row.getFloat("GameFalloffStart") * legacy_sky_coordinate_scale);
        record.write(LightDB::RadiusOuter, row.getFloat("GameFalloffEnd") * legacy_sky_coordinate_scale);

        for (std::size_t param = 0; param < resolved_params.size(); ++param)
          record.write(LightDB::DataIDs + param, resolved_params[param]);

        ++loaded_lights;
      }

      gLightDB.overwriteWith(light_dbc);
      gLightParamsDB.overwriteWith(params_dbc);
      gLightIntBandDB.overwriteWith(int_band_dbc);
      gLightFloatBandDB.overwriteWith(float_band_dbc);
      gLightSkyboxDB.overwriteWith(skybox_dbc);

      Log << "[ModernDB2][Sky] Loaded " << (retail ? "Retail native" : "Shadowlands") << " DB2 lighting: Light=" << loaded_lights
          << " LightParams=" << params_table.size()
          << " LightData=" << data_table.size()
          << " LightSkybox=" << skyboxes.size()
          << " unresolved-param-refs=" << unresolved_param_refs
          << " lights-without-primary-params=" << lights_without_primary_params << std::endl;
      for (auto& [id, keys] : fogTracks)
        std::stable_sort(keys.begin(), keys.end(), [](auto const& a, auto const& b) { return a.time < b.time; });
      retailFogTracks = std::move(fogTracks);
      for (auto const& [id, param] : params)
        if (auto sky = skyModels.find(param.skybox_id); sky != skyModels.end())
          retailSkiesByParam.emplace(id, sky->second);
      return loaded_lights != 0 && !params.empty();
    }
    catch (std::exception const& e)
    {
      LogError << "[ModernDB2][Sky] Failed loading Shadowlands sky DB2 data: " << e.what() << std::endl;
    }
    catch (...)
    {
      LogError << "[ModernDB2][Sky] Failed loading Shadowlands sky DB2 data: unknown error." << std::endl;
    }
    return false;
  }
}
