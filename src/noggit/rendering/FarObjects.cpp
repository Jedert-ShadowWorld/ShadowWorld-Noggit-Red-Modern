// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "FarObjects.hpp"
#include "FarObjectLod.hpp"
#include "HorizonCoverage.hpp"
#include "WmoLodFrame.hpp"
#include "WorldRender.hpp"
#include "TileRender.hpp"

#include <noggit/AsyncLoader.h>
#include <noggit/MapTile.h>
#include <noggit/Model.h>
#include <noggit/ModelInstance.h>
#include <noggit/World.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/formats/RetailWorldTables.hpp>
#include <noggit/formats/adt/RetailResourceSave.hpp>
#include <math/frustum.hpp>
#include <opengl/shader.hpp>
#include <external/tracy/Tracy.hpp>
#include <ClientFile.hpp>
#include <glm/gtx/quaternion.hpp>

#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace Noggit::Rendering
{
  namespace
  {
    using FarObjectLod::Placement;
    using Key = BlizzardArchive::Listfile::FileKey;

    // Optional background work must not hold up the normal terrain or model
    // queue. The index reads MAID once, then each job opens only its OBJ1.
    struct Job : AsyncObject
    {
      explicit Job(std::string const& path) : AsyncObject(Key(path)) {}
      async_priority loading_priority() const override { return async_priority::low; }
      void waitForChildrenLoaded() override {}
    };

    struct ReleaseJob
    {
      void operator()(Job* job) const
      {
        if (AsyncLoader::instance) AsyncLoader::instance->ensure_deletable(job);
        delete job;
      }
    };

    template<class T>
    using Pending = std::unique_ptr<T, ReleaseJob>;

    struct Index : Job
    {
      explicit Index(std::string const& stem) : Job(stem + ".wdt") {}
      std::vector<std::uint32_t> ids;
      void finishLoading() override
      {
        namespace Tables = Formats::RetailWorldTables;
        auto* client = Application::NoggitApplication::instance()->clientData();
        BlizzardArchive::ClientFile source(file_key(), client);
        Tables::Bytes const bytes(source.getBuffer(), source.getBuffer() + source.getSize());
        if (auto const maid = Tables::tileFileTable(bytes))
        {
          ids.resize(64 * 64);
          for (unsigned i = 0; i < ids.size(); ++i)
            ids[i] = Tables::read(bytes, Tables::tileFileOffset(*maid, i % 64, i / 64, Tables::TileFile::Obj1));
        }
        complete_loading();
      }
    };

    struct Page : Job
    {
      Page(std::string const& stem, TileIndex const& tile, Index const& index)
        : Job(stem + "_" + std::to_string(tile.x) + "_" + std::to_string(tile.z) + "_obj1.adt")
      {
        if (!index.ids.empty()) id = index.ids[tile.index()];
      }
      std::optional<std::uint32_t> id;
      std::vector<Placement> placements;
      // Placement bounds are immutable after loading. Cache only the geometric
      // part of selection; edits, primary meshes, filters and residency can
      // change between frames without moving the camera.
      struct Visible
      {
        Placement const* object;
        float priority;
        bool retainedOnly;
      };
      std::vector<Visible> visible;
      std::optional<glm::mat4> lastClip;
      glm::vec3 lastEye{};
      float lastProjectionY = 0.f;
      float lastReach = 0.f;
      void cull(glm::mat4 const& clip, math::frustum const& frustum,
                glm::vec3 const& eye, float projectionY, float reach)
      {
        if (lastClip && *lastClip == clip && lastEye == eye && lastProjectionY == projectionY && lastReach == reach)
          return;
        visible.clear();
        for (auto const& item : placements)
        {
          // Use the inclusive threshold first. Only the hysteresis band
          // needs a UID lookup against the previous frame.
          float const priority = item.priority(eye, projectionY, reach, true);
          if (!priority || !frustum.intersects(item.high, item.low)) continue;
          visible.push_back({&item, priority, !item.priority(eye, projectionY, reach, false)});
        }
        lastClip = clip;
        lastEye = eye;
        lastProjectionY = projectionY;
        lastReach = reach;
      }

      void finishLoading() override
      {
        namespace Resources = Formats::ADT::RetailResourceSave;
        auto* client = Application::NoggitApplication::instance()->clientData();
        auto const& path = file_key().filepath();
        Resources::TileFileIds ids;
        if (id) ids.emplace().emplace(QString::fromStdString(path).replace('\\', '/').toLower(), *id);
        auto const key = Resources::sourceKey(ids, path);
        if (key && (id || client->exists(*key)))
        {
          // ClientFile honours loose project overrides before consulting CASC.
          BlizzardArchive::ClientFile source(*key, client);
          auto const* first = reinterpret_cast<std::uint8_t const*>(source.getBuffer());
          if (source.getSize()) placements = FarObjectLod::read({first, first + source.getSize()});
        }
        complete_loading();
      }
    };

    struct Candidate
    {
      Placement const* object;
      float priority;
    };

    // The full renderer also draws objects from tiles it retains after
    // movement. Only those inside its camera can replace an OBJ1 silhouette.
    bool hasPrimary(World& world, Placement const& item, math::frustum const& mainFrustum,
                    glm::vec3 const& camera, float cullDistance)
    {
      auto* primary = world.getObjectInstance(item.uid);
      if (!primary || !primary->instance_model()->finishedLoading()) return false;
      if (primary->which() == eMODEL &&
          !static_cast<ModelInstance*>(primary)->isInRenderDist(cullDistance, camera, display_mode::in_3D))
        return false;
      for (auto* tile : primary->getTiles())
      {
        if (tile->renderer()->isFrustumCulled() || tile->camDist() > cullDistance + float(TILE_RADIUS) * .5f) continue;
        if (tile->renderer()->objectsFrustumCullTest() > 1) return true;
        auto const& box = primary->getExtents();
        if (mainFrustum.intersects(box[1], box[0])) return true;
      }
      return false;
    }

    // Pin only assets used by recent views. Never release an in-flight model
    // in the frame loop: its last reference may wait on the loader.
    template<class Reference>
    struct Assets
    {
      struct Lease
      {
        Reference ref;
        unsigned lastFrame;
        Lease(Key const& key, NoggitRenderContext context, unsigned frame)
          : ref(key, context), lastFrame(frame) {}
      };
      std::unordered_map<std::uint32_t, Lease> entries;
      std::unordered_set<std::uint32_t> failed;
      FarObjectLod::MeshBudget budget;
      void expire(unsigned frame, unsigned limit)
      {
        budget.selected.clear();
        unsigned const keepFrames = entries.size() >= limit ? 2 : 120;
        std::erase_if(entries, [&](auto const& pair)
        {
          auto const& lease = pair.second;
          return frame - lease.lastFrame > keepFrames
              && lease.ref->finishedLoading();
        });
      }
      Reference* acquire(std::uint32_t fileId, NoggitRenderContext context, unsigned frame,
                         unsigned& requests, unsigned limit)
      {
        if (failed.contains(fileId) || !budget.admit(fileId, limit)) return nullptr;
        auto it = entries.find(fileId);
        if (it == entries.end())
        {
          if (!requests || entries.size() >= limit) return nullptr;
          auto* client = Application::NoggitApplication::instance()->clientData();
          auto const path = client->listfile()->getPath(fileId);
          if (path.empty()) { failed.insert(fileId); return nullptr; }
          --requests;
          it = entries.try_emplace(fileId, Key(path, fileId), context, frame).first;
        }
        auto& lease = it->second;
        lease.lastFrame = frame;
        if (!lease.ref->finishedLoading()) return nullptr;
        if (lease.ref->loading_failed())
        {
          // A failed preview reference must not keep an otherwise unused
          // object in the editor's required-for-saving failure registry.
          failed.insert(fileId);
          entries.erase(it);
          return nullptr;
        }
        return &lease.ref;
      }
    };
  }

  struct FarObjects::State
  {
    explicit State(std::string const& map)
      : basename(map), stem("world/maps/" + map + "/" + map), index(new Index(stem))
    {
      AsyncLoader::instance->queue_for_load(index.get());
    }
    std::string basename, stem;
    Pending<Index> index;
    std::unordered_map<unsigned, Pending<Page>> pages;
    std::unordered_set<std::uint32_t> retained;
    Assets<scoped_model_reference> models;
    Assets<scoped_wmo_reference> wmos;
    unsigned frame = 0;
  };

  FarObjects::FarObjects() = default;
  FarObjects::~FarObjects() = default;
  void FarObjects::unload() { _state.reset(); }

  void FarObjects::draw(World& world, NoggitRenderContext context, WorldRenderParams const& settings,
                        glm::mat4 const& view, glm::mat4 const& projection, glm::vec3 const& camera,
                        float cullDistance, OpenGL::program& models, OpenGL::program& wmos,
                        bool hasSkies, float sidn, math::frustum const& mainFrustum)
  {
    ZoneScopedN("World::draw() : Distant OBJ1");
    if (!AsyncLoader::instance) return;
    if (!_state || _state->basename != world.basename) _state = std::make_unique<State>(world.basename);
    auto& state = *_state;
    if (!state.index->finishedLoading() || state.index->loading_failed()) return;

    // The WDL reaches farther. Loading every object out to its horizon would
    // consume hundreds of detailed assets even with the most distant skins.
    constexpr float reach = TILESIZE * 9.f;
    constexpr float margin = float(TILE_RADIUS) * .5f;
    glm::mat4 const clip = projection * view;
    math::frustum const frustum(clip);
    auto const columns = HorizonCoverage::axis(camera.x, reach + margin, TILESIZE);
    auto const rows = HorizonCoverage::axis(camera.z, reach + margin, TILESIZE);
    std::vector<std::pair<float, TileIndex>> queue;
    std::vector<Candidate> candidates;
    std::unordered_set<std::uint32_t> seen;
    for (auto const& legacy : world.horizon.lWMOInstances)
      if (legacy.nameID < world.horizon.wmos.size() &&
          glm::distance(camera, glm::vec3(legacy.pos[0], legacy.pos[1], legacy.pos[2])) <= cullDistance)
        seen.insert(legacy.uniqueID);
    unsigned pending = 0;
    std::erase_if(state.pages, [&](auto const& pair)
    {
      TileIndex const tile(pair.first % 64, pair.first / 64);
      if (!pair.second->finishedLoading()) { ++pending; return false; }
      auto* local = world.mapIndex.getTile(tile);
      return (local && local->changed.load()) ||
          std::abs((tile.x + .5f) * TILESIZE - camera.x) > reach + TILESIZE ||
          std::abs((tile.z + .5f) * TILESIZE - camera.z) > reach + TILESIZE;
    });
    for (int z = rows.first; z < rows.last; ++z)
      for (int x = columns.first; x < columns.last; ++x)
      {
        TileIndex const tile(x, z);
        if (!world.mapIndex.hasTile(tile)) continue;
        if (auto* local = world.mapIndex.getTile(tile); local && local->changed.load()) continue;
        glm::vec3 const center((x + .5f) * TILESIZE, camera.y, (z + .5f) * TILESIZE);
        float const distance = glm::distance(center, camera);
        if (distance > reach + margin) continue;
        // The tall prism keeps mountains and floating architecture in view.
        glm::vec3 const half(TILESIZE * .5f, reach, TILESIZE * .5f);
        if (!frustum.intersects(center + half, center - half)) continue;
        auto const page = state.pages.find(tile.index());
        if (page == state.pages.end())
        {
          queue.emplace_back(distance, tile);
          continue;
        }
        if (!page->second->finishedLoading() || page->second->loading_failed()) continue;
        page->second->cull(clip, frustum, camera, projection[1][1], reach);
        for (auto const& candidate : page->second->visible)
        {
          auto const& item = *candidate.object;
          if (!(item.wmo ? settings.draw_wmo : settings.draw_models)) continue;
          if (candidate.retainedOnly && !state.retained.contains(item.uid)) continue;
          if (!seen.insert(item.uid).second) continue;
          if (settings.object_filter && !settings.object_filter->visible(item.uid)) continue;
          if (hasPrimary(world, item, mainFrustum, camera, cullDistance)) continue;
          candidates.push_back({&item, candidate.priority});
        }
      }
    std::sort(queue.begin(), queue.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
    for (unsigned i = 0; i < queue.size() && i < 8 && pending + i < 24; ++i)
    {
      auto const& tile = queue[i].second;
      auto& page = state.pages[tile.index()];
      page.reset(new Page(state.stem, tile, *state.index));
      AsyncLoader::instance->queue_for_load(page.get());
    }

    std::sort(candidates.begin(), candidates.end(), [](Candidate const& a, Candidate const& b)
    {
      return a.priority != b.priority ? a.priority > b.priority : a.object->uid < b.object->uid;
    });
    ++state.frame;
    state.retained.clear();
    constexpr unsigned maxModels = 96, maxWmos = 80;
    state.models.expire(state.frame, maxModels);
    state.wmos.expire(state.frame, maxWmos);
    unsigned requestModels = 3, requestWmos = 2;
    struct Building
    {
      WMO* model;
      std::uint32_t uid;
      glm::mat4 transform;
    };
    std::vector<Building> buildings;
    std::unordered_map<Model*, std::vector<glm::mat4>> groups;
    for (auto const& candidate : candidates)
    {
      auto const& item = *candidate.object;
      if (item.wmo)
      {
        auto* ref = state.wmos.acquire(item.fileId, context, state.frame, requestWmos, maxWmos);
        if (!ref || (!settings.draw_hidden_models && ref->get()->is_hidden())) continue;
        auto* building = ref->get();
        buildings.push_back({building, item.uid, item.transform()});
        // Some client trees store the trunk in the WMO and the entire
        // crown in a default MODD. Reuse resident children, without spawning
        // editable instances, lights, particles or per-object child loads.
        if (settings.draw_wmo_doodads && !building->doodadsets.empty())
        {
          auto const& set = building->doodadsets.front();
          auto const& children = building->modelis;
          auto const& parent = buildings.back().transform;
          if (set.start >= 0 && set.size > 0 && std::size_t(set.start) + set.size <= children.size())
          {
            for (int i = 0; i < set.size; ++i)
            {
              auto const& child = children[std::size_t(set.start) + i];
              auto* mesh = child.model.get();
              if (!mesh || !mesh->finishedLoading() || mesh->loading_failed() ||
                  mesh->particles_only() || mesh->skin_load_failed() ||
                  (!settings.draw_hidden_models && mesh->is_hidden())) continue;
              float const radius = mesh->bounding_box_radius * child.scale * item.scale;
              if (radius < 6.f || 2.f * radius < .16f * item.size) continue;
              auto transform = glm::translate(parent, child.pos);
              transform *= glm::toMat4(glm::inverse(child.doodad_orientation));
              groups[mesh].push_back(glm::scale(transform, glm::vec3(child.scale)));
            }
          }
        }
      }
      else
      {
        auto* ref = state.models.acquire(item.fileId, context, state.frame, requestModels, maxModels);
        if (!ref || ref->get()->particles_only() || ref->get()->skin_load_failed() ||
            (!settings.draw_hidden_models && ref->get()->is_hidden())) continue;
        groups[ref->get()].push_back(item.transform());
      }
      state.retained.insert(item.uid);
    }
    if (buildings.empty() && groups.empty()) return;
    auto configure = [](OpenGL::Scoped::use_program& shader)
    {
      gl.disable(GL_BLEND);
      gl.depthMask(GL_TRUE);
      gl.enable(GL_CULL_FACE);
      shader.uniform("dynamic_shadow_map", 18);
      shader.uniform("dynamic_shadow_params", glm::vec4(0.f));
      shader.uniform("preview_texture_lod_bias", 0.f);
    };
    if (!buildings.empty())
    {
      OpenGL::Scoped::use_program shader{wmos};
      configure(shader);
      shader.uniform("camera", camera);
      shader.uniform("sidn_intensity", sidn);
      WmoLodFrame lod(false);
      GLint viewport[4]{};
      glGetIntegerv(GL_VIEWPORT, viewport);
      lod.viewportHeight = float(viewport[3]);
      lod.mode = WmoLodMode::distance;
      for (auto const& [model, uid, transform] : buildings)
      {
        lod.instance(uid);
        shader.uniform("transform", transform);
        model->renderer()->draw(shader, view, projection, transform, false, frustum, reach, camera,
            false, settings.draw_fog, static_cast<int>(world.animtime), hasSkies,
            settings.display_mode, !settings.draw_wmo_exterior, false, false);
      }
    }
    if (!groups.empty())
    {
      OpenGL::Scoped::use_program shader{models};
      configure(shader);
      OpenGL::M2RenderState renderState{};
      shader.uniform("alpha_to_coverage", 0);
      shader.uniform("blend_mode", 0);
      shader.uniform("unfogged", 0);
      shader.uniform("unlit", 0);
      shader.uniform("tex_unit_lookup_1", 0);
      shader.uniform("tex_unit_lookup_2", 0);
      shader.uniform("pixel_shader", 0);
      std::unordered_map<Model*, std::size_t> noBoxes;
      // Only solid silhouettes and alpha-tested foliage belong to the
      // backdrop. Local fog cards, particles and decals stay with OBJ0.
      for (auto const& [model, transforms] : groups)
        model->renderer()->draw(view, transforms, shader, renderState, frustum, reach,
            camera, static_cast<int>(world.animtime), false, noBoxes, settings.display_mode,
            false, settings.draw_model_animations, false, false, 2, true, 0, nullptr,
            ModelRender::DrawPhase::Opaque);
    }
    gl.depthMask(GL_TRUE);
    gl.enable(GL_CULL_FACE);
    gl.disable(GL_BLEND);
  }
}
