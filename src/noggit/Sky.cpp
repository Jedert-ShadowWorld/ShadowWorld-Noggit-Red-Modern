// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <noggit/client_data/ModernMapDB2Writer.hpp>
#include <noggit/client_data/RetailSky.hpp>
#include <noggit/project/CurrentProject.hpp>
#include <noggit/DBC.h>
#include <noggit/Log.h>
#include <noggit/MapHeaders.h>
#include <noggit/Model.h> // Model
#include <noggit/TextureManager.h>
#include <ClientData.hpp>
#include <noggit/ModelManager.h> // ModelManager
#include <noggit/Sky.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/application/Configuration/NoggitApplicationConfiguration.hpp>
#include <opengl/shader.hpp>
#include <opengl/scoped.hpp>
#include <glm/glm.hpp>
#include <noggit/project/CurrentProject.hpp>
#include <math/trig.hpp>
#include <math/ray.hpp>
#include <math/sphere.hpp>
#include <math/bounding_box.hpp>

#include <algorithm>
#include <string>
#include <array>
#include <unordered_map>
#include <QFile>
#include <QTextStream>
#include <QStringList>
#include <QMessageBox>

const float skymul = 36.0f;

namespace skyparams
{
  // Map to store SkyParams globally
  std::unordered_map<unsigned int, SkyParam> skyParamMap;
  
  // get or create SkyParam from the global map
  SkyParam* getOrCreateParam(unsigned int id, Noggit::NoggitRenderContext context) {
  
    if (!id)
      return nullptr;
  
    auto it = skyParamMap.find(id);
    if (it != skyParamMap.end()) {
      return &(it->second);  // Return existing SkyParam
    }
  
    // Try to create new SkyParam and insert into map
    SkyParam newParam = SkyParam(id, context);
  
    // Dbc loading failed
    assert(newParam.Id != 0);
    if (newParam.Id == 0)
      return nullptr;
  
    auto [newIt, inserted] = skyParamMap.emplace(id, std::move(newParam));
    return &(newIt->second);  // Return newly created SkyParam
  }
}


SkyColor::SkyColor(int t, int col)
{
  time = t;
  color.z = ((col & 0x0000ff)) / 255.0f;
  color.y = ((col & 0x00ff00) >> 8) / 255.0f;
  color.x = ((col & 0xff0000) >> 16) / 255.0f;
}

SkyFloatParam::SkyFloatParam(int t, float val)
: time(t)
, value(val)
{
}

SkyParam::SkyParam(int paramId, Noggit::NoggitRenderContext context)
: _context(context)
{
  Id = paramId;

  if (Id == 0)
  {
    // shouldn't happen in the new system, we don't load params with no valid id.
    assert(false);

    return; // don't initialise entry
  }

  try
  {
    DBCFile::Record light_param = gLightParamsDB.getByID(paramId);
    skyboxId = light_param.getUInt(LightParamsDB::skybox);

    _highlight_sky = light_param.getInt(LightParamsDB::highlightSky);
    _river_shallow_alpha = light_param.getFloat(LightParamsDB::water_shallow_alpha);
    _river_deep_alpha = light_param.getFloat(LightParamsDB::water_deep_alpha);
    _ocean_shallow_alpha = light_param.getFloat(LightParamsDB::ocean_shallow_alpha);
    _ocean_deep_alpha = light_param.getFloat(LightParamsDB::ocean_deep_alpha);
    _glow = light_param.getFloat(LightParamsDB::glow);

    if (skyboxId)
    {
      try
      {
        auto skyboxRec = gLightSkyboxDB.getByID(skyboxId);
        skybox.emplace(skyboxRec.getString(LightSkyboxDB::filename), _context);
        skyboxFlags = skyboxRec.getInt(LightSkyboxDB::flags);
      }
      catch (...)
      {
        LogError << "When trying to get the skybox id " << skyboxId << " for the param " << paramId << " in LightSkybox.dbc." << std::endl;
      }

    }
    auto const& models = Noggit::ClientData::retailSkiesByParam;
    if (auto const it = models.find(paramId); it != models.end())
    {
      skyboxId = it->second.id;
      skyboxFlags = it->second.flags;
      if (!it->second.celestialPath.empty())
      {
        try { celestialSkybox.emplace(it->second.celestialPath, _context); }
        catch (std::exception const& error) { LogError << "[CelestialSkybox] " << error.what() << std::endl; }
      }
    }
  }
  catch (...)
  {
    LogError << "When trying to initialize Params the entry " << paramId << " in LightParams.dbc." << std::endl;
    Id = 0;
  }

  // initialize colors (lightIntBand.dbc)
  int light_int_start = (paramId * NUM_SkyColorNames) - (NUM_SkyColorNames - 1);
  for (int i = 0; i < NUM_SkyColorNames; ++i)
  {
    try
    {
      DBCFile::Record rec = gLightIntBandDB.getByID(light_int_start + i);
      int entries = rec.getInt(LightIntBandDB::Entries);

      if (entries == 0)
      {
        // mmin[i] = -1;
      }
      else
      {
        // smallest/first time value
        // mmin[i] = rec.getInt(LightIntBandDB::Times);
        for (int l = 0; l < entries; l++)
        {
            SkyColor sc(rec.getInt(LightIntBandDB::Times + l), rec.getInt(LightIntBandDB::Values + l));
            colorRows[i].push_back(sc);
        }
      }
    }
    catch (...)
    {
      assert(false);
      LogError << "When trying to intialize sky, there was an error with getting an entry in LightIntBand.dbc id (" << i << "). Lightparam id : " << paramId << std::endl;
      /*
      DBCFile::Record rec = gLightIntBandDB.getByID(i);
      int entries = rec.getInt(LightIntBandDB::Entries);

      if (entries == 0)
      {
          mmin[i] = -1;
      }
      else
      {
          mmin[i] = rec.getInt(LightIntBandDB::Times);
          for (int l = 0; l < entries; l++)
          {
              SkyColor sc(rec.getInt(LightIntBandDB::Times + l), rec.getInt(LightIntBandDB::Values + l));
              colorRows[i].push_back(sc);
          }
      }*/
    }
  }

  // initialize float params
  int light_float_start = (paramId * NUM_SkyFloatParamsNames) - (NUM_SkyFloatParamsNames - 1);
  for (int i = 0; i < NUM_SkyFloatParamsNames; ++i)
    {
        try
        {
            DBCFile::Record rec = gLightFloatBandDB.getByID(light_float_start + i);
            int entries = rec.getInt(LightFloatBandDB::Entries);

            if (entries == 0)
            {
                // mmin_float[i] = -1;
            }
            else
            {
                // mmin_float[i] = rec.getInt(LightFloatBandDB::Times);
                for (int l = 0; l < entries; l++)
                {
                    SkyFloatParam sc(rec.getInt(LightFloatBandDB::Times + l), rec.getFloat(LightFloatBandDB::Values + l));
                    floatParams[i].push_back(sc);
                }
            }
        }
        catch (...)
        {
            assert(false);
            LogError << "When trying to intialize sky, there was an error with getting an entry in LightFloatBand.dbc id (" << i << "). Lightparam id : " << paramId << std::endl;
            /*
            DBCFile::Record rec = gLightFloatBandDB.getByID(i + 1);
            int entries = rec.getInt(LightFloatBandDB::Entries);

            if (entries == 0)
            {
                mmin_float[i] = -1;
            }
            else
            {
                mmin_float[i] = rec.getInt(LightFloatBandDB::Times);
                for (int l = 0; l < entries; l++)
                {
                    SkyFloatParam sc(rec.getInt(LightFloatBandDB::Times + l), rec.getFloat(LightFloatBandDB::Values + l));
                    floatParams[i].push_back(sc);
                }
            }*/
        }
    }

}

bool SkyParam::highlight_sky() const
{
  return _highlight_sky;
}

float SkyParam::river_shallow_alpha() const
{
  return _river_shallow_alpha;
}

float SkyParam::river_deep_alpha() const
{
  return _river_deep_alpha;
}

float SkyParam::ocean_shallow_alpha() const
{
  return _ocean_shallow_alpha;
}

float SkyParam::ocean_deep_alpha() const
{
  return _ocean_deep_alpha;
}

float SkyParam::glow() const
{
  return _glow;
}

void SkyParam::set_glow(float glow)
{
  _glow = glow;
}

void SkyParam::set_highlight_sky(bool state)
{
  _highlight_sky = state;
}

void SkyParam::set_river_shallow_alpha(float alpha)
{
  _river_shallow_alpha = alpha;
}

void SkyParam::set_river_deep_alpha(float alpha)
{
  _river_deep_alpha = alpha;
}

 void SkyParam::set_ocean_shallow_alpha(float alpha)
{
  _ocean_shallow_alpha = alpha;
}

void SkyParam::set_ocean_deep_alpha(float alpha)
{
  _ocean_deep_alpha = alpha;
}


Sky::Sky(DBCFile::Iterator data, Noggit::NoggitRenderContext context)
: _context(context)
, _selected(false)
{
  Id = data->getInt(LightDB::ID);
  mapId = data->getInt(LightDB::Map);
  pos = glm::vec3(data->getFloat(LightDB::PositionX) / skymul, data->getFloat(LightDB::PositionY) / skymul, data->getFloat(LightDB::PositionZ) / skymul);
  r1 = data->getFloat(LightDB::RadiusInner) / skymul;
  r2 = data->getFloat(LightDB::RadiusOuter) / skymul;

  global = (pos.x == 0.0f && pos.y == 0.0f && pos.z == 0.0f);

  for (int i = 0; i < NUM_SkyParamsNames; ++i)
  {
      int sky_param_id = data->getInt(LightDB::DataIDs + i);

      skyParams[i] = sky_param_id;

      // initialize param to map, shouldn't even be needed
      // if (sky_param_id > 0)
      // {
      //   getOrCreateParam(sky_param_id, _context);
      // }
  }
}

int Sky::getId() const
{
  return Id;
}

std::optional<SkyParam*> Sky::getParam(int param_index) const
{
  auto edit = _retailEdits.find(param_index);
  if (edit != _retailEdits.end()) return &edit->second;
  return getSavedParam(param_index);
}

std::optional<SkyParam*> Sky::getSavedParam(int param_index) const
{
  if (param_index >= 0 && param_index < NUM_SkyParamsNames)
    if (auto* param = skyparams::getOrCreateParam(skyParams[param_index], _context)) return param;
  return std::nullopt;
}

SkyParam* Sky::editRetailParam(int param_index)
{
  if (auto param = getSavedParam(param_index))
    return &_retailEdits.try_emplace(param_index, **param).first->second;
  return nullptr;
}

void Sky::clearParamCache()
{
  skyparams::skyParamMap.clear();
}

std::optional<SkyParam*> Sky::getCurrentParam() const
{
  return getParam(curr_sky_param);
}

float Sky::floatParamFor(int r, int t) const
{
  t = skyTime(t);
  auto param_opt = getCurrentParam();
  if (!param_opt.has_value())
    return 0.0f;

  SkyParam* const sky_param = param_opt.value();

  if (sky_param->floatParams[r].empty())
  {
    return 0.0f;
  }
  float c1, c2;
  int t1, t2;
  size_t last = sky_param->floatParams[r].size() - 1;

  if (t < sky_param->floatParams[r].front().time)
  {
    // reverse interpolate
    c1 = sky_param->floatParams[r][last].value;
    c2 = sky_param->floatParams[r][0].value;
    t1 = sky_param->floatParams[r][last].time;
    t2 = sky_param->floatParams[r][0].time + DAY_DURATION;
    t += DAY_DURATION;
  }
  else
  {
    for (size_t i = last; true; i--)
    { //! \todo iterator this.
      if (sky_param->floatParams[r][i].time <= t)
      {
        c1 = sky_param->floatParams[r][i].value;
        t1 = sky_param->floatParams[r][i].time;

        if (i == last)
        {
          c2 = sky_param->floatParams[r][0].value;
          t2 = sky_param->floatParams[r][0].time + DAY_DURATION;
        }
        else
        {
          c2 = sky_param->floatParams[r][i + 1].value;
          t2 = sky_param->floatParams[r][i + 1].time;
        }
        break;
      }
    }
  }

  float tt = static_cast<float>(t - t1) / static_cast<float>(t2 - t1);
  return c1 + ((c2 - c1) * tt);
}

glm::vec3 Sky::colorFor(int r, int t) const
{
  t = skyTime(t);
  auto param_opt = getCurrentParam();
  if (!param_opt.has_value())
    return glm::vec3(0.0f, 0.0f, 0.0f);

  SkyParam* const sky_param = param_opt.value();

  if (sky_param->colorRows[r].empty())
  {
    return glm::vec3(0.0f, 0.0f, 0.0f);
  }
  glm::vec3 c1, c2;
  int t1, t2;
  int last = static_cast<int>(sky_param->colorRows[r].size()) - 1;

  if (last == 0)
  {
      c1 = sky_param->colorRows[r][last].color;
      c2 = sky_param->colorRows[r][0].color;
      t1 = sky_param->colorRows[r][last].time;
      t2 = sky_param->colorRows[r][0].time + DAY_DURATION;
      t += DAY_DURATION;
  }
  else
  {

      // if (t < sky_param->mmin[r])
      if (t < sky_param->colorRows[r].front().time)
      {
          // reverse interpolate
          c1 = sky_param->colorRows[r][last].color;
          c2 = sky_param->colorRows[r][0].color;
          t1 = sky_param->colorRows[r][last].time;
          t2 = sky_param->colorRows[r][0].time + DAY_DURATION;
          t += DAY_DURATION;
      }
      else
      {
          for (int i = last; true; i--)
          { //! \todo iterator this.
              if (sky_param->colorRows[r][i].time <= t)
              {
                  c1 = sky_param->colorRows[r][i].color;
                  t1 = sky_param->colorRows[r][i].time;

                  if (i == last)
                  {
                      c2 = sky_param->colorRows[r][0].color;
                      t2 = sky_param->colorRows[r][0].time + DAY_DURATION;
                  }
                  else
                  {
                      c2 = sky_param->colorRows[r][i + 1].color;
                      t2 = sky_param->colorRows[r][i + 1].time;
                  }
                  break;
              }
          }
      }
  }

  float tt = static_cast<float>(t - t1) / static_cast<float>(t2 - t1);
  return c1*(1.0f - tt) + c2*tt;
}

const float rad = 400.0f;

//...............................top....med....medh........horiz..........bottom
const math::degrees angles[] = { math::degrees (90.0f)
                               , math::degrees (18.0f)
                               , math::degrees (10.0f)
                               , math::degrees (3.0f)
                               , math::degrees (0.0f)
                               , math::degrees (-30.0f)
                               , math::degrees (-90.0f)
                               };
const int cnum = 7;
const int skycolors[cnum] = { SKY_COLOR_TOP, SKY_COLOR_MIDDLE, SKY_COLOR_BAND1, SKY_COLOR_BAND2, SKY_COLOR_SMOG, SKY_FOG_COLOR, SKY_FOG_COLOR };
const int hseg = 32;


void Skies::loadZoneLights(int map_id)
{
  auto const* project = Noggit::Project::CurrentProject::get();
  bool const retail = project && project->projectVersion == Noggit::Project::ProjectVersion::RETAIL;
  // Retail reads client DB2 tables; other projects read the supplemental CSV files.
  {
    try
    {
      std::vector<std::string> columns{"ID", "Name", "MapID", "LightID"};
      if (retail) columns.insert(columns.end(), {"Zmin", "Zmax", "PlayerConditionID"});
      for (auto fields : Noggit::ClientData::supplementalRows("ZoneLight", "ZoneLight.3.4.3.56262.csv", columns))
      {
        assert(fields.size() == static_cast<int>(columns.size()));
        if (fields.size() != static_cast<int>(columns.size()))
        {
          continue;
        }

        bool ok;
        int light_map_id = fields[2].toInt(&ok);
        assert(ok);
        // only load this map
        if (map_id != light_map_id)
          continue;

        ZoneLight zone_light_entry;
        zone_light_entry.id = fields[0].toInt(&ok);
        zone_light_entry.name = fields[1].toStdString();
        // zone_light_entry.mapId = light_map_id;
        zone_light_entry.lightId = fields[3].toInt(&ok);
        if (retail)
        {
          zone_light_entry.zMin = fields[4].toFloat();
          zone_light_entry.zMax = fields[5].toFloat();
          zone_light_entry.playerConditionId = fields[6].toUInt();
        }

        // zoneLightsWotlk[zone_light_entry.id] = zone_light_entry;
        zoneLightsWotlk.push_back(zone_light_entry);

        // get the light reference
        Sky* light_ptr = findSkyById(zone_light_entry.lightId);
        // if light was not loaded, most likely missing or not in map.
        if (!retail) assert(light_ptr != nullptr);
        if (!light_ptr)
          continue;
        // zoneLightsWotlk[zone_light_entry.id].light = findSkyById(zone_light_entry.lightId);
        if (!retail) light_ptr->zone_light = true;
      }
    }
    catch (std::exception const& error)
    {
      LogError << "[ZoneLight] " << error.what() << std::endl;
      return;
    }
  }

  // load zone light points to temporary object
  std::unordered_map<int, std::vector<ZoneLightPoint>> zoneLightPoints;
  {
    try
    {
      for (auto fields : Noggit::ClientData::supplementalRows("ZoneLightPoint", "ZoneLightPoint.3.4.3.56262.csv", {"ID", "Pos[0]", "Pos[1]", "PointOrder", "ZoneLightID"}))
      {
        assert(fields.size() == 5);
        if (fields.size() != 5)
        {
          continue;
        }

        bool ok;
        int zone_light_id = fields[4].toUInt(&ok);
        assert(ok);

        // Check if the vector contains the zone_light_id
        // if (!zoneLightsWotlk.contains(zone_light_id))
        auto it = std::find_if(zoneLightsWotlk.begin(), zoneLightsWotlk.end(),
          [zone_light_id](const ZoneLight& zoneLight) {
            return zoneLight.id == zone_light_id;
          });
        if (it == zoneLightsWotlk.end())
          continue;

        ZoneLightPoint zone_light_point_entry;
        zone_light_point_entry.id = fields[0].toUInt(&ok);
        zone_light_point_entry.zoneLightId = zone_light_id;

        // convert server to client coords
        // need to swap X and Y
        zone_light_point_entry.posX = -fields[2].toFloat(&ok) + ZEROPOINT;
        zone_light_point_entry.posY = -fields[1].toFloat(&ok) + ZEROPOINT;
        zone_light_point_entry.pointOrder = fields[3].toUInt(&ok);

        // Automatically create a vector if the key doesn't exist, and add the entry
        zoneLightPoints[zone_light_id].push_back(zone_light_point_entry);

        // bad idea, this blindly trusts the ordering
        // zoneLightsWotlk[zone_light_id].points.push_back(glm::vec2(zone_light_point_entry.posX, zone_light_point_entry.posY));

      }
    }
    catch (std::exception const& error)
    {
      LogError << "[ZoneLightPoint] " << error.what() << std::endl;
      return;
    }
  }

  // re order points, because we don't trust the storage order
  for (auto& points_list : zoneLightPoints)
  {
    // if (!zoneLightsWotlk.contains(points_list.first))
    //   continue;

    // polygon must have at least 3 points
    if (!retail) assert(points_list.second.size() > 2);
    if (retail && points_list.second.size() < 3)
      continue;

    // Check for duplicate pointOrder values
    for (int i = 1; i < points_list.second.size(); ++i) {
      if (points_list.second[i].pointOrder == points_list.second[i - 1].pointOrder)
      {
        assert(false);
        continue;
      }
    }

    // Sort the vector based on pointOrder (ascending)
    std::sort(points_list.second.begin(), points_list.second.end(), [](const ZoneLightPoint& a, const ZoneLightPoint& b) {
      return a.pointOrder < b.pointOrder;
      });

  }


  if (retail)
    zoneLightsWotlk.erase(std::remove_if(zoneLightsWotlk.begin(), zoneLightsWotlk.end(),
        [&](auto const& light) { return zoneLightPoints[light.id].size() < 3; }), zoneLightsWotlk.end());
  for (auto& zone_light : zoneLightsWotlk)
  {
    if (retail)
      if (auto* sky = findSkyById(zone_light.lightId)) sky->zone_light = true;
    auto& list = zoneLightPoints[zone_light.id];
    // insert reordered points
    for (auto& point : list)
    {
      zone_light.points.push_back(glm::vec2(point.posX, point.posY));
      zone_light.pointIds.push_back(point.id);
    }

    // calculate 2d extents
    math::aabb_2d const bounds (zone_light.points);

    zone_light._extents[0] = bounds.min;
    zone_light._extents[1] = bounds.max;
  }

}

Sky* Skies::findSkyById(int sky_id)
{
  for (auto& sky : skies)
  {
    if (sky.getId() == sky_id)
    {
      return &sky;
    }
  }
  return nullptr;
}

Skies::Skies(unsigned int mapid, Noggit::NoggitRenderContext context)
  : stars (ModelInstance("Environments\\Stars\\Stars.mdx", context))
  , _context(context)
  , _indices_count(0)
  , _last_pos(glm::vec3(0.0f, 0.0f, 0.0f))
{
  auto const* project = Noggit::Project::CurrentProject::get();
  _retailLighting = project && project->projectVersion == Noggit::Project::ProjectVersion::RETAIL;
  bool has_global = false;
  for (DBCFile::Iterator i = gLightDB.begin(); i != gLightDB.end(); ++i)
  {
    if (mapid == i->getUInt(LightDB::Map))
    {
      Sky s(i, _context);
      skies.push_back(s);
      numSkies++;

      if (s.pos == glm::vec3(0, 0, 0))
        has_global = true;
    }
  }

  if (!has_global)
  {
    LogDebug << "No global light data found for the current map (id :" << mapid
        << ") using light id 1 as a fallback" << std::endl;
    for (DBCFile::Iterator i = gLightDB.begin(); i != gLightDB.end(); ++i)
    {
      if (1 == i->getUInt(LightDB::ID))
      {
        Sky s(i, _context);
        s.global = true;
        skies.push_back(s);
        numSkies++;
        break;
      }
    }
    using_fallback_global = true;
  }

  // sort skies from smallest to largest; global last.
  // smaller skies will have precedence when calculating weights to achieve smooth transitions etc.
  std::sort(skies.begin(), skies.end());

  // WotLK uses the supplemental CSV; Retail resolves the same zones from
  // project/client DB2 tables through supplementalRows().
  auto const project_version = Noggit::Project::CurrentProject::get()->projectVersion;
  if (project_version == Noggit::Project::ProjectVersion::WOTLK
      || project_version == Noggit::Project::ProjectVersion::RETAIL)
  {
    loadZoneLights(mapid);
  }
}

void Skies::setSkyScenes(std::vector<Noggit::Formats::RetailSkyScene> const& scenes)
{
  _skyScenes = scenes;
  _sceneConditions.clear();
  _sceneModels.clear();
  _visibleScenes.clear();
  if (!_retailLighting || scenes.empty()) return;

  try
  {
    auto const rows = Noggit::ClientData::supplementalRows("SkySceneXPlayerCondition", {},
                                                         {"SkySceneID", "PlayerConditionID"});
    for (auto const& row : rows)
    {
      unsigned const scene = row[0].toUInt(), condition = row[1].toUInt();
      if (condition && std::any_of(scenes.begin(), scenes.end(), [scene](auto const& s) { return s.id == scene; }))
        _sceneConditions[scene].push_back(condition);
    }
  }
  catch (std::exception const& error)
  {
    LogError << "[WDL sky] Player conditions unavailable: " << error.what() << std::endl;
  }
}

Sky* Skies::createNewSky(Sky*  old_sky, unsigned int new_id, glm::vec3& pos)
{
  // TODO

  Sky new_sky_copy = *old_sky;
  new_sky_copy.Id = new_id;
  new_sky_copy.pos = pos;

  new_sky_copy.weight = 0.f;
  new_sky_copy.is_new_record = true;

  new_sky_copy.save_to_dbc();

  skies.push_back(new_sky_copy);

  numSkies++;

  // refresh rendering & weights
  std::sort(skies.begin(), skies.end());
  force_update();

  for (Sky& sky : skies)
  {
    if (sky.Id == new_id)
    {
        return &sky;
    }
  }
  return nullptr;
}

Sky* Skies::addRetailLight(Sky const& source, unsigned mapId, glm::vec3 position)
{
  if (!source.skyParams[SKY_PARAM_CLEAR])
    throw std::runtime_error("Select a light with a clear-weather profile as the template.");
  Sky light = source;
  light.Id = 0;
  light.mapId = mapId;
  light.pos = position;
  light.global = false;
  light.zone_light = false;
  light.weight = 0.f;
  light.curr_sky_param = SKY_PARAM_CLEAR;
  light._retailEdits.clear();
  if (source.global || !std::isfinite(light.r1) || !std::isfinite(light.r2) || light.r2 <= 0.f)
  {
    light.r1 = 25.f;
    light.r2 = 100.f;
  }
  else
    light.r1 = std::clamp(light.r1, 0.f, light.r2);
  light.saveRetail();
  skies.push_back(std::move(light));
  ++numSkies;
  force_update();
  return &skies.back();
}

void Skies::deleteRetailLight(unsigned id, unsigned mapId)
{
  auto* light = findSkyById(id);
  if (!light || light->global || light->zone_light)
    throw std::runtime_error("Global lights and lights referenced by polygons cannot be removed here.");
  Noggit::ClientData::removeRetailLight(id, mapId);
  gLightDB.removeRecord(id);
  gLightDB.markSaved();
  std::erase_if(skies, [id](Sky const& candidate) { return candidate.Id == id; });
  --numSkies;
  force_update();
}

std::optional<ZoneLightVertex> Skies::zoneVertexAt(glm::vec2 mouse, glm::vec2 viewport,
  glm::mat4 const& viewProjection, std::optional<glm::vec3> terrainHit, int selectedId) const
{
  if (!selectedId || viewport.x <= 0.f || viewport.y <= 0.f) return {};
  auto const sky = std::find_if(skies.begin(), skies.end(), [selectedId](auto const& light) { return light.Id == selectedId; });
  if (sky == skies.end()) return {};

  float maxDepth = 1.f;
  if (terrainHit)
  {
    auto const clip = viewProjection * glm::vec4(*terrainHit, 1.f);
    if (clip.w > 0.f) maxDepth = std::min(maxDepth, clip.z / clip.w + 1e-6f);
  }
  glm::vec2 const mouseNdc{mouse.x * 2.f / viewport.x - 1.f, 1.f - mouse.y * 2.f / viewport.y};
  float bestPixels = 10.f;
  float bestDepth = maxDepth;
  std::optional<ZoneLightVertex> best;
  for (auto const& zone : zoneLightsWotlk)
  {
    if (zone.lightId != static_cast<unsigned>(selectedId)) continue;
    for (std::size_t i = 0; i < zone.points.size(); ++i)
    {
      auto const& point = zone.points[i];
      auto const clip = viewProjection * glm::vec4(point.x, sky->pos.y, point.y, 1.f);
      if (clip.w <= 0.f) continue;
      auto const ndc = glm::vec3(clip) / clip.w;
      if (ndc.z < -1.f || ndc.z > maxDepth) continue;
      float const pixels = glm::length((glm::vec2(ndc) - mouseNdc) * (viewport * 0.5f));
      if (pixels < bestPixels || (pixels == bestPixels && ndc.z < bestDepth))
      {
        best = ZoneLightVertex{zone.id, zone.pointIds[i]};
        bestPixels = pixels;
        bestDepth = ndc.z;
      }
    }
  }
  return best;
}

std::pair<ZoneLight*, glm::vec2*> Skies::findZoneVertex(ZoneLightVertex vertex)
{
  auto const zone = std::find_if(zoneLightsWotlk.begin(), zoneLightsWotlk.end(),
    [vertex](auto const& value) { return value.id == vertex.zoneId; });
  if (zone == zoneLightsWotlk.end()) return {};
  auto const id = std::find(zone->pointIds.begin(), zone->pointIds.end(), vertex.pointId);
  if (id == zone->pointIds.end()) return {};
  return {&*zone, &zone->points[id - zone->pointIds.begin()]};
}

std::optional<glm::vec3> Skies::zoneVertexPosition(ZoneLightVertex vertex)
{
  auto const [zone, point] = findZoneVertex(vertex);
  if (!point) return {};
  auto const* sky = findSkyById(zone->lightId);
  if (!sky) return {};
  return glm::vec3(point->x, sky->pos.y, point->y);
}

bool Skies::setZoneVertexPosition(ZoneLightVertex vertex, glm::vec2 position)
{
  if (!std::isfinite(position.x) || !std::isfinite(position.y)) return false;
  auto const [zone, point] = findZoneVertex(vertex);
  if (!point || *point == position) return false;
  *point = position;
  math::aabb_2d const bounds(zone->points);
  zone->_extents = {bounds.min, bounds.max};
  force_update();
  return true;
}

bool Skies::beginZoneVertexMove(ZoneLightVertex vertex)
{
  if (!_retailLighting || _movingZoneVertex) return false;
  auto const point = zoneVertexPosition(vertex);
  if (!point) return false;
  _movingZoneVertex = ZoneVertexMove{vertex, {point->x, point->z}};
  return true;
}

bool Skies::previewZoneVertexMove(glm::vec2 position)
{
  return _movingZoneVertex && setZoneVertexPosition(_movingZoneVertex->vertex, position);
}

void Skies::finishZoneVertexMove(bool commit)
{
  if (!_movingZoneVertex) return;
  auto const move = *_movingZoneVertex;
  _movingZoneVertex.reset();
  if (!commit)
  {
    setZoneVertexPosition(move.vertex, move.before);
    return;
  }
  auto const point = zoneVertexPosition(move.vertex);
  if (!point || glm::vec2(point->x, point->z) == move.before) return;
  auto const edit = _zoneVertexEdits.try_emplace(move.vertex.pointId, ZoneVertexEdit{move.before, move.before}).first;
  edit->second.current = {point->x, point->z};
  _zoneVertexUndo.push_back(move);
}

std::optional<ZoneLightVertex> Skies::undoZoneVertexMove()
{
  if (!canUndoZoneVertexMove()) return {};
  auto const move = _zoneVertexUndo.back();
  _zoneVertexUndo.pop_back();
  if (!setZoneVertexPosition(move.vertex, move.before)) return {};
  _zoneVertexEdits.at(move.vertex.pointId).current = move.before;
  return move.vertex;
}

bool Skies::hasUnsavedZoneLightVertices() const
{
  return std::ranges::any_of(_zoneVertexEdits, [](auto const& edit) { return edit.second.saved != edit.second.current; });
}

void Skies::saveRetailLighting(Sky& light)
{
  std::vector<Noggit::ClientData::RetailZoneLightPointEdit> edits;
  for (auto const& [id, edit] : _zoneVertexEdits)
    if (edit.saved != edit.current)
      edits.push_back({id, edit.current.x, edit.current.y, edit.saved.x, edit.saved.y});
  light.saveRetail(edits);
  for (auto const& edit : edits)
  {
    auto& vertex = _zoneVertexEdits.at(edit.id);
    vertex.saved = vertex.current;
  }
}

// A terrain probe must use the same radius and ZoneLight rules as the renderer
// without moving the camera or changing any Sky weights used by the current frame.
namespace
{
  bool containsPosition(ZoneLight const& zone, glm::vec3 position)
  {
    glm::vec2 const horizontal(position.x, position.z);
    return position.y >= zone.zMin && position.y <= zone.zMax
        && math::is_inside_of_aabb_2d(horizontal, zone._extents[0], zone._extents[1])
        && math::is_inside_of_polygon(horizontal, zone.points);
  }

  // Polygon lights are often stored at a common authoring location far
  // outside their regions. Compare footprints before using light distance.
  std::unordered_map<unsigned, float> enclosingZones(auto const& zones, glm::vec3 position,
                                                      unsigned previewCondition, bool retail)
  {
    std::vector<ZoneLight const*> hits;
    for (auto const& zone : zones)
      if ((!zone.playerConditionId || zone.playerConditionId == previewCondition)
          && containsPosition(zone, position))
        hits.push_back(&zone);

    std::unordered_map<unsigned, float> lights;
    for (auto const* zone : hits)
    {
      float weight = 1.f;
      if (retail) for (auto const* other : hits)
      {
        if (other->lightId == zone->lightId) continue;
        auto const& outer = zone->_extents;
        auto const& inner = other->_extents;
        if (outer == inner && !zone->playerConditionId && other->playerConditionId &&
            zone->points == other->points && zone->zMin == other->zMin && zone->zMax == other->zMax)
        {
          weight = 0.f;
          break;
        }
        if (outer != inner && glm::all(glm::lessThanEqual(outer[0], inner[0]))
            && glm::all(glm::greaterThanEqual(outer[1], inner[1])))
        {
          weight = 0.f;
          break;
        }
        // Identical footprints and light centers can have overlapping flight
        // and ground bands. At equal distance the lower ID is blended last.
        if (outer != inner || zone->lightId > other->lightId || zone->points != other->points) continue;
        auto const* low = zone->zMin < other->zMin ? zone : other;
        auto const* high = low == zone ? other : zone;
        if (low->zMin < high->zMin && high->zMin < low->zMax && low->zMax < high->zMax)
        {
          float const t = (position.y - high->zMin) / (low->zMax - high->zMin);
          weight = zone == high ? t : 1.f - t;
        }
      }
      auto& active = lights[zone->lightId];
      active = std::max(active, weight);
    }
    return lights;
  }

  float localWeight(Sky const& sky, float distance, std::unordered_map<unsigned, float> const& zones, bool retail)
  {
    if (!sky.skyParams[sky.curr_sky_param] || sky.pos == glm::vec3(0.f)) return 0.f;
    if (auto match = zones.find(sky.Id); match != zones.end()) return match->second;
    // A polygon's authoring center must not bypass its condition or Z bounds.
    if (retail && sky.zone_light) return 0.f;
    if (distance > sky.r2) return 0.f;
    return distance <= sky.r1 ? 1.f : (sky.r2 - distance) / (sky.r2 - sky.r1);
  }
}

int Skies::volumeAt(glm::vec2 mouse, glm::vec2 viewport, glm::mat4 const& viewProjection,
                    glm::vec3 camera, float cullDistance, std::optional<glm::vec3> terrainHit, bool currentOnly,
                    int selectedId)
{
  if (!(viewport.x > 0.f && viewport.y > 0.f)) return 0;
  int id = 0;
  glm::vec2 const ndc{mouse.x * 2.f / viewport.x - 1.f, 1.f - mouse.y * 2.f / viewport.y};
  auto const inverse = glm::inverse(glm::dmat4(viewProjection));
  auto const unproject = [&](float depth) {
    auto const p = inverse * glm::dvec4(ndc, depth, 1.0);
    return glm::dvec3(p) / p.w;
  };
  auto const rayOrigin = unproject(-1.f);
  math::ray const ray(glm::vec3(rayOrigin), glm::vec3(unproject(0.f) - rayOrigin));
  auto depthOf = [&](glm::vec3 point) {
    auto const clip = viewProjection * glm::vec4(point, 1.f);
    return clip.w > 0.f ? clip.z / clip.w : 2.f;
  };
  float bestDepth = terrainHit ? depthOf(*terrainHit) + 1e-6f : 1.f;
  auto pickEdge = [&](glm::vec4 start, glm::vec4 b, int lightId)
  {
    // Clip edges crossing the camera near plane before projecting.
    float const da = start.z + start.w, db = b.z + b.w;
    if (da < 0.f && db < 0.f) return;
    if ((da < 0.f) != (db < 0.f))
    {
      auto const clipped = glm::mix(start, b, da / (da - db));
      if (da < 0.f) start = clipped;
      else b = clipped;
    }
    if (!(start.w > 0.f && b.w > 0.f)) return;
    auto const pa = glm::vec3(start) / start.w, pb = glm::vec3(b) / b.w;
    auto const toMouse = (ndc - glm::vec2(pa)) * (viewport * 0.5f);
    auto const segment = glm::vec2(pb - pa) * (viewport * 0.5f);
    float const length2 = glm::dot(segment, segment);
    float const t = length2 > 0.f ? std::clamp(glm::dot(toMouse, segment) / length2, 0.f, 1.f) : 0.f;
    float const depth = glm::mix(pa.z, pb.z, t);
    if (depth < bestDepth && depth >= -1.f && glm::length(toMouse - t * segment) <= 6.f)
    {
      id = lightId;
      bestDepth = depth;
    }
  };
  for (auto const& sky : skies)
  {
    bool const selected = sky.Id == selectedId;
    if (sky.global || sky.r2 <= 0.f ||
        (!selected && sky.weight <= 0.f && (currentOnly || glm::distance(camera, sky.pos) > cullDistance)))
      continue;
    if (sky.zone_light && (selected || (sky.weight == 0.f && !currentOnly)))
    {
      // Zone lights also have a visible wire box around the sphere.
      std::array<glm::vec4, 8> corners;
      for (int i = 0; i < 8; ++i)
      {
        glm::vec3 const sign{i & 1 ? 1.f : -1.f, i & 2 ? 1.f : -1.f, i & 4 ? 1.f : -1.f};
        corners[i] = viewProjection * glm::vec4(sky.pos + sign * sky.r2, 1.f);
      }
      for (int i = 0; i < 8; ++i)
        for (int axis : {1, 2, 4})
          if (!(i & axis)) pickEdge(corners[i], corners[i | axis], sky.Id);
    }
    auto const hit = ray.intersects_sphere({sky.pos, sky.r2});
    if (!hit.hit) continue;
    float const depth = depthOf(hit.position);
    if (depth >= -1.f && depth < bestDepth) { id = sky.Id; bestDepth = depth; }
  }

  // The visible ZoneLight outline lies at the associated Light's height.
  for (auto const& zone : zoneLightsWotlk)
  {
    auto const* sky = findSkyById(zone.lightId);
    if (!sky || zone.points.size() < 3 ||
        (sky->Id != selectedId && glm::distance(camera, sky->pos) > cullDistance + sky->r2)) continue;
    auto project = [&](glm::vec2 p) {
      return viewProjection * glm::vec4(p.x, sky->pos.y, p.y, 1.f);
    };
    auto a = project(zone.points.back());
    for (auto point : zone.points)
    {
      auto b = project(point);
      pickEdge(a, b, sky->Id);
      a = b;
    }
  }
  return id;
}

int Skies::atmosphereAt(glm::vec3 pos) const
{
  auto const zones = enclosingZones(zoneLightsWotlk, pos, _previewConditionId, _retailLighting);
  struct Sample { float distance; float weight; int id; };
  std::vector<Sample> samples;
  int global = 0;
  for (auto const& sky : skies)
  {
    if (sky.pos == glm::vec3(0.f) && sky.skyParams[sky.curr_sky_param])
      global = sky.Id;
    auto const distance = glm::distance(pos, sky.pos);
    auto const weight = localWeight(sky, distance, zones, _retailLighting);
    if (weight > 0.f) samples.push_back({distance, weight, sky.Id});
  }
  std::sort(samples.begin(), samples.end(), [](auto const& a, auto const& b) {
    return a.distance == b.distance ? a.id < b.id : a.distance < b.distance;
  });
  float remaining = 1.f, largest = 0.f;
  int id = 0;
  for (auto const& sample : samples)
  {
    float const contribution = remaining * sample.weight;
    if (contribution > largest) { largest = contribution; id = sample.id; }
    remaining *= 1.f - sample.weight;
  }
  return global && remaining > largest ? global : id;
}

Sky* Skies::findSkyWeights(glm::vec3 pos)
{
  // Color blending runs farthest to nearest. Retail uses ID order for ties
  // so the surface probe and rendered profile agree at shared centers.
  std::sort(skies.begin(), skies.end(), [=](Sky const& a, Sky const& b)
  {
    float const da = glm::distance(pos, a.pos), db = glm::distance(pos, b.pos);
    return _retailLighting && da == db ? a.Id > b.Id : da > db;
  });

  auto const zones = enclosingZones(zoneLightsWotlk, pos, _previewConditionId, _retailLighting);
  auto const* held = _previewLightId ? findSkyById(_previewLightId) : nullptr;
  Sky* global = nullptr;
  for (auto& sky : skies)
  {
    if (sky.pos == glm::vec3(0.f) && !global) global = &sky;
    sky.weight = held && held->skyParams[held->curr_sky_param]
        ? (&sky == held && sky.pos != glm::vec3(0.f) ? 1.f : 0.f)
        : localWeight(sky, glm::distance(pos, sky.pos), zones, _retailLighting);
  }
  return global;
}

static void forEachContribution(std::vector<Sky>& skies, bool global_only, auto&& visit)
{
  // Color blending applies each local light over the previous result. Calculate
  // the same effective contributions for model selection, including the global
  // remainder. A winning light without a model intentionally uses the sky dome.
  Sky* global = nullptr;
  float remaining = 1.f;
  for (auto it = skies.rbegin(); it != skies.rend(); ++it)
  {
    if (it->pos == glm::vec3(0.f)) { global = &*it; continue; }
    if (global_only || !it->skyParams[it->curr_sky_param]) continue;
    float const weight = std::clamp(it->weight, 0.f, 1.f);
    float const contribution = weight * remaining;
    if (contribution > 0.f) visit(*it, contribution);
    remaining *= 1.f - weight;
    if (remaining <= 0.f) return;
  }
  if (global && global->skyParams[global->curr_sky_param])
    visit(*global, remaining);
}

Sky* Skies::findDominantSky(bool global_only)
{
  Sky* result = nullptr;
  float largest = 0.f;
  forEachContribution(skies, global_only || _last_global_only, [&](Sky& sky, float weight) {
    if (weight > largest) { result = &sky; largest = weight; }
  });
  return result;
}

Sky* Skies::findClosestSkyByWeight()
{
    // gets the highest weight sky
    if (skies.size() == 0)
        return nullptr;

    Sky* closest_sky = &skies[0];
    for (auto& sky : skies)
    {
        // use >= to make sure when we have multiple with the same weight, 
        // last one has priority, because it is the closest
        // skies is sorted by distance to center
        if (sky.weight > 0.0f && sky.weight >= closest_sky->weight)
            closest_sky = &sky;
    }
    return closest_sky;
}

Sky* Skies::findClosestSkyByDistance(glm::vec3 pos)
{
    if (skies.size() == 0)
        return nullptr;

    Sky* closest = &skies[0];
    float distance = 1000000.f;
    for (auto& sky : skies)
    {
        float distanceToCenter = glm::distance(pos, sky.pos);

        if (distanceToCenter <= sky.r2 && distanceToCenter < distance)
        {
            distance = distanceToCenter;
            closest = &sky;
        }
    }

    return closest;
}

void Skies::setCurrentParam(int param_id)
{
  assert(param_id < NUM_SkyParamsNames);

  for (auto& sky : skies)
  {
      Sky* skyptr = &sky;
      skyptr->curr_sky_param = param_id;
  }
}

void Skies::update_sky_colors(glm::vec3 pos, int time, bool global_only)
{
  time = skyTime(time);
  if (numSkies == 0 || (_last_time == time && _last_pos == pos && _last_global_only == global_only && !_force_update))
  {
    return;
  }
  _force_update = false;
  _last_global_only = global_only;

  Sky* default_sky = findSkyWeights(pos);
  auto fogAt = [time](Sky const& sky) {
    auto fog = Noggit::ClientData::sampleFog(Noggit::ClientData::retailFogTracks,
                                            sky.skyParams[sky.curr_sky_param], time);
    auto const* param = sky.getCurrentParam().value_or(nullptr);
    if (param && (param->skyboxFlags & LIGHT_SKYBOX_DISABLE_SUN_FOG)) fog.sun.w = 0.f;
    return fog;
  };
  _retailFog = _retailLighting && default_sky ? fogAt(*default_sky) : Noggit::ClientData::RetailFog{};

  // initialize lightning with default(global) light
  if (default_sky && default_sky->getCurrentParam().has_value())
  {
    for (int i = 0; i < NUM_SkyColorNames; ++i)
    {
      color_set[i] = default_sky->colorFor(i, time);
    }

    // float values
    float fog_distance = default_sky->floatParamFor(SKY_FOG_DISTANCE, time);
    _fog_distance = fog_distance == 0.0f ? 6500.0f : fog_distance;

    float fog_multiplier = default_sky->floatParamFor(SKY_FOG_MULTIPLIER, time);
    _fog_multiplier = fog_multiplier == 0.0f ? 0.1f : fog_multiplier;

    _celestial_glow = default_sky->floatParamFor(SKY_CELESTIAL_GLOW, time);
    _cloud_density = default_sky->floatParamFor(SKY_CLOUD_DENSITY, time);
    _unknown_float_param4 = default_sky->floatParamFor(SKY_UNK_FLOAT_PARAM_4, time);
    _unknown_float_param5 = default_sky->floatParamFor(SKY_UNK_FLOAT_PARAM_5, time);

    // param values
    auto param_opt = default_sky->getCurrentParam();
    if (param_opt.has_value())
    {
      SkyParam* const default_sky_param = param_opt.value();

      _river_shallow_alpha = default_sky_param->river_shallow_alpha();
      _river_deep_alpha = default_sky_param->river_deep_alpha();
      _ocean_shallow_alpha = default_sky_param->ocean_shallow_alpha();
      _ocean_deep_alpha = default_sky_param->ocean_deep_alpha();
      _glow = default_sky_param->glow();
    }
    else
    {
      // if no param data, use some default. TODO : check how client does it.
      _river_shallow_alpha = 0.5f;
      _river_deep_alpha = 1.0f;
      _ocean_shallow_alpha = 0.75f;
      _ocean_deep_alpha = 1.0f;
      _glow = 0.5f;
    }
  }
  else
  {
    LogError << "Failed to load default light. Something went seriously wrong. Potentially corrupt Light.dbc" << std::endl;

    for (int i = 0; i < NUM_SkyColorNames; ++i)
    {
      color_set[i] = glm::vec3(1.0f, 1.0f, 1.0f);
    }

    _fog_multiplier = 0.1f;
    _fog_distance = 6500.0f;
    _celestial_glow = 1.0f;
    _cloud_density = 1.0f;
    _unknown_float_param4 = 1.0f;
    _unknown_float_param5 = 1.0f;

    _river_shallow_alpha = 0.5f;
    _river_deep_alpha = 1.0f;
    _ocean_shallow_alpha = 0.75f;
    _ocean_deep_alpha = 1.0f;
    _glow = 0.5f;

  }

  if (!global_only)
  {
    // Blending interpolation with local lights
    for (size_t j = 0; j<skies.size(); j++) 
    {
      Sky const& sky = skies[j];

      if (sky.weight > 0.f)
      {
        // now calculate the color rows
        for (int i = 0; i < NUM_SkyColorNames; ++i) 
        {
          auto const timed_color = sky.colorFor(i, time);
          if (timed_color.x > 1.f || timed_color.y > 1.f || timed_color.z > 1.f)
          {
            LogDebug << "Sky " << j << " " << i << " is out of bounds!" << std::endl;
            continue;
          }
          color_set[i] = glm::mix(color_set[i], timed_color, sky.weight);
        }

        auto param_opt = sky.getCurrentParam();
        if (param_opt.has_value())
        {
          SkyParam* default_sky_param = param_opt.value();

          if (_retailLighting)
            _retailFog = Noggit::ClientData::RetailFog::blend(_retailFog, fogAt(sky), sky.weight);
          float sky_weight_remain = (1.0f - sky.weight);

          float fog_distance = sky.floatParamFor(SKY_FOG_DISTANCE, time);
          if (fog_distance != 0.0f)
            _fog_distance = (_fog_distance * sky_weight_remain) + (fog_distance * sky.weight);

          float fog_multiplier = sky.floatParamFor(SKY_FOG_MULTIPLIER, time);
          if (fog_multiplier != 0.0f)
            _fog_multiplier = (_fog_multiplier * sky_weight_remain) + (fog_multiplier * sky.weight);

          _celestial_glow = (_celestial_glow * sky_weight_remain) + (sky.floatParamFor(SKY_CELESTIAL_GLOW, time) * sky.weight);
          _cloud_density = (_cloud_density * sky_weight_remain) + (sky.floatParamFor(SKY_CLOUD_DENSITY, time) * sky.weight);
          _unknown_float_param4 = (_unknown_float_param4 * sky_weight_remain) + (sky.floatParamFor(SKY_UNK_FLOAT_PARAM_4, time) * sky.weight);
          _unknown_float_param5 = (_unknown_float_param5 * sky_weight_remain) + (sky.floatParamFor(SKY_UNK_FLOAT_PARAM_5, time) * sky.weight);

          _river_shallow_alpha = (_river_shallow_alpha * sky_weight_remain) + (default_sky_param->river_shallow_alpha() * sky.weight);
          _river_deep_alpha = (_river_deep_alpha * sky_weight_remain) + (default_sky_param->river_deep_alpha() * sky.weight);
          _ocean_shallow_alpha = (_ocean_shallow_alpha * sky_weight_remain) + (default_sky_param->ocean_shallow_alpha() * sky.weight);
          _ocean_deep_alpha = (_ocean_deep_alpha * sky_weight_remain) + (default_sky_param->ocean_deep_alpha() * sky.weight);

          _glow = (_glow * sky_weight_remain) + (default_sky_param->glow() * sky.weight);
        }
        else
        {
          // if no data for param index, it just uses default values from global light, no blending
        }

      }

    }
  }

  const float fogEnd = _fog_distance / 36.f;
  const float fogStart = _fog_multiplier * fogEnd;
  const float fogRange = fogEnd - fogStart;

  // constexpr float fogFarClip = 500.f; // Max fog farclip possible
  constexpr float fogFarClip = 1583.333374f; // 1583.333374 for wrath/tbc zones, 791.666687 for vanilla zones

  if (fogRange <= fogFarClip)
  {
    _fog_rate = ((1.0f - (fogRange / fogFarClip)) * 5.5f) + 1.5f;
  } else
  {
    _fog_rate = 1.5f;
  }

  _last_pos = pos;
  _last_time = time;

  _need_band_update = true;
}

QString Skies::previewDescription()
{
  if (_last_time < 0) return QStringLiteral("Waiting for camera lighting");
  QStringList lines;
  lines << QStringLiteral("%1:%2 \u00b7 PlayerCondition %3")
      .arg(_last_time / 120, 2, 10, QChar('0')).arg((_last_time / 2) % 60, 2, 10, QChar('0'))
      .arg(_previewConditionId);
  if (_previewLightId) lines << QStringLiteral("Held light %1").arg(_previewLightId);
  if (_last_global_only) lines << QStringLiteral("Global lighting only");
  for (auto const& zone : zoneLightsWotlk)
  {
    if (!containsPosition(zone, _last_pos)) continue;
    QString line = QStringLiteral("ZoneLight %1 \u00b7 Light %2").arg(zone.id).arg(zone.lightId);
    if (zone.playerConditionId)
      line += QStringLiteral(" \u00b7 %1 %2").arg(zone.playerConditionId)
          .arg(zone.playerConditionId == _previewConditionId ? "selected" : "inactive");
    lines << line;
  }
  auto* dominant = findDominantSky();
  forEachContribution(skies, _last_global_only, [&](Sky& sky, float contribution) {
    lines << QStringLiteral("%1% \u00b7 Light %2 \u00b7 LightParams %3")
        .arg(contribution * 100.f, 0, 'f', 1).arg(sky.Id).arg(sky.skyParams[sky.curr_sky_param]);
  });
  if (_wmoSkybox) lines << QStringLiteral("WMO skybox \u00b7 UID %1").arg(_wmoSkybox);
  else if (auto* p = dominant ? dominant->getCurrentParam().value_or(nullptr) : nullptr)
  {
    lines << QStringLiteral("LightSkybox %1 \u00b7 flags 0x%2%3").arg(p->skyboxId).arg(p->skyboxFlags, 0, 16)
        .arg(p->retailSkyboxEdited ? " (edited)" : "");
    auto const& table = Noggit::ClientData::retailSkiesByParam;
    auto const saved = table.find(p->Id);
    auto append = [&](QString label, std::optional<ModelInstance> const& instance, unsigned fdid) {
      if (!instance)
      {
        if (fdid) lines << QStringLiteral("%1 %2 \u00b7 unresolved").arg(label).arg(fdid);
        return;
      }
      auto& model = *instance->model.get();
      auto const& key = model.file_key();
      QString const path = QString::fromStdString(key.stringRepr());
      auto const id = key.hasFileDataID() ? key.fileDataID() : fdid;
      QString status = !model.finishedLoading() ? "loading" : model.loading_failed() ? "failed" : "ready";
      if (model.finishedLoading() && !model.loading_failed() && (p->skyboxFlags & LIGHT_SKYBOX_FULL_DAY))
        if (auto const length = model.get_anim_lenght(0))
          status += QStringLiteral(" \u00b7 %1/%2").arg(skyAnimationTime(_last_time, length)).arg(length);
      lines << QStringLiteral("%1 %2 \u00b7 %3\n%4").arg(label).arg(id).arg(status, path);
    };
    append("Base", p->skybox, saved == table.end() || p->retailSkyboxEdited ? 0u : saved->second.base);
    append("Celestial", p->celestialSkybox, saved == table.end() ? 0u : saved->second.celestial);
  }
  lines << QStringLiteral("Fog %1 / %2 \u00b7 height %3 \u00b7 clouds %4")
      .arg(_retailFog.density.x).arg(_retailFog.density.y).arg(_retailFog.density.z).arg(_cloud_density);
  if (!_wmoSkybox && _drawSkyScenes)
    for (auto const id : _visibleScenes)
      lines << QStringLiteral("WDL SkyScene %1").arg(id);
  return lines.join('\n');
}

bool Skies::draw(glm::mat4x4 const& model_view
                , glm::mat4x4 const& projection
                , glm::vec3 const& camera_pos
                , OpenGL::Scoped::use_program& m2_shader
                , math::frustum const& frustum
                , const float& cull_distance
                , int animtime
                , int time
                /*, bool draw_particles*/
                , bool draw_skybox
                , OutdoorLightStats const& light_stats
                , bool draw_fog
                )
{
  if (numSkies == 0)
  {
    return false;
  }

  if (!_uploaded)
  {
    upload();
  }

  Sky* const dominant = _retailLighting ? findDominantSky() : nullptr;
  SkyParam* const activeParam = dominant ? dominant->getCurrentParam().value_or(nullptr) : nullptr;
  int const flags = activeParam ? activeParam->skyboxFlags : 0;
  bool const procedural = _retailLighting && draw_skybox && activeParam
      && (!activeParam->skybox || (flags & LIGHT_SKYBOX_COMBINE));
  // The sky can be closer than the near plane or beyond the terrain far plane.
  OpenGL::Scoped::bool_setter<GL_DEPTH_CLAMP, GL_TRUE> const clamp_sky_depth;
  {
    OpenGL::Scoped::use_program shader {*_program.get()};

    if (_need_band_update)
    {
      std::array<glm::vec3, cnum> bands;
      for (int i = 0; i < cnum; ++i)
        bands[i] = color_set[skycolors[i]];
      shader.uniform("bands[0]", bands.data(), bands.size());
      _need_band_update = false;
    }
    if(_need_vao_update)
    {
      update_vao(shader);
    }

    {
      OpenGL::Scoped::vao_binder const _ (_vao);
       
      shader.uniform("model_view_projection", projection * model_view);
      shader.uniform("camera_pos", glm::vec3(camera_pos.x, camera_pos.y, camera_pos.z));
      shader.uniform("fog_cone", false);
      shader.uniform("procedural", procedural);
      if (procedural)
      {
        auto const& sun = light_stats.dayDir;
        shader.uniform("light_dir", glm::vec3(sun.z, -sun.y, sun.x));
        shader.uniform("sun_color", color_set[SUN_COLOR]);
        shader.uniform("halo_color", color_set[SUN_CLOUD_COLOR]);
        shader.uniform("cloud_light", color_set[CLOUD_EMISSIVE_COLOR]);
        shader.uniform("cloud_low", color_set[CLOUD_LAYER1_AMBIENT_COLOR]);
        shader.uniform("cloud_high", color_set[CLOUD_LAYER2_AMBIENT_COLOR]);
        shader.uniform("cloud_density", std::clamp(_cloud_density, 0.f, 1.f));
        shader.uniform("drift", float(animtime) * 0.00001f);
        shader.uniform("night", light_stats.nightIntensity);
        shader.uniform("show_bodies", !activeParam->celestialSkybox);
        shader.uniform("moon", 0);
        int layer = -1;
        if (light_stats.nightIntensity > 0.f && !activeParam->celestialSkybox)
        {
          if (!_moon) _moon.emplace(std::string("environments/stars/moon.blp"), _context);
          auto* texture = _moon->get();
          if (texture->finishedLoading() && !texture->loading_failed())
          {
            gl.activeTexture(GL_TEXTURE0);
            texture->bind();
            if (texture->is_uploaded()) layer = texture->array_index();
          }
        }
        shader.uniform("moon_layer", layer);
      }

      gl.drawElements(GL_TRIANGLES, _indices_count, GL_UNSIGNED_SHORT, nullptr);
    }
  }

  _visibleScenes.clear();
  if (!draw_skybox) return true;

  auto drawModel = [&](ModelInstance& instance, float opacity, bool fullDay) {
    auto& asset = *instance.model.get();
    if (!asset.finishedLoading() || asset.loading_failed() || opacity <= 0.f) return false;
    instance.recalcExtents();
    OpenGL::M2RenderState state;
    state.tex_arrays = {0, 0};
    state.tex_indices = {0, 0};
    state.tex_unit_lookups = {-1, -1};
    gl.blendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    gl.disable(GL_BLEND);
    gl.depthMask(GL_TRUE);
    m2_shader.uniform("blend_mode", 0);
    m2_shader.uniform("unfogged", static_cast<int>(state.unfogged));
    m2_shader.uniform("unlit", static_cast<int>(state.unlit));
    m2_shader.uniform("tex_unit_lookup_1", 0);
    m2_shader.uniform("tex_unit_lookup_2", 0);
    m2_shader.uniform("pixel_shader", 0);

    auto const length = fullDay ? asset.get_anim_lenght(0) : 0u;
    int const frame = length ? skyAnimationTime(time, length) : animtime;
    // The animation and opacity cache belongs to the shared model. Time of
    // day must update even when world animation is paused.
    if (length) asset.anim_calculated = false;
    auto const previous = asset.trans;
    asset.trans = opacity;
    asset.renderer()->draw(model_view, instance, m2_shader, state, frustum, cull_distance,
                           camera_pos, frame, display_mode::in_3D, true, true);
    asset.trans = previous;
    if (length) asset.anim_calculated = false;
    return true;
  };

  auto drawDome = [&](ModelInstance& model, float opacity, bool fullDay) {
    model.pos = camera_pos;
    model.scale = 0.1f;
    return drawModel(model, opacity, fullDay);
  };
  bool combine = false, hasSkybox = false;
  for (Sky& sky : skies)
  {
    if (_retailLighting ? &sky != dominant : sky.weight <= 0.f) continue;
    auto* param = sky.getCurrentParam().value_or(nullptr);
    if (!param) continue;
    bool const fullDay = (param->skyboxFlags & LIGHT_SKYBOX_FULL_DAY) != 0;
    float const opacity = _retailLighting ? 1.f : sky.weight;
    if (param->skybox)
    {
      hasSkybox |= drawDome(*param->skybox, opacity, fullDay);
      combine |= (param->skyboxFlags & LIGHT_SKYBOX_COMBINE) != 0;
    }
    if (param->celestialSkybox && (!param->retailSkyboxEdited || param->skybox))
      drawDome(*param->celestialSkybox, opacity, fullDay);
  }
  if (light_stats.nightIntensity > 0 && (combine || !hasSkybox))
    drawDome(stars, light_stats.nightIntensity, false);

  if (draw_fog && hasSkybox && (flags & LIGHT_SKYBOX_FOG_BLEND))
  {
    OpenGL::Scoped::use_program shader{*_program};
    OpenGL::Scoped::vao_binder const vao(_vao);
    OpenGL::Scoped::bool_setter<GL_BLEND, GL_TRUE> const blend;
    gl.blendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    shader.uniform("fog_cone", true);
    shader.uniform("combined_haze", false);
    shader.uniform("horizon_color", color_set[SKY_FOG_COLOR]);
    gl.drawElements(GL_TRIANGLES, _indices_count, GL_UNSIGNED_SHORT, nullptr);
  }

  if (!_retailLighting || !_drawSkyScenes || _skyScenes.empty()) return true;
  auto matches = [&](Noggit::Formats::RetailSkyScene::Condition const& c) {
    if (!activeParam || !c.value) return false;
    if (c.type == 2) return c.value == static_cast<unsigned>(activeParam->Id);
    if (c.type == 3) return c.value == activeParam->skyboxId;
    if (c.type == 5)
      return std::any_of(zoneLightsWotlk.begin(), zoneLightsWotlk.end(), [&](ZoneLight const& zone) {
        return zone.id == c.value && zone.lightId == dominant->Id &&
               (!zone.playerConditionId || zone.playerConditionId == _previewConditionId) && containsPosition(zone, camera_pos);
      });
    return false; // no player area hierarchy in a camera-only preview
  };

  for (auto const& scene : _skyScenes)
  {
    auto const it = _sceneConditions.find(scene.id);
    if (it != _sceneConditions.end())
    {
      auto const& ids = it->second;
      if (std::find(ids.begin(), ids.end(), _previewConditionId) == ids.end()) continue;
    }
    else if (scene.requiresPlayer) continue;
    if (!std::all_of(scene.conditions.begin(), scene.conditions.end(), matches)) continue;

    bool visible = false;
    for (auto const& object : scene.objects)
    {
      auto const& p = object.position;
      glm::vec3 const position(ZEROPOINT - p.y, p.z, ZEROPOINT - p.x);
      float const opacity = object.opacity(glm::distance(position, camera_pos));
      if (opacity <= 0.f) continue;
      auto [model, inserted] = _sceneModels.try_emplace(object.fileId);
      if (inserted)
      {
        try
        {
          auto const client = Noggit::Project::CurrentProject::get()->ClientData;
          BlizzardArchive::Listfile::FileKey key(object.fileId);
          key.deduceOtherComponent(client->listfile());
          if (key.hasFilepath() && client->exists(key)) model->second.emplace(key, _context);
          else LogError << "[WDL sky] Missing model " << object.fileId << std::endl;
        }
        catch (std::exception const& error) { LogError << "[WDL sky] " << error.what() << std::endl; }
      }
      if (!model->second) continue;
      auto& instance = *model->second;
      instance.pos = position;
      // Retail world axes to editor axes, including SceneObject's -90 yaw.
      auto const& r = object.rotation;
      instance.dir = math::degrees::vec3(r.x, r.z + 180.f, -r.y);
      instance.scale = object.scale;
      visible |= drawModel(instance, opacity, false);
    }
    if (visible) _visibleScenes.push_back(scene.id);
  }

  // WDL clouds can cover the entire procedural gradient. Apply the local
  // atmosphere once, after compositing the layers, only on combined skies
  // requesting shafts. The explicit fog cone above remains independent.
  if (draw_fog && hasSkybox && combine && !_visibleScenes.empty()
      && (flags & LIGHT_SKYBOX_FORCE_SHAFTS) && !(flags & LIGHT_SKYBOX_FOG_BLEND)
      && _retailFog.range.w > 0.f && _retailFog.density.x > 0.f)
  {
    OpenGL::Scoped::use_program shader{*_program};
    OpenGL::Scoped::vao_binder const vao(_vao);
    OpenGL::Scoped::bool_setter<GL_BLEND, GL_TRUE> const blend;
    gl.blendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    shader.uniform("fog_cone", true);
    shader.uniform("combined_haze", true);
    shader.uniform("horizon_color", color_set[SKY_COLOR_SMOG]);
    float const distance = std::max(0.f, fog_distance_end() - fog_distance_start());
    shader.uniform("haze_strength", _retailFog.range.w * (1.f - std::exp(-0.0005f * _retailFog.density.x * distance)));
    shader.uniform("sun_haze", _retailFog.sun);
    shader.uniform("sun_limit", _retailFog.params.z);
    gl.drawElements(GL_TRIANGLES, _indices_count, GL_UNSIGNED_SHORT, nullptr);
  }
  return true;
}

void Skies::drawLightingSpheres (glm::mat4x4 const& model_view
  , glm::mat4x4 const& projection
  , glm::vec3 const& camera_pos
  , math::frustum const& frustum
  , const float& cull_distance
)
{
  for (Sky& sky : skies)
  {
    if (glm::distance(sky.pos, camera_pos) <= cull_distance) // TODO: frustum cull here
    {
        glm::vec4 diffuse = { color_set[LIGHT_GLOBAL_DIFFUSE], 1.f };
        glm::vec4 ambient = { color_set[LIGHT_GLOBAL_AMBIENT], 1.f };

        Log << sky.getId() << " <=> (x,y,z) : " << sky.pos.x << "," << sky.pos.y << "," << sky.pos.z << " -- r1 : " << sky.r1 << " -- r2 : " << sky.r2 << std::endl;

        _sphere_render.draw(model_view * projection, sky.pos, ambient, sky.r1, 32, 18, 1.f);
        _sphere_render.draw(model_view * projection, sky.pos, diffuse, sky.r2, 32, 18, 1.f);
    }
  }
}

void Skies::drawLightingSphereHandles (glm::mat4x4 const& model_view
  , glm::mat4x4 const& projection
  , glm::vec3 const& camera_pos
  , math::frustum const& frustum
  , const float& cull_distance
  , bool draw_spheres)
{
  for (Sky& sky : skies)
  {
    if (glm::distance(sky.pos, camera_pos) - sky.r2 <= cull_distance) // TODO: frustum cull here
    {

      _sphere_render.draw(model_view * projection, sky.pos, {1.f, 0.f, 0.f, 1.f}, 5.f);

      if (sky.selected())
      {
        glm::vec3 diffuse = color_set[LIGHT_GLOBAL_DIFFUSE];
        glm::vec3 ambient = color_set[LIGHT_GLOBAL_AMBIENT];
        _sphere_render.draw(model_view * projection, sky.pos, {ambient.x, ambient.y, ambient.z, 0.3}, sky.r1);
        _sphere_render.draw(model_view * projection, sky.pos, {diffuse.x, diffuse.y, diffuse.z, 0.3}, sky.r2);
      }
    }
  }
}

bool Skies::hasSkies() const
{
  return numSkies > 0;
}

float Skies::river_shallow_alpha() const
{
  return _river_shallow_alpha;
}

float Skies::river_deep_alpha() const
{
  return _river_deep_alpha;
}

float Skies::ocean_shallow_alpha() const
{
  return _ocean_shallow_alpha;
}

float Skies::ocean_deep_alpha() const
{
  return _ocean_deep_alpha;
}

float Skies::fog_distance_end() const
{
  return _fog_distance / 36.f;
}

float Skies::fog_distance_start() const
{
  return (_fog_distance / 36.f) * _fog_multiplier;
}

float Skies::fog_distance_multiplier() const
{
  return _fog_multiplier;
}

float Skies::celestial_glow() const
{
  return _celestial_glow;
}

float Skies::cloud_density() const
{
  return _cloud_density;
}

float Skies::unknown_float_param4() const
{
  return _unknown_float_param4;
}

float Skies::unknown_float_param5() const
{
  return _unknown_float_param5;
}

float Skies::glow() const
{
  return _glow;
}

float Skies::fogRate() const
{
  return _fog_rate;
}

void Skies::unload()
{
  _program.reset();
  _vertex_array.unload();
  _buffers.unload();
  _sphere_render.unload();

  _uploaded = false;
  _need_vao_update = true;

}

void Skies::force_update()
{
  _force_update = true;
}

void Skies::upload()
{
  _program.reset(new OpenGL::program(
    {
        {GL_VERTEX_SHADER, R"code(
#version 330 core

uniform mat4 model_view_projection;
uniform vec3 camera_pos;

in vec4 position_band;
uniform vec3 bands[7];

out vec3 f_color;
out vec3 sky_ray;

void main()
{
  vec4 pos = vec4(position_band.xyz + camera_pos, 1.f);
  gl_Position = model_view_projection * pos;
  f_color = bands[int(position_band.w)];
  sky_ray = position_band.xyz;
}
)code" }
        , {GL_FRAGMENT_SHADER, R"code(
#version 330 core

in vec3 f_color;
in vec3 sky_ray;

uniform bool procedural, show_bodies, fog_cone, combined_haze;
uniform float haze_strength, sun_limit;
uniform vec4 sun_haze;
uniform vec3 horizon_color, light_dir, sun_color, halo_color;
uniform vec3 cloud_light, cloud_low, cloud_high;
uniform float cloud_density, drift, night;
uniform sampler2DArray moon;
uniform int moon_layer;

out vec4 out_color;

// Two scrolling layers in tangent-plane coordinates. The generated mask
// is only a preview for nonzero DB2 CloudDensity, independent of M2 artwork.
float cloudNoise(vec2 p)
{
  vec2 i = floor(p);
  vec2 f = smoothstep(vec2(0.0), vec2(1.0), fract(p));
  vec4 corners = dot(i, vec2(1.0, 157.0)) + vec4(0.0, 1.0, 157.0, 158.0);
  vec4 n = fract(sin(corners) * 43758.5453);
  return mix(mix(n.x, n.y, f.x), mix(n.z, n.w, f.x), f.y);
}

void main()
{
  vec3 ray = normalize(sky_ray);
  if (fog_cone)
  {
    if (combined_haze)
    {
      float height = smoothstep(0.0, sin(radians(18.0)), ray.y);
      vec3 tint = mix(horizon_color, f_color, height);
      if (sun_haze.w > 0.0 && sun_limit < 1.0)
      {
        float cone = clamp((dot(ray, light_dir) - sun_limit) / (1.0 - sun_limit), 0.0, 1.0);
        // Meet the distant surface at the smog colour before adding shaft light.
        tint += sun_haze.rgb * sun_haze.w * height * cone * cone * cone;
      }
      float fade = 1.0 - smoothstep(sin(radians(18.0)), sin(radians(55.0)), ray.y);
      out_color = vec4(tint, haze_strength * fade);
      return;
    }
    // Smog to the first sky band above the horizon (0 to 10 degrees).
    out_color = vec4(horizon_color, 1.0 - smoothstep(0.0, sin(radians(10.0)), ray.y));
    return;
  }
  vec3 sky = f_color;
  if (procedural && ray.y > 0.0)
  {
    float alignment = clamp(dot(ray, light_dir), 0.0, 1.0);
    float halo = pow(alignment, 64.0) * (1.0 - night);
    if (show_bodies)
    {
      sky += halo_color * halo;
      sky += sun_color * (1.0 - night) * smoothstep(cos(radians(2.0)), cos(radians(1.75)), alignment);
      if (moon_layer >= 0 && alignment > 0.99)
      {
        vec3 right = normalize(cross(light_dir, vec3(0, 1, 0)));
        vec3 up = cross(right, light_dir);
        vec2 uv = vec2(dot(ray, right), -dot(ray, up)) / (2.0 * sin(radians(4.0))) + 0.5;
        if (all(lessThanEqual(abs(uv - 0.5), vec2(0.5))))
        {
          vec4 disc = textureLod(moon, vec3(uv, float(moon_layer)), 0.0);
          sky = mix(sky, disc.rgb, disc.a * night);
        }
      }
    }
    if (cloud_density > 0.0)
    {
      vec2 uv = ray.xz / (0.125 + ray.y);
      float low = cloudNoise(uv * 3.0 + vec2(drift, 0.0));
      float high = cloudNoise(uv * 7.0 + vec2(0.0, drift));
      float field = mix(low, high, 0.35);
      float mask = smoothstep(1.0 - cloud_density, 1.0, field);
      vec3 cloud = mix(cloud_low, cloud_high, high) + cloud_light * (1.0 - field) + halo_color * halo;
      // Fade sparse layers into the underlying gradient instead of opaque dark clumps.
      sky = mix(sky, cloud, cloud_density * mask * smoothstep(0.0, sin(radians(10.0)), ray.y));
    }
  }
  out_color = vec4(sky, 1.0);
}
)code" }
    }
  ));

  _vertex_array.upload();
  _buffers.upload();

  // Each meridian shares its vertices with both neighbours, including the seam.
  static_assert(cnum == 7, "Keep the GLSL band array in sync");
  std::vector<glm::vec4> vertices;
  std::vector<std::uint16_t> indices;
  vertices.reserve(hseg * cnum);
  indices.reserve(hseg * (cnum - 1) * 6);
  for (int h = 0; h < hseg; ++h)
  {
    for (int v = 0; v < cnum; ++v)
    {
      float const angle = math::radians(angles[v])._;
      glm::vec3 p(glm::cos(angle) * rad, glm::sin(angle) * rad, 0.f);
      math::rotate(0, 0, &p.x, &p.z, math::radians(glm::pi<float>() * 2.f / hseg * h));
      vertices.emplace_back(p, static_cast<float>(v));
      if (v == cnum - 1) continue;
      int const a = h * cnum + v;
      int const b = ((h + 1) % hseg) * cnum + v;
      for (int index : {b, a, a + 1, a + 1, b + 1, b})
        indices.push_back(static_cast<std::uint16_t>(index));
    }
  }

  gl.bufferData<GL_ARRAY_BUFFER, glm::vec4>(_vertices_vbo, vertices, GL_STATIC_DRAW);
  _need_band_update = true;
  gl.bufferData<GL_ELEMENT_ARRAY_BUFFER, std::uint16_t>(_indices_vbo, indices, GL_STATIC_DRAW);

  _indices_count = static_cast<int>(indices.size());

  _uploaded = true;
  _need_vao_update = true;
}

void Skies::update_vao(OpenGL::Scoped::use_program& shader)
{
  OpenGL::Scoped::index_buffer_manual_binder indices_binder (_indices_vbo);

  {
    OpenGL::Scoped::vao_binder const _ (_vao);

    OpenGL::Scoped::buffer_binder<GL_ARRAY_BUFFER> vertices_buffer (_vertices_vbo);
    shader.attrib("position_band", 4, GL_FLOAT, GL_FALSE, 0, 0);
    indices_binder.bind();
  }

  _need_vao_update = false;
}





bool Sky::operator<(const Sky& s) const
{
  if (global) return false;
  else if (s.global) return true;
  else return r2 < s.r2;
}

bool Sky::selected() const
{
  return _selected;
}

void Sky::saveRetail(std::span<Noggit::ClientData::RetailZoneLightPointEdit const> zoneEdits)
{
  std::array<unsigned, NUM_SkyParamsNames> profiles{};
  Id = Noggit::ClientData::saveRetailLight(*this, mapId, profiles, zoneEdits);
  auto row = gLightDB.CheckIfIdExists(Id) ? gLightDB.getByID(Id) : gLightDB.addRecord(Id);
  row.write(LightDB::Map, mapId);
  row.write(LightDB::PositionX, pos.x * skymul);
  row.write(LightDB::PositionY, pos.y * skymul);
  row.write(LightDB::PositionZ, pos.z * skymul);
  row.write(LightDB::RadiusInner, r1 * skymul);
  row.write(LightDB::RadiusOuter, r2 * skymul);
  for (std::size_t slot = 0; slot < profiles.size(); ++slot)
  {
    auto id = profiles[slot];
    row.write(LightDB::DataIDs + slot, id);
    auto edit = _retailEdits.find(static_cast<int>(slot));
    if (edit != _retailEdits.end())
    {
      edit->second.Id = id;
      edit->second.retailSkyboxEdited = false;
      skyparams::skyParamMap.insert_or_assign(id, std::move(edit->second));
    }
    skyParams[slot] = id;
  }
  _retailEdits.clear();
  gLightDB.markSaved();
}

void Sky::save_to_dbc()
{
  // Save Light.dbc record
  // find new empty ID : gLightDB.getEmptyRecordID(); .prob do it when creating new light instead.
  try 
  {
    // assuming a new unused id is already set with is_new_record
    DBCFile::Record lightDbRecord = !gLightDB.CheckIfIdExists(Id) ? gLightDB.addRecord(Id) : gLightDB.getByID(Id);

    if (is_new_record)
        lightDbRecord.write(LightDB::Map, mapId);

    lightDbRecord.write(LightDB::PositionX, pos.x * skymul);
    lightDbRecord.write(LightDB::PositionY, pos.y * skymul);
    lightDbRecord.write(LightDB::PositionZ, pos.z * skymul);
    lightDbRecord.write(LightDB::RadiusInner, r1 * skymul);
    lightDbRecord.write(LightDB::RadiusOuter,r2 * skymul);

    bool save_param_dbc = false;
    bool save_colors_dbc = false;
    bool save_floats_dbc = false;
    bool save_skybox_dbc = false;

    for (int param_id = 0; param_id < NUM_SkyParamsNames; param_id++)
    {
      auto param_opt = getParam(param_id);
      if (!param_opt.has_value())
        continue;

      SkyParam* sky_param = param_opt.value();
      if (sky_param == nullptr)
        continue;

      assert(sky_param->Id > 0);

      // This is weird. Id assignation for new records need to be done either now or before.
      // int lightParam_dbc_id = sky_param->_is_new_param_record ? gLightParamsDB.getEmptyRecordID() 
      //                                                         : sky_param->Id;
      // assuming Id was properly set
      int lightParam_dbc_id = sky_param->Id;

      lightDbRecord.write(LightDB::DataIDs + param_id, lightParam_dbc_id);

      if (lightParam_dbc_id == 0)
      {
        continue;
      }

      // save lightparams.dbc
      if (sky_param->_need_save || sky_param->_is_new_param_record)
      {
          save_param_dbc = true;
          try
                {
                    DBCFile::Record light_param = !gLightParamsDB.CheckIfIdExists(lightParam_dbc_id) ? gLightParamsDB.addRecord(lightParam_dbc_id)
                        : gLightParamsDB.getByID(lightParam_dbc_id);

                    light_param.write(LightParamsDB::highlightSky, int(sky_param->highlight_sky()));
                    light_param.write(LightParamsDB::water_shallow_alpha, sky_param->river_shallow_alpha());
                    light_param.write(LightParamsDB::water_deep_alpha, sky_param->river_deep_alpha());
                    light_param.write(LightParamsDB::ocean_shallow_alpha, sky_param->ocean_shallow_alpha());
                    light_param.write(LightParamsDB::ocean_deep_alpha, sky_param->ocean_deep_alpha());
                    light_param.write(LightParamsDB::glow, sky_param->glow());

                    if (sky_param->skybox.has_value()) // TODO skybox dbc
                    {
                        // try to find an existing record with those params
                        bool exists = false;
                        for (DBCFile::Iterator i = gLightSkyboxDB.begin(); i != gLightSkyboxDB.end(); ++i)
                        {
                            if (i->getString(LightSkyboxDB::filename) == sky_param->skybox.value().model->file_key().filepath()
                                && i->getInt(LightSkyboxDB::flags) == sky_param->skyboxFlags)
                            {
                                int id = i->getInt(LightSkyboxDB::ID);
                                light_param.write(LightParamsDB::skybox, id);
                                exists = true;
                                break;
                            }
                        }

                        if (!exists) // doesn't exist, create a new record
                        {
                          int new_skybox_dbc_id = gLightSkyboxDB.getEmptyRecordID();
                          DBCFile::Record rec = gLightSkyboxDB.addRecord(new_skybox_dbc_id);
                          rec.writeString(LightSkyboxDB::filename, sky_param->skybox.value().model->file_key().filepath());
                          rec.write(LightSkyboxDB::flags, sky_param->skyboxFlags);

                          gLightSkyboxDB.save();
                          
                          light_param.write(LightParamsDB::skybox, new_skybox_dbc_id);
                        }
                    }
                    else
                        light_param.write(LightParamsDB::skybox, 0);
                }
          catch (DBCFile::NotFound)
          {
              assert(false);
              LogError << "When trying to get the lightparams for the entry " << lightParam_dbc_id << " in LightParams.dbc" << std::endl;

              // failsafe, don't point to new id that couldn't be created
              if (sky_param->_is_new_param_record)
                  lightDbRecord.write(LightDB::DataIDs + param_id, 0);
          }
      }

      // save LightIntBand.dbc
      if (sky_param->_colors_need_save || sky_param->_is_new_param_record)
      {
        save_colors_dbc = true;
        int light_int_start = (lightParam_dbc_id * NUM_SkyColorNames) - (NUM_SkyColorNames - 1);

        for (int i = 0; i < NUM_SkyColorNames; ++i)
        {
          try
          {
            DBCFile::Record rec = !gLightIntBandDB.CheckIfIdExists(light_int_start + i) ? gLightIntBandDB.addRecord(light_int_start + i)
                                                                  : gLightIntBandDB.getByID(light_int_start + i);

            int entries = static_cast<int>(sky_param->colorRows[i].size());

            rec.write(LightIntBandDB::Entries, entries); // nb of entries

            // write all entries to cleanup data
            for (int l = 0; l < 16; l++)
            {
              if (l >= entries)
              {
                rec.write(LightIntBandDB::Times + l, 0);
                rec.write(LightIntBandDB::Values + l, 0);
              }
              else
              {
                rec.write(LightIntBandDB::Times + l, sky_param->colorRows[i][l].time);
                
                int rebuilt_color_int = static_cast<int>(sky_param->colorRows[i][l].color.z * 255.0f)
                    + (static_cast<int>(sky_param->colorRows[i][l].color.y * 255.0f) << 8)
                    + (static_cast<int>(sky_param->colorRows[i][l].color.x * 255.0f) << 16);
                rec.write(LightIntBandDB::Values + l, rebuilt_color_int);
              }
            }
            // sky_param->_colors_need_save = false;
          }
          catch (...)
          {
              assert(false);
              LogError << "When trying to save sky colors, sky id : " << lightDbRecord.getInt(LightDB::ID) << std::endl;
          }
        }
      }

      // save LightFloatBand.dbc
      if (sky_param->_floats_need_save || sky_param->_is_new_param_record)
      {
        save_floats_dbc = true;
        int light_float_start = (lightParam_dbc_id * NUM_SkyFloatParamsNames) - (NUM_SkyFloatParamsNames - 1);

        for (int i = 0; i < NUM_SkyFloatParamsNames; ++i)
        {
          try
          {
            DBCFile::Record rec = !gLightFloatBandDB.CheckIfIdExists(light_float_start + i) ? gLightFloatBandDB.addRecord(light_float_start + i)
                                                                  : gLightFloatBandDB.getByID(light_float_start + i);
            int entries = static_cast<int>(sky_param->floatParams[i].size());

            rec.write(LightFloatBandDB::Entries, entries); // nb of entries

            // write all entries to cleanup data
            for (int l = 0; l < 16; l++)
            {
              if (l >= entries)
              {
                rec.write(LightFloatBandDB::Times + l, 0);
                rec.write(LightFloatBandDB::Values + l, 0.0f);
              }
              else
              {
                rec.write(LightFloatBandDB::Times + l, sky_param->floatParams[i][l].time);
                rec.write(LightFloatBandDB::Values + l, sky_param->floatParams[i][l].value);
              }
            }
            // sky_param->_floats_need_save = false;
          }
          catch (...)
          {
            LogError << "Error when trying to save sky float params, sky id : " << lightDbRecord.getInt(LightDB::ID) << std::endl;
          }
        }
      }

      // sky_param->_need_save = false;
    }

    bool const modern = Noggit::Project::CurrentProject::get()->projectVersion != Noggit::Project::ProjectVersion::WOTLK;
    if (!modern) gLightDB.save();
    // Save dependencies before publishing a new modern Light reference.
    if (modern && save_param_dbc) gLightParamsDB.save();
    if (save_colors_dbc)
        gLightIntBandDB.save();
    if (save_floats_dbc)
        gLightFloatBandDB.save();
    if (!modern && save_param_dbc)
        gLightParamsDB.save();
    if (modern) gLightDB.save();

    is_new_record = false;
    for (int index = 0; index < NUM_SkyParamsNames; ++index)
    {
      auto parameter = getParam(index);
      if (!parameter || !*parameter) continue;
      (*parameter)->_is_new_param_record = false;
    }
  }
  catch (DBCFile::AlreadyExists)
  {
    LogError << "DBCFile::AlreadyExists When trying to add light.dbc record for the entry " << Id << std::endl;
    assert(false);
  }
  catch (DBCFile::NotFound)
  {
    LogError << "DBCFile::NotFound When trying to add light.dbc record for the entry " << Id << std::endl;
    assert(false);
  }
  catch (std::exception const& error)
  {
    LogError << "Sky database save failed: " << error.what() << std::endl;
    QMessageBox::warning(nullptr, QObject::tr("Sky database save failed"), QString::fromUtf8(error.what()));
  }
  catch (...)
  {
    LogError << "Unknown exception When trying to add light.dbc record for the entry " << Id << std::endl;
    assert(false);
  }

}
