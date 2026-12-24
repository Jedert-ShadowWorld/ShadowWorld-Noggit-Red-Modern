// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include "LightEditor.hpp"

#include <noggit/client_data/ModernMapDB2Writer.hpp>
#include <noggit/client_data/RetailMapLightFile.hpp>
#include <noggit/MapHeaders.h>
#include <noggit/MapChunk.h>
#include <noggit/project/CurrentProject.hpp>
#include <noggit/rendering/WorldRender.hpp>
#include <noggit/TileIndex.hpp>
#include <noggit/World.h>
#include <ClientData.hpp>

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <map>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QScopeGuard>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTabWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <exception>

using Noggit::Ui::Tools::LightEditor;

namespace
{
  enum Source
  {
    Db2,
    MapPoints,
    Terrain,
    Occlusion,
    SkyScenes,
    FogVolumes,
  };
}

void LightEditor::setupRetailLightingSources(QVBoxLayout* layout)
{
  _retail_source = new QComboBox(this);
  _retail_source->setObjectName("retailLightingSource");
  _retail_source->addItems({tr("Atmosphere and sky (DB2)"), tr("Map point lights (_lgt.wdt)"),
    tr("Terrain colors and shadows (ADT)"), tr("Terrain occlusion (_occ.wdt)"),
    tr("Sky scenes (WDL)"), tr("Fog volumes (_fogs.wdt)")});
  layout->insertWidget(0, _retail_source);

  auto* files = new QPushButton(tr("Files and patch export"), this);
  files->setCheckable(true);
  layout->insertWidget(1, files);
  auto* fileDetails = new QWidget(this);
  auto* fileLayout = new QVBoxLayout(fileDetails);
  fileLayout->setContentsMargins(0, 0, 0, 0);
  layout->insertWidget(2, fileDetails);
  fileDetails->hide();
  connect(files, &QPushButton::toggled, fileDetails, &QWidget::setVisible);

  _retail_source_path = new QLabel(fileDetails);
  _retail_source_path->setObjectName("retailLightingPath");
  _retail_source_path->setWordWrap(true);
  _retail_source_path->setTextInteractionFlags(Qt::TextSelectableByMouse);
  fileLayout->addWidget(_retail_source_path);

  auto* paths = new QHBoxLayout;
  auto* copy = new QPushButton(tr("Copy Path"), this);
  auto* folder = new QPushButton(tr("Open Folder"), this);
  paths->addWidget(copy);
  paths->addWidget(folder);
  fileLayout->addLayout(paths);
  connect(copy, &QPushButton::clicked, this, [this]
  {
    QApplication::clipboard()->setText(QDir::toNativeSeparators(_retail_output_path));
  });
  connect(folder, &QPushButton::clicked, this, [this]
  {
    QFileInfo const output(_retail_output_path);
    QDir directory(output.isDir() ? output.absoluteFilePath() : output.absolutePath());
    while (!directory.exists() && directory.cdUp()) {}
    QDesktopServices::openUrl(QUrl::fromLocalFile(directory.absolutePath()));
  });

  _retail_export = new QPushButton(tr("Optional: export DB2 differences to SQL"), this);
  _retail_export->setObjectName("exportRetailLightingHotfix");
  fileLayout->addWidget(_retail_export);
  connect(_retail_export, &QPushButton::clicked, this, &LightEditor::exportRetailLighting);

  auto* preview = new QGroupBox(tr("Preview Layers"), this);
  auto* previewLayout = new QVBoxLayout(preview);
  auto* db2 = new QCheckBox(tr("Local DB2 atmosphere"), preview);
  auto* points = new QCheckBox(tr("Map point lights"), preview);
  auto* fog = new QCheckBox(tr("Distance fog (F12)"), preview);
  fog->setObjectName("lightingDistanceFog");
  fog->setToolTip(tr("Preview the active atmosphere's distance fog. Local fog volumes are a separate source."));
  fog->setChecked(_map_view->_draw_fog.get());
  db2->setChecked(_world->renderer()->previewLocalDb2Lights);
  points->setChecked(_world->renderer()->previewMapLights);
  previewLayout->addWidget(db2);
  previewLayout->addWidget(points);
  previewLayout->addWidget(fog);
  auto* skybox = new QCheckBox(tr("Sky models and stars"), preview);
  skybox->setChecked(_map_view->_draw_skybox.get());
  skybox->setToolTip(tr("Disable to inspect the DB2 sky gradient alone."));
  connect(skybox, &QCheckBox::toggled, &_map_view->_draw_skybox, &Noggit::BoolToggleProperty::set);
  connect(&_map_view->_draw_skybox, &Noggit::BoolToggleProperty::changed, skybox, &QCheckBox::setChecked);
  connect(&_map_view->_draw_skybox, &Noggit::BoolToggleProperty::changed, this, [this] { _map_view->update(); });
  previewLayout->addWidget(skybox);
  auto* scenes = new QCheckBox(tr("WDL sky scenes"), preview);
  scenes->setObjectName("lightingSkyScenes");
  scenes->setChecked(true);
  scenes->setEnabled(skybox->isChecked());
  connect(skybox, &QCheckBox::toggled, scenes, &QCheckBox::setEnabled);
  connect(scenes, &QCheckBox::toggled, this, [this](bool checked) {
    if (auto* skies = _world->renderer()->skies().get()) skies->setDrawSkyScenes(checked);
    _map_view->update();
  });
  previewLayout->addWidget(scenes);
  _zoneCondition = new QComboBox(preview);
  _zoneCondition->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  _zoneCondition->setToolTip(tr("Preview ZoneLight and WDL sky scenes for one PlayerConditionID. Camera bookmarks remember this choice."));
  _zoneCondition->hide();
  connect(_zoneCondition, qOverload<int>(&QComboBox::activated), this, [this](int) {
    if (auto* skies = _world->renderer()->skies().get())
    {
      skies->setPreviewCondition(_zoneCondition->currentData().toUInt());
      _map_view->update();
    }
  });
  previewLayout->addWidget(_zoneCondition);
  auto* details = new QCheckBox(tr("Show active atmosphere"), preview);
  details->setObjectName("lightingSkyDetails");
  previewLayout->addWidget(details);
  _skyDetails = new QLabel(preview);
  _skyDetails->setWordWrap(true);
  _skyDetails->setTextFormat(Qt::PlainText);
  _skyDetails->setTextInteractionFlags(Qt::TextSelectableByMouse);
  _skyDetails->hide();
  previewLayout->addWidget(_skyDetails);
  connect(details, &QCheckBox::toggled, this, [this](bool checked) {
    _skyDetails->setVisible(checked);
    if (checked) refreshRetailLightingSource();
  });
  layout->insertWidget(4, preview);
  connect(fog, &QCheckBox::toggled, &_map_view->_draw_fog, &Noggit::BoolToggleProperty::set);
  connect(&_map_view->_draw_fog, &Noggit::BoolToggleProperty::changed, fog, &QCheckBox::setChecked);
  connect(&_map_view->_draw_fog, &Noggit::BoolToggleProperty::changed, this, [this] { _map_view->update(); });
  connect(db2, &QCheckBox::toggled, this, [this](bool checked)
  {
    _world->renderer()->previewLocalDb2Lights = checked;
    _world->renderer()->skies()->force_update();
    _map_view->update();
  });
  connect(points, &QCheckBox::toggled, this, [this](bool checked)
  {
    _world->renderer()->previewMapLights = checked;
    _map_view->update();
  });

  layout->removeWidget(lightning_tabs);
  _retail_source_pages = new QStackedWidget(this);
  _retail_source_pages->setObjectName("retailLightingPages");
  auto* db2Page = new QWidget(_retail_source_pages);
  auto* db2Layout = new QVBoxLayout(db2Page);
  db2Layout->setContentsMargins(0, 0, 0, 0);
  db2Layout->setAlignment(Qt::AlignTop);
  db2Layout->addWidget(lightning_tabs);
  _retail_source_pages->addWidget(db2Page);
  auto* mapPage = new QWidget(_retail_source_pages);
  _retail_source_pages->addWidget(mapPage);
  auto* infoPage = new QWidget(_retail_source_pages);
  auto* infoLayout = new QVBoxLayout(infoPage);
  infoLayout->setAlignment(Qt::AlignTop);
  infoLayout->setContentsMargins(0, 0, 0, 0);
  _retail_source_help = new QLabel(infoPage);
  _retail_source_help->setObjectName("retailLightingSourceHelp");
  _retail_source_help->setWordWrap(true);
  _retail_source_help->setTextInteractionFlags(Qt::TextSelectableByMouse);
  infoLayout->addWidget(_retail_source_help);

  _retail_adt_controls = new QWidget(infoPage);
  auto* terrainLayout = new QVBoxLayout(_retail_adt_controls);
  terrainLayout->setContentsMargins(0, 0, 0, 0);
  _terrain_sample_label = new QLabel(_retail_adt_controls);
  _terrain_sample_label->setObjectName("terrainShadowTarget");
  _terrain_sample_label->setWordWrap(true);
  terrainLayout->addWidget(_terrain_sample_label);
  auto* shadowActions = new QHBoxLayout;
  _paint_shadow = new QPushButton(tr("Set shadow"), _retail_adt_controls);
  _erase_shadow = new QPushButton(tr("Erase shadow"), _retail_adt_controls);
  shadowActions->addWidget(_paint_shadow);
  shadowActions->addWidget(_erase_shadow);
  terrainLayout->addLayout(shadowActions);
  connect(_paint_shadow, &QPushButton::clicked, this, [this] { editTerrainShadow(true); });
  connect(_erase_shadow, &QPushButton::clicked, this, [this] { editTerrainShadow(false); });
  _clear_terrain_selection = new QPushButton(tr("Back to terrain overview"), _retail_adt_controls);
  terrainLayout->addWidget(_clear_terrain_selection);
  connect(_clear_terrain_selection, &QPushButton::clicked, this, [this]
  {
    _terrain_target.reset();
    _world->renderer()->inspectedShadowPosition.reset();
    refreshRetailLightingSource();
    _map_view->update();
  });
  auto addTerrainToggle = [&](QString const& title, Noggit::BoolToggleProperty* property)
  {
    auto* toggle = new QCheckBox(title, _retail_adt_controls);
    toggle->setChecked(property->get());
    connect(toggle, &QCheckBox::toggled, property, &Noggit::BoolToggleProperty::set);
    connect(property, &Noggit::BoolToggleProperty::changed, toggle, &QCheckBox::setChecked);
    terrainLayout->addWidget(toggle);
  };
  addTerrainToggle(tr("Vertex colors (MCCV)"), &_map_view->_draw_vertex_color);
  addTerrainToggle(tr("Baked shadows (MCSH)"), &_map_view->_draw_baked_shadows);
  addTerrainToggle(tr("Dynamic shadows (preview only)"), &_map_view->_draw_dynamic_shadows);
  auto* painter = new QPushButton(tr("Open Shader Painter"), _retail_adt_controls);
  terrainLayout->addWidget(painter);
  connect(painter, &QPushButton::clicked, this, [this]
  {
    _map_view->set_editing_mode(editing_mode::mccv);
  });
  infoLayout->addWidget(_retail_adt_controls);
  infoLayout->addStretch();
  _retail_source_pages->addWidget(infoPage);
  layout->addWidget(_retail_source_pages);

  auto showPage = [this](int page)
  {
    for (int i = 0; i < _retail_source_pages->count(); ++i)
      _retail_source_pages->widget(i)->setSizePolicy(QSizePolicy::Preferred,
          i == page ? QSizePolicy::Preferred : QSizePolicy::Ignored);
    _retail_source_pages->setCurrentIndex(page);
    _retail_source_pages->updateGeometry();
  };
  showPage(0);

  connect(_retail_source, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, mapPage, showPage](int index)
  {
    _world->renderer()->setMapLightEditorActive(index == MapPoints);
    if (index == MapPoints && !mapPage->layout())
      setupMapLightsTab(mapPage);
    if (index != Db2) clearAtmosphereSelection();
    if (index != MapPoints && _inspected_map_point && _clear_map_point) _clear_map_point();
    _world->renderer()->showAtmosphereVolumes = index == Db2;
    if (index != Terrain)
    {
      _terrain_target.reset();
      _world->renderer()->inspectedShadowPosition.reset();
    }
    showPage(index == Db2 ? 0 : index == MapPoints ? 1 : 2);
    refreshRetailLightingSource();
    refreshLightPlacement();
    _map_view->update();
  });
  refreshRetailLightingSource();
}

bool LightEditor::isTerrainLightingEditing() const
{
  return _retail_source && _retail_source->currentIndex() == Terrain;
}

bool LightEditor::isAtmosphereEditing() const
{
  return _retail_source && _retail_source->currentIndex() == Db2;
}

bool LightEditor::isMapPointEditing() const
{
  return _retail_source && _retail_source->currentIndex() == MapPoints;
}

void LightEditor::refreshRetailLightingSource()
{
  if (!_retail_source)
    return;
  auto const* project = Project::CurrentProject::get();
  // The tool is constructed before WorldRender initializes its Skies.
  if (auto* skies = _world->renderer()->skies().get(); skies && _zoneCondition && !_zoneCondition->count())
  {
    std::map<unsigned, std::string> conditions;
    for (auto const& zone : skies->zoneLightsWotlk)
      if (zone.playerConditionId) conditions.try_emplace(zone.playerConditionId, zone.name);
    for (auto const& [scene, ids] : skies->sceneConditions())
      for (auto const id : ids) conditions.try_emplace(id, "WDL SkyScene " + std::to_string(scene));
    _zoneCondition->addItem(tr("Unconditional lighting only"), 0u);
    for (auto const& [id, name] : conditions)
      _zoneCondition->addItem(QString::number(id) + " - " + QString::fromStdString(name), id);
    _zoneCondition->setCurrentIndex(_zoneCondition->findData(skies->previewCondition()));
    _zoneCondition->setVisible(!conditions.empty());
  }
  if (auto* skies = _world->renderer()->skies().get(); skies && _skyDetails && !_skyDetails->isHidden())
  {
    auto text = skies->previewDescription();
    if (!_map_view->_draw_skybox.get()) text.prepend(tr("Sky models disabled\n"));
    if (text != _skyDetails->text()) _skyDetails->setText(text);
  }
  auto const map = QString::fromStdString(_world->basename);
  auto const source = _retail_source->currentIndex();
  _retail_export->setVisible(source == Db2);
  _retail_adt_controls->setVisible(source == Terrain);

  if (source == Db2)
  {
    _retail_output_path = QDir(QString::fromStdString(project->ProjectPath)).filePath("dbfilesclient");
    _retail_source_path->setText(tr("Map %1 · Native DB2 lighting\n%2\nProject files take priority over CASC. Save writes only changed tables.")
      .arg(map, QDir::toNativeSeparators(_retail_output_path)));
    _retail_export->setEnabled(QFileInfo::exists(_retail_output_path));
    return;
  }

  if (source == Terrain)
  {
    auto const camera = _map_view->getCamera()->position;
    refreshTerrainSample();
    if (_terrain_target)
    {
      auto const& target = *_terrain_target;
      QString const suffix = target.rootShadow ? ".adt" : "_tex0.adt";
      QString const relative = QString("world/maps/%1/%1_%2_%3%4").arg(map).arg(target.tile.x).arg(target.tile.z).arg(suffix);
      _retail_output_path = QDir(QString::fromStdString(project->ProjectPath)).filePath(relative);
      _retail_source_path->setText(tr("%1 · selected shadow cell\n%2").arg(map, QDir::toNativeSeparators(_retail_output_path)));
    }
    else if (camera.x >= 0 && camera.x < 64 * TILESIZE && camera.z >= 0 && camera.z < 64 * TILESIZE)
    {
      TileIndex const tile(camera);
      auto const relative = QString("world/maps/%1/%1_%2_%3.adt").arg(map).arg(tile.x).arg(tile.z);
      _retail_output_path = QDir(QString::fromStdString(project->ProjectPath)).filePath(relative);
      _retail_source_path->setText(tr("Map %1 · camera tile %2, %3\n%4")
        .arg(map).arg(tile.x).arg(tile.z).arg(QDir::toNativeSeparators(_retail_output_path)));
    }
    else
    {
      _retail_output_path = QDir(QString::fromStdString(project->ProjectPath)).filePath(QString("world/maps/%1").arg(map));
      _retail_source_path->setText(tr("Map %1 · camera is outside the terrain grid\n%2")
        .arg(map, QDir::toNativeSeparators(_retail_output_path)));
    }
    _retail_source_help->setText(tr("Click terrain to inspect its baked shadow cell. Set or erase the cell, then save changed tiles. Shader Painter edits vertex colors (MCCV). MCLV is preserved on save."));
    return;
  }

  QString relative;
  std::uint32_t fileId = 0;
  switch (source)
  {
    case MapPoints:
      relative = QString("world/maps/%1/%1_lgt.wdt").arg(map);
      fileId = _world->mapIndex.retailMapLightFileDataId();
      break;
    case Occlusion:
      relative = QString("world/maps/%1/%1_occ.wdt").arg(map);
      fileId = _world->mapIndex.retailMapOcclusionFileDataId();
      _retail_source_help->setText(tr("MAOI and MAOH describe terrain occlusion heights. Terrain edits can leave this surface above the ground and hide otherwise valid geometry.\n\nSave the terrain, then use Update pending terrain results to rebuild the derived occlusion data. Include the resulting _occ.wdt and the other updated terrain files in the client patch. The current editor provides no direct occlusion-height painting."));
      break;
    case SkyScenes:
      relative = QString("world/maps/%1/%1.wdl").arg(map);
      fileId = _world->mapIndex.retailMapWdlFileDataId();
      _retail_source_help->setText(tr("Use Preview Layers to compare WDL sky scenes with the DB2 sky. Select a PlayerConditionID for a conditional scene and enable Show active atmosphere to inspect it.\n\nPreview supports LightParams, LightSkybox and ZoneLight conditions. Scheduled objects and scenes requiring player area data stay hidden. Rebuilding the horizon preserves scene records."));
      break;
    case FogVolumes:
      relative = QString("world/maps/%1/%1_fogs.wdt").arg(map);
      fileId = _world->mapIndex.retailMapFogFileDataId();
      _retail_source_help->setText(tr("The fog satellite contains local fog-volume data. It can affect a region independently of a DB2 atmosphere profile.\n\nVolume editing and preview are still pending. Changes made with external format-aware tools must be included as the project's _fogs.wdt client-patch override."));
      break;
  }

  _retail_output_path = QString::fromStdString(project->ClientData->getDiskPath(
    BlizzardArchive::Listfile::FileKey(relative.toStdString())));
  if (source == MapPoints)
  {
    if (auto const* file = _world->renderer()->mapLights())
      _retail_output_path = file->projectPath();
  }
  else if (!QFileInfo::exists(_retail_output_path) && fileId)
  {
    auto const idPath = QString::fromStdString(project->ClientData->getDiskPath(BlizzardArchive::Listfile::FileKey(fileId)));
    if (QFileInfo::exists(idPath))
      _retail_output_path = idPath;
  }
  bool const fromProject = source == MapPoints && _world->renderer()->mapLights()
    ? _world->renderer()->mapLights()->fromProject() : QFileInfo::exists(_retail_output_path);
  QString const origin = fromProject ? tr("Project override")
    : fileId ? tr("Referenced client file") : tr("No file referenced by the main WDT");
  _retail_source_path->setText(tr("Map %1 · %2\n%3\nFileDataID %4 · %5")
    .arg(map, relative, QDir::toNativeSeparators(_retail_output_path)).arg(fileId).arg(origin));
}

void LightEditor::exportRetailLighting()
{
  ClientData::RetailLightingChangeSummary summary;
  try
  {
    summary = ClientData::retailLightingChangeSummary();
  }
  catch (std::exception const& error)
  {
    QMessageBox::warning(this, tr("Could not read saved lighting changes"), QString::fromUtf8(error.what()));
    return;
  }
  if (!summary.records())
  {
    QMessageBox::information(this, tr("No saved lighting changes"), tr("No lighting differences between project DB2 files and CASC."));
    return;
  }

  QDialog dialog(this);
  dialog.setWindowTitle(tr("Export TrinityCore Lighting Hotfix"));
  dialog.setMinimumWidth(620);
  auto* layout = new QVBoxLayout(&dialog);
  auto* explanation = new QLabel(tr("Export all differences between project lighting DB2 files and CASC, across all maps. Save each edited DB2 light first.\n\nChoose the target TrinityCore source tree so the exporter can check its DB2 layouts and hotfix support. Ask the server administrator to reserve a Push ID and a range of Unique IDs for this patch."), &dialog);
  explanation->setWordWrap(true);
  layout->addWidget(explanation);
  auto* changes = new QLabel(tr("Saved records · %1 added, %2 updated, %3 deleted\nReserve at least %4 consecutive Unique IDs for this export.")
    .arg(summary.added).arg(summary.updated).arg(summary.removed).arg(summary.records()), &dialog);
  changes->setWordWrap(true);
  layout->addWidget(changes);
  auto* form = new QFormLayout;
  layout->addLayout(form);
  QSettings settings;
  auto addPath = [&](QString const& label, QString const& value, bool directory)
  {
    auto* row = new QWidget(&dialog);
    auto* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    auto* edit = new QLineEdit(value, row);
    auto* browse = new QPushButton(tr("Browse"), row);
    rowLayout->addWidget(edit, 1);
    rowLayout->addWidget(browse);
    form->addRow(label, row);
    connect(browse, &QPushButton::clicked, &dialog, [&, edit, directory]
    {
      auto const selected = directory
        ? QFileDialog::getExistingDirectory(&dialog, tr("TrinityCore Source Directory"), edit->text())
        : QFileDialog::getSaveFileName(&dialog, tr("Lighting Hotfix SQL"), edit->text(), tr("SQL files (*.sql)"));
      if (!selected.isEmpty()) edit->setText(selected);
    });
    return edit;
  };
  auto* core = addPath(tr("TrinityCore sources"), settings.value("retailLighting/coreSourceDirectory").toString(), true);
  auto const output = QDir(QString::fromStdString(Project::CurrentProject::get()->ProjectPath)).filePath("exports/lighting-hotfix.sql");
  auto* destination = addPath(tr("SQL file"), output, false);
  auto* pushId = new QLineEdit(&dialog);
  auto* firstId = new QLineEdit(&dialog);
  auto* lastId = new QLineEdit(&dialog);
  form->addRow(tr("Reserved Push ID"), pushId);
  form->addRow(tr("First reserved Unique ID"), firstId);
  form->addRow(tr("Last reserved Unique ID (inclusive)"), lastId);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
  layout->addWidget(buttons);
  connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  connect(buttons, &QDialogButtonBox::accepted, &dialog, [&]
  {
    bool validPush = false;
    bool validFirst = false;
    bool validLast = false;
    auto const push = pushId->text().trimmed().toInt(&validPush);
    auto const first = firstId->text().trimmed().toUInt(&validFirst);
    auto const last = lastId->text().trimmed().toUInt(&validLast);
    if (!validPush || push <= 0 || !validFirst || !first || !validLast || last < first)
    {
      QMessageBox::warning(&dialog, tr("Reserved IDs required"), tr("Enter a positive Push ID and the first and last Unique IDs reserved for this patch by the server administrator. The last ID must be at least the first ID."));
      return;
    }
    try
    {
      ClientData::RetailLightingExportOptions options;
      options.coreSourceDirectory = core->text().trimmed();
      options.outputFile = destination->text().trimmed();
      options.pushId = push;
      options.firstUniqueId = first;
      options.lastUniqueId = last;
      ClientData::RetailLightingExportResult result;
      {
        QApplication::setOverrideCursor(Qt::WaitCursor);
        auto const restoreCursor = qScopeGuard([] { QApplication::restoreOverrideCursor(); });
        result = ClientData::exportRetailLightingHotfix(options);
      }
      settings.setValue("retailLighting/coreSourceDirectory", options.coreSourceDirectory);
      QMessageBox::information(&dialog, tr("Lighting hotfix exported"),
        tr("Exported %1 records for client build %2.\n%3\n\nDB2 tables · %4\nNative blob tables · %5\n\nSend this SQL to the server administrator for review and deployment to the hotfixes database. The server must reload its DB2 stores through a restart.")
          .arg(result.records).arg(result.clientBuild).arg(QDir::toNativeSeparators(options.outputFile))
          .arg(result.tables.join(", "), result.blobTables.isEmpty() ? tr("none") : result.blobTables.join(", ")));
      dialog.accept();
    }
    catch (std::exception const& error)
    {
      QMessageBox::warning(&dialog, tr("Could not export lighting hotfix"), QString::fromUtf8(error.what()));
    }
  });
  dialog.exec();
}
