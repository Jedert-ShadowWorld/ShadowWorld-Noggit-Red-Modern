#include "MappingMinimap.hpp"
#include "MappingSideView.hpp"
#include <noggit/AsyncLoader.h>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/World.h>
#include <glm/gtc/matrix_transform.hpp>
#include <QBuffer>
#include <QJsonArray>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace Noggit::Mapping
{
  QJsonObject getMinimap(MapView& view, SideView& assistant, QJsonObject const& args)
  {
    auto const mode = args.value("mode").toString(args.contains("mode") ? "" : "overview");
    if (mode != "overview" && mode != "scene")
      throw std::runtime_error("Expected minimap mode overview or scene.");
    if (mode == "overview" && (args.contains("visibility") || args.contains("hide_uids") || args.contains("only_uids")))
      throw std::runtime_error("Visibility filters apply to the live scene minimap only.");

    auto integer = [](QJsonValue const& value, int min, int max) {
      auto n = value.toDouble(-1.);
      if (!std::isfinite(n) || n < min || n > max || n != std::floor(n))
        throw std::runtime_error("Invalid minimap integer argument.");
      return static_cast<int>(n);
    };
    auto limit = args.contains("max_size") ? integer(args["max_size"], 128, 1024) : 768;
    QRect tiles(0, 0, 64, 64);
    if (args.contains("tiles"))
    {
      auto b = args["tiles"].toArray();
      if (b.size() != 4) throw std::runtime_error("tiles must be [min_x,min_z,max_x,max_z], inclusive.");
      tiles = QRect(QPoint(integer(b[0], 0, 63), integer(b[1], 0, 63)),
                    QPoint(integer(b[2], 0, 63), integer(b[3], 0, 63)));
      if (tiles.isEmpty()) throw std::runtime_error("Tile bounds are reversed.");
    }
    else if (mode == "scene")
    {
      auto cam = TileIndex(assistant.camera().position);
      if (!cam.is_valid()) throw std::runtime_error("Camera is outside the map. Specify tile bounds.");
      tiles = QRect(int(cam.x), int(cam.z), 1, 1);
    }

    auto* world = view.getWorld();
    float const left = tiles.left() * TILESIZE, top = tiles.top() * TILESIZE;
    float const right = (tiles.right() + 1) * TILESIZE, bottom = (tiles.bottom() + 1) * TILESIZE;
    QJsonObject result{{"map", QString::fromStdString(world->basename)},
                       {"tile_bounds", QJsonArray{tiles.left(), tiles.top(), tiles.right(), tiles.bottom()}},
                       {"world_bounds", QJsonArray{left, top, right, bottom}}};
    QImage image;
    if (mode == "overview")
    {
      // Same WDL height image as the editor's minimap widget, without widget chrome.
      auto const& overview = world->horizon._qt_minimap;
      if (overview.isNull()) throw std::runtime_error("The map has no horizon minimap.");
      int const w = overview.width() / 64, h = overview.height() / 64;
      image = overview.copy(tiles.left() * w, tiles.top() * h, tiles.width() * w, tiles.height() * h);
      if (image.width() > limit || image.height() > limit)
        image = image.scaled(limit, limit, Qt::KeepAspectRatio, Qt::SmoothTransformation);
      result["source"] = "editor_horizon";
    }
    else
    {
      if (tiles.width() > 4 || tiles.height() > 4)
        throw std::runtime_error("A live minimap covers at most 4 by 4 resident ADTs. Use overview for larger regions.");
      QJsonArray loaded, missing;
      float low = std::numeric_limits<float>::max();
      float high = std::numeric_limits<float>::lowest();
      for (int z = tiles.top(); z <= tiles.bottom(); ++z)
        for (int x = tiles.left(); x <= tiles.right(); ++x)
        {
          TileIndex idx(x,z);
          auto* tile = world->mapIndex.getTile(idx);
          if (!tile || !tile->finishedLoading() || tile->loading_failed())
          {
            missing.append(QJsonArray{x,z});
            continue;
          }
          loaded.append(QJsonArray{x,z});
          auto const& extents = tile->getCombinedExtents();
          low = std::min(low, extents[0].y);
          high = std::max(high, extents[1].y);
        }
      if (loaded.isEmpty() || !std::isfinite(high) || !std::isfinite(low) || high < low)
        throw std::runtime_error("No loaded geometry in this minimap region.");
      // -Z is north and +X is east, matching the editor grid and the returned bounds.
      glm::vec3 eye((left + right)*.5f, high + 10.f, (top + bottom)*.5f);
      float halfW = (right - left)*.5f, halfH = (bottom - top)*.5f;
      auto projection = glm::ortho(-halfW, halfW, -halfH, halfH, 1.f, high-low+20.f);
      auto modelView = glm::lookAt(eye, eye+glm::vec3(0,-1,0), glm::vec3(0,0,-1));
      auto size = tiles.size().scaled(limit, limit, Qt::KeepAspectRatio);
      auto options = args;
      if (args.contains("visibility") && !args["visibility"].isObject())
        throw std::runtime_error("visibility must be an object.");
      auto visibility = args["visibility"].toObject();
      if (!visibility.contains("sky")) visibility.insert("sky", false);
      if (!visibility.contains("fog")) visibility.insert("fog", false);
      options["visibility"] = visibility;
      auto frames = assistant.renderViews(size, {{"minimap", eye, modelView, projection}}, options);
      image = frames.front().image;
      result["view_id"] = frames.front().viewId;
      result["camera_source"] = "assistant";
      result["loaded_tiles"] = loaded;
      result["missing_tiles"] = missing;
      result["loading"] = AsyncLoader::instance->is_loading(true);
      result["source"] = "live_orthographic";
    }
    QByteArray png;
    QBuffer out(&png);
    if (image.isNull() || !out.open(QIODevice::WriteOnly) || !image.save(&out, "PNG"))
      throw std::runtime_error("Could not encode the minimap.");
    result["mimeType"] = "image/png";
    result["data"] = QString::fromLatin1(png.toBase64());
    result["width"] = image.width();
    result["height"] = image.height();
    return result;
  }
}
