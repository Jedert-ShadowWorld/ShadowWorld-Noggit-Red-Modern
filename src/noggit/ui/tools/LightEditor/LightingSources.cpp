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

  _retail_export = new QPushButton(tr("Export TrinityCore Hotfix SQL"), this);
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
  auto const map = QString::fromStdString(_world->basename);
  auto const source = _retail_source->currentIndex();
  _retail_export->setVisible(source == Db2);
  _retail_adt_controls->setVisible(source == Terrain);

  if (source == Db2)
  {
    _retail_output_path = QDir(QString::fromStdString(project->ProjectPath)).filePath("hotfix_Lighting.csv");
    _retail_source_path->setText(tr("Map %1 · DB2 project-wide overlay\n%2\nSave edited lights here, then export SQL for the server administrator.")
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
      _retail_source_help->setText(tr("WDL contains the terrain horizon and can also carry sky-scene M2 placements, conditions and schedules.\n\nThe current editor preserves those scene sections when rebuilding the terrain horizon. Scene editing and conditional scene preview are still pending. Existing client-patch tools must retain the scene references and update WDL offsets when changing section sizes."));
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
    QMessageBox::information(this, tr("No saved lighting changes"), tr("Save edited DB2 lights to the project overlay before exporting a hotfix."));
    return;
  }

  QDialog dialog(this);
  dialog.setWindowTitle(tr("Export TrinityCore Lighting Hotfix"));
  dialog.setMinimumWidth(620);
  auto* layout = new QVBoxLayout(&dialog);
  auto* explanation = new QLabel(tr("Export all saved changes from the project's hotfix_Lighting.csv, across all maps. Save each edited DB2 light first.\n\nChoose the target TrinityCore source tree so the exporter can check its DB2 layouts and hotfix support. Ask the server administrator to reserve a Push ID and a range of Unique IDs for this patch."), &dialog);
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
