// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "PathAssets.hpp"
#include "PathLayout.hpp"
#include <noggit/MapChunk.h>
#include <math/ray.hpp>
#include <noggit/application/NoggitApplication.hpp>

#include <noggit/ActionManager.hpp>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/Misc.h>
#include <noggit/Model.h>
#include <noggit/ModelInstance.h>
#include <noggit/WMOInstance.h>
#include <noggit/World.h>
#include <noggit/project/ApplicationProject.h>
#include <ClientData.hpp>
#include <Listfile.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <algorithm>
#include <QOpenGLContext>
#include <QRegularExpression>
#include <cmath>
#include <optional>
#include <stdexcept>

namespace Noggit::Mapping
{
  namespace
  {
    using FileKey = BlizzardArchive::Listfile::FileKey;
    using Box = std::array<glm::vec3, 2>;

    bool finiteVector(glm::vec3 v)
    {
      return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    float number(QJsonValue const& value)
    {
      if (!value.isDouble() || !std::isfinite(value.toDouble()) || std::abs(value.toDouble()) > 100000.)
        throw std::runtime_error("Invalid path transform.");
      return float(value.toDouble());
    }

    glm::vec3 vector3(QJsonValue const& value)
    {
      auto data = value.toArray();
      if (data.size() != 3) throw std::runtime_error("Expected three path coordinates.");
      return {number(data[0]), number(data[1]), number(data[2])};
    }

    void requireInside(glm::vec3 v)
    {
      if (!finiteVector(v) || v.x < 0 || v.z < 0 || v.x >= 64 * TILESIZE || v.z >= 64 * TILESIZE)
        throw std::runtime_error("The path extends beyond the map.");
    }

    MapTile& loadedTile(World& world, TileIndex index)
    {
      auto* tile = world.mapIndex.getTile(index);
      if (!tile || !tile->finishedLoading() || tile->loading_failed())
        throw std::runtime_error(QString("Load ADT %1, %2 before placing this path.")
                                   .arg(index.x).arg(index.z).toStdString());
      return *tile;
    }

    void validateTiles(World& world, Box const& bounds)
    {
      requireInside(bounds[0]);
      requireInside(bounds[1]);
      TileIndex first(bounds[0]), last(bounds[1]);
      for (auto x = first.x; x <= last.x; ++x)
        for (auto z = first.z; z <= last.z; ++z)
          if (world.mapIndex.hasTile({x, z})) loadedTile(world, {x, z});
    }

    // Same four-triangle MCNK fan as inspect_terrain. A moving preview needs
    // only three heights, not the texture layers or the shading normals.
    float groundHeight(MapTile& tile, glm::vec3 pos)
    {
      auto cx = std::clamp(int((pos.x - tile.xbase) / CHUNKSIZE), 0, 15);
      auto cz = std::clamp(int((pos.z - tile.zbase) / CHUNKSIZE), 0, 15);
      auto* chunk = tile.getChunk(cx, cz);
      if (!chunk) throw std::runtime_error("No terrain beneath a path object.");
      float u = std::clamp((pos.x - chunk->xbase) / UNITSIZE, 0.f, 8.f);
      float v = std::clamp((pos.z - chunk->zbase) / UNITSIZE, 0.f, 8.f);
      int x = std::min(int(u), 7), z = std::min(int(v), 7);
      if ((chunk->getHighResHoleMask() >> (z * 8 + x)) & 1u)
        throw std::runtime_error("Path crosses a terrain hole. Move the path or disable ground snapping.");

      int const corner = 17 * z + x;
      float dx = u - x - .5f, dz = v - z - .5f;
      bool vertical = std::abs(dx) > std::abs(dz);
      int a = corner + (vertical ? (dx > 0 ? 1 : 0) : (dz > 0 ? 17 : 0));
      int b = a + (vertical ? 17 : 1);
      auto const& center = chunk->mVertices[corner + 9];
      auto n = glm::cross(chunk->mVertices[a] - center, chunk->mVertices[b] - center);
      if (std::abs(n.y) < 1.e-6f) throw std::runtime_error("Degenerate terrain beneath the path.");
      return center.y - (n.x * (pos.x - center.x) + n.z * (pos.z - center.z)) / n.y;
    }

    // The path tool emits yaw-only placements. Project the cached box during
    // dragging instead of rebuilding WMO groups and doodads at every sample.
    Box projected(Box const& local, glm::vec3 pos, float yaw, float scale)
    {
      auto angle = glm::radians(yaw - 90.f);
      glm::vec3 x(std::cos(angle), 0.f, -std::sin(angle)), z(-x.z, 0.f, x.x);
      auto center = .5f * scale * (local[0] + local[1]);
      auto half = .5f * scale * (local[1] - local[0]);
      center = pos + x * center.x + glm::vec3(0, center.y, 0) + z * center.z;
      half = glm::abs(x) * half.x + glm::vec3(0, half.y, 0) + glm::abs(z) * half.z;
      return {center - half, center + half};
    }
  }

  struct PathAssets::Asset
  {
    FileKey key;
    bool wmo;
    std::shared_ptr<SceneObject> sample;
    std::optional<Box> box, base;
    std::unordered_map<std::string,int> postEnds;

    // Doors, roofs and debris often extend beyond a tower's foundation.
    // Probe the visible shell near ground level once per asset. If the
    // centerline misses the building, keep the full extent on that axis.
    Box foundation()
    {
      if (base) return *base;
      auto const& building = *static_cast<WMOInstance&>(*sample).wmo.get();
      auto const& full = *box;
      base = full;
      std::uint64_t triangles = 0;
      for (auto const& group : building.groups) triangles += group.drawTriangles();
      if (triangles > 250000) return full;
      auto center = (full[0] + full[1]) * .5f;
      auto floor = std::clamp(0.f, full[0].y, full[1].y);
      for (int axis : {0, 2})
      {
        std::vector<float> starts, ends;
        // The lowest samples may cross an open gate or detached rubble.
        // Also sample the bearing walls above the opening. The median of
        // valid spans rejects isolated projections without chasing the roof.
        for (auto h : {.035f, .08f, .14f, .19f, .23f, .28f, .32f})
        {
          glm::vec3 origin = center, direction(0);
          origin[axis] = full[0][axis] - 1.f;
          origin.y = glm::mix(floor, full[1].y, h);
          direction[axis] = 1.f;
          auto hits = building.intersect(math::ray(origin,direction));
          if (hits.size() < 2) continue;
          auto [first,last] = std::minmax_element(hits.begin(), hits.end());
          auto low = origin[axis] + *first;
          auto high = origin[axis] + *last;
          if (!(low < center[axis] && high > center[axis])) continue;
          starts.push_back(low);
          ends.push_back(high);
        }
        if (starts.size() < 2) continue;
        std::sort(starts.begin(),starts.end());
        std::sort(ends.begin(),ends.end());
        (*base)[0][axis] = starts[starts.size()/2];
        (*base)[1][axis] = ends[(ends.size()-1)/2];
      }
      return *base;
    }

    // SceneObject has no virtual destructor. Keep the concrete deleter.
    std::shared_ptr<SceneObject> instance(MapView& view) const
    {
      if (wmo) return std::make_shared<WMOInstance>(key, view.getRenderContext());
      return std::make_shared<ModelInstance>(key, view.getRenderContext());
    }

    void readBounds()
    {
      if (box) return;
      if (!sample->finishedLoading()) throw std::runtime_error("Loading models\xe2\x80\xa6");
      if (sample->instance_model()->loading_failed())
        throw std::runtime_error("Cannot load model " + key.stringRepr());

      auto local = wmo ? static_cast<WMOInstance&>(*sample).getLocalExtents()
                       : static_cast<ModelInstance&>(*sample).getLocalExtents();
      if (!finiteVector(local[0]) || !finiteVector(local[1]) ||
          (!wmo && glm::any(glm::lessThan(local[1], local[0]))))
        throw std::runtime_error("Invalid model bounds for " + key.stringRepr());
      auto a = misc::transform_model_box_coords(local[0]);
      auto b = misc::transform_model_box_coords(local[1]);
      Box result{glm::min(a,b), glm::max(a,b)};
      // WMO group extents already use editor axes, unlike the root box.
      if (wmo)
        for (auto const& group : static_cast<WMOInstance&>(*sample).wmo->groups)
        {
          result[0] = glm::min(result[0], group.BoundingBoxMin);
          result[1] = glm::max(result[1], group.BoundingBoxMax);
        }
      if (!finiteVector(result[0]) || !finiteVector(result[1]) || glm::length(result[1] - result[0]) < .01f)
        throw std::runtime_error("No usable bounds for " + key.stringRepr());
      box = result;
    }
  };

  PathAssets::PathAssets(MapView& view) : _view(view) {}
  PathAssets::~PathAssets() = default;
  void PathAssets::clear() { _assets.clear(); }

  PathAssets::Asset& PathAssets::asset(std::string const& path)
  {
    auto it = _assets.find(path);
    if (it == _assets.end())
    {
      auto name = QString::fromStdString(path).replace('\\', '/');
      static QRegularExpression const bad(R"([<>:"|?*\x00-\x1f])");
      static QRegularExpression const group(R"(_\d{3}(_lod\d+)?\.wmo$)", QRegularExpression::CaseInsensitiveOption);
      bool const wmo = name.endsWith(".wmo", Qt::CaseInsensitive);
      if (name.size() > 512 || bad.match(name).hasMatch() || group.match(name).hasMatch()
          || (!wmo && !name.endsWith(".m2", Qt::CaseInsensitive)))
        throw std::runtime_error("Choose a client M2 or a root WMO file.");
      for (auto const& segment : name.split('/'))
        if (segment.isEmpty() || segment.endsWith('.') || segment.endsWith(' '))
          throw std::runtime_error("Expected a client-relative model path.");

      auto* client = _view.project()->ClientData.get();
      if (!client) throw std::runtime_error("Client data is unavailable.");
      auto value = std::make_unique<Asset>();
      value->key = FileKey(name.toStdString());
      value->key.deduceOtherComponent(client->listfile());
      if (!client->exists(value->key)) throw std::runtime_error("Model not found: " + path);
      value->wmo = wmo;
      value->sample = value->instance(_view);
      it = _assets.emplace(path, std::move(value)).first;
    }
    it->second->readBounds();
    return *it->second;
  }

  std::array<glm::vec3, 2> PathAssets::bounds(std::string const& path, bool fitBase)
  {
    auto& model = asset(path);
    return model.wmo && fitBase ? model.foundation() : *model.box;
  }

  int PathAssets::sharedPost(std::string const& section, std::string const& post)
  {
    auto& rail = asset(section);
    auto& joint = asset(post);
    if (rail.wmo || joint.wmo) return 0;
    auto& cache = rail.postEnds;
    if (auto it = cache.find(post); it != cache.end()) return it->second;
    auto vertices = [](Asset& a) -> auto const& {
      return static_cast<ModelInstance&>(*a.sample).model->vertexData();
    };
    int end = PathLayout::sharedPost({rail.box->front(),rail.box->back()},
                                     {joint.box->front(),joint.box->back()},
                                     vertices(rail),vertices(joint));
    cache.emplace(post,end);
    return end;
  }

  std::vector<std::shared_ptr<SceneObject>> PathAssets::prepare(QJsonArray& placements, bool snap, bool committing)
  {
    if (placements.isEmpty() || placements.size() > 200)
      throw std::runtime_error("A path needs 1 to 200 placements.");

    auto& world = *_view.getWorld();
    auto* client = _view.project()->ClientData.get();
    if (!client) throw std::runtime_error("Client data is unavailable.");
    bool const scaleWmo = client->version() != BlizzardArchive::ClientVersion::WOTLK ||
        Noggit::Application::NoggitApplication::instance()->getConfiguration()->modern_features;
    std::vector<std::shared_ptr<SceneObject>> plan;
    if (committing) plan.reserve(placements.size());
    for (int i = 0; i < placements.size(); ++i)
    {
      auto row = placements.at(i).toObject();
      auto pos = vector3(row["position"]);
      auto rotation = vector3(row["rotation"]);
      float const scale = number(row["scale"]);
      if (scale < SceneObject::min_scale() || scale > SceneObject::max_scale())
        throw std::runtime_error("A path model is outside the ADT scale range.");
      if (rotation.x != 0.f || rotation.z != 0.f)
        throw std::runtime_error("The path tool supports yaw rotation only.");
      requireInside(pos);
      auto& tile = loadedTile(world, TileIndex(pos));
      if (snap)
      {
        float y = groundHeight(tile, pos) + number(row["height_offset"]);
        if (committing && std::abs(pos.y - y) > .001f)
          throw std::runtime_error("Terrain changed. Preview the path again.");
        pos.y = y;
        row["position"] = QJsonArray{pos.x, pos.y, pos.z};
        placements[i] = row;
      }

      auto& model = asset(row["file"].toString().toStdString());
      if (model.wmo && !scaleWmo && scale != 1.f)
        throw std::runtime_error("WMO scaling is unavailable here. Set scale to 1 and turn off fitting.");
      validateTiles(world, projected(*model.box, pos, rotation.y, scale));
      if (!committing) continue;

      auto object = model.instance(_view);
      object->pos = pos;
      object->dir = rotation;
      object->scale = scale;
      object->recalcExtents();
      validateTiles(world, object->getExtents());
      plan.emplace_back(std::move(object));
    }
    return plan;
  }

  void PathAssets::ground(QJsonArray& placements, bool snap)
  {
    auto result = placements;
    prepare(result, snap, false);
    placements = std::move(result);
  }

  void PathAssets::apply(QJsonArray const& placements, bool snap)
  {
    if (NOGGIT_CUR_ACTION || !_view.context() || !_view.context()->isValid())
      throw std::runtime_error("Finish the current edit before placing a path.");
    _view.makeCurrent();
    OpenGL::context::scoped_setter const scope(::gl, _view.context());
    auto& world = *_view.getWorld();
    auto checked = placements;
    auto plan = prepare(checked, snap, true);
    for (auto& object : plan)
    {
      object->uid = world.mapIndex.newGUID();
      if (!object->uid || world.getObjectInstance(object->uid))
        throw std::runtime_error("Duplicate placement ID. Check map UIDs before placing.");
    }

    std::vector<std::uint32_t> placed;
    placed.reserve(plan.size());
    auto* action = NOGGIT_ACTION_MGR->beginAction(&_view, ActionFlags::eOBJECTS_ADDED);
    try
    {
      for (auto& object : plan)
        placed.push_back(object->which() == eWMO
            ? world.add_wmo_instance(std::move(static_cast<WMOInstance&>(*object)), true, true)
            : world.add_model_instance(std::move(static_cast<ModelInstance&>(*object)), true, true));
      world.wait_for_all_tile_updates();
    }
    catch (...)
    {
      // Detach a partial action before rolling it back. It must not be
      // offered by Redo after a failed placement.
      action->addFlags(ActionFlags::eDO_NOT_WRITE_HISTORY);
      NOGGIT_ACTION_MGR->endAction();
      std::unique_ptr<Action> aborted(action);
      aborted->undo();
      throw;
    }
    NOGGIT_ACTION_MGR->endAction();

    world.reset_selection();
    for (auto uid : placed)
      if (auto entry = world.get_model(uid)) world.add_to_selection(*entry, true, false);
    world.update_selection_pivot();
    _view.update();
  }
}
