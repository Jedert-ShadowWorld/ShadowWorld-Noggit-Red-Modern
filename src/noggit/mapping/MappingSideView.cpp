#include "MappingSideView.hpp"
#include "MappingTerrain.hpp"
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/ModelInstance.h>
#include <noggit/WMOInstance.h>
#include <noggit/World.h>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QOpenGLExtraFunctions>
#include <QOpenGLFramebufferObject>
#include <QScopeGuard>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace Noggit::Mapping
{
  namespace
  {
    std::optional<WorldObjectFilter> objectFilter(QJsonObject const& args)
    {
      if (!args.contains("only_uids") && !args.contains("hide_uids")) return std::nullopt;
      WorldObjectFilter filter;
      filter.includeOnly = args.contains("only_uids");
      if (filter.includeOnly && args.contains("hide_uids")) throw std::runtime_error("Choose either only_uids or hide_uids.");
      auto value = args[filter.includeOnly ? "only_uids" : "hide_uids"];
      if (!value.isArray() || value.toArray().size() > 256)
        throw std::runtime_error("Provide an array of at most 256 instance UIDs.");
      for (auto uid : value.toArray())
      {
        auto n = uid.toDouble(-1);
        if (!uid.isDouble() || n < 0 || n > std::numeric_limits<std::uint32_t>::max() || std::floor(n) != n)
          throw std::runtime_error("Invalid instance UID.");
        filter.uids.insert(static_cast<std::uint32_t>(n));
      }
      return filter;
    }

    bool setVisibility(WorldRenderParams& p, QJsonObject const& args)
    {
      if (!args.contains("visibility")) return false;
      if (!args["visibility"].isObject()) throw std::runtime_error("visibility must be an object.");
      auto flags = args["visibility"].toObject();
      bool terrainNormals = false;
      for (auto it = flags.begin(); it != flags.end(); ++it)
      {
        if (!it.value().isBool()) throw std::runtime_error("Visibility flags must be boolean.");
        bool on = it.value().toBool();
        if (it.key() == "terrain") p.draw_terrain = on;
        else if (it.key() == "m2") p.draw_models = on;
        else if (it.key() == "wmo") p.draw_wmo = on;
        else if (it.key() == "water") p.draw_water = on;
        else if (it.key() == "doodads") p.draw_wmo_doodads = on;
        else if (it.key() == "sky") p.draw_sky = on;
        else if (it.key() == "fog") p.draw_fog = on;
        else if (it.key() == "normals") terrainNormals = on;
        else throw std::runtime_error("Unknown visibility flag.");
      }
      if (flags.contains("m2") && !p.draw_models && !flags.contains("doodads")) p.draw_wmo_doodads = false;
      return terrainNormals;
    }
  }

  Camera& SideView::camera()
  {
    if (!_camera) _camera = *_view.getCamera();
    return *_camera;
  }

  void SideView::reset()
  {
    _frames.clear();
    _analysisFrames.clear();
    _camera.reset();
    _selected.reset();
  }

  QJsonValue SideView::selection() const
  {
    if (_selected)
      if (auto* object = _view.getWorld()->getObjectInstance(*_selected))
      {
        auto model = describeModel(*object);
        if (object->finishedLoading())
        {
          auto const& bounds = object->getExtents();
          auto center = (bounds[0] + bounds[1]) * .5f;
          model["center"] = QJsonArray{center.x, center.y, center.z};
          model["bounding_radius"] = glm::distance(center, bounds[1]);
        }
        return model;
      }
    return QJsonValue::Null;
  }

  QJsonObject SideView::select(std::optional<std::uint32_t> uid)
  {
    if (uid && !_view.getWorld()->getObjectInstance(*uid))
      throw std::runtime_error("The selected object is no longer loaded.");
    _selected = uid;
    return {{"model", selection()}};
  }

  BrowserFrame SideView::render(int maxSize, QJsonObject const& args)
  {
    QSize size = _view.size().scaled(maxSize, maxSize, Qt::KeepAspectRatio);
    return renderViews(size, {{QString(), camera().position, camera().look_at_matrix(), _view.projection()}}, args).front();
  }

  std::vector<BrowserFrame> SideView::renderViews(QSize size, std::vector<CaptureView> const& views, QJsonObject const& args)
  {
    if (views.empty() || size.isEmpty()) throw std::runtime_error("No secondary view to render.");
    auto filter = objectFilter(args);
    std::deque<Frame> frames;
    std::vector<BrowserFrame> images;
    _view.withSecondaryRender([&](WorldRenderParams params, MinimapRenderSettings& minimap) {
      bool const terrainNormals = setVisibility(params, args);
      params.object_filter = filter ? &*filter : nullptr;
      auto* api = _view.context()->extraFunctions();
      GLint viewport[4], drawFbo, readFbo;
      api->glGetIntegerv(GL_VIEWPORT, viewport);
      api->glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
      api->glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
      auto restore = qScopeGuard([&] {
        api->glBindFramebuffer(GL_DRAW_FRAMEBUFFER, drawFbo);
        api->glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo);
        api->glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
      });
      // Scene shaders also write material alpha. The viewport presents opaque RGB;
      // an RGBA capture would turn that alpha into transparent scenery in PNGs.
      QOpenGLFramebufferObject target(size, QOpenGLFramebufferObject::CombinedDepthStencil, GL_TEXTURE_2D, GL_RGB8);
      if (!target.isValid() || !target.bind()) throw std::runtime_error("Cannot create the secondary framebuffer.");
      api->glViewport(0, 0, size.width(), size.height());
      params.camera_moved = true;
      params.cursor_type = CursorType::NONE;
      params.use_ref_pos = false;
      params.alpha_light_sphere = 0;
      // Terrain streaming remains in the editor tick; this pass only draws resident tiles.
      auto* world = _view.getWorld();
      for (auto const& view : views)
      {
        // toImage may restore the default framebuffer before the next angle.
        if (!target.bind()) throw std::runtime_error("Cannot bind the secondary framebuffer.");
        api->glViewport(0, 0, size.width(), size.height());
        api->glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        auto& frame = frames.emplace_back();
        frame.coverage.terrainNormals = terrainNormals;
        frame.eye = view.eye;
        frame.modelView = view.modelView;
        frame.projection = view.projection;
        params.secondary_view = &frame.coverage;
        world->renderer()->draw(frame.modelView, frame.projection, {}, {}, {}, frame.eye, &minimap, params);
        frame.animationTime = world->renderer()->modelPreviewTime();
        frame.exterior = params.draw_wmo_exterior;
        if (_selected && std::find(frame.coverage.objects.begin(), frame.coverage.objects.end(), *_selected) != frame.coverage.objects.end())
          if (auto* model = world->getObjectInstance(*_selected))
          {
            auto const& bounds = model->getExtents();
            Rendering::Primitives::WireBox::getInstance(_view.getRenderContext()).draw(
              frame.modelView, frame.projection, glm::mat4(1.f), {.1f, 1.f, .95f, 1.f}, bounds[0], bounds[1]);
          }
        auto image = target.toImage();
        if (image.isNull()) throw std::runtime_error("Secondary camera produced no frame.");
        frame.id = QString::fromLatin1(QCryptographicHash::hash(QUuid::createUuid().toRfc4122(), QCryptographicHash::Sha256).toHex());
        images.push_back({std::move(image), frame.id, QString::fromStdString(world->basename)});
      }
    });
    auto& cache = views.front().name.isEmpty() ? _frames : _analysisFrames;
    for (auto& frame : frames) cache.push_front(std::move(frame));
    while (cache.size() > 12) cache.pop_back();
    return images;
  }

  bool SideView::canPaintFrame(QString const& id) const
  {
    return isCurrentFrame(id) || std::any_of(_analysisFrames.begin(), _analysisFrames.end(), [&](auto const& frame) { return frame.id == id; });
  }

  bool SideView::isCurrentFrame(QString const& id) const
  {
    return _camera && std::any_of(_frames.begin(), _frames.end(), [&](auto const& frame) {
      return frame.id == id && frame.eye == _camera->position && frame.modelView == _camera->look_at_matrix()
             && frame.projection == _view.projection();
    });
  }

  QJsonObject SideView::pick(QString const& id, float u, float v, bool objects, bool changeSelection)
  {
    Frame const* found = nullptr;
    for (auto* cache : {&_frames, &_analysisFrames})
      for (auto const& frame : *cache)
        if (frame.id == id) found = &frame;
    if (!found) throw std::runtime_error("This side frame expired. Capture a fresh side view.");
    auto const& f = *found;
    // Subtract in double precision near the map's large world coordinates.
    auto inverse = glm::inverse(glm::dmat4(f.projection) * glm::dmat4(f.modelView));
    auto nearPoint = inverse * glm::dvec4(2*u-1, 1-2*v, -1, 1);
    auto middlePoint = inverse * glm::dvec4(2*u-1, 1-2*v, 0, 1);
    auto origin = glm::dvec3(nearPoint) / nearPoint.w;
    math::ray ray(glm::vec3(origin), glm::vec3(glm::dvec3(middlePoint) / middlePoint.w - origin));
    selection_result hits;
    auto* world = _view.getWorld();
    for (auto const& [x, z] : f.coverage.terrain)
      if (auto* tile = world->mapIndex.getTile(TileIndex(x, z)); tile && tile->finishedLoading())
        tile->intersect(ray, &hits);
    if (objects)
      for (auto uid : f.coverage.objects)
      {
        auto* model = world->getObjectInstance(uid);
        if (!model || !model->finishedLoading()) continue;
        auto const& bounds = model->getExtents();
        if (!ray.intersect_bounds(bounds[0], bounds[1])) continue;
        if (model->which() == eMODEL)
          static_cast<ModelInstance*>(model)->intersect(glm::transpose(f.modelView), ray, &hits, f.animationTime, f.coverage.animate, false, false);
        else
          static_cast<WMOInstance*>(model)->intersect(ray, &hits, f.exterior, true, false);
      }
    auto const vp = f.projection * f.modelView;
    std::erase_if(hits, [&](selection_entry const& entry) {
      auto clip = vp * glm::vec4(ray.position(entry.first), 1.f);
      return clip.w <= 0 || clip.z < -clip.w || clip.z > clip.w;
    });
    auto hit = std::min_element(hits.begin(), hits.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
    if (hit == hits.end())
    {
      if (objects && changeSelection) return select(std::nullopt);
      throw std::runtime_error("No loaded terrain at this point.");
    }
    auto pos = ray.position(hit->first);
    QJsonObject result{{"position", QJsonArray{pos.x, pos.y, pos.z}}};
    if (objects)
    {
      auto object = std::get_if<selected_object_type>(&hit->second);
      if (changeSelection) result["model"] = select(object ? std::optional((*object)->uid) : std::nullopt)["model"];
      else if (object) result["model"] = describeModel(**object);
    }
    return result;
  }
}
