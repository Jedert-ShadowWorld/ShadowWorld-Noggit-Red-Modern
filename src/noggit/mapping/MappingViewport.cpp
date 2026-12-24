#include "MappingViewport.hpp"
#include "MappingArtist.hpp"
#include "MappingBatchEdit.hpp"
#include "MappingBrowser.hpp"
#include "MappingChunkAudit.hpp"
#include "MappingEndpoint.hpp"
#include "MappingHeightAudit.hpp"
#include "MappingLights.hpp"
#include "MappingMaskPainter.hpp"
#include "MappingMasks.hpp"
#include "MappingMinimap.hpp"
#include "MappingObjectAudit.hpp"
#include "MappingObjectOps.hpp"
#include "MappingTerrain.hpp"
#include "MappingTerrainRepair.hpp"
#include "MappingVertexColors.hpp"
#include "MappingWaterTools.hpp"
#include "MappingSideView.hpp"

#include <noggit/ActionManager.hpp>
#include <noggit/AsyncLoader.h>
#include <noggit/DerivedMapState.hpp>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/World.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/formats/adt/ShadowlandsADTCodec.hpp>
#include <noggit/formats/adt/RetailResourceSave.hpp>
#include <noggit/project/CurrentProject.hpp>
#include <noggit/ui/windows/noggitWindow/NoggitWindow.hpp>
#include <opengl/scoped.hpp>
#include <ClientData.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <Listfile.hpp>
#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDesktopServices>
#include <QDirIterator>
#include <QJsonArray>
#include <QHash>
#include <QInputDialog>
#include <QMenu>
#include <QMessageBox>
#include <QOpenGLContext>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <QStandardPaths>
#include <QStatusBar>
#include <QUuid>
#include <cmath>
#include <set>
#include <stdexcept>

namespace Noggit::Mapping
{
  namespace
  {
    QJsonArray vectorJson(glm::vec3 const& p) { return {p.x, p.y, p.z}; }

    QJsonObject pose(Camera const& camera)
    {
      return {{"position", vectorJson(camera.position)}, {"yaw", camera.yaw()._}, {"pitch", camera.pitch()._}};
    }

    QString viewId(MapView& view)
    {
      // Picking uses the last rendered projection and the current ray origin.
      QByteArray state;
      QDataStream stream(&state, QIODevice::WriteOnly);
      auto matrix = view.viewProjection();
      for (int column = 0; column < 4; ++column)
        for (int row = 0; row < 4; ++row)
          stream << matrix[column][row];
      auto const& camera = *view.getCamera();
      stream << camera.position.x << camera.position.y << camera.position.z
             << camera.yaw()._ << camera.pitch()._ << view.width() << view.height();
      return QString::fromLatin1(QCryptographicHash::hash(state, QCryptographicHash::Sha256).toHex());
    }

    double number(QJsonValue value, double low, double high)
    {
      if (!value.isDouble() || !std::isfinite(value.toDouble()) || value.toDouble() < low || value.toDouble() > high)
        throw std::runtime_error("Numeric argument missing or outside the supported range.");
      return value.toDouble();
    }

    int integer(QJsonObject const& args, QString const& key, int fallback, int low, int high)
    {
      if (!args.contains(key)) return fallback;
      auto value = number(args[key], low, high);
      if (value != std::floor(value)) throw std::runtime_error("Expected an integer.");
      return static_cast<int>(value);
    }

    QJsonObject info(MapView& view, Camera const* camera)
    {
      auto* world = view.getWorld();
      QJsonArray changed;
      for (auto* tile : world->mapIndex.loaded_tiles())
        if (tile->changed.load()) changed.append(QJsonArray{int(tile->index.x), int(tile->index.z)});
      return {{"map", QString::fromStdString(world->basename)}, {"map_id", static_cast<double>(world->getMapID())},
              {"camera", vectorJson(camera->position)}, {"yaw", camera->yaw()._}, {"pitch", camera->pitch()._},
              {"cursor", vectorJson(view.cursorPosition())}, {"position_format", "[x, height, z] in Noggit world units"},
              {"width", view.width()}, {"height", view.height()}, {"changed_tiles", changed.size()},
              {"changed_tile_indices", changed},
              {"loading", AsyncLoader::instance->is_loading(true)}};
    }

    QJsonObject assets(QJsonObject const& args, bool textures)
    {
      auto query = args["query"].toString().trimmed();
      if (query.size() < 2 || query.size() > 128) throw std::runtime_error("Provide a search term of 2 to 128 characters.");
      int limit = integer(args, "limit", 30, 1, 100);
      auto* client = Application::NoggitApplication::instance()->clientData();
      auto const needle = query.replace('\\', '/').toLower().toStdString();
      static QRegularExpression const group("_\\d{3}(_lod[^/]*)?\\.wmo$", QRegularExpression::CaseInsensitiveOption);
      QJsonArray found;
      bool truncated = false;
      QSet<QString> projectTextures;
      if (textures && !client->projectPath().empty())
      {
        QDir project(QString::fromStdString(client->projectPath()));
        QDirIterator files(project.filePath("tileset"), {"*.blp"}, QDir::Files | QDir::NoSymLinks,
                           QDirIterator::Subdirectories);
        while (files.hasNext())
        {
          auto path = project.relativeFilePath(files.next()).toLower();
          if (!path.contains(query, Qt::CaseInsensitive) || !isDiffuseTerrainPath(path)) continue;
          if (found.size() == limit) return {{"assets", found}, {"truncated", true}};
          projectTextures.insert(path);
          found.append(QJsonObject{{"asset", path}, {"file_data_id", double(client->listfile()->getFileDataID(path.toStdString()))}});
        }
      }
      for (auto const& entry : client->listfile()->pathToFileDataIDMap())
      {
        auto const& key = entry.first; // Listfile indexes normalized lower-case, forward-slash paths.
        if (textures ? !(key.starts_with("tileset/") && key.ends_with(".blp"))
                     : !(key.ends_with(".m2") || key.ends_with(".wmo"))) continue;
        if (key.find(needle) == std::string::npos) continue;
        auto path = QString::fromStdString(key);
        if (textures)
        {
          if (projectTextures.contains(path) || !isDiffuseTerrainPath(path)
              || !client->exists(BlizzardArchive::Listfile::FileKey(key, entry.second))) continue;
        }
        else if (group.match(path).hasMatch()) continue;
        if (found.size() == limit) { truncated = true; break; }
        found.append(QJsonObject{{"asset", path}, {"file_data_id", static_cast<double>(entry.second)}});
      }
      return {{"assets", found}, {"truncated", truncated}};
    }

    QJsonObject encodeFrame(BrowserFrame const& frame, bool independent)
    {
      QByteArray png;
      QBuffer out(&png);
      if (!out.open(QIODevice::WriteOnly) || !frame.image.save(&out, "PNG")) throw std::runtime_error("Could not encode the frame.");
      return {{"mimeType", "image/png"}, {"data", QString::fromLatin1(png.toBase64())},
              {"view_id", frame.viewId}, {"camera_source", independent ? "assistant" : "editor"},
              {"loading", AsyncLoader::instance->is_loading(true)}, {"width", frame.image.width()}, {"height", frame.image.height()}};
    }

    QJsonObject capture(MapView& view, QJsonObject const& args, SideView* side)
    {
      if (args.contains("require_ready") && !args["require_ready"].isBool())
        throw std::runtime_error("require_ready must be a boolean.");
      int limit = integer(args, "max_size", 1024, 128, 1280);
      bool requireReady = args["require_ready"].toBool(!side);
      if (requireReady && AsyncLoader::instance->is_loading(true))
        throw std::runtime_error("Scene assets are loading. Retry render_view after the viewport updates.");
      if (!side && (args.contains("visibility") || args.contains("only_uids") || args.contains("hide_uids")))
        throw std::runtime_error("Visibility filters require the assistant camera.");
      auto frame = side ? side->render(limit, args) : BrowserFrame{view.grabFramebuffer(), viewId(view), {}};
      auto& image = frame.image;
      if (image.isNull()) throw std::runtime_error("The viewport has no rendered frame.");
      if (requireReady && AsyncLoader::instance->is_loading(true))
        throw std::runtime_error("The frame requested additional assets. Retry render_view after loading.");
      if (std::max(image.width(), image.height()) > limit)
        image = image.scaled(limit, limit, Qt::KeepAspectRatio, Qt::SmoothTransformation);
      return encodeFrame(frame, side != nullptr);
    }

    QJsonObject captureViews(MapView& view, SideView& assistant, QJsonObject const& args)
    {
      auto p = args["target"].toArray();
      if (p.size() != 3) throw std::runtime_error("Expected target [x,height,z].");
      glm::vec3 target(number(p[0], 0, TILESIZE*64), number(p[1], -100000, 100000), number(p[2], 0, TILESIZE*64));
      if (!TileIndex(target).is_valid()) throw std::runtime_error("Target is outside the map.");
      float distance = static_cast<float>(number(args["distance"], 1, 8000));
      float angle = glm::radians(args.contains("elevation") ? static_cast<float>(number(args["elevation"], 0, 80)) : 18.f);
      int pixels = integer(args, "max_size", 512, 128, 768);
      if (args.contains("require_ready") && !args["require_ready"].isBool()) throw std::runtime_error("require_ready must be a boolean.");
      auto checkLoading = [&] {
        if (args["require_ready"].toBool() && AsyncLoader::instance->is_loading(true))
          throw std::runtime_error("Scene assets are loading. Retry render_views.");
      };
      checkLoading();
      // Square images share the same FOV and distance, including the true overhead view.
      float farPlane = std::max(distance * 2.f, view.getWorld()->renderer()->_view_distance);
      auto proj = glm::perspective(view.getCamera()->fov()._, 1.f, .1f, farPlane);
      glm::vec3 up{0,1,0};
      std::vector<CaptureView> views;
      auto add = [&](QString name, glm::vec3 offset, glm::vec3 cameraUp) {
        auto eye = target + distance * offset;
        views.push_back({name, eye, glm::lookAt(eye, target, cameraUp), proj});
      };
      float h = std::cos(angle), y = std::sin(angle);
      add("north", {0,y,-h}, up);
      add("east", {h,y,0}, up);
      add("south", {0,y,h}, up);
      add("west", {-h,y,0}, up);
      add("top", up, {0,0,-1});
      auto frames = assistant.renderViews(QSize(pixels, pixels), views, args);
      checkLoading();
      QJsonArray result;
      for (size_t i = 0; i < frames.size(); ++i)
      {
        auto item = encodeFrame(frames[i], true);
        item["name"] = views[i].name;
        item["position"] = vectorJson(views[i].eye);
        result.append(item);
      }
      return {{"views", result}};
    }

    QJsonArray tileList(std::vector<TileIndex> const& tiles)
    {
      QJsonArray result;
      for (auto const& tile : tiles) result.append(QJsonArray{int(tile.x), int(tile.z)});
      return result;
    }

    QJsonObject stageTiles(MapView& view, QJsonArray const& tiles)
    {
      auto const map = QString::fromStdString(view.getWorld()->basename).toLower();
      QStringList roots;
      for (auto item : tiles)
      {
        auto const pair = item.toArray();
        if (pair.size() != 2) throw std::runtime_error("Expected [x,z] tile indices.");
        auto const x = integer({{"x",pair[0]}}, "x", -1, 0, 63);
        auto const z = integer({{"z",pair[1]}}, "z", -1, 0, 63);
        roots.append(QString("world/maps/%1/%1_%2_%3.adt").arg(map).arg(x).arg(z));
      }
      return Formats::ADT::RetailResourceSave::stageClientPackage(
        QString::fromStdString(Project::CurrentProject::get()->ProjectPath), roots);
    }

    QJsonObject scopedTiles(MapView& view, QString const& name, QJsonObject const& args)
    {
      auto input = args["tiles"].toArray();
      if (input.isEmpty() || input.size() > 64) throw std::runtime_error("Expected 1–64 tile indices.");
      std::vector<TileIndex> tiles;
      for (auto item : input)
      {
        auto pair = item.toArray();
        if (pair.size() != 2) throw std::runtime_error("Expected [x,z] tile indices.");
        tiles.emplace_back(integer({{"x", pair[0]}}, "x", -1, 0, 63),
                           integer({{"z", pair[1]}}, "z", -1, 0, 63));
      }
      bool preview = !args.contains("preview") || args["preview"].toBool();
      bool saving = name == "save_selected_tiles", include = args["include_related_edits"].toBool();
      bool const deriving = name == "update_terrain_results";
      MapView::ScopedTileResult result;
      if (deriving && args["force_rebuild"].toBool())
      {
        result = view.inspectSelectedTiles(tiles, false);
        auto* world = view.getWorld();
        if (world->mapIndex.hasUnsavedMapDefinition())
          result.error = "Save the map definition before rebuilding terrain results.";
        if (result.error.empty())
        {
          if (preview)
            for (auto const& tile : result.tiles) result.derived_flags.emplace_back(tile, DerivedMapState::All);
          else
          {
            {
              DerivedMapState::Writer writer(Project::CurrentProject::get()->ProjectPath, world->basename);
              writer.mark(result.tiles, DerivedMapState::All);
            }
            result = view.updateSelectedTerrain(result.tiles, false, args["recover_from_retained"].toBool());
          }
        }
      }
      else if (deriving) result = view.updateSelectedTerrain(tiles, preview, args["recover_from_retained"].toBool());
      else if (preview) result = view.inspectSelectedTiles(tiles, saving, include);
      else result = saving ? view.saveSelectedTiles(tiles, include) : view.reloadSelectedTiles(tiles);
      QJsonArray files, derived;
      for (auto const& file : result.files) files.append(QString::fromStdString(file));
      for (auto const& [tile, flags] : result.derived_flags)
        derived.append(QJsonObject{{"tile", QJsonArray{int(tile.x), int(tile.z)}}, {"flags", double(flags)}});
      QJsonObject response{{"tiles", tileList(result.tiles)}, {"dirty", tileList(result.dirty)}, {"blocked", tileList(result.blocked)},
                           {"related", tileList(result.related)}, {"pending_derived", derived}, {"files", files},
                           {"error", QString::fromStdString(result.error)},
                           {deriving ? "queued" : "applied", !preview && result.error.empty() && (!deriving || !result.tiles.empty())}};
      if (saving && !preview)
      {
        response["object_warnings"] = QJsonArray::fromStringList(result.object_warnings);
        response["layer_warnings"] = QJsonArray::fromStringList(result.layer_warnings);
      }
      return response;
    }

    QJsonObject editRetailTerrain(MapView& view, QJsonObject const& args)
    {
      using namespace Formats::ADT;
      auto* client = Application::NoggitApplication::instance()->clientData();
      if (client->version() != BlizzardArchive::ClientVersion::RETAIL)
        throw std::runtime_error("Exact terrain edits require a Retail map.");
      auto pair = [&](char const* name, int high) {
        auto const values = args[name].toArray();
        if (values.size() != 2) throw std::runtime_error(std::string("Expected a pair in ") + name + ".");
        return std::array{integer({{"v", values[0]}}, "v", -1, 0, high),
                          integer({{"v", values[1]}}, "v", -1, 0, high)};
      };
      auto const [tx, tz] = pair("tile", 63);
      TileIndex const tile(tx, tz);
      auto const check = view.inspectSelectedTiles({tile}, false);
      if (!check.error.empty()) throw std::runtime_error(check.error);
      auto* world = view.getWorld();
      auto const& project = Project::CurrentProject::get()->ProjectPath;
      auto tilePath = [&](int x, int z) {
        return "world/maps/" + world->basename + "/" + world->basename + "_"
             + std::to_string(x) + "_" + std::to_string(z) + ".adt";
      };
      bool const preview = !args.contains("preview") || args["preview"].toBool();
      std::optional<DerivedMapState::Writer> writer;
      if (!preview) writer.emplace(project, world->basename);
      auto backing = ShadowlandsADTCodec::loadBackingStore(tilePath(tx, tz));
      auto const kind = args["edit"].toString();
      if (args.contains("sync_existing_uids") && kind != "restore_m2_lod")
        throw std::runtime_error("sync_existing_uids applies only to restore_m2_lod");
      QCryptographicHash hash(QCryptographicHash::Sha256);
      auto fingerprintPart = [&](ShadowlandsADTPart part)
      {
        auto const& bytes = backing.part(part).bytes;
        hash.addData(reinterpret_cast<char const*>(bytes.data()), static_cast<int>(bytes.size()));
      };
      fingerprintPart(ShadowlandsADTPart::Root);
      fingerprintPart(kind == "normalize_m2_fdid" || kind == "restore_m2_lod"
                      ? ShadowlandsADTPart::Obj0 : ShadowlandsADTPart::Tex0);
      if (kind == "restore_m2_lod") fingerprintPart(ShadowlandsADTPart::Obj1);
      std::optional<std::vector<std::uint8_t>> donor;
      if (args.contains("donor_tile"))
      {
        if (kind != "restore_m2_lod") throw std::runtime_error("donor_tile applies only to restore_m2_lod");
        auto const [dx, dz] = pair("donor_tile",63);
        if (dx == tx && dz == tz) throw std::runtime_error("Select a different tile for the donor");
        donor = ShadowlandsADTCodec::loadRetailModelLodDonor(tilePath(dx,dz));
        hash.addData(reinterpret_cast<char const*>(donor->data()), static_cast<int>(donor->size()));
      }
      QString const fingerprint = QString::fromLatin1(hash.result().toHex());
      if (!preview && args["source_sha256"].toString() != fingerprint)
        throw std::runtime_error("The saved tile changed after the preview. Preview it again.");
      auto part = ShadowlandsADTPart::Root;
      unsigned pending = DerivedMapState::All;
      bool changed = true;
      QJsonObject result{{"source_sha256", fingerprint}, {"tile", QJsonArray{tx, tz}}};
      if (kind == "swap_overlays")
      {
        auto const [cx, cz] = pair("chunk", 15);
        auto const [a, b] = pair("slots", 15);
        auto const ids = args["expected_ids"].toArray();
        if (ids.size() != 2) throw std::runtime_error("Provide the expected FileDataID for each slot.");
        auto id = [](QJsonValue value) {
          auto const exact = number(value, 1, 4294967295.);
          if (std::floor(exact) != exact) throw std::runtime_error("FileDataID must be an integer.");
          return static_cast<std::uint32_t>(exact);
        };
        ShadowlandsADTCodec::swapRetailOverlays(backing, cx, cz, a, b, id(ids[0]), id(ids[1]));
        part = ShadowlandsADTPart::Tex0;
        pending = DerivedMapState::Diffuse;
        result["slots"] = QJsonArray{a, b};
      }
      else if (kind == "set_hole")
      {
        auto const [cx, cz] = pair("chunk", 15);
        auto const [x, z] = pair("cell", 7);
        if (!args["hole"].isBool()) throw std::runtime_error("Pass hole=true to open or false to fill the cell.");
        changed = ShadowlandsADTCodec::setRetailHole(backing, cx, cz, x, z, args["hole"].toBool());
      }
      else if (kind == "clip_liquid")
      {
        auto const center = args["center"].toArray();
        if (center.size() != 2) throw std::runtime_error("Provide the pond center in tile-local units.");
        auto const radius = number(args["radius"], 1, 100);
        auto const selectionRadius = number(args["selection_radius"], radius + 3, radius + 32);
        auto const [kept, removed, edge] = ShadowlandsADTCodec::clipRetailLiquid(backing,
          number(center[0], 0, TILESIZE), number(center[1], 0, TILESIZE), radius, selectionRadius,
          number(args["level"], -100000, 100000), integer(args, "liquid_type", -1, 1, 65535));
        if (!args.contains("liquid_type")) throw std::runtime_error("Provide the liquid type.");
        changed = removed != 0;
        result["kept_cells"] = static_cast<int>(kept);
        result["removed_cells"] = static_cast<int>(removed);
        result["boundary_cells"] = static_cast<int>(edge);
      }
      else if (kind == "normalize_m2_fdid")
      {
        part = ShadowlandsADTPart::Obj0;
        pending = 0;
        auto const restored = ShadowlandsADTCodec::normalizeRetailDoodadFileIds(backing);
        changed = restored != 0;
        result["placements"] = static_cast<int>(restored);
      }
      else if (kind == "restore_m2_lod")
      {
        auto const id = number(args["model_id"], 1, 4294967295.);
        if (std::floor(id) != id) throw std::runtime_error("model_id must be an integer FileDataID");
        part = ShadowlandsADTPart::Obj1;
        pending = DerivedMapState::Lod;
        std::set<std::uint32_t> requested;
        if (args.contains("sync_existing_uids"))
        {
          auto const uids = args["sync_existing_uids"].toArray();
          if (uids.isEmpty()) throw std::runtime_error("Provide a nonempty array of sync_existing_uids");
          for (auto const& value : uids)
          {
            auto const uid = number(value, 1, 4294967295.);
            if (std::floor(uid) != uid || !requested.insert(static_cast<std::uint32_t>(uid)).second)
              throw std::runtime_error("sync_existing_uids must contain unique positive integer UIDs");
          }
        }
        bool usedDonor = false;
        auto const restored = ShadowlandsADTCodec::restoreRetailModelLod(backing, static_cast<std::uint32_t>(id),
                                                                         donor ? &*donor : nullptr, &usedDonor, requested);
        result["profile_tile"] = usedDonor ? args["donor_tile"].toArray() : QJsonArray{tx,tz};
        changed = restored != 0 || !requested.empty();
        result["placements"] = static_cast<int>(restored);
        result["synced_count"] = static_cast<int>(requested.size());
        result["synced_uids"] = args["sync_existing_uids"].toArray();
      }
      else throw std::runtime_error("Unknown exact Retail terrain edit.");

      result["file"] = QString::fromStdString(backing.source.paths[static_cast<unsigned>(part)]);
      result["would_change"] = changed;
      result["applied"] = !preview && changed;
      if (!preview && changed)
      {
        if (pending) writer->mark({tile}, pending);
        ShadowlandsADTCodec::saveRetailPart(backing, part);
        writer.reset();
        auto const reloaded = view.reloadSelectedTiles({tile});
        if (!reloaded.error.empty())
          result["reload_error"] = QString::fromStdString(reloaded.error);
      }
      return result;
    }

    QJsonArray pickFrame(MapView& view, SideView& assistant, QJsonObject const& args)
    {
      auto id = args["view_id"].toString();
      auto camera = args["camera"].toString("assistant");
      bool side = camera == "assistant";
      auto input = args["points"].toArray();
      if (id.size() != 64 || input.isEmpty() || input.size() > 200 || (!side && camera != "editor"))
        throw std::runtime_error("Provide a current frame and 1–200 points.");
      if (side ? !assistant.canPaintFrame(id) : id != viewId(view))
        throw std::runtime_error("The frame expired. Capture a fresh frame.");
      bool objects = args["objects"].toBool();
      QJsonArray results;
      for (auto item : input)
      {
        auto xy = item.toArray();
        if (xy.size() != 2) throw std::runtime_error("Expected [u,v].");
        float u = float(number(xy[0], 0, 1)), v = float(number(xy[1], 0, 1));
        try
        {
          QJsonObject hit;
          if (side) hit = assistant.pick(id, u, v, objects, false);
          else
          {
            QPoint pixel(qRound(u * (view.width() - 1)), qRound(v * (view.height() - 1)));
            auto hits = view.intersect_result(!objects, pixel, objects);
            if (hits.empty()) throw std::runtime_error("No visible surface at this point.");
            auto const& entry = hits.front();
            hit["position"] = vectorJson(view.intersect_ray(pixel).position(entry.first));
            if (auto model = std::get_if<selected_object_type>(&entry.second)) hit["model"] = describeModel(**model);
          }
          auto sample = terrainCommand(view, "inspect_terrain", {{"positions", QJsonArray{hit["position"]}}})
                          ["samples"].toArray().first().toObject();
          hit["surface"] = hit.contains("model") ? hit["model"].toObject().value("type") : QJsonValue("terrain");
          hit["ground_height"] = sample["ground_height"];
          hit["ground_normal"] = sample["surface_normal"];
          if (sample.contains("error")) hit["ground_error"] = sample["error"];
          results.append(hit);
        }
        catch (std::runtime_error const& error)
        {
          results.append(QJsonObject{{"error", QString::fromUtf8(error.what())}});
        }
      }
      return results;
    }

    QJsonObject renderRoadDraft(MapView& view, SideView& assistant, QJsonObject const& draft, QJsonObject const& args)
    {
      auto params = args;
      params["mode"] = "scene";
      if (!params.contains("tiles")) params["tiles"] = draft["tiles"];
      auto result = getMinimap(view, assistant, params);
      auto image = QImage::fromData(QByteArray::fromBase64(result["data"].toString().toLatin1()), "PNG");
      auto bounds = result["world_bounds"].toArray();
      double x0 = bounds[0].toDouble(), z0 = bounds[1].toDouble();
      double sx = image.width() / (bounds[2].toDouble() - x0), sy = image.height() / (bounds[3].toDouble() - z0);
      auto pixel = [&](QPointF p) { return QPointF((p.x() - x0) * sx, (p.y() - z0) * sy); };
      QPainter painter(&image);
      painter.setRenderHint(QPainter::Antialiasing);
      QPainterPath road, edges, axis;
      road.setFillRule(Qt::WindingFill);
      edges.setFillRule(Qt::WindingFill);
      for (auto value : draft["branches"].toArray())
      {
        auto line = value.toArray();
        for (int i = 1; i < line.size(); ++i)
        {
          auto a = line[i - 1].toArray(), b = line[i].toArray();
          QPointF start(a[0].toDouble(), a[1].toDouble()), end(b[0].toDouble(), b[1].toDouble());
          auto d = end - start;
          auto length = std::hypot(d.x(), d.y());
          if (length < .01) continue;
          auto normal = QPointF(-d.y(), d.x()) / length;
          double w0 = a[2].toDouble() / 2, w1 = b[2].toDouble() / 2;
          auto quad = [&](QPainterPath& path, double left, double right) {
            path.moveTo(pixel(start - normal * (w0 + left)));
            path.lineTo(pixel(end - normal * (w1 + left)));
            path.lineTo(pixel(end + normal * (w1 + right)));
            path.lineTo(pixel(start + normal * (w0 + right)));
            path.closeSubpath();
          };
          quad(edges, draft["left_shoulder"].toDouble(), draft["right_shoulder"].toDouble());
          quad(road, 0., 0.);
          axis.moveTo(pixel(start));
          axis.lineTo(pixel(end));
        }
      }
      painter.fillPath(edges, QColor(76, 190, 181, 100));
      painter.fillPath(road, QColor(39, 205, 235, 145));
      painter.strokePath(axis, QPen(QColor(203, 250, 255), 1.25));
      painter.end();
      QByteArray png;
      QBuffer out(&png);
      if (!out.open(QIODevice::WriteOnly) || !image.save(&out, "PNG"))
        throw std::runtime_error("Could not encode the road preview.");
      result["data"] = QString::fromLatin1(png.toBase64());
      result.remove("view_id"); // A painted preview is not a picking frame.
      result["source"] = "road_outline_overlay";
      return result;
    }

    QJsonObject dispatch(MapView& view, SideView& assistant, QString const& tool, QJsonObject const& args,
                         std::function<bool(QStringList&)> const& save, Scripting::scripting_tool* scripts = nullptr)
    {
      namespace Resources = Noggit::Formats::ADT::RetailResourceSave;
      Resources::MappingRequest resourceIds{args.value("file_data_ids").toObject(), {}};
      QScopedValueRollback<Resources::MappingRequest*> assigning(Resources::mappingRequest, &resourceIds);
      bool const side = tool.startsWith("side_");
      auto name = side ? tool.mid(5) : tool;
      if (name == "apply_pattern_brush") name = "apply_brush";
      auto* c = side ? &assistant.camera() : view.getCamera();
      if (name == "get_minimap") return getMinimap(view, assistant, args);
      if (name == "render_map_overlay" || name == "inspect_map_masks" || name == "render_chunk_layer_sheet")
        return maskCommand(view, assistant, name, args);
      if (name == "inspect_heightmap" || name == "render_heightmap_overlay")
        return heightAuditCommand(view, name, args);
      if (name == "inspect_chunk_visibility") return chunkAuditCommand(view, name, args);
      if (name == "scan_objects") return objectAuditCommand(view, name, args);
      if (name == "render_views") return captureViews(view, assistant, args);
      if (name == "list_dirty_changes" || name == "undo_last_action" || name == "snapshot_view" || name == "compare_view")
        return artistCommand(view, assistant, name, args);
      if (name == "map_info")
      {
        auto result = info(view, c);
        result["camera_source"] = side ? "assistant" : "editor";
        result["assistant_selection"] = assistant.selection();
        return result;
      }
      if (name == "render_view" || (side && name == "filtered_render_view")) return capture(view, args, side ? &assistant : nullptr);
      if (name == "clear_model_selection") return assistant.select(std::nullopt);
      if (name == "select_model" && args.contains("uid"))
      {
        if (args.contains("u") || args.contains("v") || args.contains("view_id"))
          throw std::runtime_error("Select by UID or by a frame coordinate.");
        auto uid = number(args["uid"], 0, UINT32_MAX);
        if (uid != std::floor(uid)) throw std::runtime_error("Expected an integer UID.");
        return assistant.select(static_cast<std::uint32_t>(uid));
      }
      if (name == "find_assets" || name == "find_textures") return assets(args, name == "find_textures");
      if (name == "stage_client_package") return stageTiles(view, args["tiles"].toArray());
      if (name == "save_map")
      {
        QStringList objectWarnings;
        if (!save(objectWarnings))
        {
          if (!resourceIds.missing.isEmpty())
            return {{"saved", false}, {"required_file_data_ids", QJsonArray::fromStringList(resourceIds.missing)}};
          throw std::runtime_error("Map save did not complete. Inspect Noggit's status and log.txt.");
        }
        return {{"saved", true}, {"object_warnings", QJsonArray::fromStringList(objectWarnings)}};
      }
      if (name == "set_camera")
      {
        auto p = args["position"].toArray();
        if (p.size() != 3) throw std::runtime_error("Expected camera position [x, height, z].");
        if (args.contains("if_camera"))
        {
          if (args["if_camera"].toObject() != pose(*c))
            throw std::runtime_error("The shared camera moved. Read its new pose before continuing.");
        }
        glm::vec3 position(number(p[0], 0, TILESIZE*64), number(p[1], -100000, 100000), number(p[2], 0, TILESIZE*64));
        if (!TileIndex(position).is_valid()) throw std::runtime_error("Camera position is outside the map.");
        auto yaw = args.contains("yaw") ? number(args["yaw"], -180, 180) : c->yaw()._;
        auto pitch = args.contains("pitch") ? number(args["pitch"], -80, 80) : c->pitch()._;
        c->position = position;
        c->yaw(math::degrees(static_cast<float>(yaw)));
        c->pitch(math::degrees(static_cast<float>(pitch)));
        if (!side) { view.setCameraDirty(); view.update(); }
        return info(view, c);
      }
      view.makeCurrent();
      if (QOpenGLContext::currentContext() != view.context()) throw std::runtime_error("The viewport GL context is unavailable.");
      OpenGL::context::scoped_setter const scoped(::gl, view.context());
      if (name == "save_selected_tiles" || name == "reload_selected_tiles" || name == "update_terrain_results")
      {
        auto result = scopedTiles(view, name, args);
        if (!resourceIds.missing.isEmpty())
          result["required_file_data_ids"] = QJsonArray::fromStringList(resourceIds.missing);
        return result;
      }
      if (name == "edit_retail_terrain") return editRetailTerrain(view, args);
      if (name == "scan_tile_chunks" || name == "inspect_chunk" || name == "inspect_object_lod"
          || name == "edit_chunk_layers" || name == "reduce_chunk_layers" || name == "delete_models"
          || name == "update_models" || name == "set_adt_material" || name == "edit_area_id"
          || name == "edit_shadows")
        return batchCommand(view, name, args);
      if (name == "inspect_chunk_mask" || name == "paint_chunk_mask")
        return maskPainterCommand(view, name, args);
      if (name == "edit_holes" || name == "edit_impass" || name == "stitch_terrain_seams")
        return terrainRepairCommand(view, name, args);
      if (name == "inspect_water_region" || name == "edit_water")
        return waterToolsCommand(view, name, args);
      if (name == "replace_models" || name == "scatter_models")
        return objectOpsCommand(view, name, args);
      if (name == "inspect_vertex_colors" || name == "edit_vertex_colors")
        return vertexColorsCommand(view, name, args);
      if (name == "pick_frame_points") return {{"samples", pickFrame(view, assistant, args)}};
      if (name == "compare_adt_materials" || name == "transfer_adt_materials" || name == "export_terrain_mask"
          || name == "apply_terrain_mask" || name == "draw_road" || name == "object_row" || name == "terrain_transects")
      {
        if (name == "object_row" && args["uids"].toArray().isEmpty())
          throw std::runtime_error("Pass the ordered object UIDs to preview a row.");
        auto resolved = args;
        if (name == "draw_road" && args.contains("frame"))
        {
          if (args.contains("branches")) throw std::runtime_error("Choose frame or branches.");
          QJsonArray positions;
          for (auto entry : pickFrame(view, assistant, args["frame"].toObject()))
          {
            auto point = entry.toObject();
            if (point.contains("error")) throw std::runtime_error(point["error"].toString().toStdString());
            positions.append(point["position"]);
          }
          resolved["branches"] = QJsonArray{QJsonValue(positions)};
        }
        auto result = terrainCommand(view, name, resolved);
        if (name == "draw_road" && args.contains("frame")) result["resolved_branches"] = resolved["branches"];
        if (result["applied"].toBool()) view.update();
        return result;
      }
      if (scripts && (name == "list_editor_brushes" || name == "reload_editor_brushes" || name == "run_editor_brush"))
      {
        auto result = editorBrushCommand(view, *scripts, name, args);
        if (name == "run_editor_brush") view.update();
        return result;
      }
      if (name == "pick_terrain" || name == "select_model")
      {
        bool const objects = name == "select_model";
        auto u = number(args["u"], 0, 1), v = number(args["v"], 0, 1);
        if (side) return assistant.pick(args["view_id"].toString(), u, v, objects);
        if (objects && !args.contains("view_id")) throw std::runtime_error("Pick from a rendered frame using its view_id.");
        if (args.contains("view_id") && args["view_id"].toString() != viewId(view))
          throw std::runtime_error("The camera or viewport changed. Call render_view again before picking.");
        QPoint screen(qRound(u * (view.width() - 1)), qRound(v * (view.height() - 1)));
        for (auto const& hit : view.intersect_result(!objects, screen, objects))
        {
          if (objects)
          {
            auto object = std::get_if<selected_object_type>(&hit.second);
            auto result = assistant.select(object ? std::optional((*object)->uid) : std::nullopt);
            result["position"] = vectorJson(view.intersect_ray(screen).position(hit.first));
            return result;
          }
          if (auto* terrain = std::get_if<selected_chunk_type>(&hit.second))
            return {{"position", vectorJson(terrain->position)}};
        }
        if (objects) return assistant.select(std::nullopt);
        throw std::runtime_error("No loaded terrain at this viewport coordinate.");
      }
      if (name == "list_models" || name == "inspect_water" || name == "inspect_terrain" || name == "select_texture"
          || name == "check_brush_script")
        return terrainCommand(view, name, args);
      if (name == "apply_brush" || name == "run_brush_script")
      {
        QJsonObject resolved = args;
        if (args.contains("frame"))
        {
          if (args.contains("positions")) throw std::runtime_error("Provide frame or positions.");
          auto frame = args["frame"].toObject();
          auto pixels = frame["points"].toArray();
          auto camera = frame["camera"].toString("assistant");
          auto id = frame["view_id"].toString();
          if (id.size() != 64 || pixels.isEmpty() || pixels.size() > 64 || (camera != "assistant" && camera != "editor"))
            throw std::runtime_error("Invalid brush frame.");
          if (camera == "assistant" && !assistant.canPaintFrame(id))
            throw std::runtime_error("The brush frame expired or its camera moved. Capture a fresh frame.");
          QJsonArray positions;
          for (auto pixel : pixels)
          {
            auto uv = pixel.toArray();
            if (uv.size() != 2) throw std::runtime_error("Expected [u,v].");
            auto pick = dispatch(view, assistant, camera == "assistant" ? "side_pick_terrain" : "pick_terrain",
                                 {{"view_id", id}, {"u", uv[0]}, {"v", uv[1]}}, {});
            positions.append(pick["position"]);
          }
          resolved["positions"] = positions;
        }
        auto result = terrainCommand(view, name, resolved);
        if (!args["preview"].toBool()) view.update();
        return result;
      }
      if (name == "place_model" || name == "copy_model" || name == "move_model" || name == "paint_water")
      {
        auto result = terrainCommand(view, name, args);
        view.update();
        return result;
      }
      if (name == "list_lights" || name == "place_light" || name == "copy_light" || name == "update_light" || name == "save_lights")
        return lightCommand(view, name, args);
      throw std::runtime_error("Unknown mapping tool.");
    }

    QJsonObject navigate(MapView& view, SideView& assistant, QJsonObject const& args, bool side)
    {
      auto id = args["view_id"].toString();
      if (side ? !assistant.isCurrentFrame(id) : id != viewId(view))
        throw std::runtime_error("The view changed. Use the live frame and try again.");
      auto& eye = side ? assistant.camera() : *view.getCamera();
      auto const previous = pose(eye);
      auto action = args["action"].toString();
      QJsonObject next;
      if (side && action == "select") return dispatch(view, assistant, "side_select_model", args, {});
      if (side && action == "sync") next = pose(*view.getCamera());
      else if (action == "return")
      {
        next = args["return_to"].toObject();
        next["if_camera"] = args.value("if_camera");
        if (!next.contains("yaw") || !next.contains("pitch") || next["if_camera"].toObject() != previous)
          throw std::runtime_error("Another participant moved the camera. Choose a new point.");
      }
      else
      {
        auto point = args["target"].toArray();
        if (point.size() != 3) throw std::runtime_error("Pick a terrain point first.");
        glm::vec3 target(number(point[0], 0, TILESIZE*64), number(point[1], -100000, 100000),
                         number(point[2], 0, TILESIZE*64));
        auto camera = eye;
        auto delta = target - camera.position;
        float horizontal = std::hypot(delta.x, delta.z);
        float yaw = horizontal > .001f ? glm::degrees(std::atan2(delta.x, delta.z)) : camera.yaw()._;
        float pitch = glm::degrees(std::atan2(-delta.y, horizontal));
        float distance = glm::length(delta);
        if (action == "left") yaw -= 45.f;
        else if (action == "right") yaw += 45.f;
        else if (action == "near") distance *= .65f;
        else if (action == "far") distance /= .65f;
        else if (action == "higher") pitch += 20.f;
        else if (action == "lower") pitch -= 20.f;
        else throw std::runtime_error("Unknown camera action.");
        camera.yaw(math::degrees(yaw));
        camera.pitch(math::degrees(pitch));
        camera.position = target - camera.direction() * std::max(.5f, distance);
        next = pose(camera);
      }
      dispatch(view, assistant, side ? "side_set_camera" : "set_camera", next, {});
      return {{"camera", pose(eye)}, {"return_to", previous}};
    }
  }

  void addMenu(MapView& view, QMenu& menu, Scripting::scripting_tool* scripts,
               std::function<bool()> ready, std::function<bool(QStringList&)> save)
  {
    auto path = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/Noggit/mapping-mcp/session.json";
    auto available = [&view, ready] {
      return ready() && view.isValid() && view.isVisible() && !QApplication::activeModalWidget();
    };
    auto assistant = std::make_shared<SideView>(view);
    auto browser = new MappingBrowser([&view] { view.update(); }, [&view, available]() -> BrowserFrame {
      if (!available()) return {};
      // Called inside the normal paintGL pass, after the scene has been drawn.
      return {view.grabFramebuffer(), viewId(view), QString::fromStdString(view.getWorld()->basename)};
    }, [&view, available, assistant](QJsonObject const& args) {
      if (!available() || NOGGIT_CUR_ACTION) throw std::runtime_error("The editor is busy. Pick again after the edit.");
      return dispatch(view, *assistant, "pick_terrain", args, {});
    }, [&view, available, assistant](QJsonObject const& args) {
      if (!available() || NOGGIT_CUR_ACTION || view.leftMouse || view.rightMouse)
        throw std::runtime_error("The editor is busy. Finish the current edit first.");
      return navigate(view, *assistant, args, false);
    }, &view);
    QObject::connect(&view, &MapView::sceneFrameRendered, browser, &MappingBrowser::frameRendered);
    auto* sideBrowser = new MappingBrowser({}, [available, assistant]() -> BrowserFrame {
      return available() ? assistant->render(960) : BrowserFrame{};
    }, [&view, available, assistant](QJsonObject const& args) {
      if (!available()) throw std::runtime_error("The map is unavailable.");
      return dispatch(view, *assistant, "side_pick_terrain", args, {});
    }, [&view, available, assistant](QJsonObject const& args) {
      if (!available()) throw std::runtime_error("The map is unavailable.");
      return navigate(view, *assistant, args, true);
    }, &view);
    sideBrowser->useSideView();
    struct Operation
    {
      QString name;
      QJsonObject arguments;
      quint64 revision;
      QJsonObject draft;
      std::optional<QJsonObject> receipt;
    };
    auto operations = std::make_shared<QHash<QString, Operation>>();
    auto revision = std::make_shared<quint64>(0);
    QObject::connect(NOGGIT_ACTION_MGR, &ActionManager::onActionEnd, &view, [revision] { ++*revision; });
    QObject::connect(NOGGIT_ACTION_MGR, &ActionManager::currentActionChanged, &view, [revision] { ++*revision; });
    QObject::connect(NOGGIT_ACTION_MGR, &ActionManager::purged, &view, [revision] { ++*revision; });
    auto* endpoint = new Endpoint(path, [=, &view](QString const& name, QJsonObject const& args) {
      if (name == "browser_links")
      {
        auto views = args["views"].toArray();
        if (views.isEmpty() || views.size() > 3) throw std::runtime_error("Expected 1 to 3 browser views.");
        QJsonObject urls;
        for (auto item : views)
        {
          auto key = item.toString();
          if (key == "assistant") urls[key] = sideBrowser->url(true).toString();
          else if (key == "view" || key == "editor") urls[key] = browser->url(key == "editor").toString();
          else throw std::runtime_error("Unknown browser view.");
        }
        return urls;
      }
      if (name == "browser_view") return QJsonObject{{"url", browser->url().toString()}};
      if (name == "browser_camera_view") return QJsonObject{{"url", browser->url(true).toString()}};
      if (name == "browser_side_view") return QJsonObject{{"url", sideBrowser->url(true).toString()}};
      bool const independent = name == "side_render_view" || name == "side_filtered_render_view" || name == "render_views"
          || name == "get_minimap" || name == "side_map_info" || name == "side_set_camera"
          || name == "side_pick_terrain" || name == "side_select_model" || name == "clear_model_selection";
      if (name.startsWith("side_") && !independent) throw std::runtime_error("Unknown side-view operation.");
      if (!available() || (!independent && (NOGGIT_CUR_ACTION || view.leftMouse || view.rightMouse)))
        throw std::runtime_error("The viewport is busy. Finish the current edit, dialog or terrain export and retry.");
      if (name == "render_road_preview")
      {
        auto found = operations->constFind(args["operation_id"].toString());
        if (found == operations->cend() || found->name != "draw_road" || found->receipt || found->revision != *revision)
          throw std::runtime_error("The road preview expired. Preview the road again.");
        return renderRoadDraft(view, *assistant, found->draft, args);
      }
      bool previewable = name == "draw_road" || name == "object_row" || name == "transfer_adt_materials"
                      || name == "apply_terrain_mask" || name == "reload_selected_tiles" || name == "save_selected_tiles"
                      || name == "update_terrain_results" || name == "edit_retail_terrain"
                      || name == "edit_chunk_layers" || name == "reduce_chunk_layers"
                      || name == "update_models" || name == "set_adt_material"
                      || name == "edit_area_id" || name == "edit_shadows"
                      || name == "paint_chunk_mask" || name == "edit_holes" || name == "edit_impass"
                      || name == "stitch_terrain_seams" || name == "edit_water"
                      || name == "replace_models" || name == "scatter_models" || name == "edit_vertex_colors";
      if (previewable)
      {
        auto id = args["operation_id"].toString();
        if (!id.isEmpty())
        {
          auto found = operations->find(id);
          if (found == operations->end() || found->name != name)
            throw std::runtime_error("The operation expired. Preview it again.");
          if (found->receipt) return *found->receipt;
          if (args.size() != 1 || found->revision != *revision)
            throw std::runtime_error("The map or arguments changed after preview. Preview again.");
          auto resolved = found->arguments;
          resolved["preview"] = false;
          auto result = dispatch(view, *assistant, name, resolved, save, scripts);
          result.remove("draft");
          result["operation_id"] = id;
          found->receipt = result;
          if (name == "save_selected_tiles" || name == "reload_selected_tiles" || name == "update_terrain_results"
              || name == "edit_retail_terrain")
            ++*revision;
          return result;
        }
        if (args.contains("preview") && !args["preview"].toBool())
          throw std::runtime_error("Preview the operation and apply it using its operation_id.");
        auto result = dispatch(view, *assistant, name, args, save, scripts);
        auto operationArgs = args;
        if (name == "edit_retail_terrain")
          operationArgs["source_sha256"] = result["source_sha256"];
        if (result.contains("resolved_branches"))
        {
          operationArgs["branches"] = result.take("resolved_branches");
          operationArgs.remove("frame");
        }
        auto draft = result.take("draft").toObject();
        if (!draft.isEmpty())
        {
          int x0 = 63, z0 = 63, x1 = 0, z1 = 0;
          for (auto value : result["tiles"].toArray())
          {
            auto tile = value.toArray();
            x0 = std::min(x0, tile[0].toInt());
            z0 = std::min(z0, tile[1].toInt());
            x1 = std::max(x1, tile[0].toInt());
            z1 = std::max(z1, tile[1].toInt());
          }
          if (x0 <= x1 && z0 <= z1) draft["tiles"] = QJsonArray{x0,z0,x1,z1};
          result["tile_bounds"] = draft["tiles"];
        }
        if (operations->size() >= 64) operations->erase(operations->begin());
        id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        operations->insert(id, {name, operationArgs, *revision, draft, std::nullopt});
        result["operation_id"] = id;
        return result;
      }
      return dispatch(view, *assistant, name, args, save, scripts);
    }, &view);
    auto* submenu = menu.addMenu(QObject::tr("Mapping assistant (MCP)"));
    auto* stagePackage = menu.addAction(QObject::tr("Stage saved Retail client package..."));
    QObject::connect(stagePackage, &QAction::triggered, &view, [&view, available] {
      try
      {
        if (!available() || NOGGIT_CUR_ACTION) throw std::runtime_error("Finish the active edit or export first.");
        auto const tile = TileIndex(view.cursorPosition());
        bool accepted;
        auto indices = QInputDialog::getText(&view, QObject::tr("Stage saved Retail client package"), QObject::tr("Saved tile indices, e.g. 31_31, 31_32"),
          QLineEdit::Normal, QString("%1_%2").arg(tile.x).arg(tile.z), &accepted);
        if (!accepted) return;
        QJsonArray tiles;
        for (auto const& index : indices.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts))
        {
          static QRegularExpression const pattern("^(\\d{1,2})_(\\d{1,2})$");
          auto const pair = pattern.match(index);
          if (!pair.hasMatch()) throw std::runtime_error("Use x_z tile indices.");
          tiles.append(QJsonArray{pair.captured(1).toInt(), pair.captured(2).toInt()});
        }
        auto result = stageTiles(view, tiles);
        QMessageBox::information(&view, QObject::tr("Retail client package"), result["package"].toString());
      }
      catch (std::exception const& e) { QMessageBox::warning(&view, QObject::tr("Retail client package"), QString::fromUtf8(e.what())); }
    });
    auto* masks = menu.addMenu(QObject::tr("Terrain material masks"));
    auto* exportMask = masks->addAction(QObject::tr("Export mask from ADTs..."));
    auto* restoreMask = masks->addAction(QObject::tr("Restore mask..."));
    auto maskCommand = [&view, available](bool exporting) {
      try
      {
        if (!available() || NOGGIT_CUR_ACTION) throw std::runtime_error("Finish the active edit first.");
        auto title = exporting ? "Export terrain mask" : "Restore terrain mask";
        bool accepted = false;
        auto name = QInputDialog::getText(&view, title, "Mask name", QLineEdit::Normal, {}, &accepted);
        if (!accepted) return;
        QJsonObject arguments{{"name", name}};
        if (exporting)
        {
          auto const tile = TileIndex(view.cursorPosition());
          auto targets = QInputDialog::getText(&view, title, "ADT indices, e.g. 31_30, 31_31",
              QLineEdit::Normal, QString("%1_%2").arg(tile.x).arg(tile.z), &accepted);
          if (!accepted) return;
          auto channels = QInputDialog::getText(&view, title, "Material FileDataIDs, separated by commas",
                                                QLineEdit::Normal, {}, &accepted);
          if (!accepted) return;
          QJsonArray materials, chunks;
          for (auto part : channels.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts))
          {
            bool valid;
            auto id = part.toUInt(&valid);
            if (!valid || id == 0) throw std::runtime_error("Each material requires a positive FileDataID.");
            materials.append(double(id));
          }
          for (auto part : targets.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts))
          {
            auto pair = part.split('_');
            auto const pattern = QRegularExpression("^\\d{1,2}_\\d{1,2}$");
            if (!pattern.match(part).hasMatch() || pair[0].toInt() > 63 || pair[1].toInt() > 63)
              throw std::runtime_error("Use x_z tile indices within the map.");
            for (int z = 0; z < 16; ++z)
              for (int x = 0; x < 16; ++x)
                chunks.append(QJsonObject{{"tile", QJsonArray{pair[0].toInt(), pair[1].toInt()}}, {"chunk", QJsonArray{x, z}}});
          }
          arguments["materials"] = materials;
          arguments["chunks"] = chunks;
        }
        view.makeCurrent();
        OpenGL::context::scoped_setter const scoped(::gl, view.context());
        if (exporting)
        {
          auto result = terrainCommand(view, "export_terrain_mask", arguments);
          QMessageBox::information(&view, title, QString("Exported %1 chunks to .noggit/masks.").arg(result["chunks"].toInt()));
          return;
        }
        auto preview = terrainCommand(view, "apply_terrain_mask", arguments);
        if (preview["changed_texels"].toDouble() == 0)
        {
          QMessageBox::information(&view, title, "The current terrain already matches the mask.");
          return;
        }
        if (QMessageBox::question(&view, title, QString("Restore %1 texels in %2 tiles?")
            .arg(preview["changed_texels"].toInt()).arg(preview["tiles"].toArray().size())) != QMessageBox::Yes)
          return;
        view.makeCurrent();
        arguments["preview"] = false;
        terrainCommand(view, "apply_terrain_mask", arguments);
        view.update();
      }
      catch (std::exception const& error)
      {
        QMessageBox::warning(&view, QObject::tr("Terrain material masks"), QString::fromUtf8(error.what()));
      }
    };
    QObject::connect(exportMask, &QAction::triggered, &view, [maskCommand] { maskCommand(true); });
    QObject::connect(restoreMask, &QAction::triggered, &view, [maskCommand] { maskCommand(false); });
    auto* enable = submenu->addAction(QObject::tr("Enable for this map"));
    enable->setCheckable(true);
    auto* copyPath = submenu->addAction(QObject::tr("Copy session file path"));
    copyPath->setEnabled(false);
    QList<QAction*> browserActions;
    for (auto const& [viewer, control] : {std::pair{sideBrowser, true}, std::pair{browser, false}, std::pair{browser, true}})
    {
      auto* open = submenu->addAction(viewer == sideBrowser ? "Open independent assistant view" :
                                      control ? "Open browser with camera controls" : "Open live view in browser");
      open->setEnabled(false);
      browserActions.append(open);
      QObject::connect(open, &QAction::triggered, viewer, [viewer, control, &view] {
        try
        {
          if (!QDesktopServices::openUrl(viewer->url(control))) throw std::runtime_error("Could not open the default browser.");
        }
        catch (std::exception const& e) { QMessageBox::warning(&view, QObject::tr("Mapping assistant"), QString::fromUtf8(e.what())); }
      });
    }
    QObject::connect(copyPath, &QAction::triggered, endpoint, [path] { QApplication::clipboard()->setText(path); });
    QObject::connect(enable, &QAction::toggled, endpoint, [=, &view](bool on) {
      try
      {
        if (on) endpoint->start();
        else { browser->stop(); sideBrowser->stop(); assistant->reset(); endpoint->stop(); }
        copyPath->setEnabled(on);
        for (auto* action : browserActions) action->setEnabled(on);
        view.mainWindow()->statusBar()->showMessage(on ? "Mapping assistant enabled for this map."
                                                     : "Mapping assistant disabled.", 6000);
      }
      catch (std::exception const& e)
      {
        QSignalBlocker block(enable);
        enable->setChecked(false);
        QMessageBox::warning(&view, QObject::tr("Mapping assistant"), QString::fromUtf8(e.what()));
      }
    });
  }
}
