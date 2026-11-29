#include "MappingLights.hpp"

#include <noggit/MapHeaders.h>
#include <noggit/MapView.h>
#include <noggit/World.h>
#include <noggit/client_data/RetailMapLightFile.hpp>
#include <noggit/ui/tools/LightEditor/LightEditor.hpp>
#include <QJsonArray>
#include <QStringList>
#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace Noggit::Mapping
{
  namespace
  {
    using Point = Formats::RetailMapLights::PointLight;

    void checkFields(QJsonObject const& args, QStringList const& allowed)
    {
      for (auto it = args.begin(); it != args.end(); ++it)
        if (!allowed.contains(it.key()))
          throw std::invalid_argument(("Unexpected lighting argument: " + it.key()).toStdString());
    }

    double number(QJsonValue const& value, char const* field, double low, double high, bool integer = false)
    {
      auto const n = value.toDouble();
      if (!value.isDouble() || !std::isfinite(n) || n < low || n > high || (integer && std::floor(n) != n))
        throw std::invalid_argument(std::string("Missing or out-of-range numeric field: ") + field);
      return n;
    }

    glm::vec3 readPosition(QJsonValue const& value)
    {
      auto const xyz = value.toArray();
      if (xyz.size() != 3) throw std::invalid_argument("position must be a Noggit [x, height, z] array");
      auto const upper = std::nextafter(64.f * TILESIZE, 0.f);
      return glm::vec3(number(xyz[0], "position.x", 0, upper),
                       number(xyz[1], "position.height", -100000, 100000),
                       number(xyz[2], "position.z", 0, upper));
    }

    QJsonObject describe(Point const& point)
    {
      return {{"id", double(point.id)}, {"position", QJsonArray{point.position.x, point.position.y, point.position.z}},
              {"color", QJsonArray{point.color[0], point.color[1], point.color[2]}},
              {"inner_radius", point.attenuationStart}, {"outer_radius", point.attenuationEnd},
              {"intensity", point.intensity}};
    }

    QJsonObject nearby(std::vector<Point> const& points, QJsonObject const& args)
    {
      checkFields(args, {"position", "radius", "limit"});
      auto const center = readPosition(args["position"]);
      auto const radius = args.contains("radius") ? number(args["radius"], "radius", 1, 4096) : 128.;
      auto const limit = args.contains("limit") ? static_cast<std::size_t>(number(args["limit"], "limit", 1, 128, true)) : 32;
      struct Match { float distanceSquared; Point const* light; };
      std::vector<Match> matches;
      for (auto const& point : points)
      {
        auto const delta = point.position - center;
        auto const squared = glm::dot(delta, delta);
        if (squared <= radius * radius) matches.push_back({squared, &point});
      }
      auto const end = matches.begin() + std::min(limit, matches.size());
      std::partial_sort(matches.begin(), end, matches.end(), [](Match const& a, Match const& b) {
        return a.distanceSquared == b.distanceSquared ? a.light->id < b.light->id : a.distanceSquared < b.distanceSquared;
      });
      QJsonArray lights;
      for (auto it = matches.begin(); it != end; ++it)
      {
        auto item = describe(*it->light);
        item.insert("distance", std::sqrt(it->distanceSquared));
        lights.append(item);
      }
      return {{"lights", lights}, {"total_in_radius", double(matches.size())}};
    }
  }

  QJsonObject lightCommand(MapView& view, QString const& name, QJsonObject const& args)
  {
    auto* editor = view.getLightEditor();
    if (!editor || !editor->isRetailLighting())
      throw std::runtime_error("Map point lighting requires an open Retail map");
    auto* file = view.getWorld()->renderer()->mapLights();
    if (!file || !file->lights)
      throw std::runtime_error(file && !file->error.empty() ? file->error : "Map light satellite is unavailable");
    auto const source = QString::fromStdString(file->virtualPath());
    if (name == "list_lights")
    {
      auto result = nearby(*file->lights, args);
      result.insert("source", source);
      result.insert("file_data_id", double(file->fileDataId()));
      return result;
    }
    if (name == "save_lights")
    {
      checkFields(args, {});
      bool const pending = file->hasUnsavedChanges();
      if (pending) editor->saveMapPoints();
      return {{"source", source}, {"saved", pending}};
    }

    bool const adding = name == "place_light";
    bool const copying = name == "copy_light";
    if (!adding && !copying && name != "update_light") throw std::invalid_argument("Unknown mapping light command");
    QStringList fields{"position"};
    if (!copying) fields << "inner_radius" << "outer_radius" << "color" << "intensity";
    if (!adding) fields << "id";
    checkFields(args, fields);
    Point point;
    if (adding)
    {
      point.attenuationStart = 2.f;
      point.attenuationEnd = 12.f;
    }
    else
    {
      auto const id = static_cast<std::uint32_t>(number(args["id"], "id", 0, std::numeric_limits<std::uint32_t>::max(), true));
      auto const& points = *file->lights;
      auto const it = std::ranges::find(points, id, &Point::id);
      if (it == points.end()) throw std::invalid_argument("No point with that ID on the current map");
      if (args.size() == 1) throw std::invalid_argument("Supply point properties to update or a position to copy to");
      point = *it;
    }
    if (adding || copying || args.contains("position")) point.position = readPosition(args["position"]);
    if (args.contains("color"))
    {
      auto const rgb = args["color"].toArray();
      if (rgb.size() != 3) throw std::invalid_argument("color must be an [r,g,b] array of bytes");
      for (int i = 0; i < 3; ++i)
        point.color[i] = static_cast<std::uint8_t>(number(rgb[i], "color", 0, 255, true));
    }
    if (args.contains("inner_radius")) point.attenuationStart = number(args["inner_radius"], "inner_radius", 0, 100000);
    if (args.contains("outer_radius")) point.attenuationEnd = number(args["outer_radius"], "outer_radius", 0, 100000);
    if ((adding || copying || args.contains("inner_radius") || args.contains("outer_radius"))
        && (!std::isfinite(point.attenuationStart) || !std::isfinite(point.attenuationEnd)
            || point.attenuationStart < 0 || point.attenuationStart > point.attenuationEnd))
      throw std::invalid_argument("Radii must be finite with 0 <= inner_radius <= outer_radius");
    if (args.contains("intensity")) point.intensity = number(args["intensity"], "intensity", 0, 100000);
    if (copying && (!std::isfinite(point.intensity) || point.intensity < 0))
      throw std::invalid_argument("Source point has an invalid intensity");

    if (view.get_editing_mode() != editing_mode::light) view.set_editing_mode(editing_mode::light);
    auto id = editor->applyMapPoint(point, adding || copying);
    if (!id) throw std::runtime_error("Could not allocate or edit the map point light");
    point.id = *id;
    return {{"source", source}, {"light", describe(point)}};
  }
}
