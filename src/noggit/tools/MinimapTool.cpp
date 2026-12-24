// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include "MinimapTool.hpp"

#include <noggit/ActionManager.hpp>
#include <noggit/DerivedMapState.hpp>
#include <noggit/TerrainExportLog.hpp>
#include <noggit/formats/adt/ShadowlandsADTCodec.hpp>
#include <noggit/formats/adt/RetailResourceSave.hpp>
#include <noggit/MapTile.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/Input.hpp>
#include <noggit/MapView.h>
#include <noggit/project/CurrentProject.hpp>
#include <noggit/ui/minimap_widget.hpp>
#include <noggit/ui/MinimapCreator.hpp>
#include <noggit/ui/tools/ToolPanel/ToolPanel.hpp>
#include <noggit/ui/windows/noggitWindow/NoggitWindow.hpp>
#include <noggit/World.h>

#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QMenu>
#include <QProgressBar>
#include <QPushButton>
#include <QStatusBar>
#include <QMessageBox>
#include <algorithm>
#include <array>
#include <stdexcept>

namespace
{
    bool isRetail()
    {
        return Noggit::Application::NoggitApplication::instance()->clientData()->version()
            == BlizzardArchive::ClientVersion::RETAIL;
    }

    MinimapRenderSettings mapTextureSettings(MinimapGenMode mode)
    {
        MinimapRenderSettings settings;
        settings.export_mode = mode;
        settings.draw_m2 = settings.draw_wmo = settings.draw_water = false;
        settings.draw_adt_grid = settings.draw_elevation = settings.draw_shadows = false;
        settings.use_filters = settings.combined_minimap = false;
        settings.generate_mipmaps = true;
        settings.draw_only_normals = mode == LOD_MAPTEXTURES_N;
        settings.point_normals_up = !settings.draw_only_normals;
        settings.resolution = settings.draw_only_normals ? 256 : 512;
        settings.file_format = settings.draw_only_normals ? ".blp (DXT1)" : ".blp (DXT5)";
        return settings;
    }
}

namespace Noggit
{
    MinimapTool::MinimapTool(MapView* mapView)
        : Tool{ mapView }
    {
    }

    MinimapTool::~MinimapTool()
    {
        if (saving_minimap)
        {
            delete _progress;
            delete _cancel;
        }
        delete _minimapTool;
    }

    char const* MinimapTool::name() const
    {
        return "Minimap Editor";
    }

    editing_mode MinimapTool::editingMode() const
    {
        return editing_mode::minimap;
    }

    Ui::FontNoggit::Icons MinimapTool::icon() const
    {
        return Ui::FontNoggit::TOOL_MINIMAP_EDITOR;
    }

    void MinimapTool::setupUi(Ui::Tools::ToolPanel* toolPanel)
    {
        auto mv = mapView();
        _minimapTool = new Noggit::Ui::MinimapCreator(mv, mv->getWorld(), mv);
        toolPanel->registerTool(this, _minimapTool);

        QObject::connect(_minimapTool, &Ui::MinimapCreator::onSave, [=] {
            beginSaving();
            });
    }

    void MinimapTool::registerMenuItems(QMenu* menu)
    {
        if (!isRetail()) return;
        auto addTerrainAction = [this, menu](char const* title, char const* tooltip, MapTextureScope scope) {
            auto* action = menu->addAction(title);
            action->setToolTip(tooltip);
            QObject::connect(action, &QAction::triggered, _minimapTool, [this, scope]() {
                if (saving_minimap) return;
                mapView()->set_editing_mode(editing_mode::minimap);
                auto* settings = _minimapTool->getMinimapRenderSettings();
                settings->export_mode = TERRAIN_DERIVED;
                settings->map_texture_scope = scope;
                beginSaving();
            });
        };
        addTerrainAction("Update pending terrain results",
            "Continue unfinished LOD, map textures and heightmap work for saved tiles.", MapTextureScope::Stale);
        addTerrainAction("Rebuild project LOD + map textures + heightmap...",
            "Rebuild derived data for all saved project tiles of the open map.", MapTextureScope::Project);
        auto* reference = menu->addAction(QObject::tr("Choose LOD reference folder..."));
        reference->setToolTip(QObject::tr("Choose original ROOT and LOD files for the open map. They are read only."));
        QObject::connect(reference, &QAction::triggered, _minimapTool, [this]() {
            if (saving_minimap) return;
            auto const& map = mapView()->getWorld()->basename;
            auto const root = "world/maps/" + map + "/" + map + "_0_0.adt";
            try
            {
                using Codec = Formats::ADT::ShadowlandsADTCodec;
                QString initialDirectory;
                try
                {
                    initialDirectory = QString::fromStdString(Codec::lodReferenceDirectory(root));
                }
                catch (std::exception const& error)
                {
                    // A bad saved setting must not prevent choosing its replacement.
                    LogError << "[LOD reference] Could not read the saved folder: " << error.what() << std::endl;
                }
                auto const directory = QFileDialog::getExistingDirectory(mapView(), "Original ROOT and LOD files",
                    initialDirectory);
                if (directory.isEmpty()) return;
                Codec::setLodReferenceDirectory(root, directory.toStdString());
                mapView()->mainWindow()->statusBar()->showMessage("LOD reference folder saved for this map.", 5000);
            }
            catch (std::exception const& error)
            {
                QMessageBox::warning(mapView(), "LOD reference folder", error.what());
            }
        });
    }

    ToolDrawParameters MinimapTool::drawParameters() const
    {
        return
        {
            .radius = _minimapTool->brushRadius(),
            .minimapRenderSettings = *_minimapTool->getMinimapRenderSettings(),
        };
    }

    void MinimapTool::onSelected()
    {
        mapView()->getWorld()->renderer()->getTerrainParamsUniformBlock()->draw_selection_overlay = true;
        mapView()->getMinimapWidget()->use_selection(_minimapTool->getSelectedTiles());
    }

    void MinimapTool::onTick(float deltaTime, TickParameters const& params)
    {
        if (!mapView()->getWorld()->has_selection() || !params.left_mouse)
        {
            return;
        }
    }

    bool MinimapTool::queueSavedTerrain(std::vector<TileIndex> const& savedTiles, bool recoverFromRetained)
    {
        if (!isRetail() || savedTiles.empty()) return false;
        return beginSaving(&savedTiles, recoverFromRetained);
    }

    bool MinimapTool::beginSaving(std::vector<TileIndex> const* savedTiles, bool recoverFromRetained)
    {
        if (saving_minimap)
            return false;
        if (!isRetail())
        {
            saving_minimap = true;
            return true;
        }
        auto world = mapView()->getWorld();
        _export_settings = *_minimapTool->getMinimapRenderSettings();
        _recover_from_retained = recoverFromRetained;
        if (savedTiles)
            _export_settings.export_mode = TERRAIN_DERIVED;
        _export_settings.draw_only_normals = false;
        _export_settings.point_normals_up = false;
        _export_jobs.clear();
        _heightmap_tiles.clear();
        _mmap_render_index = 0;
        _failed = 0;
        _blocked = 0;
        _deferred = 0;
        _terrain_errors.clear();
        const auto mode = _export_settings.export_mode;
        const bool derived = mode == TERRAIN_DERIVED;
        const bool paired = mode == LOD_MAPTEXTURES_BOTH || derived;
        const bool textures = paired || mode == LOD_MAPTEXTURES || mode == LOD_MAPTEXTURES_N;
        bool const pendingScope = paired && _export_settings.map_texture_scope == MapTextureScope::Stale;
        bool const resume = pendingScope || savedTiles != nullptr;
        bool const selectedScope = mode == SELECTED_ADTS
            || (paired && _export_settings.map_texture_scope == MapTextureScope::Selected);
        QString scope = selectedScope ? "selected tiles" : "whole map";
        std::vector<TileIndex> tiles;
        try
        {
            auto const& project = Project::CurrentProject::get()->ProjectPath;
            auto const pending = resume ? DerivedMapState::pendingFlags(project, world->basename)
                                        : std::array<unsigned, 64 * 64>{};
            if (savedTiles)
            {
                scope = "saved tiles";
                tiles = *savedTiles;
            }
            else if (mode == PROJECT_ADTS || (paired && _export_settings.map_texture_scope == MapTextureScope::Project))
            {
                scope = "project tiles";
                tiles = DerivedMapState::projectTiles(project, world->basename);
            }
            else if (pendingScope)
            {
                scope = "pending tiles";
                auto const flags = derived ? DerivedMapState::All : DerivedMapState::Diffuse | DerivedMapState::Normal;
                for (unsigned x = 0; x < 64; ++x)
                    for (unsigned z = 0; z < 64; ++z)
                        if (pending[TileIndex(x, z).index()] & flags)
                            tiles.emplace_back(x, z);
            }
            else if (mode == CURRENT_ADT)
            {
                scope = "camera tile";
                tiles.emplace_back(mapView()->getCamera()->position);
            }
            else
                for (unsigned x = 0; x < 64; ++x)
                    for (unsigned z = 0; z < 64; ++z)
                        if (!selectedScope || _export_settings.selected_tiles.at(64 * x + z))
                            tiles.emplace_back(x, z);

            std::vector<TileIndex> targets;
            std::vector<TileIndex> heightmapTargets;
            DerivedMapState::Flags planned{};
            auto const requested = derived ? DerivedMapState::All : paired
                ? DerivedMapState::Diffuse | DerivedMapState::Normal
                : mode == LOD_MAPTEXTURES_N ? DerivedMapState::Normal : DerivedMapState::Diffuse;
            for (const auto& tile : tiles)
            {
                if (!world->mapIndex.hasTile(tile))
                    continue;
                if (textures && world->mapIndex.has_unsaved_changes(tile))
                {
                    if (resume) continue;
                    QMessageBox::information(mapView(), "Terrain results",
                        "Save the affected ADTs before updating terrain results.");
                    return false;
                }
                targets.push_back(tile);
                auto flags = resume ? requested & pending[tile.index()] : requested;
                if (paired && (flags & (DerivedMapState::Diffuse | DerivedMapState::Normal)))
                    flags |= DerivedMapState::Diffuse | DerivedMapState::Normal;
                if (textures) planned[tile.index()] = flags;
                if (paired)
                {
                    if (derived && (flags & DerivedMapState::Lod))
                        _export_jobs.push_back({tile, TERRAIN_DERIVED});
                    if (flags & (DerivedMapState::Diffuse | DerivedMapState::Normal))
                        _export_jobs.push_back({tile, LOD_MAPTEXTURES_BOTH});
                    if (derived && (flags & DerivedMapState::Wdl))
                        heightmapTargets.push_back(tile);
                }
                else
                    _export_jobs.push_back({tile, mode});
            }
            if (derived && !resume && !targets.empty()
                && QMessageBox::question(mapView(), "Update terrain results",
                    QString("Rebuild LOD, map textures and WDL heights for %1 saved tiles of %2?\n"
                            "ROOT/TEX0/OBJ0 are not rewritten; OBJ1 water heights may be updated.")
                        .arg(targets.size()).arg(QString::fromStdString(world->basename)),
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
                return false;
            for (auto const& tile : heightmapTargets)
                _export_jobs.push_back({tile, WDL_SAMPLE});
            if (!heightmapTargets.empty())
                _export_jobs.push_back({heightmapTargets.front(), WDL_HEIGHTMAP});
            if (textures && !_export_jobs.empty())
                _export_state = std::make_unique<DerivedMapState::Export>(project, world->basename, planned);
            if (resume && targets.size() != tiles.size())
            {
                _deferred = static_cast<unsigned>(tiles.size() - targets.size());
                Log << "Terrain export deferred " << _deferred
                    << " pending tiles with unsaved changes or missing map entries." << std::endl;
            }
        }
        catch (const std::exception& error)
        {
            QMessageBox::warning(mapView(), "Map textures", error.what());
            return false;
        }
        if (_export_jobs.empty())
        {
            auto const message = _deferred
                ? QString("%1 pending tiles need a saved ADT on this map.").arg(_deferred)
                : resume ? QString("No pending terrain results to update.")
                : mode == PROJECT_ADTS ? QString("No project ADTs to export for this map.")
                : QString("No tiles to export.");
            mapView()->mainWindow()->statusBar()->showMessage(message, 5000);
            return false;
        }
        LogTerrainExport(QString("Terrain export queue: map=%1 scope=%2 jobs=%3 deferred=%4")
            .arg(QString::fromStdString(world->basename), scope).arg(_export_jobs.size()).arg(_deferred));
        if (textures)
            _export_settings.combined_minimap = false;
        if (_export_settings.combined_minimap)
        {
            _mmap_combined_image.emplace(8192, 8192, QImage::Format_RGBA8888);
            _mmap_combined_image->fill(Qt::black);
        }
        _progress = new QProgressBar();
        _progress->setRange(0, static_cast<int>(_export_jobs.size()));
        _progress->setMinimumWidth(_progress->fontMetrics().horizontalAdvance(
            "0000/0000 · diffuse map texture 00_00 · 0000 failed, 0000 blocked") + 12);
        _progress->setValue(0);
        _progress->setFormat("Starting · %v/%m");
        _cancel = new QPushButton(QObject::tr("Cancel"));
        mapView()->mainWindow()->statusBar()->addPermanentWidget(_progress);
        mapView()->mainWindow()->statusBar()->addPermanentWidget(_cancel);
        QObject::connect(_cancel, &QPushButton::clicked, _cancel, [this]() {
            LogTerrainExport(QString("Terrain export cancelled after %1/%2 jobs.")
                .arg(_mmap_render_index).arg(_export_jobs.size()));
            _export_settings.combined_minimap = false;
            _mmap_combined_image.reset();
            bool const terrainResults = bool(_export_state);
            bool const recorded = checkpointExport(true);
            finishSaving(_progress, _cancel, mapView()->getWorld(), &_export_settings);
            if (recorded)
                mapView()->mainWindow()->statusBar()->showMessage(terrainResults
                    ? "Export cancelled. Unfinished terrain results remain pending."
                    : "Minimap export cancelled. Finished tiles were saved.", 10000);
        });
        _minimapTool->setEnabled(false);
        setExportActive(true);
        return true;
    }

    void MinimapTool::setExportActive(bool active)
    {
        if (saving_minimap == active)
            return;
        if (active)
        {
            _previous_update_behavior = mapView()->updateBehavior();
            // Keep the editor image while only the offscreen export renders.
            mapView()->setUpdateBehavior(QOpenGLWidget::PartialUpdate);
        }
        else
        {
            mapView()->setUpdateBehavior(_previous_update_behavior);
            mapView()->update();
        }
        saving_minimap = active;
    }

    bool MinimapTool::checkpointExport(bool force)
    {
        try
        {
            if (_export_state) _export_state->checkpoint(force);
            return true;
        }
        catch (std::exception const& error)
        {
            LogTerrainExport(QString("Terrain export stopped: checkpoint failed: %1").arg(QString::fromUtf8(error.what())));
            mapView()->mainWindow()->statusBar()->showMessage(QString(
                "Export stopped. %1. Use Tools > Update pending terrain results to resume.").arg(error.what()), 30000);
            return false;
        }
    }

    bool MinimapTool::preRender()
    {
        if (!isRetail())
            return preRenderLegacy();
        if (!saving_minimap)
            return true;
        auto mv = mapView();
        auto world = mv->getWorld();
        mv->setCameraDirty();
        OpenGL::context::scoped_setter const context(::gl, mv->context());
        mv->makeCurrent();
        GLint framebuffer = 0;
        std::array<GLint, 4> viewport{};
        gl.getIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
        gl.getIntegerv(GL_VIEWPORT, viewport.data());
        const auto job = _export_jobs.at(_mmap_render_index);
        auto stageName = [](MinimapGenMode mode) {
            if (mode == TERRAIN_DERIVED) return "LOD";
            if (mode == WDL_SAMPLE) return "WDL sampling";
            if (mode == WDL_HEIGHTMAP) return "WDL / occlusion";
            if (mode == LOD_MAPTEXTURES_BOTH) return "map-texture pair";
            if (mode == LOD_MAPTEXTURES) return "diffuse map texture";
            if (mode == LOD_MAPTEXTURES_N) return "normal map texture";
            return "minimap";
        };
        auto jobLocation = [this](ExportJob const& item) {
            if (item.mode == WDL_HEIGHTMAP)
                return QString("%1 tiles").arg(_heightmap_tiles.size());
            return QString("%1_%2").arg(item.tile.x).arg(item.tile.z);
        };
        auto const* stage = stageName(job.mode);
        auto const location = jobLocation(job);
        QElapsedTimer elapsed;
        elapsed.start();
        auto const jobLabel = QString("map=%1 target=%2 stage=%3")
            .arg(QString::fromStdString(world->basename), location, stage);
        LogTerrainExport(QString("Terrain export begin: %1 job=%2/%3")
            .arg(jobLabel).arg(_mmap_render_index + 1).arg(_export_jobs.size()));
        QString failureReason;
        bool failed = false;
        auto settings = _export_settings;
        settings.export_mode = job.mode;
        settings.draw_only_normals = false;
        settings.point_normals_up = false;
        const bool pair = job.mode == LOD_MAPTEXTURES_BOTH;
        const bool textures = pair || job.mode == LOD_MAPTEXTURES || job.mode == LOD_MAPTEXTURES_N;
        if (textures)
        {
            settings = mapTextureSettings(job.mode);
        }
        auto const terrain_error = _terrain_errors.find(job.tile);
        bool const blocked = (pair && terrain_error != _terrain_errors.end())
            || (job.mode == WDL_HEIGHTMAP && _heightmap_tiles.empty());
        if (blocked)
        {
            ++_blocked;
            if (pair)
                failureReason = QString(" dependency=LOD reason=%1").arg(QString::fromStdString(terrain_error->second));
            else
                failureReason = " dependency=WDL-sample reason=No tiles were sampled successfully.";
            LogError << "Terrain export blocked: " << (jobLabel + failureReason).toStdString()
                     << ". Existing outputs were kept." << std::endl;
        }
        else try
        {
            if ((textures || job.mode == TERRAIN_DERIVED || job.mode == WDL_SAMPLE)
                && world->mapIndex.has_unsaved_changes(job.tile))
                throw std::runtime_error("Tile changed during export; save and regenerate.");
            if (job.mode == TERRAIN_DERIVED)
            {
                auto const root = "world/maps/" + world->basename + "/" + world->basename + "_"
                    + std::to_string(job.tile.x) + "_" + std::to_string(job.tile.z) + ".adt";
                Formats::ADT::ShadowlandsADTCodec::rebuildDerived(root, _recover_from_retained);
                _export_state->complete(job.tile, DerivedMapState::Lod);
            }
            else if (job.mode == WDL_SAMPLE)
            {
                bool const unload = !world->mapIndex.tileLoaded(job.tile) && !world->mapIndex.tileAwaitingLoading(job.tile);
                auto* tile = world->mapIndex.loadTile(job.tile, false, false, false);
                if (!tile) throw std::runtime_error("Cannot load saved terrain heights.");
                try
                {
                    tile->wait_until_loaded();
                    if (tile->loading_failed())
                        throw std::runtime_error("Saved terrain failed to load; heights were not sampled.");
                    world->horizon.update_horizon_tile(tile);
                }
                catch (...)
                {
                    if (unload) world->mapIndex.unloadTile(job.tile);
                    throw;
                }
                if (unload) world->mapIndex.unloadTile(job.tile);
                _heightmap_tiles.push_back(job.tile);
            }
            else if (job.mode == WDL_HEIGHTMAP)
            {
                for (auto const& tile : _heightmap_tiles)
                    if (world->mapIndex.has_unsaved_changes(tile))
                        throw std::runtime_error("Tile " + std::to_string(tile.x) + "_" + std::to_string(tile.z)
                            + " changed during heightmap export; save and regenerate.");
                world->horizon.save_wdl(world, false, &_heightmap_tiles);
                for (auto const& tile : _heightmap_tiles)
                    _export_state->complete(tile, DerivedMapState::Wdl);
            }
            else if (pair)
            {
                writeMapTexturePair(job.tile);
                _export_state->complete(job.tile, DerivedMapState::Diffuse | DerivedMapState::Normal);
            }
            else if (!world->renderer()->saveMinimap(job.tile, &settings, _mmap_combined_image))
                throw std::runtime_error("Rendering or writing the texture failed.");
            if (textures && !pair)
                _export_state->complete(job.tile,
                    job.mode == LOD_MAPTEXTURES_N ? DerivedMapState::Normal : DerivedMapState::Diffuse);
        }
        catch (const std::exception& error)
        {
            failed = true;
            failureReason = QString(" reason=%1").arg(QString::fromUtf8(error.what()));
            ++_failed;
            if (job.mode == TERRAIN_DERIVED)
                _terrain_errors[job.tile] = error.what();
            LogError << "Terrain export " << stage << " (" << location.toStdString() << "): "
                << error.what() << std::endl;
        }
        LogTerrainExport(QString("Terrain export end: %1 result=%2 elapsed_ms=%3")
            .arg(jobLabel, blocked ? "blocked" : failed ? "failed" : "completed")
            .arg(elapsed.elapsed()) + failureReason);
        _progress->setValue(++_mmap_render_index);
        bool const last = _mmap_render_index == _export_jobs.size();
        if (!checkpointExport(last))
            finishSaving(_progress, _cancel, world, &_export_settings);
        else if (last)
        {
            auto const complete = _mmap_render_index - _failed - _blocked;
            QString message;
            if (!_export_state)
                message = _failed ? QString("Minimap export: %1 tiles saved, %2 failed. See log.txt.").arg(complete).arg(_failed)
                                  : QString("Minimap export completed: %1 tiles.").arg(complete);
            else if (_failed || _blocked || _deferred)
                message = QString("Terrain export incomplete: %1 jobs completed, %2 failed, %3 blocked, %4 tiles deferred. See log.txt and retry pending terrain results.")
                    .arg(complete).arg(_failed).arg(_blocked).arg(_deferred);
            else
                message = QString("Terrain export completed: %1 jobs.").arg(complete);
            LogTerrainExport(message);
            finishSaving(_progress, _cancel, world, &_export_settings);
            mv->mainWindow()->statusBar()->showMessage(message, 30000);
        }
        else
        {
            auto const& next = _export_jobs.at(_mmap_render_index);
            _progress->setFormat(QString("%v/%m · %1 %2 · %3 failed, %4 blocked")
                .arg(stageName(next.mode)).arg(jobLocation(next)).arg(_failed).arg(_blocked));
        }
        // Status widget updates can switch the current GL context; the editor
        // framebuffer is not FBO 0.
        mv->makeCurrent();
        gl.bindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(framebuffer));
        gl.viewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        // Returning false skips the normal scene, but paintGL is still called
        // by the frame timer to advance the next export job.
        return !saving_minimap;
    }

    void MinimapTool::writeMapTexturePair(TileIndex const& tile)
    {
        auto* world = mapView()->getWorld();
        std::optional<QImage> unusedAtlas;
        auto encode = [&](MinimapGenMode mode) {
            auto settings = mapTextureSettings(mode);
            QByteArray bytes;
            if (!world->renderer()->saveMinimap(tile, &settings, unusedAtlas, &bytes) || bytes.isEmpty())
                throw std::runtime_error(mode == LOD_MAPTEXTURES
                    ? "Failed to render or encode the diffuse map texture."
                    : "Failed to render or encode the normal map texture.");
            return bytes;
        };
        auto const map = QString::fromStdString(world->basename).toLower();
        auto const stem = QString("%1_%2_%3").arg(map).arg(tile.x).arg(tile.z);
        auto const root = "world/maps/" + map + '/' + stem + ".adt";
        auto const texture = "world/maptextures/" + map + '/' + stem;
        using namespace Formats::ADT;
        RetailResourceSave::saveGroup(QString::fromStdString(Project::CurrentProject::get()->ProjectPath),
            {{root, {{texture + ".blp", encode(LOD_MAPTEXTURES)},
                     {texture + "_n.blp", encode(LOD_MAPTEXTURES_N)}}}},
            [](QString const& line) { Log << line.toStdString() << std::endl; });
    }

    bool MinimapTool::preRenderLegacy()
    {
        if (!saving_minimap)
        {
            return true;
        }

        auto mv = mapView();
        auto world = mv->getWorld();
        auto settings = _minimapTool->getMinimapRenderSettings();

        mv->setCameraDirty();

        OpenGL::context::scoped_setter const _(::gl, mv->context());
        mv->makeCurrent();

        bool mmap_render_success = false;

        static QProgressBar* progress;
        static QPushButton* cancel_btn;

        auto init = [=](int max) {
            progress = new QProgressBar(nullptr);
            progress->setMinimum(0);
            progress->setMaximum(max);
            mv->mainWindow()->statusBar()->addPermanentWidget(progress);

            cancel_btn = new QPushButton(nullptr);
            cancel_btn->setText(QObject::tr("Cancel"));

            QObject::connect(cancel_btn, &QPushButton::clicked,
                [=]
                {
                    _mmap_async_index = 0;
                    _mmap_render_index = 0;
                    saving_minimap = false;
                    progress->deleteLater();
                    cancel_btn->deleteLater();
                    _mmap_combined_image.reset();
                });

            mv->mainWindow()->statusBar()->addPermanentWidget(cancel_btn);

            QObject::connect(mv, &MapView::updateProgress,
                [=](int value)
                {
                    // This weirdness is required due to a bug on Linux when QT repaint crashes due to too many events
                    // being passed through. TODO: this potentially only masks the issue, which may reappear on faster
                    // hardware.
                    if (progress->value() != value)
                        progress->setValue(value);
                });

            // setup combined image if necessary
            if (settings->combined_minimap)
            {
                _mmap_combined_image.emplace(8192, 8192, QImage::Format_RGBA8888);
                _mmap_combined_image->fill(Qt::black);
            }
            };

        auto save = [=, &mmap_render_success]()
            {
                while (!world->mapIndex.hasTile({ _mmap_async_index / 64, _mmap_async_index % 64 }))
                {
                    ++_mmap_async_index;
                }

                TileIndex tile = TileIndex(_mmap_async_index / 64, _mmap_async_index % 64);

                if (world->mapIndex.hasTile(tile))
                {
                    OpenGL::context::scoped_setter const _(::gl, mv->context());
                    mv->makeCurrent();
                    mmap_render_success = world->renderer()->saveMinimap(tile, settings, _mmap_combined_image);

                    _mmap_render_index++;
                    emit mv->updateProgress(_mmap_render_index);

                    if (!mmap_render_success)
                    {
                        LogError << "Minimap rendered incorrectly for tile: " << tile.x << "_" << tile.z << std::endl;
                    }
                }
            };


        switch (settings->export_mode)
        {
        case MinimapGenMode::CURRENT_ADT:
        {
            TileIndex tile = TileIndex(mv->getCamera()->position);

            if (world->mapIndex.hasTile(tile))
            {
                mmap_render_success = world->renderer()->saveMinimap(tile, settings, _mmap_combined_image);
            }

            if (mmap_render_success)
            {
                world->mapIndex.saveMinimapMD5translate();
            }

            saving_minimap = false;

            break;
        }
        case MinimapGenMode::MAP:
        case MinimapGenMode::LOD_MAPTEXTURES:
        case MinimapGenMode::LOD_MAPTEXTURES_N:
        {
            // init progress
            if (!_mmap_async_index)
            {
                init(world->mapIndex.getNumExistingTiles());
            }

            if (!saving_minimap)
                return false;

            bool modern_features = Noggit::Application::NoggitApplication::instance()->getConfiguration()->modern_features;
            if (modern_features && (settings->export_mode == MinimapGenMode::LOD_MAPTEXTURES || settings->export_mode == MinimapGenMode::LOD_MAPTEXTURES_N))
            {
                settings->draw_m2 = false;
                settings->draw_wmo = false;
                settings->draw_water = false;
                settings->resolution = 512;
                settings->file_format = ".blp (DXT5)";

                if (settings->export_mode == MinimapGenMode::LOD_MAPTEXTURES_N)
                {
                    settings->draw_only_normals = true;
                    settings->resolution = 256;
                }
                else if (settings->export_mode == MinimapGenMode::LOD_MAPTEXTURES) {
                    // Point normals upwards for diffuse maptexture baking
                    settings->point_normals_up = true;
                }
            }

            if (_mmap_async_index < 4096 && static_cast<int>(_mmap_render_index) < progress->maximum())
            {
                save();
                _mmap_async_index++;
            }
            else
            {
                finishSavingLegacy(progress, cancel_btn, world, settings);
            }

            //_main_window->statusBar()->showMessage("Minimap rendering done.", 2000);
            break;
        }
        case MinimapGenMode::SELECTED_ADTS:
        {
            auto selected_tiles = _minimapTool->getSelectedTiles();

            // init progress
            if (!_mmap_async_index)
            {
                int n_selected_tiles = 0;

                for (int i = 0; i < 4096; ++i)
                {
                    if (selected_tiles->at(i))
                        n_selected_tiles++;
                }

                init(n_selected_tiles);
            }

            if (!saving_minimap)
                return false;

            if (_mmap_async_index < 4096 && static_cast<int>(_mmap_render_index) < progress->maximum())
            {
                if (selected_tiles->at(_mmap_async_index))
                {
                    save();
                }
                _mmap_async_index++;
            }
            else
            {
                finishSavingLegacy(progress, cancel_btn, world, settings);
            }

            break;
        }
        }

        //minimapTool->progressUpdate(0);
        return !saving_minimap;
    }

    void MinimapTool::finishSavingLegacy(QProgressBar* progress, QPushButton* cancel_btn, World* world, MinimapRenderSettings* settings)
    {
        _mmap_async_index = 0;
        _mmap_render_index = 0;
        saving_minimap = false;
        progress->deleteLater();
        cancel_btn->deleteLater();
        world->mapIndex.saveMinimapMD5translate();

        // save combined minimap
        if (settings->combined_minimap)
        {
            QString image_path = QString(std::string(world->basename + "_combined_minimap.png").c_str());
            QString str = QString(Noggit::Project::CurrentProject::get()->ProjectPath.c_str());
            if (!(str.endsWith('\\') || str.endsWith('/')))
            {
                str += "/";
            }

            QDir dir(str + "/textures/minimap/");
            if (!dir.exists())
                dir.mkpath(".");

            _mmap_combined_image->save(dir.filePath(image_path));
            _mmap_combined_image.reset();
        }
    }

    void MinimapTool::onMouseMove(MouseMoveParameters const& params)
    {
        if (params.left_mouse)
        {
            if (params.mod_alt_down && !params.mod_shift_down && !params.mod_ctrl_down)
            {
                _minimapTool->changeRadius(params.relative_movement.dx() / XSENS);
            }

            if (params.mod_shift_down || params.mod_ctrl_down)
            {
                mapView()->doSelection(false, true);
            }
        }
    }

    void MinimapTool::finishSaving(QProgressBar* progress, QPushButton* cancel_btn, World* world, MinimapRenderSettings* settings)
    {
        _export_state.reset();
        _export_jobs.clear();
        _heightmap_tiles.clear();
        _minimapTool->setEnabled(true);
        _mmap_render_index = 0;
        setExportActive(false);
        progress->deleteLater();
        cancel_btn->deleteLater();
        _progress = nullptr;
        _cancel = nullptr;
        if (settings->export_mode != LOD_MAPTEXTURES && settings->export_mode != LOD_MAPTEXTURES_N
            && settings->export_mode != LOD_MAPTEXTURES_BOTH && settings->export_mode != TERRAIN_DERIVED)
            world->mapIndex.saveMinimapMD5translate();

        // save combined minimap
        if (settings->combined_minimap)
        {
            QString image_path = QString(std::string(world->basename + "_combined_minimap.png").c_str());
            QString str = QString(Noggit::Project::CurrentProject::get()->ProjectPath.c_str());
            if (!(str.endsWith('\\') || str.endsWith('/')))
            {
                str += "/";
            }

            QDir dir(str + "/textures/minimap/");
            if (!dir.exists())
                dir.mkpath(".");

            _mmap_combined_image->save(dir.filePath(image_path));
            _mmap_combined_image.reset();
        }
    }

    void MinimapTool::saveSettings()
    {
        // Save minimap creator model filters
        _minimapTool->saveFiltersToJSON();
    }
}
