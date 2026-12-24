// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/DBC.h>
#include <noggit/FrameTimings.hpp>
#include <noggit/Alphamap.hpp>
#include <noggit/MapChunk.h>
#include <noggit/MapView.h>
#include <noggit/project/MapCopies.hpp>
#include <noggit/mapping/MappingViewport.hpp>
#include <noggit/rendering/RenderPreviewSettings.hpp>
#include <noggit/Misc.h>
#include <noggit/ModelManager.h> // ModelManager
#include <noggit/TextureManager.h> // TextureManager, Texture
#include <noggit/WMOInstance.h> // WMOInstance
#include <noggit/World.h>
#include <noggit/MapTile.h>
#include <noggit/map_index.hpp>
#include <noggit/TabletManager.hpp>
#include <opengl/texture.hpp>
#include <noggit/Tool.hpp>
#include <noggit/uid_storage.hpp>
#include <noggit/ui/CurrentTexture.h>
#include <noggit/ui/DetailInfos.h> // detailInfos
#include <noggit/ui/FlattenTool.hpp>
#include <noggit/ui/Help.h>
#include <noggit/ui/HelperModels.h>
#include <noggit/ui/ModelImport.h>
#include <noggit/ui/ObjectEditor.h>
#include <noggit/ui/RotationEditor.h>
#include <noggit/ui/TexturePicker.h>
#include <noggit/ui/TexturingGUI.h>
#include <noggit/ui/Toolbar.h> // Noggit::Ui::toolbar
#include <noggit/ui/Water.h>
#include <noggit/ui/ZoneIDBrowser.h>
#include <noggit/ui/windows/noggitWindow/NoggitWindow.hpp>
#include <noggit/ui/minimap_widget.hpp>
#include <noggit/ui/ShaderTool.hpp>
#include <noggit/ui/texture_swapper.hpp>
#include <noggit/ui/texturing_tool.hpp>
#include <noggit/ui/GroundEffectsTool.hpp>
#include <noggit/ui/hole_tool.hpp>
#include <noggit/ui/texture_palette_small.hpp>
#include <noggit/ui/MinimapCreator.hpp>
#include <noggit/project/CurrentProject.hpp>
#include <noggit/DerivedMapState.hpp>
#include <opengl/scoped.hpp>
#include <noggit/ui/tools/ViewToolbar/Ui/ViewToolbar.hpp>
#include <noggit/ui/tools/AssetBrowser/Ui/AssetBrowser.hpp>
#include <noggit/ui/tools/PresetEditor/Ui/PresetEditor.hpp>
#include <noggit/ui/tools/NodeEditor/Ui/NodeEditor.hpp>
#include <noggit/ui/tools/UiCommon/ImageBrowser.hpp>
#include <noggit/ui/tools/BrushStack/BrushStack.hpp>
#include <noggit/ui/tools/LightEditor/LightEditor.hpp>
#include <noggit/ui/tools/ToolPanel/ToolPanel.hpp>
#include <noggit/ui/tools/ChunkManipulator/ChunkManipulatorPanel.hpp>
#include <external/imguipiemenu/PieMenu.hpp>
#include <external/tracy/Tracy.hpp>
#include <noggit/ui/object_palette.hpp>
#include <external/glm/gtc/type_ptr.hpp>
#include <external/qtimgui/QtImGui.h>
#include <opengl/types.hpp>
#include <limits>
#include <variant>
#include <noggit/Selection.h>
#include <noggit/ui/FontAwesome.hpp>

#include <noggit/Input.hpp>
#include <noggit/ToolDrawParameters.hpp>
#include <noggit/tools/RaiseLowerTool.hpp>
#include <noggit/tools/FlattenBlurTool.hpp>
#include <noggit/tools/TexturingTool.hpp>
#include <noggit/tools/HoleTool.hpp>
#include <noggit/tools/AreaTool.hpp>
#include <noggit/tools/ImpassTool.hpp>
#include <noggit/tools/WaterTool.hpp>
#include <noggit/tools/VertexPainterTool.hpp>
#include <noggit/tools/ObjectTool.hpp>
#include <noggit/tools/MinimapTool.hpp>
#include <noggit/tools/StampTool.hpp>
#include <noggit/tools/LightTool.hpp>
#include <noggit/tools/ScriptingTool.hpp>
#include <noggit/tools/ChunkTool.hpp>
#include <noggit/tools/AreaTriggerTool.hpp>
#include <noggit/StringHash.hpp>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/database/SqlDatabaseManager.h>

#include <QtCore/QSettings>
#include <QtCore/QScopedValueRollback>
#include <QtWidgets/QActionGroup>

#include <noggit/scripting/scripting_tool.hpp>
#include <noggit/scripting/script_settings.hpp>

#include <noggit/ActionManager.hpp>
#include <noggit/Action.hpp>

#include <noggit/ui/FontNoggit.hpp>

#include <ui_MapViewOverlay.h>

#include <noggit/application/BuildVersion.hpp>

#include <QtCore/QTimer>
#include <QtGui/QMouseEvent>
#include <QtWidgets/QApplication>
#include <QtWidgets/QDockWidget>
#include <QtWidgets/QLabel>
#include <QtWidgets/QMenuBar>
#include <QComboBox>
#include <QHBoxLayout>
#include <QtWidgets/QOpenGLWidget>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QStatusBar>
#include <QDialog>
#include <QDialogButtonBox>
#include <QCheckBox>
#include <QListWidget>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <QSurfaceFormat>
#include <QMessageBox>
#include <QAbstractScrollArea>
#include <QScrollBar>
#include <QDateTime>
#include <QCursor>
#include <QFileDialog>
#include <QProgressDialog>
#include <QClipboard>
#include <QOpenGLContext>
#include <QProcess>
#include <QWidgetAction>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <fstream>
#include <vector>
#include <random>
#include <format>
#include <set>
#include <unordered_set>


namespace
{
  bool usesRetailMapWorkflow()
  {
    auto* app = Noggit::Application::NoggitApplication::instance();
    return app->hasClientData() && app->clientData()->version() == BlizzardArchive::ClientVersion::RETAIL;
  }

  QStringList savedObjectWarnings(MapIndex const& index, std::vector<TileIndex> const& tiles)
  {
    QStringList warnings;
    for (auto const& tile : tiles)
      if (auto* map_tile = index.getTile(tile); map_tile)
        for (auto const& warning : map_tile->retailObjectWarnings())
          warnings << QString::fromStdString(warning);
    return warnings;
  }

  QStringList terrainLayerWarnings(MapIndex const& index, std::vector<TileIndex> const& tiles)
  {
    QStringList warnings;
    for (auto const& tile : tiles)
      if (auto* map_tile = index.getTile(tile); map_tile)
      {
        for (auto const& warning : map_tile->textureLayerWarnings())
          warnings << QString::fromStdString(warning);
        for (auto const& warning : map_tile->terrainMaterialWarnings())
          warnings << QString::fromStdString(warning);
      }
    return warnings;
  }

  void showObjectWarnings(MapView* view, QStringList const& warnings)
  {
    if (warnings.isEmpty()) return;
    QMessageBox report(QMessageBox::Warning, "Object draw distance",
      "The objects were saved. Some placements need a draw-distance profile. "
      "Open Details for the tile, model, UID and reason.", QMessageBox::Ok, view);
    report.setDetailedText(warnings.join("\n"));
    report.exec();
  }

  void showPendingTerrain(QStatusBar* bar, std::string const& map, bool afterSave)
  {
    using State = Noggit::DerivedMapState;
    try
    {
      auto const flags = State::pendingFlags(Noggit::Project::CurrentProject::get()->ProjectPath, map);
      int textures = 0, lod = 0, heights = 0;
      for (auto tile : flags)
      {
        if (tile & (State::Diffuse | State::Normal)) ++textures;
        if (tile & State::Lod) ++lod;
        if (tile & State::Wdl) ++heights;
      }
      if (textures || lod || heights)
      {
        auto message = QString("%1 pending tiles for textures, %2 for LOD, %3 for heightmap. "
                               "Continue with Tools > Update pending terrain results.")
                         .arg(textures).arg(lod).arg(heights);
        bar->showMessage(afterSave ? "Map saved. " + message : message, 20000);
      }
      else if (afterSave)
        bar->showMessage("Map saved", 2000);
    }
    catch (std::exception const& error)
    {
      bar->showMessage(afterSave ? "Map saved. Could not read pending terrain results. See log.txt."
                                 : "Could not read pending terrain results. See log.txt.", 20000);
      LogError << "[Derived maps] " << map << ": " << error.what() << std::endl;
    }
  }
}

/* Some ugly macros we use */
// TODO: make those methods instead???

#define DESTRUCTIVE_ACTION(ACTION_CODE)                                                                                \
QMessageBox::StandardButton reply;                                                                                     \
reply = QMessageBox::question(this, QObject::tr("Destructive action"), QObject::tr("This action cannot be undone. Current change history will be lost. Continue?"), \
QMessageBox::Yes|QMessageBox::No);                                                                                     \
if (reply == QMessageBox::Yes)                                                                                         \
{                                                                                                                      \
NOGGIT_ACTION_MGR->purge();                                                                            \
ACTION_CODE                                                                                                            \
}                                                                                                                      \

// add action no shortcut
#define ADD_ACTION_NS(menu, name, on_action)                      \
  {                                                               \
    auto action (menu->addAction (tr(name)));                         \
    connect (action, &QAction::triggered, on_action);             \
  }


#define ADD_TOGGLE(menu_, name_, shortcut_, property_)            \
  do                                                              \
  {                                                               \
    QAction* action (new QAction (tr(name_), this));                  \
    action->setShortcut (QKeySequence (shortcut_));               \
    action->setCheckable (true);                                  \
    action->setChecked (property_.get());                         \
    menu_->addAction (action);                                    \
    connect ( action, &QAction::toggled                           \
            , &property_, &Noggit::BoolToggleProperty::set      \
            );                                                    \
    connect ( &property_, &Noggit::BoolToggleProperty::changed  \
            , action, &QAction::setChecked                        \
            );                                                    \
  }                                                               \
  while (false)


#define ADD_TOGGLE_NS(menu_, name_, property_)                    \
  do                                                              \
  {                                                               \
    QAction* action (new QAction (tr(name_), this));                  \
    action->setCheckable (true);                                  \
    action->setChecked (property_.get());                         \
    menu_->addAction (action);                                    \
    connect ( action, &QAction::toggled                           \
            , &property_, &Noggit::BoolToggleProperty::set      \
            );                                                    \
    connect ( &property_, &Noggit::BoolToggleProperty::changed  \
            , action, &QAction::setChecked                        \
            );                                                    \
  }                                                               \
  while (false)


#define ADD_TOGGLE_POST(menu_, name_, shortcut_, property_, post_)\
  do                                                              \
  {                                                               \
    QAction* action (new QAction (tr(name_), this));                  \
    action->setShortcut (QKeySequence (shortcut_));               \
    action->setCheckable (true);                                  \
    action->setChecked (property_.get());                         \
    menu_->addAction (action);                                    \
    connect ( action, &QAction::toggled                           \
            , &property_, &Noggit::BoolToggleProperty::set      \
            );                                                    \
    connect ( &property_, &Noggit::BoolToggleProperty::changed  \
            , action, &QAction::setChecked                        \
            );                                                    \
    connect ( action, &QAction::toggled, post_);                  \
    connect ( &property_, &Noggit::BoolToggleProperty::changed, \
    post_);                                                       \
  }                                                               \
  while (false)



#define ADD_TOGGLE_NS_POST(menu_, name_, property_, code_)        \
  do                                                              \
  {                                                               \
    QAction* action (new QAction (tr(name_), this));                  \
    action->setCheckable (true);                                  \
    action->setChecked (property_.get());                         \
    menu_->addAction (action);                                    \
    connect ( action, &QAction::toggled                           \
            , &property_, &Noggit::bool_toggle_property::set      \
            );                                                    \
    connect ( &property_, &Noggit::bool_toggle_property::changed  \
            , action, &QAction::setChecked                        \
            );                                                    \
      connect ( action, &QAction::toggled                         \
            ,  code_                                              \
            );                                                    \
    connect ( &property_, &Noggit::bool_toggle_property::changed  \
            , code_                                               \
            );                                                    \
  }                                                               \
  while (false)



#define ADD_ACTION(menu, name, shortcut, on_action)               \
  {                                                               \
    auto action (menu->addAction (tr(name)));                         \
    action->setShortcut (QKeySequence (shortcut));                \
    auto callback = on_action;                                    \
    connect (action, &QAction::triggered, [this, callback]()      \
    {                                                             \
       if (NOGGIT_CUR_ACTION) \
        return;                                                   \
       callback();                                                \
                                                                  \
    });                                                           \
  }

using Noggit::XSENS;
using Noggit::YSENS;
using Noggit::Rendering::RenderPreviewSettings;

void MapView::set_editing_mode(editing_mode mode)
{

  {
    QSignalBlocker const asset_browser_blocker(_asset_browser_dock);

    _asset_browser_dock->hide();
    _viewport_overlay_ui->gizmoBar->hide();
  }

  auto previous_mode = _left_sec_toolbar->getCurrentMode();

  _left_sec_toolbar->setCurrentMode(this, mode);

  // hack to hide empty tools
  if (mode == editing_mode::impass)
  {
    _tool_panel_dock->hide();
  }
  else
  {
    _tool_panel_dock->show();
  }

  if (context() && context()->isValid())
  {
    _world->renderer()->getTerrainParamsUniformBlock()->draw_areaid_overlay = false;
    _world->renderer()->getTerrainParamsUniformBlock()->draw_impass_overlay = false;
    _world->renderer()->getTerrainParamsUniformBlock()->draw_paintability_overlay = false;
    _world->renderer()->getTerrainParamsUniformBlock()->draw_selection_overlay = false;
    _world->renderer()->getTerrainParamsUniformBlock()->draw_groundeffectid_overlay = false;
    _world->renderer()->getTerrainParamsUniformBlock()->draw_groundeffect_layerid_overlay = false;
    _world->renderer()->getTerrainParamsUniformBlock()->draw_noeffectdoodad_overlay = false;
    _world->renderer()->getTerrainParamsUniformBlock()->draw_only_normals = false;
    _world->renderer()->getTerrainParamsUniformBlock()->point_normals_up = false;
    _minimap->use_selection(nullptr);
    
    if (terrainMode != mode)
    {
        activeTool()->onDeselected();
        activeTool(mode);
        activeTool()->onSelected();
    }
  }

  _world->reset_selection();
  emit rotationChanged();

  if (!ui_hidden)
  {
    setToolPropertyWidgetVisibility(mode);
  }

  terrainMode = mode;
  _toolbar->check_tool (mode);
  this->activateWindow();

  _tool_panel_dock->setWindowTitle(tr(activeTool()->name()));

  _world->renderer()->markTerrainParamsUniformBlockDirty();
}

editing_mode MapView::get_editing_mode() const
{
  return terrainMode;
}

bool MapView::objectPlacementActive() const
{
  auto const index = static_cast<std::size_t>(editing_mode::object);
  return index < _tools.size() && _tools[index]
      && static_cast<Noggit::ObjectTool const*>(_tools[index].get())->placementActive();
}

void MapView::setToolPropertyWidgetVisibility(editing_mode mode)
{
  _tool_panel_dock->setCurrentTool(mode);
  _objectSteps->setVisible(mode == editing_mode::object);

  switch (mode)
  {

  case editing_mode::object:
    _asset_browser_dock->setVisible(!ui_hidden && _settings->value("map_view/asset_browser", false).toBool());
    _viewport_overlay_ui->gizmoBar->setVisible(!ui_hidden && !objectPlacementActive());
    break;
  default:
    break;
  }

  
}

void MapView::ResetSelectedObjectRotation()
{
  if (terrainMode != editing_mode::object)
  {
    return;
  }

  for (auto& selection : _world->current_selection())
  {
    if (selection.index() != eEntry_Object)
      continue;

    auto obj = std::get<selected_object_type>(selection);

    if (obj->which() == eWMO)
    {
      WMOInstance* wmo = static_cast<WMOInstance*>(obj);
      _world->updateTilesWMO(wmo, model_update::remove);
      wmo->resetDirection();
      wmo->recalcExtents();
      _world->updateTilesWMO(wmo, model_update::add);
    }
    else if (obj->which() == eMODEL)
    {
      ModelInstance* m2 = static_cast<ModelInstance*>(obj);
      _world->updateTilesModel(m2, model_update::remove);
      m2->resetDirection();
      m2->recalcExtents();
      _world->updateTilesModel(m2, model_update::add);
    }
  }

  emit rotationChanged();
}

void MapView::snap_selected_models_to_the_ground()
{
  if (terrainMode != editing_mode::object)
  {
    return;
  }

  _world->snap_selected_models_to_the_ground();
  emit rotationChanged();
}

bool MapView::isRotatingCamera() const
{
    return look;
}


void MapView::DeleteSelectedObjects()
{
  if (terrainMode != editing_mode::object)
  {
    return;
  }

  makeCurrent();
  OpenGL::context::scoped_setter const _ (::gl, context());

  _world->delete_selected_models();
  emit rotationChanged();
}

QWidgetAction* MapView::createTextSeparator(const QString& text)
{
  auto* pLabel = new QLabel(text);
  //pLabel->setMinimumWidth(this->minimumWidth() - 4);
  pLabel->setAlignment(Qt::AlignCenter);
  auto* separator = new QWidgetAction(this);
  separator->setDefaultWidget(pLabel);
  return separator;
}

void MapView::enterEvent(QEvent* event)
{
  // check if noggit is the currently active windows
  if (static_cast<QApplication*>(QApplication::instance())->applicationState() & Qt::ApplicationActive)
  {
    activateWindow();
  }
}

void MapView::setupViewportOverlay()
{
  _overlay_widget = new QWidget(this);
  _viewport_overlay_ui = new ::Ui::MapViewOverlay();
  _viewport_overlay_ui->setupUi(_overlay_widget);
  _overlay_widget->setAttribute(Qt::WA_TranslucentBackground);
  _overlay_widget->setMouseTracking(true);
  _overlay_widget->setGeometry(0,0, width(), height());

  _viewport_overlay_ui->gizmoVisibleButton->setIcon(Noggit::Ui::FontNoggitIcon(Noggit::Ui::FontNoggit::Icons::GIZMO_VISIBILITY));
  _viewport_overlay_ui->gizmoModeButton->setIcon(Noggit::Ui::FontNoggitIcon(Noggit::Ui::FontNoggit::Icons::GIZMO_LOCAL));
  _viewport_overlay_ui->gizmoRotateButton->setIcon(Noggit::Ui::FontNoggitIcon(Noggit::Ui::FontNoggit::Icons::GIZMO_ROTATE));
  _viewport_overlay_ui->gizmoScaleButton->setIcon(Noggit::Ui::FontNoggitIcon(Noggit::Ui::FontNoggit::Icons::GIZMO_SCALE));
  _viewport_overlay_ui->gizmoTranslateButton->setIcon(Noggit::Ui::FontNoggitIcon(Noggit::Ui::FontNoggit::Icons::GIZMO_TRANSLATE));

  _objectSteps = new QWidget(_viewport_overlay_ui->gizmoBar);
  _objectSteps->setObjectName("objectSteps");
  auto* steps = new QHBoxLayout(_objectSteps);
  steps->setContentsMargins(4, 0, 0, 0);
  steps->setSpacing(3);
  auto addStep = [this, steps](QString const& name, QString const& off, QString const& unit,
                               std::initializer_list<float> values, auto setter)
  {
    auto* box = new QComboBox(_objectSteps);
    box->setObjectName(name);
    box->setFocusPolicy(Qt::ClickFocus);
    box->addItem(off, 0.f);
    for (float value : values)
      box->addItem(QString::number(value) + unit, value);
    connect(box, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, box, setter](int)
    {
      (_transform_gizmo.*setter)(box->currentData().toFloat());
    });
    steps->addWidget(box);
    return box;
  };
  using Gizmo = Noggit::Ui::Tools::ViewportGizmo::ViewportGizmo;
  addStep("objectMoveStep", tr("Move: free"), tr(" yd"), {0.05f, 0.1f, 0.25f, 0.5f, 1.f, 2.f, 5.f},
          &Gizmo::setMoveStep)->setToolTip(tr("Move in steps from the start of the gizmo drag."));
  addStep("objectTurnStep", tr("Turn: free"), tr("°"), {1.f, 5.f, 15.f, 30.f, 45.f, 90.f},
          &Gizmo::setRotationStep)->setToolTip(tr("Snap gizmo rotation to an angle."));
  auto* pivot = new QComboBox(_objectSteps);
  pivot->setObjectName("groupPivot");
  pivot->setFocusPolicy(Qt::ClickFocus);
  pivot->addItems({tr("Pivot: center"), tr("Pivot: first"), tr("Pivot: last")});
  pivot->setToolTip(tr("Use the group center or the first or last selected object. Enable Rotate around pivot point for group rotation."));
  connect(pivot, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index)
  {
    _world->setPivotMode(static_cast<World::PivotMode>(index));
    emit rotationChanged();
    update();
  });
  steps->addWidget(pivot);
  _viewport_overlay_ui->gizmoBar->layout()->addWidget(_objectSteps);
  _objectSteps->hide();

  connect(this, &MapView::resized
    ,[this]()
          {
            _overlay_widget->setGeometry(0, 0, width(), height());
          }
  );

  connect(_viewport_overlay_ui->gizmoVisibleButton, &QPushButton::clicked
    ,[this]()
          {
            _gizmo_on.set(_viewport_overlay_ui->gizmoVisibleButton->isChecked());
          }
  );

  connect(&_gizmo_on, &Noggit::BoolToggleProperty::changed
    ,[this](bool state)
          {
            _viewport_overlay_ui->gizmoVisibleButton->setChecked(state);
          }
  );

  connect(_viewport_overlay_ui->gizmoModeButton, &QPushButton::clicked, [this]()
  {
      if (_viewport_overlay_ui->gizmoModeButton->isChecked())
      {
          _gizmo_mode = ImGuizmo::MODE::WORLD;
      }
      else
      {
          _gizmo_mode = ImGuizmo::MODE::LOCAL;
      }
  });

  connect(_viewport_overlay_ui->gizmoTranslateButton, &QPushButton::clicked, [this]() {
      updateGizmoOverlay(ImGuizmo::OPERATION::TRANSLATE);
    });

  connect(_viewport_overlay_ui->gizmoRotateButton, &QPushButton::clicked, [this]() {
      updateGizmoOverlay(ImGuizmo::OPERATION::ROTATE);
    });

  connect(_viewport_overlay_ui->gizmoScaleButton, &QPushButton::clicked, [this]() {
      updateGizmoOverlay(ImGuizmo::OPERATION::SCALE);
    });
}

void MapView::updateGizmoOverlay(ImGuizmo::OPERATION operation)
{
  if (operation == ImGuizmo::OPERATION::TRANSLATE)
  {
    _viewport_overlay_ui->gizmoRotateButton->setChecked(false);
    _viewport_overlay_ui->gizmoScaleButton->setChecked(false);

    if (!_viewport_overlay_ui->gizmoTranslateButton->isChecked())
      _viewport_overlay_ui->gizmoTranslateButton->setChecked(true);
  }

  if (operation == ImGuizmo::OPERATION::ROTATE)
  {
    _viewport_overlay_ui->gizmoTranslateButton->setChecked(false);
    _viewport_overlay_ui->gizmoScaleButton->setChecked(false);

    if (!_viewport_overlay_ui->gizmoRotateButton->isChecked())
      _viewport_overlay_ui->gizmoRotateButton->setChecked(true);
  }

  if (operation == ImGuizmo::OPERATION::SCALE)
  {
    _viewport_overlay_ui->gizmoTranslateButton->setChecked(false);
    _viewport_overlay_ui->gizmoRotateButton->setChecked(false);

    if (!_viewport_overlay_ui->gizmoScaleButton->isChecked())
      _viewport_overlay_ui->gizmoScaleButton->setChecked(true);
  }

  _gizmo_operation = operation;
}

void MapView::setupNodeEditor()
{
  auto _node_editor = new Noggit::Ui::Tools::NodeEditor::Ui::NodeEditorWidget(this);
  _node_editor_dock = new QDockWidget("Node editor", this);
  _node_editor_dock->setWidget(_node_editor);
  _node_editor_dock->setAllowedAreas(Qt::BottomDockWidgetArea | Qt::TopDockWidgetArea | Qt::LeftDockWidgetArea);

  _main_window->addDockWidget(Qt::LeftDockWidgetArea, _node_editor_dock);
  _node_editor_dock->setFeatures(QDockWidget::DockWidgetMovable
                                 | QDockWidget::DockWidgetFloatable
                                 | QDockWidget::DockWidgetClosable);

  _node_editor_dock->setVisible(_settings->value ("map_view/node_editor", false).toBool());

  connect(_node_editor_dock, &QDockWidget::visibilityChanged,
          [=](bool visible)
          {
            if (ui_hidden)
              return;

            _settings->setValue ("map_view/node_editor", visible);
            _settings->sync();
          });

  connect(this, &QObject::destroyed, _node_editor_dock, &QObject::deleteLater);

  connect ( &_show_node_editor, &Noggit::BoolToggleProperty::changed
    , _node_editor_dock, [this]
            {
              if (!ui_hidden)
                _node_editor_dock->setVisible(_show_node_editor.get());
            }
  );

  connect ( _node_editor_dock, &QDockWidget::visibilityChanged
    , &_show_node_editor, &Noggit::BoolToggleProperty::set
  );

}

void MapView::setupAssetBrowser()
{
  _asset_browser_dock = new QDockWidget("Asset browser", this);
  _asset_browser = new Noggit::Ui::Tools::AssetBrowser::Ui::AssetBrowserWidget(this, this);

  //_main_window->addDockWidget(Qt::BottomDockWidgetArea, _asset_browser_dock);
  _asset_browser_dock->setFeatures(QDockWidget::DockWidgetMovable
                                   | QDockWidget::DockWidgetFloatable
                                   | QDockWidget::DockWidgetClosable);
  _asset_browser_dock->setAllowedAreas(Qt::NoDockWidgetArea);

  _asset_browser_dock->setFloating(true);
  _asset_browser_dock->hide();

  _asset_browser_dock->setWidget(_asset_browser);
  _asset_browser_dock->setWindowFlags(
    Qt::CustomizeWindowHint |
    Qt::Window | 
    Qt::WindowMinimizeButtonHint |
    Qt::WindowMaximizeButtonHint |
    Qt::WindowCloseButtonHint | 
    Qt::WindowStaysOnTopHint);

  connect(_asset_browser_dock, &QDockWidget::visibilityChanged,
          [=](bool visible)
          {
            if (ui_hidden)
              return;

            _settings->setValue ("map_view/asset_browser", visible);
            _settings->sync();
          });;

  connect(this, &QObject::destroyed, _asset_browser_dock, &QObject::deleteLater);
}

void MapView::setupDetailInfos()
{

  // Dock
  _detail_infos_dock = new QDockWidget("Detail info", this);
  _detail_infos_dock->setFeatures(QDockWidget::DockWidgetMovable
                                  | QDockWidget::DockWidgetFloatable
                                  | QDockWidget::DockWidgetClosable);

  _detail_infos_dock->setAllowedAreas(Qt::BottomDockWidgetArea | Qt::TopDockWidgetArea | Qt::LeftDockWidgetArea);


  _main_window->addDockWidget(Qt::BottomDockWidgetArea, _detail_infos_dock);
  _detail_infos_dock->setFloating(true);
  _detail_infos_dock->hide();
  // End Dock

  guidetailInfos = new Noggit::Ui::detail_infos(this);
  _detail_infos_dock->setWidget(guidetailInfos);


  connect ( &_show_detail_info_window, &Noggit::BoolToggleProperty::changed
    , guidetailInfos, [this]
            {
              if (!ui_hidden)
              {
                  _detail_infos_dock->setVisible(_show_detail_info_window.get());
                  updateDetailInfos();
              }
            }
  );

  connect ( guidetailInfos, &Noggit::Ui::widget::visibilityChanged
    , &_show_detail_info_window, &Noggit::BoolToggleProperty::set
  );

  connect(NOGGIT_ACTION_MGR, &Noggit::ActionManager::onActionBegin,
    [this](Noggit::Action*)
    {
      updateDetailInfos();
    });

  connect(NOGGIT_ACTION_MGR, &Noggit::ActionManager::onActionEnd,
    [this](Noggit::Action*)
    {
      updateDetailInfos();
    });

  connect(NOGGIT_ACTION_MGR, &Noggit::ActionManager::currentActionChanged,
    [this](unsigned)
    {
      updateDetailInfos();
    });
}

void MapView::updateDetailInfos()
{
  auto& current_selection = _world->current_selection();

  // update detail infos TODO: selection update signal.


  if (guidetailInfos->isVisible())
  {
    if (!current_selection.empty())
    {
      selection_type& selection_last = const_cast<selection_type&>(current_selection.back());

      switch (selection_last.index())
      {
        case eEntry_Object:
        {
          auto obj = std::get<selected_object_type>(selection_last);
          obj->updateDetails(guidetailInfos);
          break;
        }
        case eEntry_MapChunk:
        {
          selected_chunk_type& chunk_sel(std::get<selected_chunk_type>(selection_last));
          chunk_sel.updateDetails(guidetailInfos);
          break;
        }
      }
    }
    else
    {
      guidetailInfos->setText("");
    }
  }
}

void MapView::setupToolbars()
{
  _toolbar = new Noggit::Ui::toolbar(_tools, [this] (editing_mode mode) { set_editing_mode (mode); });
  _toolbar->setOrientation(Qt::Vertical);
  auto left_toolbar_layout = new QVBoxLayout(_viewport_overlay_ui->leftToolbarHolder);
  left_toolbar_layout->addWidget( _toolbar);
  left_toolbar_layout->setDirection(QBoxLayout::LeftToRight);
  left_toolbar_layout->setContentsMargins(0, 5, 0, 5);
  connect (this, &QObject::destroyed, _toolbar, &QObject::deleteLater);

  auto left_sec_toolbar_layout = new QVBoxLayout(_viewport_overlay_ui->leftSecondaryToolbarHolder);
  left_sec_toolbar_layout->setContentsMargins(5, 0, 5, 0);

  _left_sec_toolbar = new Noggit::Ui::Tools::ViewToolbar::Ui::ViewToolbar(this, terrainMode);
  connect(this, &QObject::destroyed, _left_sec_toolbar, &QObject::deleteLater);
  left_sec_toolbar_layout->addWidget( _left_sec_toolbar);

  auto top_toolbar_layout = new QVBoxLayout(_viewport_overlay_ui->upperToolbarHolder);
  top_toolbar_layout->setContentsMargins(5, 0, 5, 0);
  auto sec_toolbar_layout = new QVBoxLayout(_viewport_overlay_ui->secondaryToolbarHolder);
  sec_toolbar_layout->setContentsMargins(5, 0, 5, 0);

  _viewport_overlay_ui->secondaryToolbarHolder->hide();
  _secondary_toolbar = new Noggit::Ui::Tools::ViewToolbar::Ui::ViewToolbar(this);
  connect (this, &QObject::destroyed, _secondary_toolbar, &QObject::deleteLater);

  _view_toolbar = new Noggit::Ui::Tools::ViewToolbar::Ui::ViewToolbar(this, _secondary_toolbar);
  connect (this, &QObject::destroyed, _view_toolbar, &QObject::deleteLater);

  top_toolbar_layout->addWidget( _view_toolbar);
  sec_toolbar_layout->addWidget( _secondary_toolbar);
}

void MapView::setupMainToolbar()
{
    _main_window->_app_toolbar = new QToolBar("Menu Toolbar", this); // this or mainwindow as parent?
    connect(this, &QObject::destroyed, _main_window->_app_toolbar, &QObject::deleteLater);

    _main_window->_app_toolbar->setOrientation(Qt::Horizontal);
    _main_window->addToolBar(_main_window->_app_toolbar);
    _main_window->_app_toolbar->setVisible(_settings->value("map_view/app_toolbar", false).toBool()); // hide by default.

    connect(_main_window->_app_toolbar, &QToolBar::visibilityChanged,
        [=](bool visible)
        {
            if (ui_hidden)
                return;

            _settings->setValue("map_view/app_toolbar", visible);
            _settings->sync();
        });

    // TODO
    /*
    auto save_changed_btn = new QPushButton(this);
    save_changed_btn->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::save));
    save_changed_btn->setToolTip(QObject::tr("Save Changed"));
    // save_changed_btn->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_S));
    _main_window->_app_toolbar->addWidget(save_changed_btn);

    auto undo_btn = new QPushButton(this);
    undo_btn->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::undo));
    undo_btn->setToolTip(QObject::tr("Undo"));
    // undo_btn->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Z));
    _main_window->_app_toolbar->addWidget(undo_btn);

    auto redo_btn = new QPushButton(this);
    redo_btn->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::redo));
    redo_btn->setToolTip(QObject::tr("Undo"));
    // redo_btn->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z));
    _main_window->_app_toolbar->addWidget(redo_btn);

    _main_window->_app_toolbar->addSeparator();

    QAction* start_server_action = _main_window->_app_toolbar->addAction(QObject::tr("Start Server"));
    start_server_action->setToolTip(QObject::tr("Start World and Auth servers."));
    start_server_action->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::server));
    
    QAction* extract_server_map_action = _main_window->_app_toolbar->addAction(QObject::tr("Extract Server Map"));
    extract_server_map_action->setToolTip(QObject::tr("Start server extractors for this map."));
    // TODO idea : detect modified tiles and only extract those.
    extract_server_map_action->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::map));
*/

    auto build_data_btn = new QPushButton(this); 
    _main_window->_app_toolbar->addWidget(build_data_btn);
    build_data_btn->setToolTip(QObject::tr("Save content of project folder as MPQ patch in the client."));
    build_data_btn->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::filearchive));
    connect(build_data_btn, &QPushButton::clicked
        , [=]()
        {
            _main_window->patchWowClient(); // code to open dialog

        });

    auto start_wow_btn = new QPushButton(this);
    start_wow_btn->setIcon(Noggit::Ui::FontAwesomeIcon(Noggit::Ui::FontAwesome::play));
    start_wow_btn->setToolTip(QObject::tr("Launch the client"));
    _main_window->_app_toolbar->addWidget(start_wow_btn);

    connect(start_wow_btn, &QPushButton::clicked
        , [=]()
        {
            _main_window->startWowClient();
        });


    // TODO : restart button while WoW is running?

  // IDEAs : various client utils like synchronize client view with noggit, reload, patch WoW.exe with community patches like unlock md5 check, set WoW client version
}

std::unique_ptr<Noggit::Tool>& MapView::activeTool()
{
    return _tools[_activeToolIndex];
}

void MapView::activeTool(editing_mode newTool)
{
    for (size_t i = 0; i < _tools.size(); ++i)
    {
        if (_tools[i]->editingMode() == newTool)
        {
            _activeToolIndex = i;
            return;
        }
    }

    throw std::exception{ std::format("Tried to call MapView::activeTool with invalid editing_mode `{}`!", static_cast<int>(newTool)).c_str() };
}

Noggit::Ui::Tools::ViewToolbar::Ui::ViewToolbar* MapView::getLeftSecondaryViewToolbar()
{
    return _left_sec_toolbar;
}

QSettings* MapView::settings()
{
    return _settings;
}

Noggit::Ui::Windows::NoggitWindow* MapView::mainWindow()
{
    return _main_window;
}

bool MapView::isUiHidden() const
{
    return ui_hidden;
}

bool MapView::drawAdtGrid() const
{
    return _draw_lines.get();
}

bool MapView::drawHoleGrid() const
{
    return _draw_hole_lines.get();
}

void MapView::invalidate()
{
    update();
}

void MapView::selectObjects(std::array<glm::vec2, 2> selection_box, float depth)
{
    _world->select_objects_in_area(selection_box, !_mod_shift_down, _model_view, _projection, width(), height(), depth, _camera.position);
}

std::shared_ptr<Noggit::Project::NoggitProject>& MapView::project()
{
    return _project;
}

float MapView::timeSpeed() const
{
    return mTimespeed;
}

void MapView::setupKeybindingsGui()
{
  _keybindings = new Noggit::Ui::help(this);
  _keybindings->hide();
  connect(this, &QObject::destroyed, _keybindings, &QObject::deleteLater);

  connect ( &_show_keybindings_window, &Noggit::BoolToggleProperty::changed
    , _keybindings, &QWidget::setVisible
  );

  connect ( _keybindings, &Noggit::Ui::widget::visibilityChanged
    , &_show_keybindings_window, &Noggit::BoolToggleProperty::set
  );
}

void MapView::setupFileMenu()
{
  auto file_menu (_main_window->_menuBar->addMenu(tr("Editor")));
  connect (this, &QObject::destroyed, file_menu, &QObject::deleteLater);

  ADD_ACTION (file_menu, "Save current tile", "Ctrl+Shift+S", [this] { save(save_mode::current); emit saved();});
  ADD_ACTION (file_menu, "Save changed tiles", QKeySequence::Save, [this] { save(save_mode::changed); emit saved(); });
  ADD_ACTION (file_menu, "Save all tiles", "Ctrl+Shift+A", [this] { save(save_mode::all); emit saved(); });
  if (usesRetailMapWorkflow())
  {
    ADD_ACTION_NS(file_menu, "Save selected tiles...", [this] { selectTileOperation(true); });
    ADD_ACTION_NS(file_menu, "Reload selected tiles...", [this] { selectTileOperation(false); });
  }
  ADD_ACTION(file_menu, "Generate new WDL", "", [this] 
      { 
     QMessageBox prompt;
    prompt.setIcon(QMessageBox::Warning);
    prompt.setWindowFlags(Qt::WindowStaysOnTopHint);
     prompt.setText(std::string("Warning!\nThis will attempt to load all tiles in the map to generate a new WDL."
         "\nThis is likely to crash if there is any issue with any tile, it is recommended that you save your work first. Only use this if you really need a fresh WDL.").c_str());
     prompt.setInformativeText(std::string("Are you sure ?").c_str());
     prompt.setStandardButtons(QMessageBox::StandardButton::Yes | QMessageBox::StandardButton::No);
     prompt.setDefaultButton(QMessageBox::No);
     bool answer = prompt.exec() == QMessageBox::StandardButton::Yes;
     if (answer)
         _world->horizon.save_wdl(_world.get(), true);
      }
  );

  ADD_ACTION ( file_menu
  , "Reload tile"
  , "Shift+J"
  , [this]
               {
                 makeCurrent();
                 OpenGL::context::scoped_setter const _ (::gl, context());
                 _world->reload_tile (_camera.position);
                 emit rotationChanged();
                 emit saved();
               }
  );

  file_menu->addSeparator();
  ADD_ACTION_NS (file_menu, "Force uid check on next opening", [this] { _force_uid_check = true; });
  file_menu->addSeparator();

  ADD_ACTION ( file_menu
  , "Add bookmark"
  , Qt::CTRL | Qt::Key_F5
      , [this]
      {

          auto bookmark = Noggit::Project::NoggitProjectBookmarkMap();
          bookmark.position = _camera.position;
          bookmark.camera_pitch = _camera.pitch()._;
          bookmark.camera_yaw = _camera.yaw()._;
          if (auto const& skies = _world->renderer()->skies())
            bookmark.preview_condition = skies->previewCondition();
          bookmark.map_id = _world->getMapID();
          bookmark.name = gAreaDB.getAreaFullName(_world->getAreaID(_camera.position));

        _project->createBookmark(bookmark);

      }
  );

  ADD_ACTION(file_menu
      , "Write coordinates to port.txt and copy to clipboard"
      , Qt::Key_G
      , [this]
      {
                 std::stringstream port_command;
                 port_command << ".go XYZ " << (ZEROPOINT - _camera.position.z) << " " << (ZEROPOINT - _camera.position.x) << " " << _camera.position.y << " " << _world->getMapID();
                 std::ofstream f("ports.txt", std::ios_base::app);
                 f << "Map: " << gAreaDB.getAreaFullName(_world->getAreaID (_camera.position)) << " on ADT " << std::floor(_camera.position.x / TILESIZE) << " " << std::floor(_camera.position.z / TILESIZE) << std::endl;
                 f << "Trinity/AC:" << std::endl << port_command.str() << std::endl;
                 // f << "ArcEmu:" << std::endl << ".worldport " << _world->getMapID() << " " << (ZEROPOINT - _camera.position.z) << " " << (ZEROPOINT - _camera.position.x) << " " << _camera.position.y << " " << std::endl << std::endl;
                 f.close();
                 QClipboard* clipboard = QGuiApplication::clipboard();
                 clipboard->setText(port_command.str().c_str(), QClipboard::Clipboard);
               }
  );

}

namespace
{
  // Both menu actions and viewport keys must consult the same local history
  // before changing map data. Qt editors keep their native text shortcuts.
  bool draftCommand(MapView& view, Noggit::Tool* tool, int key, Qt::KeyboardModifiers mods = {})
  {
    auto* painter = dynamic_cast<Noggit::TexturingTool*>(tool);
    auto* objects = dynamic_cast<Noggit::ObjectTool*>(tool);
    if (!(painter && (painter->roadActive() || key == Qt::Key_Escape)) && !(objects && objects->placementActive()))
      return false;
    view.makeCurrent();
    OpenGL::context::scoped_setter const scope(::gl, view.context());
    if (painter) return painter->draftKey(key, mods);
    return objects->draftKey(key, mods);
  }

  void editHistory(MapView& view, Noggit::Tool* tool, bool redo)
  {
    if (NOGGIT_CUR_ACTION) return;
    auto mods = Qt::KeyboardModifiers(Qt::ControlModifier);
    if (redo) mods |= Qt::ShiftModifier;
    if (draftCommand(view, tool, Qt::Key_Z, mods)) return;
    if (redo) NOGGIT_ACTION_MGR->redo();
    else NOGGIT_ACTION_MGR->undo();
  }
}

void MapView::setupEditMenu()
{
  auto edit_menu (_main_window->_menuBar->addMenu(tr("Edit")));
  connect (this, &QObject::destroyed, edit_menu, &QObject::deleteLater);

  edit_menu->addSeparator();
  edit_menu->addAction(createTextSeparator(tr("Selected object")));
  edit_menu->addSeparator();
  ADD_ACTION(edit_menu, "Delete", Qt::Key_Delete, [this]
    {
      if (draftCommand(*this, activeTool().get(), Qt::Key_Delete)) return;
      if (get_editing_mode() == editing_mode::object && !objectPlacementActive() && !NOGGIT_CUR_ACTION)
      {
        NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eOBJECTS_REMOVED);
        DeleteSelectedObjects();
        NOGGIT_ACTION_MGR->endAction();
      }
      else
      {
        for (auto&& hotkey : hotkeys)
        {
          if (Qt::Key_Delete == hotkey.key && hotkey.condition())
          {
            makeCurrent();
            OpenGL::context::scoped_setter const _(::gl, context());

            hotkey.onPress();
            return;
          }
        }
      }
    }
  );

  ADD_ACTION (edit_menu, "Reset rotation", "Ctrl+R",
              [this]
              {
                if (NOGGIT_CUR_ACTION || (terrainMode == editing_mode::object && objectPlacementActive())) return;
                NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eOBJECTS_TRANSFORMED);
                ResetSelectedObjectRotation();
                NOGGIT_ACTION_MGR->endAction();
              });
  ADD_ACTION (edit_menu, "Set to ground", Qt::Key_PageDown,
              [this] {
                if (NOGGIT_CUR_ACTION || (terrainMode == editing_mode::object && objectPlacementActive())) return;
                NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eOBJECTS_TRANSFORMED);
                snap_selected_models_to_the_ground();
                NOGGIT_ACTION_MGR->endAction();

              });

  edit_menu->addSeparator();
  edit_menu->addAction(createTextSeparator(tr("Options")));
  edit_menu->addSeparator();
  ADD_TOGGLE_NS (edit_menu, "Locked cursor mode", _locked_cursor_mode);

  edit_menu->addSeparator();
  edit_menu->addAction(createTextSeparator(tr("State")));
  edit_menu->addSeparator();
  ADD_ACTION (edit_menu, "Undo", "Ctrl+Z", [this] { editHistory(*this, activeTool().get(), false); });
  ADD_ACTION (edit_menu, "Redo", "Ctrl+Shift+Z", [this] { editHistory(*this, activeTool().get(), true); });
}

void MapView::setupAssistMenu()
{
  auto assist_menu (_main_window->_menuBar->addMenu(tr("Assist")));
  connect (this, &QObject::destroyed, assist_menu, &QObject::deleteLater);

  assist_menu->addSeparator();
  assist_menu->addAction(createTextSeparator(tr("Current ADT")));
  assist_menu->addSeparator();

  ADD_ACTION_NS ( assist_menu
  , "Ensure 4 texture layers"
  , [=]
    {
      makeCurrent();
      OpenGL::context::scoped_setter const _(::gl, context());

      NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_TEXTURE);
      _world->ensureAllTilesetsADT(_camera.position);
      NOGGIT_ACTION_MGR->endAction();

    }
  );

  auto cleanup_menu (assist_menu->addMenu(tr("Clean up")));

  ADD_ACTION_NS ( cleanup_menu
  , "Clear height map"
  , [this]
                  {
                    makeCurrent();
                    OpenGL::context::scoped_setter const _ (::gl, context());
                    NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_TERRAIN);
                    _world->clearHeight(_camera.position);
                    NOGGIT_ACTION_MGR->endAction();
                  }
  );
  ADD_ACTION_NS ( cleanup_menu
  , "Remove texture duplicates"
  , [this]
                  {
                    makeCurrent();
                    OpenGL::context::scoped_setter const _ (::gl, context());
                    NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_TEXTURE);
                    _world->removeTexDuplicateOnADT(_camera.position);
                    NOGGIT_ACTION_MGR->endAction();
                  }
  );
  ADD_ACTION_NS ( cleanup_menu
  , "Clear textures"
  , [this]
                  {
                    makeCurrent();
                    OpenGL::context::scoped_setter const _ (::gl, context());
                    NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_TEXTURE);
                    _world->clearTextures(_camera.position);
                    NOGGIT_ACTION_MGR->endAction();
                  }
  );
  ADD_ACTION_NS ( cleanup_menu
  , "Clear textures + set base"
  , [this]
                  {
                    makeCurrent();
                    OpenGL::context::scoped_setter const _ (::gl, context());
                    NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_TEXTURE);
                    _world->setBaseTexture(_camera.position);
                    NOGGIT_ACTION_MGR->endAction();
                  }
  );
  ADD_ACTION_NS ( cleanup_menu
  , "Clear shadows"
  , [this]
                  {
                    makeCurrent();
                    OpenGL::context::scoped_setter const _ (::gl, context());
                    NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNK_SHADOWS);
                    _world->clear_shadows(_camera.position);
                    NOGGIT_ACTION_MGR->endAction();
                  }
  );
  ADD_ACTION_NS ( cleanup_menu
  , "Clear models"
  , [this]
                  {
                    makeCurrent();
                    OpenGL::context::scoped_setter const _ (::gl, context());
                    NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eOBJECTS_REMOVED);
                    _world->clearAllModelsOnADT(_camera.position, true);
                    NOGGIT_ACTION_MGR->endAction();
                    emit rotationChanged();
                  }
  );
  ADD_ACTION_NS ( cleanup_menu
  , "Clear duplicate models"
  , [this]
                  {
                    DESTRUCTIVE_ACTION
                      (
                        makeCurrent();
                    OpenGL::context::scoped_setter const _(::gl, context());
                    _world->delete_duplicate_model_and_wmo_instances();
                    )
                  }
  );

  auto cur_adt_export_menu(assist_menu->addMenu(tr("Export")));
  ADD_ACTION_NS ( cur_adt_export_menu
  , "Export alphamaps"
  , [this]
  {
    makeCurrent();
    OpenGL::context::scoped_setter const _(::gl, context());
    _world->exportADTAlphamap(_camera.position);
  }
  );

  ADD_ACTION_NS ( cur_adt_export_menu
  , "Export alphamaps (current texture)"
  , [this]
  {
    makeCurrent();
    OpenGL::context::scoped_setter const _(::gl, context());

    if (!!Noggit::Ui::selected_texture::get())
    {
      _world->exportADTAlphamap(_camera.position, Noggit::Ui::selected_texture::get()->get()->file_key().filepath());
    }

  }
  );

  ADD_ACTION_NS ( cur_adt_export_menu
  , "Export vertex color map"
  , [this]
                  {
                    makeCurrent();
                    OpenGL::context::scoped_setter const _(::gl, context());

                    _world->exportADTVertexColorMap(_camera.position);
                  }
  );

  // vertices can support up to 32bit but other things break at 16bit like WDL and MFBO
  //  DB/ZoneLight appears to be using -64000 and 64000
  //  DB/DungeonMapChunk seems to use -10000 for lower default.
  int constexpr MIN_HEIGHT = std::numeric_limits<short>::min(); // -32768
  int constexpr MAX_HEIGHT = std::numeric_limits<short>::max(); // 32768

  int constexpr DEFAULT_MIN_HEIGHT = -2000; // outland goes to -1200
  int constexpr DEFAULT_MAX_HEIGHT = 3000; // hyjal goes to 2000

  QDialog* heightmap_export_params = new QDialog(this);
  heightmap_export_params->setWindowFlags(Qt::Popup);
  heightmap_export_params->setWindowTitle(QObject::tr("Heightmap Exporter"));
  QVBoxLayout* heightmap_export_params_layout = new QVBoxLayout(heightmap_export_params);

  heightmap_export_params_layout->addWidget(new QLabel(QObject::tr("Import with the same values \nto keep the same coordinates."),
      heightmap_export_params));

  heightmap_export_params_layout->addWidget(new QLabel(QObject::tr("Min Height:"), heightmap_export_params));
  QDoubleSpinBox* heightmap_export_min = new QDoubleSpinBox(heightmap_export_params);
  heightmap_export_min->setRange(MIN_HEIGHT, MAX_HEIGHT);
  heightmap_export_min->setValue(DEFAULT_MIN_HEIGHT);
  heightmap_export_params_layout->addWidget(heightmap_export_min);

  heightmap_export_params_layout->addWidget(new QLabel(QObject::tr("Max Height:"), heightmap_export_params));
  QDoubleSpinBox* heightmap_export_max = new QDoubleSpinBox(heightmap_export_params);
  heightmap_export_max->setRange(MIN_HEIGHT, MAX_HEIGHT);
  heightmap_export_max->setValue(DEFAULT_MAX_HEIGHT);
  heightmap_export_params_layout->addWidget(heightmap_export_max);

  std::string const autoheights_tooltip_str = "Sets fields to this tile's min and max heights\nDefaults : Min: "
      + std::to_string(DEFAULT_MIN_HEIGHT) + ", Max: " + std::to_string(DEFAULT_MAX_HEIGHT);
  QPushButton* heightmap_export_params_auto_height = new QPushButton(QObject::tr("Auto Heights"), heightmap_export_params);
  heightmap_export_params_auto_height->setToolTip(autoheights_tooltip_str.c_str());
  heightmap_export_params_layout->addWidget(heightmap_export_params_auto_height);

  QPushButton* heightmap_export_okay = new QPushButton(QObject::tr("Okay"), heightmap_export_params);
  heightmap_export_params_layout->addWidget(heightmap_export_okay);

  connect(heightmap_export_min, qOverload<double>(&QDoubleSpinBox::valueChanged),
          [=](double value)
          {
            if (!(heightmap_export_max->value() > value))
              heightmap_export_max->setValue(value + 1.0);

          });

  connect(heightmap_export_max, qOverload<double>(&QDoubleSpinBox::valueChanged),
          [=](double value)
          {
            if (!(heightmap_export_min->value() < value))
              heightmap_export_min->setValue(value - 1.0);

          });

  connect(heightmap_export_params_auto_height, &QPushButton::clicked
      , [=]()
      {
          MapTile* tile = _world->mapIndex.getTile(_camera.position);
          if (tile)
          {
              QSignalBlocker const blocker_min(heightmap_export_min);
              QSignalBlocker const blocker_max(heightmap_export_max);

              heightmap_export_min->setValue(tile->getMinHeight());
              heightmap_export_max->setValue(tile->getMaxHeight());
          }
      });

  connect(heightmap_export_okay, &QPushButton::clicked
    ,[=]()
    {
      heightmap_export_params->accept();

    });



  ADD_ACTION_NS ( cur_adt_export_menu
  , "Export heightmap"
  , [=]
              {
                QPoint new_pos = QCursor::pos();

                heightmap_export_params->setGeometry(new_pos.x(),
                new_pos.y(),
                heightmap_export_params->width(),
                heightmap_export_params->height());

                if (heightmap_export_params->exec() == QDialog::Accepted)
                {
                  makeCurrent();
                  OpenGL::context::scoped_setter const _(::gl, context());

                  _world->exportADTHeightmap(_camera.position, heightmap_export_min->value(), heightmap_export_max->value());
                }

              }
  );

  ADD_ACTION_NS ( cur_adt_export_menu
  , "Export normalmap"
  , [this]
      {
        makeCurrent();
        OpenGL::context::scoped_setter const _(::gl, context());
        _world->exportADTNormalmap(_camera.position);
      }
  );

  auto cur_adt_import_menu(assist_menu->addMenu(tr("Import")));

  // alphamaps import
  auto const alphamap_image_format = "Required Image format :\n1024x1024 and 8bit color channel.";

  QDialog* adt_import_params = new QDialog(this);
  adt_import_params->setWindowFlags(Qt::Popup);
  adt_import_params->setWindowTitle(QObject::tr("Alphamap Importer"));
  QVBoxLayout* adt_import_params_layout = new QVBoxLayout(adt_import_params);

  adt_import_params_layout->addWidget(new QLabel(QObject::tr("Layer:"), adt_import_params));
  QSpinBox* adt_import_params_layer = new QSpinBox(adt_import_params);
  adt_import_params_layer->setRange(1, MAX_ALPHAMAPS);
  adt_import_params_layout->addWidget(adt_import_params_layer);

  QCheckBox* adt_import_params_cleanup_layers = new QCheckBox(QObject::tr("Cleanup unused chunk layers"), adt_import_params);
  adt_import_params_cleanup_layers->setToolTip(QObject::tr("Remove textures that have empty layers from chunks."));
  adt_import_params_cleanup_layers->setChecked(false);
  adt_import_params_layout->addWidget(adt_import_params_cleanup_layers);

  QPushButton* adt_import_params_okay = new QPushButton(QObject::tr("Okay"), adt_import_params);
  adt_import_params_layout->addWidget(adt_import_params_okay);

  auto const alphamap_file_info_tooltip = "\nThe image file must be placed in the map's directory in the project"
      " folder with the following naming : MAPNAME_XX_YY_layer1.png (up to layer15)."
      "\nLayer1 is the alphamap for the second texture; the base texture has no alphamap."
      "\nFor example \"C:/noggitproject/world/maps/MAPNAME/MAPNAME_29_53_layer2.png\"";
  adt_import_params_okay->setToolTip(alphamap_file_info_tooltip);

  connect(adt_import_params_okay, &QPushButton::clicked
    ,[=]()
    {
      adt_import_params->accept();

    });

  ADD_ACTION_NS ( cur_adt_import_menu
  , "Import alphamap (file)"
  , [=]
                  {
                    QPoint new_pos = QCursor::pos();

                    adt_import_params->setGeometry(new_pos.x(),
                                                   new_pos.y(),
                                                   heightmap_export_params->width(),
                                                   heightmap_export_params->height());

                    if (adt_import_params->exec() == QDialog::Accepted)
                    {
                      makeCurrent();
                      OpenGL::context::scoped_setter const _(::gl, context());

                      QString filepath = QFileDialog::getOpenFileName(
                        this,
                        tr("Open alphamap"),
                        "",
                        "PNG file (*.png);;"
                      );

                      if(!QFileInfo::exists(filepath))
                        return;

                      QImage img;
                      img.load(filepath, "PNG");

                      NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_TEXTURE);
                      _world->importADTAlphamap(_camera.position, img, adt_import_params_layer->value(), adt_import_params_cleanup_layers->isChecked());
                      NOGGIT_ACTION_MGR->endAction();
                    }

                  }
  );

  ADD_ACTION_NS ( cur_adt_import_menu
  , "Import alphamaps"
  , [=]
    {

        makeCurrent();
        OpenGL::context::scoped_setter const _(::gl, context());

        NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_TEXTURE);
        _world->importADTAlphamap(_camera.position, adt_import_params_cleanup_layers->isChecked());
        NOGGIT_ACTION_MGR->endAction();
    }
  );

  auto const heightmap_image_format = "Required Image format :\n257x257 or 256x256(tiled edges)\nand 16bit per color channel.";

  auto const heightmap_file_info_tooltip = "Requires a .png image of 257x257, or 256x256 in Tiled Edges mode.(Otherwise it will be stretched)"
      "\nThe image file must be placed in the map's directory in the project folder with the following naming : MAPNAME_XX_YY_height.png."
      "\nFor example \"C:/noggitproject/world/maps/MAPNAME/MAPNAME_29_53_height.png\"";

  auto const tiled_edges_tooltip_str = "Tiled edge uses a 256x256 image instead 257."
      "\nTiled image imports encroach on edge vertices on neighboring tiles to avoid duplicate edges. ";

  /*auto const multiplier_tooltip_str = "Multiplies pixel values by this to obtain the final position."
      "\n For example a pixel grayscale of 40%(0.4%) with a multiplier of 100 means this vertex's height will be 0.4*100 = 40.";
*/

  // heightmaps
  QDialog* adt_import_height_params = new QDialog(this);
  adt_import_height_params->setWindowFlags(Qt::Popup);
  adt_import_height_params->setWindowTitle(QObject::tr("Heightmap Importer"));
  QVBoxLayout* adt_import_height_params_layout = new QVBoxLayout(adt_import_height_params);

  adt_import_height_params_layout->addWidget(new QLabel(heightmap_image_format, adt_import_height_params));

  adt_import_height_params_layout->addWidget(new QLabel(QObject::tr("Min Height:"), adt_import_height_params));
  QDoubleSpinBox* heightmap_import_min = new QDoubleSpinBox(adt_import_height_params);
  heightmap_import_min->setRange(MIN_HEIGHT, MAX_HEIGHT);
  heightmap_import_min->setValue(DEFAULT_MIN_HEIGHT);
  adt_import_height_params_layout->addWidget(heightmap_import_min);

  adt_import_height_params_layout->addWidget(new QLabel(QObject::tr("Max Height:"), adt_import_height_params));
  QDoubleSpinBox* heightmap_import_max = new QDoubleSpinBox(adt_import_height_params);
  heightmap_import_max->setRange(MIN_HEIGHT, MAX_HEIGHT);
  heightmap_import_max->setValue(DEFAULT_MAX_HEIGHT);
  adt_import_height_params_layout->addWidget(heightmap_import_max);

  QPushButton* adt_import_height_params_auto_height = new QPushButton(QObject::tr("Auto Heights"), adt_import_height_params);
  adt_import_height_params_auto_height->setToolTip(autoheights_tooltip_str.c_str());
  adt_import_height_params_layout->addWidget(adt_import_height_params_auto_height);

  adt_import_height_params_layout->addWidget(new QLabel(QObject::tr("Mode:"), adt_import_height_params));
  QComboBox* adt_import_height_params_mode = new QComboBox(adt_import_height_params);
  adt_import_height_params_layout->addWidget(adt_import_height_params_mode);
  adt_import_height_params_mode->addItems({QObject::tr("Set"), QObject::tr("Add"), QObject::tr("Subtract"), QObject::tr("Multiply") });

  QCheckBox* adt_import_height_tiled_edges = new QCheckBox(QObject::tr("Tiled Edges"), adt_import_height_params);
  adt_import_height_tiled_edges->setToolTip(tiled_edges_tooltip_str);
  adt_import_height_params_layout->addWidget(adt_import_height_tiled_edges);

  QPushButton* adt_import_height_params_okay = new QPushButton(QObject::tr("Okay"), adt_import_height_params);
  adt_import_height_params_layout->addWidget(adt_import_height_params_okay);
  adt_import_height_params_okay->setToolTip(heightmap_file_info_tooltip);

  connect(adt_import_height_params_auto_height, &QPushButton::clicked
    , [=]()
    {
      MapTile* tile = _world->mapIndex.getTile(_camera.position);
      if (tile)
      {
        heightmap_import_min->setValue(tile->getMinHeight());
        heightmap_import_max->setValue(tile->getMaxHeight());
      }
    });

  connect(adt_import_height_params_okay, &QPushButton::clicked
    ,[=]()
          {
            adt_import_height_params->accept();

          });

  ADD_ACTION_NS ( cur_adt_import_menu
  , "Import heightmap (file)"
  , [=]
      {
        if (adt_import_height_params->exec() == QDialog::Accepted)
        {
          makeCurrent();
          OpenGL::context::scoped_setter const _(::gl, context());

          QString filepath = QFileDialog::getOpenFileName(
            this,
            tr("Open heightmap (257x257)"),
            "",
            "PNG file (*.png);;"
          );

          if(!QFileInfo::exists(filepath))
            return;

          QImage img;
          img.load(filepath, "PNG");

          NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_TERRAIN);
          _world->importADTHeightmap(_camera.position, img, heightmap_import_min->value(), heightmap_import_max->value(),
                                     adt_import_height_params_mode->currentIndex(), adt_import_height_tiled_edges->isChecked());
          NOGGIT_ACTION_MGR->endAction();
        }
      }
  );

  ADD_ACTION_NS ( cur_adt_import_menu
  , "Import heightmap"
  , [=]
      {
        if (adt_import_height_params->exec() == QDialog::Accepted)
        {
          makeCurrent();
          OpenGL::context::scoped_setter const _(::gl, context());

          NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_TERRAIN);
          _world->importADTHeightmap(_camera.position, heightmap_import_min->value(), heightmap_import_max->value(),
                                     adt_import_height_params_mode->currentIndex(), adt_import_height_tiled_edges->isChecked());
          NOGGIT_ACTION_MGR->endAction();
        }
      }
  );

  // Watermap
  QDialog* adt_import_water_params = new QDialog(this);
  adt_import_water_params->setWindowFlags(Qt::Popup);
  adt_import_water_params->setWindowTitle(QObject::tr("Watermap Importer"));
  QVBoxLayout* adt_import_water_params_layout = new QVBoxLayout(adt_import_water_params);

  // MIN MAX
  adt_import_water_params_layout->addWidget(new QLabel(QObject::tr("Min Height:"), adt_import_water_params));
  QDoubleSpinBox* watermap_import_min = new QDoubleSpinBox(adt_import_water_params);
  watermap_import_min->setRange(MIN_HEIGHT, MAX_HEIGHT);
  watermap_import_min->setValue(MIN_HEIGHT);
  adt_import_water_params_layout->addWidget(watermap_import_min);

  adt_import_water_params_layout->addWidget(new QLabel(QObject::tr("Max Height:"), adt_import_water_params));
  QDoubleSpinBox* watermap_import_max = new QDoubleSpinBox(adt_import_water_params);
  watermap_import_max->setRange(MIN_HEIGHT, MAX_HEIGHT);
  watermap_import_max->setValue(MAX_HEIGHT);
  adt_import_water_params_layout->addWidget(watermap_import_max);

  adt_import_water_params_layout->addWidget(new QLabel(QObject::tr("Mode:"), adt_import_water_params));
  QComboBox* adt_import_water_params_mode = new QComboBox(adt_import_water_params);
  adt_import_water_params_layout->addWidget(adt_import_water_params_mode);
  adt_import_water_params_mode->addItems({ QObject::tr("Set"), QObject::tr("Add"), QObject::tr("Subtract"), QObject::tr("Multiply") });

  QCheckBox* adt_import_water_tiled_edges = new QCheckBox(QObject::tr("Tiled Edges"), adt_import_water_params);
  adt_import_water_params_layout->addWidget(adt_import_water_tiled_edges);

  QPushButton* adt_import_water_params_okay = new QPushButton(QObject::tr("Okay"), adt_import_water_params);
  adt_import_water_params_layout->addWidget(adt_import_water_params_okay);

  connect(adt_import_water_params_okay, &QPushButton::clicked
      , [=]()
      {
          adt_import_water_params->accept();

      });

  ADD_ACTION_NS(cur_adt_import_menu
      , "Import watermap (file)"
      , [=]
      {
          if (adt_import_water_params->exec() == QDialog::Accepted)
          {
              makeCurrent();
              OpenGL::context::scoped_setter const _(::gl, context());

              QString filepath = QFileDialog::getOpenFileName(
                  this,
                  tr("Open watermap (257x257)"),
                  "",
                  "PNG file (*.png);;"
              );

              if (!QFileInfo::exists(filepath))
                  return;

              QImage img;
              img.load(filepath, "PNG");

              NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_WATER);
              _world->importADTWatermap(_camera.position, img, watermap_import_min->value(), watermap_import_max->value(),
                  adt_import_water_params_mode->currentIndex(), adt_import_water_tiled_edges->isChecked());
              NOGGIT_ACTION_MGR->endAction();
          }
      }
  );

  // Vertex Colors
  QDialog* adt_import_vcol_params = new QDialog(this);
  adt_import_vcol_params->setWindowFlags(Qt::Popup);
  adt_import_vcol_params->setWindowTitle(QObject::tr("Vertex Color Map Importer"));
  QVBoxLayout* adt_import_vcol_params_layout = new QVBoxLayout(adt_import_vcol_params);

  adt_import_vcol_params_layout->addWidget(new QLabel(QObject::tr("Mode:"), adt_import_vcol_params));
  QComboBox* adt_import_vcol_params_mode = new QComboBox(adt_import_vcol_params);
  adt_import_vcol_params_layout->addWidget(adt_import_vcol_params_mode);
  adt_import_vcol_params_mode->addItems({QObject::tr("Set"), QObject::tr("Add"), QObject::tr("Subtract"), QObject::tr("Multiply")});

  QCheckBox* adt_import_vcol_params_mode_tiled_edges = new QCheckBox(QObject::tr("Tiled Edges"), adt_import_vcol_params);
  adt_import_vcol_params_layout->addWidget(adt_import_vcol_params_mode_tiled_edges);

  QPushButton* adt_import_vcol_params_okay = new QPushButton(QObject::tr("Okay"), adt_import_vcol_params);
  adt_import_vcol_params_layout->addWidget(adt_import_vcol_params_okay);

  connect(adt_import_vcol_params_okay, &QPushButton::clicked
    ,[=]()
          {
            adt_import_vcol_params->accept();

          });


  ADD_ACTION_NS ( cur_adt_import_menu
  , "Import vertex color map (file)"
  , [=]
    {
      if (adt_import_vcol_params->exec() == QDialog::Accepted)
      {
        makeCurrent();
        OpenGL::context::scoped_setter const _(::gl, context());

        QString filepath = QFileDialog::getOpenFileName(
          this,
          tr("Open vertex color map (257x257)"),
          "",
          "PNG file (*.png);;"
        );

        if(!QFileInfo::exists(filepath))
          return;

        QImage img;
        img.load(filepath, "PNG");

        NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_VERTEX_COLOR);
        _world->importADTVertexColorMap(_camera.position, img, adt_import_vcol_params_mode->currentIndex(), adt_import_vcol_params_mode_tiled_edges->isChecked());
        NOGGIT_ACTION_MGR->endAction();
      }
    }
  );

  ADD_ACTION_NS ( cur_adt_import_menu
  , "Import vertex color map"
  , [=]
      {
        if (adt_import_vcol_params->exec() == QDialog::Accepted)
        {
          makeCurrent();
          OpenGL::context::scoped_setter const _(::gl, context());

          NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_VERTEX_COLOR);
          _world->importADTVertexColorMap(_camera.position, adt_import_vcol_params_mode->currentIndex(), adt_import_vcol_params_mode_tiled_edges->isChecked());
          NOGGIT_ACTION_MGR->endAction();
        }
      }
  );


  assist_menu->addSeparator();
  assist_menu->addAction(createTextSeparator(tr("Loaded ADTs")));
  assist_menu->addSeparator();
  ADD_ACTION_NS ( assist_menu
  , "Fix terrain gaps between chunks"
  , [this]
      {
        makeCurrent();
        OpenGL::context::scoped_setter const _ (::gl, context());
        NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_TERRAIN);
        _world->fixAllGaps();
        NOGGIT_ACTION_MGR->endAction();
      }
  );

  ADD_ACTION_NS(assist_menu
      , "Cleanup empty texture chunks"
      , [this]
      {
          makeCurrent();
          OpenGL::context::scoped_setter const _(::gl, context());
          NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_TEXTURE);
          _world->CleanupEmptyTexturesChunks();
          NOGGIT_ACTION_MGR->endAction();
      }
  );

  ADD_ACTION_NS(assist_menu
      , "Clear textures"
      , [this]
      {
          makeCurrent();
          OpenGL::context::scoped_setter const _(::gl, context());
          NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_TEXTURE);
          _world->clearTexturesLoaded();
          NOGGIT_ACTION_MGR->endAction();
      }
  );

  assist_menu->addSeparator();
  assist_menu->addAction(createTextSeparator(tr("Global")));
  assist_menu->addSeparator();
  ADD_ACTION_NS ( assist_menu
  , "Convert Map to 8bits alphamaps"
  , [this]
    {
      DESTRUCTIVE_ACTION
      (
        makeCurrent();
        OpenGL::context::scoped_setter const _ (::gl, context());
        if (_world->mapIndex.hasBigAlpha())
        {
            QMessageBox::information(this
                , QObject::tr("Noggit")
                , QObject::tr("Map is already Big Alpha.")
                , QMessageBox::Ok
            );
        }
        else
        {
            QProgressDialog progress_dialog("Converting Alpha format...", "", 0, _world->mapIndex.getNumExistingTiles(), this);
            progress_dialog.setWindowModality(Qt::WindowModal);
            _world->convert_alphamap(&progress_dialog, true);
        }
      )
    }
  );

  ADD_ACTION_NS ( assist_menu
  , "Convert Map to 4bits alphamaps (old format)"
  , [this]
    {
      DESTRUCTIVE_ACTION
      (
        makeCurrent();
        OpenGL::context::scoped_setter const _(::gl, context());
        if (!_world->mapIndex.hasBigAlpha())
        {
            QMessageBox::information(this
                , QObject::tr("Noggit")
                , QObject::tr("Map is already Old Alpha.")
                , QMessageBox::Ok
            );
        }
        else
        {
            QProgressDialog progress_dialog("Converting Alpha format...", "", 0, _world->mapIndex.getNumExistingTiles(), this);
            _world->convert_alphamap(&progress_dialog, false);
        }
      )
    }
  );


  ADD_ACTION_NS ( assist_menu
  , "Ensure 4 texture layers"
  , [=]
      {
        DESTRUCTIVE_ACTION
        (
          makeCurrent();
          OpenGL::context::scoped_setter const _(::gl, context());
          _world->ensureAllTilesetsAllADTs();
        )

      }
  );

  ADD_ACTION_NS ( assist_menu
  , "Clear textures"
  , [this]
      {
        DESTRUCTIVE_ACTION
        (
          makeCurrent();
          OpenGL::context::scoped_setter const _(::gl, context());
          _world->clearTexturesGlobal();
        )
      }
  );

  auto all_adts_export_menu(assist_menu->addMenu(tr("Export")));

  ADD_ACTION_NS ( all_adts_export_menu
  , "Export alphamaps"
  , [this]
    {
      DESTRUCTIVE_ACTION
      (
        makeCurrent();
        OpenGL::context::scoped_setter const _(::gl, context());
        _world->exportAllADTsAlphamap();
      )
    }
  );

  ADD_ACTION_NS ( all_adts_export_menu
  , "Export alphamaps (current texture)"
  , [this]
  {
    DESTRUCTIVE_ACTION
    (
      makeCurrent();
      OpenGL::context::scoped_setter const _(::gl, context());

      if (!!Noggit::Ui::selected_texture::get())
      {
        _world->exportAllADTsAlphamap(Noggit::Ui::selected_texture::get()->get()->file_key().filepath());
      }
    )
  }
  );

  ADD_ACTION_NS ( all_adts_export_menu
  , "Export heightmap"
  , [this]
    {
      DESTRUCTIVE_ACTION
      (
        makeCurrent();
        OpenGL::context::scoped_setter const _(::gl, context());

        _world->exportAllADTsHeightmap();
      )
    }
  );

  ADD_ACTION_NS ( all_adts_export_menu
  , "Export vertex color map"
  , [this]
    {
      DESTRUCTIVE_ACTION
      (
        makeCurrent();
        OpenGL::context::scoped_setter const _(::gl, context());

        _world->exportAllADTsVertexColorMap();
      )
    }
  );

  auto all_adts_import_menu(assist_menu->addMenu(tr("Import")));

  ADD_ACTION_NS ( all_adts_import_menu
  , "Import alphamaps"
  , [this]
  {
    DESTRUCTIVE_ACTION
    (
        makeCurrent();
        OpenGL::context::scoped_setter const _(::gl, context());
        unsigned int num_tiles = _world->mapIndex.getNumExistingTiles();
        QProgressDialog progress_dialog("Importing Alphamaps...", "Cancel", 0, num_tiles, this);
        progress_dialog.setWindowModality(Qt::WindowModal);
        // if (num_tiles > 30)
          NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_TEXTURE);

        setUpdatesEnabled(false);
        QSignalBlocker blocker(this);
        {
          Log << "Benchmark : Importing alphamaps for " << num_tiles << " tiles." << std::endl;
          QElapsedTimer timer;
          timer.start();
          _world->importAllADTsAlphamaps(&progress_dialog);

          qint64 elapsedMs = timer.elapsed();
          Log << "Alphamaps import finished in " << (elapsedMs * 1000) << "seconds." << std::endl;
        }

        setUpdatesEnabled(true);

        // if (num_tiles > 30)
          NOGGIT_ACTION_MGR->endAction();
    )
  }
  );
  ADD_ACTION_NS ( all_adts_import_menu
  , "Import heightmaps"
  , [=]
    {
      if (adt_import_height_params->exec() == QDialog::Accepted)
      {
        DESTRUCTIVE_ACTION
        (
            makeCurrent();
            OpenGL::context::scoped_setter const _(::gl, context());
            unsigned int num_tiles = _world->mapIndex.getNumExistingTiles();
            QProgressDialog progress_dialog("Importing Heightmaps...", "Cancel", 0, num_tiles, this);
            progress_dialog.setWindowModality(Qt::WindowModal);

            if (num_tiles > 30)
              NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_TERRAIN);

            // block paint event triggered by progress bar
            setUpdatesEnabled(false);
            QSignalBlocker blocker(this);
            _world->importAllADTsHeightmaps(&progress_dialog, heightmap_import_min->value(), heightmap_import_max->value(), 
                adt_import_height_params_mode->currentIndex(), adt_import_height_tiled_edges->isChecked());
            setUpdatesEnabled(true);

            if (num_tiles > 30)
              NOGGIT_ACTION_MGR->endAction();
        )
      }
    }
  );

  ADD_ACTION_NS ( all_adts_import_menu
  , "Import vertex color maps"
  , [=]
  {
    if (adt_import_vcol_params->exec() == QDialog::Accepted)
    {
      DESTRUCTIVE_ACTION
      (
          makeCurrent();
          OpenGL::context::scoped_setter const _(::gl, context());
          NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eCHUNKS_VERTEX_COLOR);
          QSignalBlocker blocker(this);
          _world->importAllADTVertexColorMaps(adt_import_vcol_params_mode->currentIndex(), adt_import_vcol_params_mode_tiled_edges->isChecked());
          NOGGIT_ACTION_MGR->endAction();
      )

    }
  }
  );

  auto debug_menu(assist_menu->addMenu(tr("Debug")));

  ADD_ACTION_NS ( debug_menu
  , "Load all tiles"
  , [=]
  {
    makeCurrent();
    OpenGL::context::scoped_setter const _(::gl, context());
    _unload_tiles = false;
    _world->loadAllTiles(_camera.position);
  }
  );

}

void MapView::setupViewMenu()
{
  auto view_menu (_main_window->_menuBar->addMenu(tr("View")));
  connect (this, &QObject::destroyed, view_menu, &QObject::deleteLater);

  view_menu->addSeparator();
  view_menu->addAction(createTextSeparator(tr("Drawing")));
  view_menu->addSeparator();
  ADD_TOGGLE (view_menu, "Doodads",     Qt::Key_F1, _draw_models);
  ADD_TOGGLE (view_menu, "WMO doodads", Qt::Key_F2, _draw_wmo_doodads);
  ADD_TOGGLE (view_menu, "Terrain",     Qt::Key_F3, _draw_terrain);
  ADD_TOGGLE (view_menu, "Water",       Qt::Key_F4, _draw_water);
  auto* opticsMenu = view_menu->addMenu(tr("Water optics"));
  auto* opticsGroup = new QActionGroup(opticsMenu);
  QStringList const opticsLabels{tr("Basic"), tr("Refraction"), tr("Reflection"), tr("Reflection and refraction")};
  for (int mode = 0; mode < opticsLabels.size(); ++mode)
  {
    auto* action = opticsMenu->addAction(opticsLabels[mode]);
    opticsGroup->addAction(action);
    action->setCheckable(true);
    action->setChecked(_water_optics == mode);
    connect(action, &QAction::triggered, this, [this, mode]
    {
      _water_optics = mode;
      if (_persist_preview_settings)
        RenderPreviewSettings::saveWaterOptics(*_settings, mode);
      update();
    });
  }
  ADD_TOGGLE (view_menu, "WMOs",        Qt::Key_F6, _draw_wmo);

  ADD_TOGGLE_POST (view_menu, "Lines", Qt::Key_F7, _draw_lines,
                   [=]
                   {
                     _world->renderer()->getTerrainParamsUniformBlock()->draw_lines = _draw_lines.get();
                     _world->renderer()->markTerrainParamsUniformBlockDirty();
                   });

  ADD_TOGGLE_POST (view_menu, "Contours", Qt::Key_F9, _draw_contour,
                   [=]
                   {
                     _world->renderer()->getTerrainParamsUniformBlock()->draw_terrain_height_contour = _draw_contour.get();
                     _world->renderer()->markTerrainParamsUniformBlockDirty();
                   });

  ADD_TOGGLE_POST (view_menu, "Wireframe", Qt::Key_F10, _draw_wireframe,
                   [=]
                   {
                     _world->renderer()->getTerrainParamsUniformBlock()->draw_wireframe = _draw_wireframe.get();
                     _world->renderer()->markTerrainParamsUniformBlockDirty();
                   });

  if (usesRetailMapWorkflow())
  {
    auto previewMenu = view_menu->addMenu(tr("Model preview"));
    auto addPreviewChoices = [this, previewMenu](QString const& title, QString const& key,
                                                QStringList const& labels, int defaultValue)
    {
      auto menu = previewMenu->addMenu(title);
      for (int i = 0; i < labels.size(); ++i)
      {
        auto action = menu->addAction(labels[i]);
        action->setCheckable(true);
        connect(action, &QAction::triggered, this, [this, key, i]
        {
          _settings->setValue(key, i);
          if (key == "retail/model_preview_animation")
            _draw_model_animations.set(true);
          update();
        });
        connect(menu, &QMenu::aboutToShow, action, [this, action, key, i, defaultValue]
        {
          action->setChecked(_settings->value(key, defaultValue).toInt() == i);
        });
      }
    };
    addPreviewChoices(tr("Quality"), "retail/model_preview_quality",
        {tr("Low — layout"), tr("Medium — editing"), tr("High — review"), tr("Ultra — full detail")}, 3);
    addPreviewChoices(tr("Model geometry (LOD)"), "retail/model_preview_lod",
        {tr("From quality preset"), tr("Highest"), tr("Reduced"), tr("Lowest available")}, 0);
    addPreviewChoices(tr("Animation playback"), "retail/model_preview_animation",
        {tr("Running"), tr("Paused — hold current pose"), tr("Off — static pose")}, 0);
    addPreviewChoices(tr("Surface decals (identified)"), "retail/model_preview_decals",
        {tr("Full"), tr("Reduced texture detail"), tr("Hidden")}, 0);
    auto pauseModels = previewMenu->addAction(tr("Pause / resume model animations"));
    pauseModels->setShortcut(Qt::Key_F11);
    connect(pauseModels, &QAction::triggered, this, [this]
    {
      int const mode = _settings->value("retail/model_preview_animation", 0).toInt();
      _settings->setValue("retail/model_preview_animation", mode == 0 ? 1 : 0);
      _draw_model_animations.set(true);
      update();
    });
  }
  else
  {
    ADD_TOGGLE (view_menu, "Toggle Animation", Qt::Key_F11, _draw_model_animations);
  }
  ADD_TOGGLE (view_menu, "Draw fog", Qt::Key_F12, _draw_fog);

  ADD_TOGGLE_POST (view_menu, "Hole lines", Qt::SHIFT | Qt::Key_F1, _draw_hole_lines,
                   [=]
                   {
                     _world->renderer()->getTerrainParamsUniformBlock()->draw_hole_lines = _draw_hole_lines.get();
                     _world->renderer()->markTerrainParamsUniformBlockDirty();
                   });

  ADD_TOGGLE_POST(view_menu, "Climb", Qt::SHIFT | Qt::Key_F2, _draw_climb,
                  [=]
                  {
                      _world->renderer()->getTerrainParamsUniformBlock()->draw_impassible_climb = _draw_climb.get();
                      _world->renderer()->markTerrainParamsUniformBlockDirty();
                  });

  ADD_TOGGLE_POST(view_menu, "Vertex Color", Qt::SHIFT | Qt::Key_F3, _draw_vertex_color,
      [=]
      {
          _world->renderer()->getTerrainParamsUniformBlock()->draw_vertex_color = _draw_vertex_color.get();
          _world->renderer()->markTerrainParamsUniformBlockDirty();
      });

  ADD_TOGGLE(view_menu, "Baked Shadows (MCSH)", Qt::SHIFT | Qt::Key_F4, _draw_baked_shadows);
  ADD_TOGGLE_NS(view_menu, "Dynamic Shadows", _draw_dynamic_shadows);
  connect(&_draw_baked_shadows, &Noggit::BoolToggleProperty::changed, this, [this](bool enabled)
  {
    _world->renderer()->getTerrainParamsUniformBlock()->draw_shadows = enabled;
    _world->renderer()->markTerrainParamsUniformBlockDirty();
    if (_persist_preview_settings)
      RenderPreviewSettings::saveBakedShadows(*_settings, enabled);
    update();
  });
  connect(&_draw_dynamic_shadows, &Noggit::BoolToggleProperty::changed, this, [this](bool enabled)
  {
    if (_persist_preview_settings)
      RenderPreviewSettings::saveDynamicShadows(*_settings, enabled);
    update();
  });

  ADD_TOGGLE (view_menu, "Hidden texture layers (>8)", Qt::SHIFT | Qt::Key_F5, _draw_layer_overflow);

  ADD_TOGGLE_NS (view_menu, "Flight Bounds", _draw_mfbo);

  ADD_TOGGLE_NS (view_menu, "Models with box", _draw_models_with_box);
  //! \todo space+h in object mode
  ADD_TOGGLE_NS (view_menu, "Hidden models", _draw_hidden_models);

  ADD_TOGGLE_NS(view_menu, "Draw Sky", _draw_sky);
  ADD_TOGGLE_NS(view_menu, "Draw Skybox", _draw_skybox);

  auto debug_menu (view_menu->addMenu(tr("Debug")));
  ADD_TOGGLE_NS (debug_menu, "Occlusion boxes", _draw_occlusion_boxes);

  view_menu->addSeparator();
  view_menu->addAction(createTextSeparator(tr("Tools")));
  view_menu->addSeparator();

  ADD_TOGGLE (view_menu, "Show Node Editor", "Shift+N", _show_node_editor);

  // ADD_TOGGLE_NS(view_menu, "Game View", _game_mode_camera);

  view_menu->addSeparator();
  view_menu->addAction(createTextSeparator(tr("Minimap")));
  view_menu->addSeparator();

  ADD_TOGGLE (view_menu, "Show", Qt::Key_M, _show_minimap_window);


  ADD_TOGGLE_NS(view_menu, "Show ADT borders", _show_minimap_borders);

  ADD_TOGGLE_NS(view_menu, "Show light zones", _show_minimap_skies);

  view_menu->addSeparator();
  view_menu->addAction(createTextSeparator(tr("Windows")));
  view_menu->addSeparator();

  auto hide_widgets = [=]
  {

    QWidget *widget_list[] =
      {
        _detail_infos_dock,
        _keybindings,
        _minimap_dock,
        _asset_browser_dock,
        _overlay_widget,
        _tool_panel_dock

      };

    if (_main_window->displayed_widgets.empty())
    {
      for (auto widget : widget_list)
        if (widget->isVisible())
        {
          _main_window->displayed_widgets.emplace(widget);
          widget->hide();
        }

    }
    else
    {
      for (auto widget : _main_window->displayed_widgets)
        widget->show();

      _main_window->displayed_widgets.clear();
    }


    _main_window->statusBar()->setVisible(ui_hidden);
    _toolbar->setVisible(ui_hidden);
    _view_toolbar->setVisible(ui_hidden);

    ui_hidden = !ui_hidden;

    setToolPropertyWidgetVisibility(terrainMode);

  };

  ADD_ACTION(view_menu, "Toggle UI", Qt::Key_Tab, hide_widgets);

  ADD_TOGGLE (view_menu, "Detail infos", Qt::Key_F8, _show_detail_info_window);

  addHotkey( Qt::Key_H
    , MOD_none
    , [this] { activeTool()->onHotkeyPress("toggleTexturePalette"_hash); }
    , [this] { return activeTool()->hotkeyCondition("toggleTexturePalette"_hash); }
  );

  if (qEnvironmentVariableIntValue("NOGGIT_TERRAIN_DEBUG") > 0)
  {
    auto* diagnostic = view_menu->addAction(tr("Cycle terrain lighting diagnostics"));
    diagnostic->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F9));
    connect(diagnostic, &QAction::triggered, this, [this] {
      int const current = qEnvironmentVariableIntValue("NOGGIT_TERRAIN_DEBUG");
      int const next = current >= 25 && current < 30 ? current + 1 : 25;
      qputenv("NOGGIT_TERRAIN_DEBUG", QByteArray::number(next));
      LogDebug << "[Terrain diagnostic] Stage " << next << std::endl;
      update();
    });
  }

  ADD_ACTION (view_menu, "Increase time speed", Qt::Key_N, [this] { mTimespeed += 90.0f; });
  ADD_ACTION (view_menu, "Decrease time speed", Qt::Key_B, [this] { mTimespeed = std::max (0.0f, mTimespeed - 90.0f); });
  ADD_ACTION (view_menu, "Pause time", Qt::Key_J, [this] { mTimespeed = 0.0f; });
  ADD_ACTION (view_menu, "Invert mouse", "I", [this] { mousedir *= -1.f; });
  ADD_ACTION (view_menu, "Decrease camera speed", Qt::Key_O, [this] { _camera.move_speed *= 0.5f; });
  ADD_ACTION (view_menu, "Increase camera speed", Qt::Key_P, [this] { _camera.move_speed *= 2.0f; });
  ADD_ACTION ( view_menu
  , "Turn camera around 180°"
  , "Shift+R"
  , [this]
               {
                 _camera.add_to_yaw(math::degrees(180.f));
                 _camera_moved_since_last_draw = true;
               }
  );

  ADD_ACTION ( view_menu
  , "Toggle tile mode"
  , Qt::Key_U
  , [this]
               {
                 if (NOGGIT_CUR_ACTION)
                   return;

                 if (_display_mode == display_mode::in_2D)
                 {
                   _display_mode = display_mode::in_3D;
                   set_editing_mode (saveterrainMode);
                 }
                 else
                 {
                   _display_mode = display_mode::in_2D;
                   saveterrainMode = terrainMode;
                   set_editing_mode (editing_mode::paint);
                 }
               }
  );

  view_menu->addSeparator();
  view_menu->addAction(createTextSeparator(tr("Camera Modes")));
  view_menu->addSeparator();

  /* // TODO, doesn't work for some reason.
  ADD_TOGGLE_NS(view_menu, "Debug cam", _debug_cam_mode);
  connect(&_debug_cam_mode, &Noggit::BoolToggleProperty::changed
      , [this]
      {
          _debug_cam = Noggit::Camera(_camera.position, _camera.yaw(), _camera.pitch());
      }
  );

  ADD_ACTION_NS(view_menu
      , "Go to debug camera"
      , [this]
      {
          _camera = Noggit::Camera(_debug_cam.position, _debug_cam.yaw(), _debug_cam.pitch());
      }
  );*/

  ADD_TOGGLE_NS(view_menu, "FPS camera", _fps_mode);
  connect(&_fps_mode, &Noggit::BoolToggleProperty::changed
    , [this]
    {
      setCameraDirty();
      auto ground_pos = getWorld()->get_ground_height(getCamera()->position);
      getCamera()->position.y = ground_pos.y + 2;
    }
  );

  ADD_TOGGLE_NS(view_menu, "Camera Collision", _camera_collision);

}

void MapView::setupToolsMenu()
{
    auto menu(_main_window->_menuBar->addMenu(tr("Tools")));
    connect(this, &QObject::destroyed, menu, &QObject::deleteLater);

    for (auto&& tool : _tools)
    {
        tool->registerMenuItems(menu);
    }
    auto* scripts = static_cast<Noggit::ScriptingTool*>(_tools[static_cast<int>(editing_mode::scripting)].get());
    Noggit::Mapping::addMenu(*this, *menu, scripts->panel(), [this] {
      auto* minimap = static_cast<Noggit::MinimapTool*>(_tools[static_cast<int>(editing_mode::minimap)].get());
      return _gl_initialized && !_uid_fix_pending && !_uid_fix_failed && !minimap->isExportActive()
             && _display_mode == display_mode::in_3D;
    }, [this](QStringList& objectWarnings) {
      if (!save(save_mode::changed, false, &objectWarnings)) return false;
      emit saved();
      return true;
    });
}

void MapView::setupHelpMenu()
{
  auto help_menu (_main_window->_menuBar->addMenu(tr("Help")));
  connect (this, &QObject::destroyed, help_menu, &QObject::deleteLater);

  ADD_TOGGLE (help_menu, "Key Bindings", "Ctrl+F1", _show_keybindings_window);

#if defined(_WIN32) || defined(WIN32)
  ADD_ACTION_NS ( help_menu
                , "WoW Modding Discord"
                , []
                  {
                    ShellExecute ( nullptr
                                 , "open"
                                 , "https://discord.gg/Dnrztg7dCZ"
                                 , nullptr
                                 , nullptr
                                 , SW_SHOWNORMAL
                                 );
                  }
                );
  ADD_ACTION_NS ( help_menu
                , "Noggit Red Repository"
                , []
                  {
                    ShellExecute ( nullptr
                                 , "open"
                                 , "https://gitlab.com/prophecy-rp/noggit-red/"
                                 , nullptr
                                 , nullptr
                                 , SW_SHOWNORMAL
                                 );
                  }
                );

  ADD_ACTION_NS ( help_menu
                , "Noggit Red Discord"
                , []
                  {
                    ShellExecute ( nullptr
                                 , "open"
                                 , "https://discord.gg/Tk2TpN8CaF"
                                 , nullptr
                                 , nullptr
                                 , SW_SHOWNORMAL
                                 );
                  }
                );
#endif

}

void MapView::setupClientMenu()
{
  // can add this to main menu instead in NoggitWindow()

  auto client_menu(_main_window->_menuBar->addMenu(tr("Client")));
  connect(this, &QObject::destroyed, client_menu, &QObject::deleteLater); // to remove from main menu

  // ADD_ACTION_NS(client_menu, "Start Client",  [this] { _main_window->startWowClient(); });
  auto start_client_action(client_menu->addAction(QObject::tr("Start Client")));
  connect(start_client_action, &QAction::triggered, [this] { _main_window->startWowClient(); });

  // ADD_ACTION_NS(client_menu, "Patch Client", [this] { _main_window->patchWowClient(); });
  auto pack_client_action(client_menu->addAction(QObject::tr("Patch Client")));
  pack_client_action->setToolTip(QObject::tr("Save content of project folder as MPQ patch in the client."));
  connect(pack_client_action, &QAction::triggered, [this] { _main_window->patchWowClient(); });

}

void MapView::setupHotkeys()
{

  addHotkey ( Qt::Key_F1
    , MOD_shift
    , [this]
              {
                // This diagnostic view temporarily hides shadows without changing user preferences.
                QScopedValueRollback<bool> const temporaryView(_persist_preview_settings, false);
                if (alloff)
                {
                  alloff_models = _draw_models.get();
                  alloff_doodads = _draw_wmo_doodads.get();
                  alloff_contour = _draw_contour.get();
                  alloff_climb = _draw_climb.get();
                  alloff_vertex_color = _draw_vertex_color.get();
                  alloff_baked_shadows = _draw_baked_shadows.get();
                  alloff_dynamic_shadows = _draw_dynamic_shadows.get();
                  alloff_wmo = _draw_wmo.get();
                  alloff_fog = _draw_fog.get();
                  alloff_terrain = _draw_terrain.get();

                  _draw_models.set (false);
                  _draw_wmo_doodads.set (false);
                  _draw_contour.set (true);
                  _draw_climb.set (false);
                  _draw_vertex_color.set(true);
                  _draw_baked_shadows.set(false);
                  _draw_dynamic_shadows.set(false);
                  _draw_wmo.set (false);
                  _draw_terrain.set (true);
                  _draw_fog.set (false);
                }
                else
                {
                  _draw_models.set (alloff_models);
                  _draw_wmo_doodads.set (alloff_doodads);
                  _draw_contour.set (alloff_contour);
                  _draw_climb.set(alloff_climb);
                  _draw_vertex_color.set(alloff_vertex_color);
                  _draw_baked_shadows.set(alloff_baked_shadows);
                  _draw_dynamic_shadows.set(alloff_dynamic_shadows);
                  _draw_wmo.set (alloff_wmo);
                  _draw_terrain.set (alloff_terrain);
                  _draw_fog.set (alloff_fog);
                }
                alloff = !alloff;
              }
  );

  addHotkey(Qt::Key_C, MOD_ctrl, "copySelection"_hash);

  addHotkey(Qt::Key_V, MOD_ctrl, "paste"_hash);

  addHotkey(Qt::Key_V, MOD_shift, "importM2FromWmv"_hash);

  addHotkey(Qt::Key_V, MOD_alt, "importWmoFromWmv"_hash);

  addHotkey(Qt::Key_C, MOD_none, "clearVertexSelection"_hash);

  addHotkey(Qt::Key_B, MOD_ctrl, "duplacteSelection"_hash);

  addHotkey(Qt::Key_Y, MOD_none, "nextType"_hash);

  addHotkey(Qt::Key_T, MOD_none, "toggleAngle"_hash);

  addHotkey(Qt::Key_T, MOD_space, "nextMode"_hash);

  addHotkey(Qt::Key_T, MOD_none, "toggleTool"_hash);

  addHotkey(Qt::Key_T, MOD_none, "unsetAdtHole"_hash);
  addHotkey(Qt::Key_T, MOD_alt, "setAdtHole"_hash);

  addHotkey(Qt::Key_T, MOD_none, "toggleAngled"_hash);

  addHotkey(Qt::Key_T, MOD_none, "togglePasteMode"_hash);

  addHotkey ( Qt::Key_H
    , MOD_none
    , [&]
              {
                if (_world->has_selection())
                {
                  for (auto& selection : _world->current_selection())
                  {
                    if (selection.index() != eEntry_Object)
                      continue;

                    auto obj = std::get<selected_object_type>(selection);

                    if (obj->which() == eMODEL)
                    {
                      static_cast<ModelInstance*>(obj)->model->toggle_visibility();
                    }
                    else if (obj->which() == eWMO)
                    {
                      static_cast<WMOInstance*>(obj)->wmo->toggle_visibility();
                    }
                  }
                }
              }
    , [&] { return terrainMode == editing_mode::object && !objectPlacementActive() && !NOGGIT_CUR_ACTION; }
  );

  addHotkey ( Qt::Key_H
    , MOD_space
    , [&]
              {
                _draw_hidden_models.toggle();
              }
    , [&] { return terrainMode == editing_mode::object && !objectPlacementActive() && !NOGGIT_CUR_ACTION; }
  );

  addHotkey(Qt::Key_R, MOD_space, "setBrushLevelMinMax"_hash);

  addHotkey ( Qt::Key_H
    , MOD_shift
    , [&]
              {
                ModelManager::clear_hidden_models();
                WMOManager::clear_hidden_wmos();
              }
    , [&] { return terrainMode == editing_mode::object && !objectPlacementActive() && !NOGGIT_CUR_ACTION; }
  );

  addHotkey(Qt::Key_F, MOD_space, "toggleLock"_hash);

  addHotkey(Qt::Key_F, MOD_none, "lockCursor"_hash);

  addHotkey ( Qt::Key_F
    , MOD_none
    , [&]
              {

                NOGGIT_ACTION_MGR->beginAction(this, Noggit::ActionFlags::eOBJECTS_TRANSFORMED);
                _world->set_selected_models_pos(_cursor_pos);
                emit rotationChanged();
                NOGGIT_ACTION_MGR->endAction();
              }
    , [&] { return terrainMode == editing_mode::object && !objectPlacementActive() && !NOGGIT_CUR_ACTION; }
  );

  addHotkey(Qt::Key_Plus, MOD_alt, "increaseRadius"_hash);
  addHotkey(Qt::Key_Minus, MOD_alt, "decreaseRadius"_hash);

  addHotkey (Qt::Key_1, MOD_shift, [this] { _camera.move_speed = 15.0f; });
  addHotkey (Qt::Key_2, MOD_shift, [this] { _camera.move_speed = 50.0f; });
  addHotkey (Qt::Key_3, MOD_shift, [this] { _camera.move_speed = 200.0f; });
  addHotkey (Qt::Key_4, MOD_shift, [this] { _camera.move_speed = 800.0f; });

  addHotkey(Qt::Key_1, MOD_alt, "setBrushLevel0Pct"_hash);
  addHotkey(Qt::Key_2, MOD_alt, "setBrushLevel25Pct"_hash);
  addHotkey(Qt::Key_3, MOD_alt, "setBrushLevel50Pct"_hash);
  addHotkey(Qt::Key_4, MOD_alt, "setBrushLevel75Pct"_hash);
  addHotkey(Qt::Key_5, MOD_alt, "setBrushLevel100Pct"_hash);

  addHotkey(Qt::Key_1, MOD_none, [this] { set_editing_mode(editing_mode::ground); }
    , [this] { return !_mod_num_down && !NOGGIT_CUR_ACTION;  });
  addHotkey (Qt::Key_2, MOD_none, [this] { set_editing_mode (editing_mode::flatten_blur); }
    , [this] { return !_mod_num_down && !NOGGIT_CUR_ACTION;  });
  addHotkey (Qt::Key_3, MOD_none, [this] { set_editing_mode (editing_mode::paint); }
    , [this] { return !_mod_num_down && !NOGGIT_CUR_ACTION;  });
  addHotkey (Qt::Key_4, MOD_none, [this] { set_editing_mode (editing_mode::holes); }
    , [this] { return !_mod_num_down && !NOGGIT_CUR_ACTION;  });
  addHotkey (Qt::Key_5, MOD_none, [this] { set_editing_mode (editing_mode::areaid); }
    , [this] { return !_mod_num_down && !NOGGIT_CUR_ACTION;  });
  addHotkey (Qt::Key_6, MOD_none, [this] { set_editing_mode (editing_mode::impass); }
    , [this] { return !_mod_num_down && !NOGGIT_CUR_ACTION;  });
  addHotkey (Qt::Key_7, MOD_none, [this] { set_editing_mode (editing_mode::water); }
    , [this] { return !_mod_num_down && !NOGGIT_CUR_ACTION;  });
  addHotkey (Qt::Key_8, MOD_none, [this] { set_editing_mode (editing_mode::mccv); }
    , [this] { return !_mod_num_down && !NOGGIT_CUR_ACTION;  });
  addHotkey (Qt::Key_9, MOD_none, [this] { set_editing_mode (editing_mode::object); }
    , [this] { return !_mod_num_down && !NOGGIT_CUR_ACTION;  });

  addHotkey(Qt::Key_0, MOD_ctrl, [this] { change_selected_wmo_doodadset(0); });
  addHotkey(Qt::Key_1, MOD_ctrl, [this] { change_selected_wmo_doodadset(1); });
  addHotkey(Qt::Key_2, MOD_ctrl, [this] { change_selected_wmo_doodadset(2); });
  addHotkey(Qt::Key_3, MOD_ctrl, [this] { change_selected_wmo_doodadset(3); });
  addHotkey(Qt::Key_4, MOD_ctrl, [this] { change_selected_wmo_doodadset(4); });
  addHotkey(Qt::Key_5, MOD_ctrl, [this] { change_selected_wmo_doodadset(5); });
  addHotkey(Qt::Key_6, MOD_ctrl, [this] { change_selected_wmo_doodadset(6); });
  addHotkey(Qt::Key_7, MOD_ctrl, [this] { change_selected_wmo_doodadset(7); });
  addHotkey(Qt::Key_8, MOD_ctrl, [this] { change_selected_wmo_doodadset(8); });
  addHotkey(Qt::Key_9, MOD_ctrl, [this] { change_selected_wmo_doodadset(9); });

  addHotkey(Qt::Key_Escape, MOD_none, [this]
  {
    _main_window->close();
  });

  addHotkey(Qt::Key_Plus, MOD_none, "addColor"_hash);

  addHotkey(Qt::Key_2, MOD_num, "moveSelectedDown"_hash);
  addHotkey(Qt::Key_8, MOD_num, "moveSelectedUp"_hash);
  addHotkey(Qt::Key_4, MOD_num, "moveSelectedLeft"_hash);
  addHotkey(Qt::Key_6, MOD_num, "moveSelectedRight"_hash);

  addHotkey(Qt::Key_3, MOD_num, "rotateSelectedPitchCcw"_hash);
  addHotkey(Qt::Key_1, MOD_num, "rotateSelectedPitchCw"_hash);

  addHotkey(Qt::Key_7, MOD_num, "rotateSelectedYawCcw"_hash);
  addHotkey(Qt::Key_9, MOD_num, "rotateSelectedYawCw"_hash);

  addHotkey(Qt::Key_Plus, MOD_num, "increaseSelectedScale"_hash);
  addHotkey(Qt::Key_Minus, MOD_num, "decreaseSelectedScale"_hash);

  addHotkey(Qt::Key_F, MOD_none, "setAreaId"_hash);

  addHotkey(Qt::Key_Delete, MOD_none, "deleteSelection"_hash);
}

void MapView::setupMinimap()
{
  _minimap = new Noggit::Ui::minimap_widget(this);
  _minimap_dock = new QDockWidget("Minimap", this);
  _minimap_dock->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Maximum);
  _minimap_dock->setFixedSize(_minimap->sizeHint());
  _minimap_dock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::BottomDockWidgetArea | Qt::TopDockWidgetArea);

  _minimap->world (_world.get());
  _minimap->camera (&_camera);
  _minimap->draw_boundaries (_show_minimap_borders.get());
  _minimap->draw_skies (_show_minimap_skies.get());
  _minimap->set_resizeable(true);

  connect ( _minimap, &Noggit::Ui::minimap_widget::map_clicked
    , [this] (glm::vec3 const& pos)
            {
              move_camera_with_auto_height (pos);
            }
  );

  _minimap_dock->setFeatures ( QDockWidget::DockWidgetMovable
                               | QDockWidget::DockWidgetFloatable
                               | QDockWidget::DockWidgetClosable
  );
  auto minimap_scroll_area = new QScrollArea(_minimap_dock);
  minimap_scroll_area->setWidget(_minimap);
  minimap_scroll_area->setAlignment(Qt::AlignHCenter | Qt::AlignVCenter);

  _minimap_dock->setWidget(minimap_scroll_area);
  _main_window->addDockWidget (Qt::LeftDockWidgetArea, _minimap_dock);
  _minimap_dock->setVisible (false);
  _minimap_dock->setFloating(true);
  _minimap_dock->move(_main_window->rect().center() - _minimap->rect().center());


  connect(this, &QObject::destroyed, _minimap_dock, &QObject::deleteLater);
  connect(this, &QObject::destroyed, _minimap, &QObject::deleteLater);

  connect ( &_show_minimap_window, &Noggit::BoolToggleProperty::changed
    , _minimap_dock, [this]
            {
              if (!ui_hidden)
                _minimap_dock->setVisible(_show_minimap_window.get());
            }
  );


  connect ( _minimap_dock, &QDockWidget::visibilityChanged
    , &_show_minimap_window, &Noggit::BoolToggleProperty::set
  );

  connect ( &_show_minimap_borders, &Noggit::BoolToggleProperty::changed
    , [this]
            {
              _minimap->draw_boundaries(_show_minimap_borders.get());
            }
  );

  connect ( &_show_minimap_skies, &Noggit::BoolToggleProperty::changed
    , [this]
            {
              _minimap->draw_skies(_show_minimap_skies.get());
            }
  );

}

void MapView::createGUI()
{
  // Combined dock
  _tool_panel_dock = new Noggit::Ui::Tools::ToolPanel(this);
  _tool_panel_dock->setFeatures(QDockWidget::DockWidgetMovable
                                | QDockWidget::DockWidgetFloatable);
  _tool_panel_dock->setAllowedAreas(Qt::RightDockWidgetArea | Qt::LeftDockWidgetArea);

  connect(this, &QObject::destroyed, _tool_panel_dock, &QObject::deleteLater);
  _main_window->addDockWidget(Qt::RightDockWidgetArea, _tool_panel_dock);

  setupAssetBrowser();

  _tools.emplace_back(std::make_unique<Noggit::RaiseLowerTool>(this))->setupUi(_tool_panel_dock);
  _tools.emplace_back(std::make_unique<Noggit::FlattenBlurTool>(this))->setupUi(_tool_panel_dock);
  _tools.emplace_back(std::make_unique<Noggit::TexturingTool>(this))->setupUi(_tool_panel_dock);
  _tools.emplace_back(std::make_unique<Noggit::HoleTool>(this))->setupUi(_tool_panel_dock);
  _tools.emplace_back(std::make_unique<Noggit::AreaTool>(this))->setupUi(_tool_panel_dock);
  _tools.emplace_back(std::make_unique<Noggit::ImpassTool>(this))->setupUi(_tool_panel_dock);
  _tools.emplace_back(std::make_unique<Noggit::WaterTool>(this))->setupUi(_tool_panel_dock);
  _tools.emplace_back(std::make_unique<Noggit::VertexPainterTool>(this))->setupUi(_tool_panel_dock);
  _tools.emplace_back(std::make_unique<Noggit::ObjectTool>(this))->setupUi(_tool_panel_dock);
  _tools.emplace_back(std::make_unique<Noggit::MinimapTool>(this))->setupUi(_tool_panel_dock);
  _tools.emplace_back(std::make_unique<Noggit::StampTool>(this))->setupUi(_tool_panel_dock);
  _tools.emplace_back(std::make_unique<Noggit::LightTool>(this))->setupUi(_tool_panel_dock);
  _tools.emplace_back(std::make_unique<Noggit::ScriptingTool>(this))->setupUi(_tool_panel_dock);
  _tools.emplace_back(std::make_unique<Noggit::ChunkTool>(this))->setupUi(_tool_panel_dock);
  _tools.emplace_back(std::make_unique<Noggit::AreaTriggerTool>(this))->setupUi(_tool_panel_dock);

  // End combined dock

  setupViewportOverlay();
  // texturingTool->setup_ge_tool_renderer();
  setupNodeEditor();
  setupDetailInfos();
  setupToolbars();
  setupKeybindingsGui();

  setupMinimap();
  setupFileMenu();
  setupEditMenu();
  setupViewMenu();
  setupToolsMenu();
  setupAssistMenu();
  setupHelpMenu();
  setupClientMenu();
  setupHotkeys();

  setupMainToolbar();

  for (auto&& tool : _tools)
  {
      tool->postUiSetup();
  }

  connect(_main_window, &Noggit::Ui::Windows::NoggitWindow::exitPromptOpened, this, &MapView::on_exit_prompt);

  set_editing_mode (editing_mode::ground);

  // do we need to do this every tick ?
  if (_settings->value("project/mysql/enabled").toBool())
  {
    auto& db_mgr = Noggit::Sql::SqlDatabaseManager::instance();

    if (db_mgr.testConnection(Noggit::Sql::SQLDbType::Noggit))
    {
       _status_database->setText("UID SQL Database is active: "
           + _settings->value("project/mysql/server").toString() + ":"
           + _settings->value("project/mysql/port").toString());
    }
    else
    {
      _status_database->setText("UID SQL Database is not working: "
        + _settings->value("project/mysql/server").toString() + ":"
        + _settings->value("project/mysql/port").toString());
    }
  }
}

void MapView::on_exit_prompt()
{
  // hide all popups
  _keybindings->hide();
  _minimap_dock->hide();
  _detail_infos_dock->hide();
}

MapView::MapView( math::degrees camera_yaw0
                , math::degrees camera_pitch0
                , glm::vec3 camera_pos
                , Noggit::Ui::Windows::NoggitWindow* NoggitWindow
				        , std::shared_ptr<Noggit::Project::NoggitProject> Project
                , std::unique_ptr<World> world
                , uid_fix_mode uid_fix
                , bool from_bookmark
                )
  : _camera (camera_pos, camera_yaw0, camera_pitch0)
  , mTimespeed(0.0f)
  , _uid_fix (uid_fix)
  , _from_bookmark (from_bookmark)
  , _settings (new QSettings (this))
  , cursor_color (1.f, 1.f, 1.f, 1.f)
  , _cursorType{CursorType::CIRCLE}
  , _main_window (NoggitWindow)
  , _debug_cam(camera_pos, camera_yaw0, camera_pitch0)
  , _world (std::move (world))
  , _status_position (new QLabel (this))
  , _status_selection (new QLabel (this))
  , _status_area (new QLabel (this))
  , _status_time (new QLabel (this))
  , _status_fps (new QLabel (this))
  , _status_culling (new QLabel (this))
  , _status_database(new QLabel(this))
  , _texBrush{new OpenGL::texture{}}
  , _transform_gizmo(Noggit::Ui::Tools::ViewportGizmo::GizmoContext::MAP_VIEW)
  , _tablet_manager(Noggit::TabletManager::instance()),
    _project(Project)
{
  setWindowTitle (QStringLiteral("Noggit Studio Red - ") + QString::fromUtf8(Noggit::buildVersion()));
  setFocusPolicy (Qt::StrongFocus);
  setMouseTracking (true);
  setMinimumHeight(200);
  setMaximumHeight(10000);
  setAttribute(Qt::WA_OpaquePaintEvent, true);
  setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);

  _world->LoadSavedSelectionGroups(); // not doing this in world constructor because noggit loads world twice

  _context = Noggit::NoggitRenderContext::MAP_VIEW;
  _transform_gizmo.setWorld(_world.get());

  _main_window->setCorner(Qt::TopLeftCorner, Qt::LeftDockWidgetArea);
  _main_window->setCorner(Qt::BottomLeftCorner, Qt::LeftDockWidgetArea);
  _main_window->setCorner(Qt::TopRightCorner, Qt::RightDockWidgetArea);
  _main_window->setCorner(Qt::BottomRightCorner, Qt::RightDockWidgetArea);

  _main_window->statusBar()->addWidget (_status_position);
  connect ( this
          , &QObject::destroyed
          , _main_window
          , [=] { _main_window->statusBar()->removeWidget (_status_position); }
          );
  _main_window->statusBar()->addWidget (_status_selection);
  connect ( this
          , &QObject::destroyed
          , _main_window
          , [=] { _main_window->statusBar()->removeWidget (_status_selection); }
          );
  _main_window->statusBar()->addWidget (_status_area);
  connect ( this
          , &QObject::destroyed
          , _main_window
          , [=] { _main_window->statusBar()->removeWidget (_status_area); }
          );
  _main_window->statusBar()->addWidget (_status_time);
  connect ( this
          , &QObject::destroyed
          , _main_window
          , [=] { _main_window->statusBar()->removeWidget (_status_time); }
          );
  _main_window->statusBar()->addWidget (_status_fps);
  connect ( this
          , &QObject::destroyed
          , _main_window
          , [=] { _main_window->statusBar()->removeWidget (_status_fps); }
          );
  _main_window->statusBar()->addWidget (_status_culling);
  connect ( this
      , &QObject::destroyed
      , _main_window
      , [=] { _main_window->statusBar()->removeWidget (_status_culling); }
  );
  _main_window->statusBar()->addWidget(_status_database);
  connect(this
      , &QObject::destroyed
      , _main_window
      , [=] { _main_window->statusBar()->removeWidget(_status_database); }
  );

  setContextMenuPolicy(Qt::CustomContextMenu);

  connect(this, SIGNAL(customContextMenuRequested(const QPoint&)),
      this, SLOT(ShowContextMenu(const QPoint&)));

  connect(this, &MapView::selectionUpdated, [this](std::vector<selection_type>&)
      {
          // updateDetailInfos();
      });

  moving = strafing = updown = lookat = turn = 0.0f;

  freelook = false;

  mousedir = -1.0f;

  look = false;
  _display_mode = display_mode::in_3D;

  _startup_time.start();

  int _fps_limit = _settings->value("fps_limit", 60).toInt();
  int _frametime = static_cast<int>((1.f / static_cast<float>(_fps_limit)) * 1000.f);
  Log << "FPS limit is set to : " << _fps_limit << " (" << _frametime << ")" << std::endl;

  _update_every_event_loop.start (_frametime);
  connect(&_update_every_event_loop, &QTimer::timeout,[=]
      { 
          Qt::ApplicationState app_state = QGuiApplication::applicationState();
          if (app_state == Qt::ApplicationState::ApplicationSuspended)
          {
              return;
          };

          if (_main_window->isMinimized() && _settings->value("background_fps_limit", true).toBool())
          {
              return;
          }

          update();
      });

  // reduce frame rate in background
  connect(QGuiApplication::instance(), SIGNAL(applicationStateChanged(Qt::ApplicationState)),
      this, SLOT(onApplicationStateChanged(Qt::ApplicationState)));

  auto const preview = RenderPreviewSettings::load(*_settings);
  _draw_baked_shadows.set(preview.bakedShadows);
  _draw_dynamic_shadows.set(preview.dynamicShadows);
  _water_optics = preview.waterOptics;
  createGUI();
}

void MapView::tabletEvent(QTabletEvent* event)
{
  _tablet_manager->setPressure(event->pressure());
  _tablet_manager->setIsActive(true);
  event->ignore();
}

auto MapView::setBrushTexture(QImage const* img) -> void
{

  int const height{img->height()};
  int const width{img->width()};

  std::vector<std::uint32_t> tex(height * width);

  for(int i{}; i < height; ++i)
    for(int j{}; j < width; ++j)
      tex[i * width + j] = img->pixel(j, i);

  makeCurrent();
  OpenGL::context::scoped_setter const _{gl, context()};
  OpenGL::texture::set_active_texture(4);
  _texBrush->bind();
  gl.texImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex.data());
  gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

Noggit::Camera* MapView::getCamera()
{
  return &_camera;
}

void MapView::move_camera_with_auto_height (glm::vec3 const& pos)
{
  makeCurrent();
  OpenGL::context::scoped_setter const _ (::gl, context());

  TileIndex tile_index = TileIndex(pos);
  if (_world->mapIndex.hasTile(tile_index))
  {
    _world->mapIndex.loadTile(pos)->wait_until_loaded();
  }

  _camera.position = pos;
  _camera.position.y = 0.0f;

  if (!_world->GetVertex (pos.x, pos.z, &_camera.position))
  {
    _camera.position.y = pos.y;
  }

  // min elevation according to https://wowdev.wiki/AreaTable.dbc
  //! \ todo use the current area's MinElevation
  if (_camera.position.y < -5000.0f)
  {
    //! \todo use the height of a model/wmo of the tile (or the map) ?
    _camera.position.y = 0.0f;
  }

  _camera.position.y += 50.0f;

  _camera_moved_since_last_draw = true;
}

void MapView::on_uid_fix_fail()
{
  if (!usesRetailMapWorkflow())
  {
    emit uid_fix_failed();
    _uid_fix_failed = true;
    deleteLater();
    return;
  }
  _uid_fix_failed = true;
  // The failure UI must not run inside the GL callback.
  QTimer::singleShot(0, this, [this]()
  {
    emit uid_fix_failed();
    deleteLater();
  });
}

void MapView::initializeGL()
{
  if (usesRetailMapWorkflow())
  {
    if (_uid_fix_failed || _uid_fix_pending) return;
    if (_uid_fix != uid_fix_mode::none)
    {
      _uid_fix_pending = true;
      QTimer::singleShot(0, this, [this]()
      {
        makeCurrent();
        OpenGL::context::scoped_setter const scoped_context(::gl, context());
        uid_fix_status result = uid_fix_status::done;
        try
        {
          if (_uid_fix == uid_fix_mode::max_uid) _world->mapIndex.searchMaxUID();
          else result = _world->mapIndex.fixUIDs(_world.get(), false,
            _uid_fix == uid_fix_mode::fix_project_tiles);
        }
        catch (std::exception const& error)
        {
          LogError << "[UID repair] " << error.what() << std::endl;
          result = uid_fix_status::failed;
        }
        _uid_fix_pending = false;
        if (result == uid_fix_status::cancelled)
        {
          _force_uid_check = false;
          _uid_fix_failed = true;
          emit uid_fix_cancelled();
          deleteLater();
          return;
        }
        if (result == uid_fix_status::failed) { on_uid_fix_fail(); return; }
        _uid_fix = uid_fix_mode::none;
        update();
      });
      return;
    }
  }

  bool uid_warning = false;

  OpenGL::context::scoped_setter const _ (::gl, context());

  LogDebug << "GL: MapView: " << gl.getString(GL_VERSION) << std::endl;

  gl.viewport(0.0f, 0.0f, width(), height());

  gl.clearColor (0.0f, 0.0f, 0.0f, 1.0f);

  if (_uid_fix == uid_fix_mode::max_uid)
  {
    _world->mapIndex.searchMaxUID();
  }
  else if (_uid_fix == uid_fix_mode::fix_all_fail_on_model_loading_error)
  {
    auto result = _world->mapIndex.fixUIDs (_world.get(), true);

    if (result == uid_fix_status::failed)
    {
      on_uid_fix_fail();
      return;
    }
  }
  else if (_uid_fix == uid_fix_mode::fix_all_fuckporting_edition)
  {
    auto result = _world->mapIndex.fixUIDs (_world.get(), false);

    uid_warning = result == uid_fix_status::done_with_errors;
  }

  _uid_fix = uid_fix_mode::none;

  if (!_from_bookmark)
  {
    move_camera_with_auto_height (_camera.position);
  }

  if (uid_warning)
  {
    QMessageBox::warning
      ( nullptr
      , QObject::tr("UID Warning")
      , QObject::tr("Some models were missing or couldn't be loaded. "
        "This will lead to culling (visibility) errors in game\n"
        "It is recommended to fix those models (listed in the log file) and run the uid fix all again.")
      , QMessageBox::Ok
      );
  }

  _imgui_context = QtImGui::initialize(this);

  emit resized();

  _last_opengl_context = context();

  _world->renderer()->upload();
  onSettingsSave();

  _buffers.upload();

  gl.bufferData<GL_PIXEL_PACK_BUFFER>(_buffers[0], 4, nullptr, GL_DYNAMIC_READ);
  gl.bufferData<GL_PIXEL_PACK_BUFFER>(_buffers[1], 4, nullptr, GL_DYNAMIC_READ);

  connect(context(), &QOpenGLContext::aboutToBeDestroyed, [this](){ emit aboutToLooseContext(); });

  _gl_initialized = true;
  if (usesRetailMapWorkflow())
    showPendingTerrain(_main_window->statusBar(), _world->basename, false);
}

void MapView::paintGL()
{
  ZoneScoped;
  if (usesRetailMapWorkflow() && (_uid_fix_failed || _uid_fix_pending))
    return;

  static bool lock = false;

  if (lock)
    return;

  // NoPartialUpdate invalidates the framebuffer before every Qt paint request,
  // including repaints caused by sibling editor controls between FPS ticks.
  // Throttle scheduled update() calls, never skip a requested scene paint.

  if (!_gl_initialized)
  {
    initializeGL();
    if (usesRetailMapWorkflow() && (!_gl_initialized || _uid_fix_failed))
      return;
  }

  if (_last_opengl_context != context())
  {
    _gl_initialized = false;
    return;
  }

  const qreal now(_startup_time.elapsed() / 1000.0);
  bool const assistantCapture = static_cast<bool>(_secondaryPass);
  if (!assistantCapture) _last_frame_durations.emplace_back(now - _last_update);

  lock = true;
  auto* frameTool = activeTool().get();
  if (usesRetailMapWorkflow())
  {
      auto* minimap = static_cast<Noggit::MinimapTool*>(_tools[static_cast<int>(editing_mode::minimap)].get());
      if (minimap->isExportActive())
          frameTool = minimap;
  }
  if (!frameTool->preRender())
  {
      // Export jobs keep receiving frames while the normal scene is paused.
      // Do not turn their duration into one large simulation tick on resume.
      if (usesRetailMapWorkflow() && !assistantCapture)
      {
          _last_update = now;
          _last_frame_durations.pop_back();
      }
      lock = false;
      return;
  }
  lock = false;

  OpenGL::context::scoped_setter const _(::gl, context());
  makeCurrent();

  static Noggit::FrameTimings::Counters frameCounters{"draw", "post_render", "tick", "overlay_ui"};
  Noggit::FrameTimings timings(frameCounters, "MapView", usesRetailMapWorkflow());
  gl.clear (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

  {
    lock = true;
    draw_map();
    timings.mark(0);
    activeTool()->postRender();
    timings.mark(1);
    lock = false;
    if (!assistantCapture) tick(now - _last_update);
    timings.mark(2);
  }

  if (!assistantCapture) _last_update = now;

  bool const toolGizmo = _gizmo_on.get() && activeTool()->hasIndependentGizmo();
  bool const placement = terrainMode == editing_mode::object && objectPlacementActive();
  if (!placement && _gizmo_on.get() && (toolGizmo || _world->has_selection()))
  {
    ImGui::SetCurrentContext(_imgui_context);
    QtImGui::newFrame();

    static bool is_open = false;
    ImGui::SetNextWindowBgAlpha(0.0f);
    ImGui::SetNextWindowPos(ImVec2(-100.f, -100.f));
    ImGui::Begin("Gizmo", &is_open, ImGuiWindowFlags_::ImGuiWindowFlags_NoTitleBar
                                                | ImGuiWindowFlags_::ImGuiWindowFlags_NoBackground);

    if (toolGizmo)
    {
      activeTool()->renderIndependentGizmo(_model_view, _projection);
    }
    else
    {
      _transform_gizmo.setCurrentGizmoOperation(_gizmo_operation);
      _transform_gizmo.setCurrentGizmoMode(_gizmo_mode);
      _transform_gizmo.setUseMultiselectionPivot(activeTool()->useMultiselectionPivot());
      _transform_gizmo.setMultiselectionPivot(_world->multi_select_pivot().value_or(glm::vec3(0.f)));
      _transform_gizmo.handleTransformGizmo(this, _world->current_selection(), _model_view, _projection);
      activeTool()->renderImGui(_gizmo_mode, _gizmo_operation);
    }

    ImGui::End();

    /* Example
    std::string sText;

    if(ImGui::IsMouseClicked( 1 ) )
    {
      ImGui::OpenPopup( "PieMenu" );
    }

    if( BeginPiePopup( "PieMenu", 1 ) )
    {
      if( PieMenuItem( "Test1" ) ) sText = "Test1";
      if( PieMenuItem( "Test2" ) )
      {
        sText = "Test2";
      }
      if( PieMenuItem( "Test3", false ) ) sText = "Test3";
      if( BeginPieMenu( "Sub" ) )
      {
        if( BeginPieMenu( "Sub sub\nmenu" ) )
        {
          if( PieMenuItem( "SubSub" ) ) sText = "SubSub";
          if( PieMenuItem( "SubSub2" ) ) sText = "SubSub2";
          EndPieMenu();
        }
        if( PieMenuItem( "TestSub" ) ) sText = "TestSub";
        if( PieMenuItem( "TestSub2" ) ) sText = "TestSub2";
        EndPieMenu();
      }
      if( BeginPieMenu( "Sub2" ) )
      {
        if( PieMenuItem( "TestSub" ) ) sText = "TestSub";
        if( BeginPieMenu( "Sub sub\nmenu" ) )
        {
          if( PieMenuItem( "SubSub" ) ) sText = "SubSub";
          if( PieMenuItem( "SubSub2" ) ) sText = "SubSub2";
          EndPieMenu();
        }
        if( PieMenuItem( "TestSub2" ) ) sText = "TestSub2";
        EndPieMenu();
      }

      EndPiePopup();
    }

   */

    //ImGui::ShowDemoWindow();
    //ImGui::ShowStyleEditor();

    ImGui::Render();

  }

  if (_world->uid_duplicates_found() && !_uid_duplicate_warning_shown)
  {
    _uid_duplicate_warning_shown = true;

    QMessageBox::critical( this
        , QObject::tr("UID ALREADY IN USE")
        , QObject::tr("Please enable 'Always check for max UID', mysql uid store or synchronize your "
          "uid.ini file if you're sharing the map between several mappers.\n\n"
          "Use 'Editor > Force uid check on next opening' to fix the issue.")
    );
  }

  emit sceneFrameRendered();
  FrameMark
}

void MapView::resizeGL (int width, int height)
{
  OpenGL::context::scoped_setter const _ (::gl, context());
  gl.viewport(0.0f, 0.0f, width, height);
  emit resized();
  _camera_moved_since_last_draw = true;
}


MapView::~MapView()
{
  makeCurrent();

  bool const has_current_context = context()
    && context()->isValid()
    && QOpenGLContext::currentContext() == context();

  _destroying = true;

  _main_window->removeToolBar(_main_window->_app_toolbar);

  if (_force_uid_check && _world)
  {
    uid_storage::remove_uid_for_map(_world->getMapID());
  }

  if (has_current_context)
  {
    OpenGL::context::scoped_setter const _ (::gl, context());
    delete _texBrush;
    delete _viewport_overlay_ui;

    // when the uid fix fail the UI isn't created
    if (!_uid_fix_failed)
    {
      // delete TexturePicker; // explicitly delete this here to avoid opengl context related crash
      // delete objectEditor;
      // since the ground effect tool preview renderer got added, this causes crashing on exit to menu.
      // Now it crashes in application exit.
      // delete texturingTool;

      if (_tools[static_cast<int>(editing_mode::paint)])
      {
        _tools[static_cast<int>(editing_mode::paint)]->unload();
      }
      if (_tools.size() > static_cast<std::size_t>(editing_mode::object) && _tools[static_cast<int>(editing_mode::object)])
      {
        _tools[static_cast<int>(editing_mode::object)]->unload();
      }
    }

    // Returning to the menu can bypass unloadAll while the GL share group lives on.
    if (_world && _world->renderer())
      _world->renderer()->unloadPreviewEffects();
    _world.reset();

    _buffers.unload();
  }
  else
  {
    LogError << "Map view cleanup could not release OpenGL resources because its context is no longer current." << std::endl;

    delete _texBrush;
    delete _viewport_overlay_ui;
  }

  if (!_uid_fix_failed)
  {
    _tools[static_cast<int>(editing_mode::paint)].reset();
    _tools[static_cast<int>(editing_mode::object)].reset();
  }

  if (!usesRetailMapWorkflow()) AsyncLoader::instance->reset_object_fail();

  Noggit::Ui::selected_texture::texture.reset();

  ModelManager::report();
  TextureManager::report();
  WMOManager::report();

  NOGGIT_ACTION_MGR->disconnect();

}

void MapView::tick (float dt)
{
	_mod_shift_down = QApplication::keyboardModifiers().testFlag(Qt::ShiftModifier);
	_mod_ctrl_down = QApplication::keyboardModifiers().testFlag(Qt::ControlModifier);
	_mod_alt_down = QApplication::keyboardModifiers().testFlag(Qt::AltModifier);
	_mod_num_down = QApplication::keyboardModifiers().testFlag(Qt::KeypadModifier);

	unsigned action_modality = 0;
	if (_mod_shift_down)
    action_modality |= Noggit::ActionModalityControllers::eSHIFT;
	if (_mod_ctrl_down)
    action_modality |= Noggit::ActionModalityControllers::eCTRL;
  if (_mod_alt_down)
    action_modality |= Noggit::ActionModalityControllers::eALT;
  if (_mod_num_down)
    action_modality |= Noggit::ActionModalityControllers::eNUM;
  if (_mod_space_down)
    action_modality |= Noggit::ActionModalityControllers::eSPACE;
  if (leftMouse)
    action_modality |= Noggit::ActionModalityControllers::eLMB;
  if (rightMouse)
    action_modality |= Noggit::ActionModalityControllers::eRMB;

  action_modality |= activeTool()->actionModality();
  // if (keyx != 0 || keyy != 0 || keyz != 0)
  //   action_modality |= Noggit::ActionModalityControllers::eTRANSLATE;

  NOGGIT_ACTION_MGR->endActionOnModalityMismatch(action_modality);

  // start unloading tiles
  _world->mapIndex.enterTile (TileIndex (_camera.position));
  if (_unload_tiles)
    _world->mapIndex.unloadTiles (TileIndex (_camera.position));

  dt = std::min(dt, 1.0f);

  math::degrees yaw (-_camera.yaw()._);

  glm::vec3 dir(1.0f, 0.0f, 0.0f);
  glm::vec3 dirUp(1.0f, 0.0f, 0.0f);
  glm::vec3 dirRight(0.0f, 0.0f, 1.0f);
  math::rotate(0.0f, 0.0f, &dir.x, &dir.y, _camera.pitch());
  math::rotate(0.0f, 0.0f, &dir.x, &dir.z, yaw);

  if (_mod_ctrl_down)
  {
    dirUp.x = 0.0f;
    dirUp.y = 1.0f;
    math::rotate(0.0f, 0.0f, &dirUp.x, &dirUp.y, _camera.pitch());
    math::rotate(0.0f, 0.0f, &dirRight.x, &dirRight.y, _camera.pitch());
    math::rotate(0.0f, 0.0f, &dirUp.x, &dirUp.z, yaw);
    math::rotate(0.0f, 0.0f, &dirRight.x, &dirRight.z,yaw);
  }
  else if(!_mod_shift_down)
  {
    math::rotate(0.0f, 0.0f, &dirUp.x, &dirUp.z, yaw);
    math::rotate(0.0f, 0.0f, &dirRight.x, &dirRight.z, yaw);
  }

  // note : selection update most commonly happens in mouseReleaseEvent, which sets leftMouse to false
  bool selection_changed = false;

  // update camera
  if (_display_mode == display_mode::in_3D)
  {
    if (turn)
    {
      _camera.add_to_yaw(math::degrees(turn));
      _camera_moved_since_last_draw = true;
    }
    if (lookat)
    {
      _camera.add_to_pitch(math::degrees(lookat));
      _camera_moved_since_last_draw = true;
    }

    if (moving)
    {
      _camera.move_forward(moving, dt);
      _camera_moved_since_last_draw = true;
    }
    if (strafing)
    {
      _camera.move_horizontal(strafing, dt);
      _camera_moved_since_last_draw = true;
    }
    if (updown)
    {
      _camera.move_vertical(updown, dt);
      _camera_moved_since_last_draw = true;
    }

    if (_camera_moved_since_last_draw)
    {
      if (_fps_mode.get())
      {
        // there is a also hack to update camera when entering mode in void ViewToolbar::add_tool_icon()
        float h = _world->get_ground_height(_camera.position).y;
        _camera.position.y = h + 3.f;
      }
      else if (_camera_collision.get())
      {
        float h = _world.get()->get_ground_height(_camera.position).y;
        if (_camera.position.y < h + 3.f)
        {
          _camera.position.y = h + 3.f;
        }
      }
    }
  }
  else if (_display_mode == display_mode::in_2D)
  {
    //! \todo this is total bullshit. there should be a seperate view and camera class for tilemode
    if (moving)
    {
      _camera.position.z -= dt * _camera.move_speed * moving;
      _camera_moved_since_last_draw = true;
    }
    if (strafing)
    {
      _camera.position.x += dt * _camera.move_speed * strafing;
      _camera_moved_since_last_draw = true;
    }
    if (updown)
    {
      _2d_zoom *= pow(2.0f, dt * updown * 4.0f);
      _2d_zoom = std::max(0.01f, _2d_zoom);
      _camera_moved_since_last_draw = true;
    }
  }

  // udpate MVP after moving camera
  _model_view = model_view(_debug_cam_mode.get());
  _projection = projection();

  // update cursor pos after camera
  auto cur_action = NOGGIT_CUR_ACTION;

  if ((cur_action && !cur_action->getBlockCursor()) || !cur_action)
  {
    if (_locked_cursor_mode.get())
    {
      switch (terrainMode)
      {
      case editing_mode::areaid:
      case editing_mode::impass:
      case editing_mode::holes:
      case editing_mode::object:
        update_cursor_pos();
        break;
      default:
        break;
      }
    }
    else
    {
      update_cursor_pos();
    }
  }

  // _minimap->update(); // causes massive performance issues, should only be done when moving
  Noggit::TickParameters tickParams
  {
      .displayMode = _display_mode,
      .underMap = _world->isUnderMap(_cursor_pos),
      .camera_moved_since_last_draw = _camera_moved_since_last_draw,
      .left_mouse = leftMouse,
      .right_mouse = rightMouse,
      .mod_shift_down = _mod_shift_down,
      .mod_ctrl_down = _mod_ctrl_down,
      .mod_alt_down = _mod_alt_down,
      .mod_num_down = _mod_num_down,
      .dir = dir,
      .dirUp = dirUp,
      .dirRight = dirRight,
  };

  activeTool()->onTick(dt, tickParams);

  auto currentSelection = _world->current_selection();
  if (_world->has_selection())
  {
    // update rotation editor if the selection has changed
    if (lastSelected != currentSelection)
    {
      selection_changed = true;
      emit rotationChanged();
    }
  }

  _world->time += this->mTimespeed * dt;
  _world->animtime += dt * 1000.0f;

  // emitters now tick per instance from the render pass

  if (_world->has_selection())
  {
    lastSelected = currentSelection;
  }

  QString status;
  status += ( QString ("tile: %1 %2")
            . arg (std::floor (_camera.position.x / TILESIZE))
            . arg (std::floor (_camera.position.z / TILESIZE))
            );
  status += ( QString ("; coordinates client: (%1, %2, %3), server: (%4, %5, %6)")
            . arg (_camera.position.x, 0, 'f', 2)
            . arg (_camera.position.z, 0, 'f', 2)
            . arg (_camera.position.y, 0, 'f', 2)
            . arg (ZEROPOINT - _camera.position.z, 0, 'f', 2)
            . arg (ZEROPOINT - _camera.position.x, 0, 'f', 2)
            . arg (_camera.position.y, 0, 'f', 2)
            );

  _status_position->setText (status);

  if (currentSelection.size() > 0) // currently disabled, change to == to enable status bar selection
  {
    _status_selection->setText ("");
  }
  else if (currentSelection.size() == 1)
  {
    switch (currentSelection.begin()->index())
    {
    case eEntry_Object:
      {
        auto obj = std::get<selected_object_type>(*currentSelection.begin());

        if (obj->which() == eMODEL)
        {
          auto instance(static_cast<ModelInstance*>(obj));
          _status_selection->setText
              ( QString ("%1: %2")
                    . arg (instance->uid)
                    . arg (QString::fromStdString (instance->model->file_key().stringRepr()))
              );
        }
        else if (obj->which() == eWMO)
        {
          auto instance(static_cast<WMOInstance*>(obj));
          _status_selection->setText
              ( QString ("%1: %2")
                    . arg (instance->uid)
                    . arg (QString::fromStdString (instance->wmo->file_key().stringRepr()))
              );
        }

        break;
      }
    case eEntry_MapChunk:
      {
      auto chunk(std::get<selected_chunk_type>(*currentSelection.begin()).chunk);
        _status_selection->setText
          (QString ("%1, %2").arg (chunk->px).arg (chunk->py));
        break;
      }
    }
  }
  else
  {
	  _status_selection->setText(QString::number(currentSelection.size()) + " objects selected");
  }

  if (selection_changed || NOGGIT_CUR_ACTION)
    updateDetailInfos(); // checks if sel changed

  if (selection_changed)
  {
      emit selectionUpdated(currentSelection);
      // updateDetailInfos();
  }

  _status_area->setText
    (QString::fromStdString (gAreaDB.getAreaFullName (_world->getAreaID (_camera.position))));

  {
    int time ((static_cast<int>(_world->time) % 2880) / 2);
    std::stringstream timestrs;
    timestrs << "Time: " << (time / 60) << ":" << std::setfill ('0')
             << std::setw (2) << (time % 60);


    timestrs << ", Pres: " << _tablet_manager->pressure();

    _status_time->setText (QString::fromStdString (timestrs.str()));
  }

  _last_fps_update += dt;

  // update fps every sec
  if (_last_fps_update > 1.f && !_last_frame_durations.empty())
  {
    auto avg_frame_duration
      ( std::accumulate ( _last_frame_durations.begin()
                        , _last_frame_durations.end()
                        , 0.
                        )
      / qreal (_last_frame_durations.size())
      );
    _status_fps->setText ( "FPS: " + QString::number (int (1. / avg_frame_duration)) 
                         + " - Average frame time: " + QString::number(avg_frame_duration*1000.0) + "ms"
                         );

    _last_frame_durations.clear();
    _last_fps_update = 0.f;
  }

  _status_culling->setText ( "Loaded tiles: " + QString::number(_world->getNumLoadedTiles())
                         + ", Rendered tiles: " + QString::number(_world->getNumRenderedTiles())
                         + "\t Loaded objects: " + QString::number(_world->getModelInstanceStorage().getTotalModelsCount())
                         + ", Rendered objects: " + QString::number(_world->getNumRenderedObjects())
  );
}

glm::vec4 MapView::normalized_device_coords (int x, int y) const
{
  return {2.0f * x / width() - 1.0f, 1.0f - 2.0f * y / height(), 0.0f, 1.0f};
}

float MapView::aspect_ratio() const
{
  return float (width()) / float (height());
}

math::ray MapView::intersect_ray() const
{
  return intersect_ray(_last_mouse_pos);
}

math::ray MapView::intersect_ray(QPointF const& screenPosition) const
{
  float mx = screenPosition.x(), mz = screenPosition.y();

  if (_display_mode == display_mode::in_3D)
  {
    // during rendering we multiply perspective * view
    // so we need the same order here and then invert.
    glm::mat4x4 const invertedViewMatrix = glm::inverse(_projection * _model_view);
    auto normalisedView = invertedViewMatrix * normalized_device_coords(mx, mz);

    auto pos = glm::vec3(normalisedView.x / normalisedView.w, normalisedView.y / normalisedView.w, normalisedView.z / normalisedView.w);

    return { _camera.position, pos - _camera.position };
  }
  else
  {
    glm::vec3 const pos
    ( _camera.position.x - (width() * 0.5f - mx) * _2d_zoom
    , _camera.position.y
    , _camera.position.z - (height() * 0.5f - mz) * _2d_zoom
    );
    
    return { pos, glm::vec3(0.f, -1.f, 0.f) };
  }
}

selection_result MapView::intersect_result(bool terrain_only, std::optional<QPoint> screenPosition, bool includeObjects)
{
  bool const retailPreview = usesRetailMapWorkflow();
  selection_result results
  ( _world->intersect 
    ( glm::transpose(_model_view)
    , screenPosition ? intersect_ray(*screenPosition) : intersect_ray()
    , terrain_only
    , includeObjects || terrainMode == editing_mode::object || terrainMode == editing_mode::minimap
    , _draw_terrain.get()
    , _draw_wmo.get()
    , _draw_models.get()
    , _draw_hidden_models.get()
    , _draw_wmo_exterior.get()
    , retailPreview || _draw_model_animations.get()
    , false
    , false
    , 0.0f
    , true // !_draw_wmo_exterior.get() // invert so that we only cast interiors if exterior is hidden
    , retailPreview ? _world->renderer()->modelPreviewTime() : -1
    )
  );

  std::sort ( results.begin()
            , results.end()
            , [](selection_entry const& lhs, selection_entry const& rhs)
              {
                return lhs.first < rhs.first;
              }
            );

  return std::move(results);
}

void MapView::doSelection (bool selectTerrainOnly, bool mouseMove)
{
  if (_world->get_selected_model_count() && _gizmo_on.get() && (_transform_gizmo.isUsing() || _transform_gizmo.isOver()))
    return;

  selection_result results(intersect_result(selectTerrainOnly));

  if (results.empty())
  {
    _world->reset_selection();
  }
  else
  {
    auto const& hit (results.front().second);

    if (terrainMode == editing_mode::object || terrainMode == editing_mode::minimap)
    {
      float radius = activeTool()->brushRadius();

      if (_mod_shift_down)
      {
        if (hit.index() == eEntry_Object)
        {
          if (!_world->is_selected(hit))
          {
            _world->add_to_selection(hit);
          }
          else if (!mouseMove)
          {
            _world->remove_from_selection(hit);
          }
        }
        else if (hit.index() == eEntry_MapChunk)
        {
          _world->range_add_to_selection(_cursor_pos, radius, false);
        }
      }
      else if (_mod_ctrl_down)
      {
        if (hit.index() == eEntry_MapChunk)
        {
          _world->range_add_to_selection(_cursor_pos, radius, true);
        }
      }
      else if (!_mod_space_down && !_mod_alt_down && !_mod_ctrl_down)
      {
        // objectEditor->update_selection(_world.get());
        _world->reset_selection();
        _world->add_to_selection(hit);
      }
    }
    else if (hit.index() == eEntry_MapChunk && !mouseMove)
    {
      _world->reset_selection();
      _world->add_to_selection(hit);
    }

    auto action = NOGGIT_CUR_ACTION;

    if (!action || (!action->getBlockCursor()) || !_locked_cursor_mode.get())
    {
      _cursor_pos = hit.index() == eEntry_Object ? std::get<selected_object_type>(hit)->pos
                                                 : hit.index() == eEntry_MapChunk ? std::get<selected_chunk_type>(hit).position
                                                                                  : throw std::logic_error("bad variant");
    }

  }

  emit rotationChanged();
}

void MapView::update_cursor_pos()
{
  static bool buffer_switch = false;

  if (false && terrainMode != editing_mode::holes) // figure out why this does not work on every hardware.
  {
    float mx = _last_mouse_pos.x(), mz = _last_mouse_pos.y();

    //gl.readBuffer(GL_FRONT);
    gl.bindBuffer(GL_PIXEL_PACK_BUFFER, _buffers[static_cast<unsigned>(buffer_switch)]);

    gl.readPixels(mx, height() - mz - 1, 1, 1, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, 0);

    gl.bindBuffer(GL_PIXEL_PACK_BUFFER, _buffers[static_cast<unsigned>(!buffer_switch)]);
    GLushort* ptr = static_cast<GLushort*>(gl.mapBuffer(GL_PIXEL_PACK_BUFFER, GL_READ_ONLY));

    buffer_switch = !buffer_switch;

    if(ptr)
    {
      glm::vec4 viewport = glm::vec4(0, 0, width(), height());
      glm::vec3 wincoord = glm::vec3(mx, height() - mz - 1, static_cast<float>(*ptr) / std::numeric_limits<unsigned short>::max());

      // glm::mat4x4 model_view_ = model_view();
      // glm::mat4x4 projection_ = projection();

      glm::vec3 objcoord = glm::unProject(wincoord, _model_view, _projection, viewport);


      TileIndex tile({objcoord.x, objcoord.y, objcoord.z});

      if (!_world->mapIndex.tileLoaded(tile))
      {
        gl.unmapBuffer(GL_PIXEL_PACK_BUFFER);
        gl.bindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        return;
      }

      _cursor_pos = {objcoord.x, objcoord.y, objcoord.z};

      gl.unmapBuffer(GL_PIXEL_PACK_BUFFER);
    }

    gl.bindBuffer(GL_PIXEL_PACK_BUFFER, 0);

    return;
  }

  // use raycasting for holes

  selection_result results (intersect_result (true));

  if (!results.empty())
  {
    auto const& hit(results.front().second);
    // hit cannot be something else than a chunk
    auto const& chunkHit = std::get<selected_chunk_type>(hit);
    _cursor_pos = chunkHit.position;

  }
}

glm::mat4x4 MapView::model_view(bool use_debug_cam) const
{
  if (_display_mode == display_mode::in_2D)
  {
    glm::vec3 eye = use_debug_cam ? _debug_cam.position : _camera.position;
    glm::vec3 target = eye;
    target.y -= 1.f;
    target.z -= 0.001f;
    auto center = target;
    auto up = glm::vec3(0.f, 1.f, 0.f);

    return glm::lookAt(eye, target, up);
  }
  else
  {
    if (use_debug_cam)
    {
        return _debug_cam.look_at_matrix();
    }
    else
    {
        return _camera.look_at_matrix();
    }
  }
}

glm::mat4x4 MapView::projection() const
{
  // float far_z = _settings->value("view_distance", 2000.f).toFloat() + 1.f; // don't access qsettings in mainloop, it's slow
  float far_z = _world->renderer()->_view_distance - TILE_RADIUS + 1.0f;

  if (_display_mode == display_mode::in_2D)
  {
    float half_width = width() * 0.5f * _2d_zoom;
    float half_height = height() * 0.5f * _2d_zoom;

    return glm::ortho(-half_width, half_width, -half_height, half_height, -1.f, far_z);
  }
  else
  {
    return glm::perspective(_camera.fov()._, aspect_ratio(), _fps_mode.get() ? 0.1f : 1.f, far_z);
  }
}

void MapView::withSecondaryRender(SecondaryPass pass)
{
  if (_secondaryPass) throw std::runtime_error("Another secondary render is pending.");
  // Run between editor picking and the normal world pass. The latter rebuilds
  // its visibility lists, sky, light grid and matrices before input or presentation.
  bool drawn = false;
  std::exception_ptr failure;
  _secondaryPass = [&](WorldRenderParams const& params, MinimapRenderSettings& minimap) {
    try { pass(params, minimap); }
    catch (...) { failure = std::current_exception(); }
    drawn = true;
  };
  // Qt may coalesce repaint() when another window covers the editor.
  // grabFramebuffer() synchronously invokes paintGL on the widget's own FBO.
  grabFramebuffer();
  _secondaryPass = {};
  if (failure) std::rethrow_exception(failure);
  if (!drawn) throw std::runtime_error("The editor could not draw the secondary view. Keep the 3D map visible.");
}

void MapView::draw_map()
{
  ZoneScoped;
  //! \ todo: make the current tool return the radius
  float radius = 0.0f, inner_radius = 0.0f, angle = 0.0f, orientation = 0.0f;
  glm::vec3 ref_pos;
  bool angled_mode = false, use_ref_pos = false;

  _cursorType = CursorType::CIRCLE;

  eTerrainType terrainType = eTerrainType_Flat;
  bool show_unpaintable_chunks = false;
  int displayed_water_layer = -1;
  auto cursorColor = cursor_color;
  MinimapRenderSettings minimapRenderSettings;

  auto draw_parameters = activeTool()->drawParameters();
  radius = draw_parameters.radius;
  inner_radius = draw_parameters.inner_radius;
  _cursorType = draw_parameters.cursor_type;
  terrainType = draw_parameters.terrain_type;
  angle = draw_parameters.angle;
  orientation = draw_parameters.orientation;
  ref_pos = draw_parameters.ref_pos;
  angled_mode = draw_parameters.angled_mode;
  use_ref_pos = draw_parameters.use_ref_pos;
  show_unpaintable_chunks = draw_parameters.show_unpaintable_chunks;
  displayed_water_layer = draw_parameters.displayed_water_layer;
  cursorColor = draw_parameters.cursor_color;
  minimapRenderSettings = draw_parameters.minimapRenderSettings;

  bool debug_cam = _debug_cam_mode.get();

  // math::frustum frustum(model_view(debug_cam) * projection());
  _model_view = model_view(debug_cam);
  _projection = projection();

  //! \note Select terrain below mouse, if no item selected or the item is map.
  if (!_secondaryPass && !(_world->has_selection()
    || _locked_cursor_mode.get()))
  {
    doSelection(true);
  }

  if (_camera_moved_since_last_draw)
  {
      _minimap->update();
  }

  bool show_unpaintable = _classic_ui ? show_unpaintable_chunks : _left_sec_toolbar->showUnpaintableChunk();



  WorldRenderParams renderParams;

  renderParams.cursorRotation = _cursorRotation;
  renderParams.cursor_type = _cursorType;
  renderParams.brush_radius = radius;
  renderParams.show_unpaintable_chunks = show_unpaintable;
  auto* renderer = _world->renderer();
  renderer->mapLightCursor.reset();
  if (terrainMode == editing_mode::light && renderer->mapLightEditorActive() && underMouse())
  {
    auto const mouse = mapFromGlobal(QCursor::pos());
    if (rect().contains(mouse) && !childAt(mouse))
    {
      renderer->mapLightCursor = glm::vec2(mouse.x(), mouse.y());
      renderer->mapLightViewport = glm::vec2(width(), height());
    }
  }
  renderParams.draw_only_inside_light_sphere = _left_sec_toolbar->drawOnlyInsideSphereLight();
  renderParams.draw_wireframe_light_sphere = _left_sec_toolbar->drawWireframeSphereLight();
  renderParams.alpha_light_sphere = _left_sec_toolbar->getAlphaSphereLight();
  renderParams.inner_radius_ratio = inner_radius;
  renderParams.angle = angle;
  renderParams.orientation = orientation;
  renderParams.use_ref_pos = use_ref_pos;
  renderParams.angled_mode = angled_mode;
  renderParams.draw_paintability_overlay = terrainMode == editing_mode::paint;
  renderParams.draw_layer_overflow = _draw_layer_overflow.get();
  renderParams.editing_mode = terrainMode;
  renderParams.camera_moved = debug_cam ? false : _camera_moved_since_last_draw;
  renderParams.draw_mfbo = _draw_mfbo.get();
  renderParams.draw_terrain = _draw_terrain.get();
  renderParams.draw_wmo = _draw_wmo.get();
  renderParams.draw_water = _draw_water.get();
  renderParams.water_optics = RenderPreviewSettings::opticsForFrame(_water_optics, renderParams.draw_water);
  renderParams.draw_dynamic_shadows = _draw_dynamic_shadows.get();
  renderParams.draw_wmo_doodads = _draw_wmo_doodads.get();
  renderParams.draw_models = _draw_models.get();
  renderParams.draw_model_animations = _draw_model_animations.get();
  renderParams.draw_models_with_box = _draw_models_with_box.get();
  renderParams.draw_hidden_models = _draw_hidden_models.get();
  renderParams.draw_sky = _draw_sky.get();
  renderParams.draw_skybox = _draw_skybox.get();
  renderParams.draw_fog = _draw_fog.get();
  renderParams.ground_editing_brush = terrainType;
  renderParams.water_layer = displayed_water_layer;
  renderParams.display_mode = _display_mode;
  renderParams.draw_occlusion_boxes = _draw_occlusion_boxes.get();
  renderParams.minimap_render = false;
  renderParams.draw_wmo_exterior = _draw_wmo_exterior.get();
  renderParams.render_select_m2_aabb = _render_m2_aabb;
  renderParams.render_select_m2_collission_bbox = _render_m2_collission_bbox;
  renderParams.render_select_wmo_aabb = _render_wmo_aabb;
  renderParams.render_select_wmo_groups_bounds = _render_wmo_groups_bounds;

  if (_secondaryPass)
  {
    auto pass = std::move(_secondaryPass);
    pass(renderParams, minimapRenderSettings);
    renderParams.camera_moved = true;
  }

  _world->renderer()->draw (
                  _model_view
                , _projection
                , _cursor_pos
                , cursorColor
                , ref_pos
                , _camera.position
                , &minimapRenderSettings
                , renderParams
                );

  // reset after each world::draw call
  _camera_moved_since_last_draw = false;
}

void MapView::keyPressEvent (QKeyEvent *event)
{
  int const key = event->key();
  auto const mods = event->modifiers() & ~Qt::KeypadModifier;
  bool const draftGesture = mods == Qt::NoModifier
      && (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Escape || key == Qt::Key_Delete);
  if (draftGesture && (hasFocus() || key == Qt::Key_Escape))
  {
    auto* tool = activeTool().get();
    if (draftCommand(*this, tool, key == Qt::Key_Enter ? Qt::Key_Return : key, mods))
      return;
    if (key == Qt::Key_Escape && terrainMode == editing_mode::object && objectPlacementActive())
      return;
  }

  if (event->key() == Qt::Key_Space)
  {
    _mod_space_down = true;
  }

  size_t const modifier
    ( ((event->modifiers() & Qt::ShiftModifier) ? MOD_shift : 0)
    | ((event->modifiers() & Qt::ControlModifier) ? MOD_ctrl : 0)
    | ((event->modifiers() & Qt::AltModifier) ? MOD_alt : 0)
    | ((event->modifiers() & Qt::MetaModifier) ? MOD_meta : 0)
    | ((event->modifiers() & Qt::KeypadModifier) ? MOD_num : 0)
    | (_mod_space_down ? MOD_space : 0)
    );

  for (auto&& hotkey : hotkeys)
  {
    if (event->key() == hotkey.key && modifier == hotkey.modifiers && hotkey.condition())
    {
      makeCurrent();
      OpenGL::context::scoped_setter const _ (::gl, context());

      hotkey.onPress();
      return;
    }
  }

  checkInputsSettings();

  // movement
  if (event->key() == _inputs[0])
  {
    moving = 1.0f;
  }
  if (event->key() == _inputs[1])
  {
    moving = -1.0f;
  }

  if (event->key() == Qt::Key_Up)
  {
    lookat = 0.75f;
  }
  if (event->key() == Qt::Key_Down)
  {
    lookat = -0.75f;
  }

  if (event->key() == Qt::Key_Right)
  {
    turn = 0.75f;
  }
  if (event->key() == Qt::Key_Left)
  {
    turn = -0.75f;
  }

  if (event->key() == _inputs[2])
  {
    strafing = 1.0f;
  }
  if (event->key() == _inputs[3])
  {
    strafing = -1.0f;
  }

  if (event->key() == _inputs[4])
  {
    updown = 1.0f;
  }
  if (event->key() == _inputs[5])
  {
    updown = -1.0f;
  }

  if (event->key() == Qt::Key_Home)
  {
	  _camera.position = glm::vec3(_cursor_pos.x, _cursor_pos.y + 50, _cursor_pos.z);
    _camera_moved_since_last_draw = true;
  }

  if (event->key() == Qt::Key_L)
  {
    freelook = true;
  }

  if (_display_mode == display_mode::in_2D)
  {
    TileIndex cur_tile = TileIndex(_camera.position);

    if (event->key() == Qt::Key_Up)
    {
      auto next_z = cur_tile.z - 1;
      _camera.position = glm::vec3((cur_tile.x * TILESIZE) + (TILESIZE / 2), _camera.position.y, (next_z * TILESIZE) + (TILESIZE / 2));
      _camera_moved_since_last_draw = true;
    }
    else if (event->key() == Qt::Key_Down)
    {
      auto next_z = cur_tile.z + 1;
      _camera.position = glm::vec3((cur_tile.x * TILESIZE) + (TILESIZE / 2), _camera.position.y, (next_z * TILESIZE) + (TILESIZE / 2));
      _camera_moved_since_last_draw = true;
    }
    else if (event->key() == Qt::Key_Left)
    {
      auto next_x = cur_tile.x - 1;
      _camera.position = glm::vec3((next_x * TILESIZE) + (TILESIZE / 2), _camera.position.y, (cur_tile.z * TILESIZE) + (TILESIZE / 2));
      _camera_moved_since_last_draw = true;
    }
    else if (event->key() == Qt::Key_Right)
    {
      auto next_x = cur_tile.x + 1;
      _camera.position = glm::vec3((next_x * TILESIZE) + (TILESIZE / 2), _camera.position.y, (cur_tile.z * TILESIZE) + (TILESIZE / 2));
      _camera_moved_since_last_draw = true;
    }

  }

  if (_gizmo_on.get() && !_transform_gizmo.isUsing())
  {
    if (!_change_operation_mode && event->key() == Qt::Key_Space)
    {
      if (_gizmo_operation == ImGuizmo::OPERATION::TRANSLATE)
      {
        updateGizmoOverlay(ImGuizmo::OPERATION::ROTATE);
      }
      else if (_gizmo_operation == ImGuizmo::OPERATION::ROTATE)
      {
        updateGizmoOverlay(ImGuizmo::OPERATION::SCALE);
      }
      else
      {
        updateGizmoOverlay(ImGuizmo::OPERATION::TRANSLATE);
      }

      _change_operation_mode = true;
    }
  }
}

void MapView::keyReleaseEvent (QKeyEvent* event)
{
  if (event->key() == Qt::Key_Space)
    _mod_space_down = false;

  if (_change_operation_mode && event->key() == Qt::Key_Space)
    _change_operation_mode = false;

  checkInputsSettings();

  size_t const modifier
  (((event->modifiers() & Qt::ShiftModifier) ? MOD_shift : 0)
      | ((event->modifiers() & Qt::ControlModifier) ? MOD_ctrl : 0)
      | ((event->modifiers() & Qt::AltModifier) ? MOD_alt : 0)
      | ((event->modifiers() & Qt::MetaModifier) ? MOD_meta : 0)
      | ((event->modifiers() & Qt::KeypadModifier) ? MOD_num : 0)
      | (_mod_space_down ? MOD_space : 0)
  );
  for (auto&& hotkey : hotkeys)
  {
      auto k = event->key();
      if (k == hotkey.key && modifier == hotkey.modifiers && hotkey.condition())
      {
          makeCurrent();
          OpenGL::context::scoped_setter const _(::gl, context());

          hotkey.onRelease();
          return;
      }
  }

  // movement
  if (event->key() == _inputs[0] || event->key() == _inputs[1])
  {
    moving = 0.0f;
  }

  if (event->key() == Qt::Key_Up || event->key() == Qt::Key_Down)
  {
    lookat = 0.0f;
  }

  if (event->key() == Qt::Key_Right || event->key() == Qt::Key_Left)
  {
    turn  = 0.0f;
  }

  if (event->key() == _inputs[2] || event->key() == _inputs[3])
  {
    strafing  = 0.0f;
  }

  if (event->key() == _inputs[4] || event->key() == _inputs[5])
  {
    updown  = 0.0f;
  }

  if (event->key() == Qt::Key_L || event->key() == Qt::Key_Minus)
  {
    freelook = false;
  }

}

void MapView::checkInputsSettings()
{
  QString _locale = _settings->value("keyboard_locale", "QWERTY").toString();

  // default is QWERTY
  _inputs = std::array<Qt::Key, 6>{Qt::Key_W, Qt::Key_S, Qt::Key_D, Qt::Key_A, Qt::Key_Q, Qt::Key_E};

  if (_locale == "AZERTY")
  {
      _inputs = std::array<Qt::Key, 6>{Qt::Key_Z, Qt::Key_S, Qt::Key_D, Qt::Key_Q, Qt::Key_A, Qt::Key_E};
  }
}

void MapView::focusOutEvent (QFocusEvent*)
{
  _mod_alt_down = false;
  _mod_ctrl_down = false;
  _mod_shift_down = false;
  _mod_space_down = false;
  _mod_num_down = false;

  moving = 0.0f;
  lookat = 0.0f;
  turn = 0.0f;
  strafing = 0.0f;
  updown = 0.0f;

  leftMouse = false;
  rightMouse = false;
  look = false;
  freelook = false;

  activeTool()->onFocusLost();
}

void MapView::mouseMoveEvent (QMouseEvent* event)
{
  //! \todo:  move the function call requiring a context in tick ?
  makeCurrent();
  OpenGL::context::scoped_setter const _ (::gl, context());
  QLineF const relative_movement (_last_mouse_pos, event->pos());

  if ((look || freelook) && !(_mod_shift_down || _mod_ctrl_down || _mod_alt_down || _mod_space_down))
  {
    _camera.add_to_yaw(math::degrees(relative_movement.dx() / XSENS));
    _camera.add_to_pitch(math::degrees(mousedir * relative_movement.dy() / YSENS));
    _camera_moved_since_last_draw = true;
  }

  Noggit::MouseMoveParameters params{
    .displayMode = _display_mode,
    .left_mouse = leftMouse,
    .right_mouse = rightMouse,
    .mod_shift_down = _mod_shift_down,
    .mod_ctrl_down = _mod_ctrl_down,
    .mod_alt_down = _mod_alt_down,
    .mod_num_down = _mod_num_down,
    .mod_space_down = _mod_space_down,
    .relative_movement = relative_movement,
    .mouse_position = event->pos()
  };

  activeTool()->onMouseMove(params);

  if (_display_mode == display_mode::in_2D && leftMouse && _mod_alt_down && _mod_shift_down)
  {
    strafing = ((relative_movement.dx() / XSENS) / -1) * 5.0f;
    moving = (relative_movement.dy() / YSENS) * 5.0f;
  }

  if (_display_mode == display_mode::in_2D && rightMouse && _mod_shift_down)
  {
    updown = (relative_movement.dy() / YSENS);
  }

  _last_mouse_pos = event->pos();
}

void MapView::change_selected_wmo_nameset(int set)
{
    auto last_entry = _world->get_last_selected_model();
    if (last_entry)
    {
        if (last_entry.value().index() != eEntry_Object)
        {
            return;
        }
        auto obj = std::get<selected_object_type>(last_entry.value());
        if (obj->which() == eWMO)
        {
            WMOInstance* wmo = static_cast<WMOInstance*>(obj);
            wmo->change_nameset(set);
            _world->updateTilesWMO(wmo, model_update::none); // needed?
            auto tiles = wmo->getTiles();
            for (auto tile : tiles)
            {
                tile->changed = true;
            }
        }
    }
}

void MapView::change_selected_wmo_doodadset(int set)
{
  for (auto& selection : _world->current_selection())
  {
    if (selection.index() != eEntry_Object)
      continue;

    auto obj = std::get<selected_object_type>(selection);

    if (obj->which() == eWMO)
    {
      auto wmo = static_cast<WMOInstance*>(obj);
      wmo->change_doodadset(set);
      _world->updateTilesWMO(wmo, model_update::none);
      auto tiles = wmo->getTiles();
      for (auto tile : tiles)
      {
        tile->changed = true;
      }
    }
  }
}

void MapView::mousePressEvent(QMouseEvent* event)
{
  if(event->source() == Qt::MouseEventNotSynthesized)
  {
    _tablet_manager->setIsActive(false);
  }

  makeCurrent();
  OpenGL::context::scoped_setter const _(::gl, context());

  // A modifier can change between ticks. Use the actual click for branching,
  // inserting a road node and sampling a placement model.
  auto* tool = activeTool().get();
  auto* painter = dynamic_cast<Noggit::TexturingTool*>(tool);
  bool const road = painter && painter->roadActive();
  tool->onMousePress({
      .button = event->button(),
      .mouse_position = event->pos(),
      .mod_shift_down = road ? event->modifiers().testFlag(Qt::ShiftModifier) : _mod_shift_down,
      .mod_ctrl_down = road || (terrainMode == editing_mode::object && objectPlacementActive())
                     ? event->modifiers().testFlag(Qt::ControlModifier) : _mod_ctrl_down,
      .mod_alt_down = road || (terrainMode == editing_mode::object && objectPlacementActive())
                    ? event->modifiers().testFlag(Qt::AltModifier) : _mod_alt_down,
      .mod_num_down = _mod_num_down,
      .mod_space_down = _mod_space_down,
      });

  switch (event->button())
  {
  case Qt::LeftButton:
    leftMouse = true;
    break;

  case Qt::RightButton:
    rightMouse = true;
    break;

  default:
    break;
  }

  if (leftMouse && terrainMode == editing_mode::minimap && !_mod_ctrl_down)
  {
      _drag_start_pos = event->pos();
      update();
  }

  if (rightMouse)
  {
    _right_click_pos = event->pos();
    look = true;
  }
}

void MapView::wheelEvent (QWheelEvent* event)
{
  //! \todo: move the function call requiring a context in tick ?
  makeCurrent();
  OpenGL::context::scoped_setter const _ (::gl, context());

  auto&& delta_for_range
    ( [&] (float range)
      {
        //! \note / 8.f for degrees, / 40.f for smoothness
        return (_mod_ctrl_down ? 0.01f : 0.1f) 
          * range 
          // alt = horizontal delta
          * (_mod_alt_down ? event->angleDelta().x() : event->angleDelta().y())
          / 320.f
          ;
      }
    );

  Noggit::MouseWheelParameters params
  {
      .event = *event,
      .mod_shift_down = _mod_shift_down,
      .mod_ctrl_down = _mod_ctrl_down,
      .mod_alt_down = _mod_alt_down,
      .mod_num_down = _mod_num_down,
      .mod_space_down = _mod_space_down,
  };
  activeTool()->onMouseWheel(params);
}

void MapView::mouseReleaseEvent (QMouseEvent* event)
{
  makeCurrent();
  OpenGL::context::scoped_setter const _(::gl, context());

  activeTool()->onMouseRelease(
  {
      .button = event->button(),
      .mouse_position = event->pos(),
      .mod_ctrl_down = _mod_ctrl_down,
  });

  switch (event->button())
  {
  case Qt::LeftButton:
    leftMouse = false;

    if (_display_mode == display_mode::in_2D)
    {
      strafing = 0;
      moving = 0;
    }

    if (terrainMode == editing_mode::minimap )
    {
        if (!_mod_ctrl_down)
        {
            auto drag_end_pos = event->pos();

            if (_drag_start_pos != drag_end_pos && !ImGuizmo::IsUsing())
            {
                const std::array<glm::vec2, 2> selection_box
                {
                    glm::vec2(std::min(_drag_start_pos.x(), drag_end_pos.x()), std::min(_drag_start_pos.y(), drag_end_pos.y())),
                    glm::vec2(std::max(_drag_start_pos.x(), drag_end_pos.x()), std::max(_drag_start_pos.y(), drag_end_pos.y()))
                };
                // _world->select_objects_in_area(selection_box, !_mod_shift_down, model_view(), projection(), width(), height(), objectEditor->drag_selection_depth(), _camera.position);
                _world->select_objects_in_area(selection_box, !_mod_shift_down, _model_view, _projection, width(), height(), 50000.0f, _camera.position);
            }
            else // Do normal selection when we just clicked
            {
                doSelection(false);
            }
        }
        else
        {
            doSelection(true);
        }
    }

    break;

  case Qt::RightButton:
    rightMouse = false;

    look = false;

    if (_display_mode == display_mode::in_2D)
      updown = 0;

    // // may need to be done in constructor of widget
    // this->setContextMenuPolicy(Qt::CustomContextMenu); 
    // connect(this, SIGNAL(customContextMenuRequested(const QPoint&)),
    //     this, SLOT(ShowContextMenu(const QPoint&)));



    break;

  default:
    break;
  }
}

MapView::ScopedTileResult MapView::inspectSelectedTiles(std::vector<TileIndex> const& requested,
                                                       bool saving, bool include_related_edits)
{
  ScopedTileResult result;
  if (!usesRetailMapWorkflow())
  {
    result.error = "Selected-tile operations are available on Retail maps.";
    return result;
  }
  if (NOGGIT_CUR_ACTION)
  {
    result.error = "Finish the active editing action first.";
    return result;
  }
  auto* terrainExport = static_cast<Noggit::MinimapTool*>(_tools[static_cast<int>(editing_mode::minimap)].get());
  if (terrainExport && terrainExport->isExportActive())
  {
    result.error = "Finish or cancel the terrain export first.";
    return result;
  }
  std::set<TileIndex> const unique(requested.begin(), requested.end());
  if (unique.empty() || unique.size() > 64)
  {
    result.error = "Select between 1 and 64 tiles.";
    return result;
  }

  auto& index = _world->mapIndex;
  if (saving && index.hasUnsavedMapDefinition())
  {
    result.error = "The map's WDT has unsaved changes. Save the map definition first.";
    return result;
  }
  _world->wait_for_all_tile_updates();
  auto const related = index.relatedDirtyTiles({unique.begin(), unique.end()});
  if (related.size() > 64)
  {
    result.error = "This group includes more than 64 dependent tiles.";
    return result;
  }
  for (auto const& tile : related)
  {
    bool const selected = unique.contains(tile);
    bool const dirty = index.has_unsaved_changes(tile);
    if (dirty)
      result.dirty.push_back(tile);
    if (!selected)
      result.related.push_back(tile);

    if (!index.hasTile(tile)
        || (saving && (!index.tileLoaded(tile) || index.getTile(tile)->loading_failed()))
        || (!saving && dirty)
        || (!selected && !include_related_edits))
      result.blocked.push_back(tile);
    else if (!saving || dirty)
      result.tiles.push_back(tile);
  }
  if (!result.blocked.empty())
    result.error = saving ? "Some tiles are unavailable or need related edits to be included."
                          : "Some tiles are unavailable or have unsaved edits.";
  return result;
}

MapView::ScopedTileResult MapView::saveSelectedTiles(std::vector<TileIndex> const& requested,
                                                    bool include_related_edits)
{
  auto result = inspectSelectedTiles(requested, true, include_related_edits);
  if (!result.error.empty())
  {
    result.tiles.clear();
    return result;
  }
  if (result.tiles.empty())
    return result;

  makeCurrent();
  OpenGL::context::scoped_setter const contextScope(::gl, context());
  auto tiles = std::move(result.tiles);
  try
  {
    _world->mapIndex.saveTileGroup(tiles, _world.get(), result.files);
  }
  catch (std::exception const& error)
  {
    result.error = error.what();
    return result;
  }
  result.tiles = std::move(tiles);
  result.object_warnings = savedObjectWarnings(_world->mapIndex, result.tiles);
  result.layer_warnings = terrainLayerWarnings(_world->mapIndex, result.tiles);
  try
  {
    using State = Noggit::DerivedMapState;
    auto const flags = State::pendingFlags(Noggit::Project::CurrentProject::get()->ProjectPath, _world->basename);
    for (auto const& tile : result.tiles)
      if (auto const pending = flags[tile.index()] & State::All)
      {
        result.pending_derived.push_back(tile);
        result.derived_flags.emplace_back(tile, pending);
      }
  }
  catch (std::exception const& error)
  {
    LogError << "[ADT Save] Saved, but could not read pending terrain state: " << error.what() << std::endl;
  }
  emit saved();
  return result;
}

MapView::ScopedTileResult MapView::updateSelectedTerrain(std::vector<TileIndex> const& requested, bool preview,
                                                        bool recover_from_retained)
{
  ScopedTileResult result;
  if (!usesRetailMapWorkflow())
  {
    result.error = "Terrain results are available on Retail maps.";
    return result;
  }
  if (_world->mapIndex.hasUnsavedMapDefinition())
  {
    result.error = "Save the map definition before updating terrain results.";
    return result;
  }
  using State = Noggit::DerivedMapState;
  auto const flags = State::pendingFlags(Noggit::Project::CurrentProject::get()->ProjectPath, _world->basename);
  std::set<TileIndex> const unique(requested.begin(), requested.end());
  for (auto const& tile : unique)
  {
    if (!_world->mapIndex.hasTile(tile) || _world->mapIndex.has_unsaved_changes(tile))
    {
      result.blocked.push_back(tile);
      continue;
    }
    if (auto const pending = flags[tile.index()] & State::All)
    {
      result.tiles.push_back(tile);
      result.derived_flags.emplace_back(tile, pending);
    }
  }
  if (!result.blocked.empty())
    result.error = "Save the selected ADTs and verify that they exist on this map.";
  if (!preview && result.error.empty() && !result.tiles.empty())
  {
    auto* minimap = static_cast<Noggit::MinimapTool*>(_tools[static_cast<int>(editing_mode::minimap)].get());
    if (!minimap->queueSavedTerrain(result.tiles, recover_from_retained))
      result.error = "Terrain results could not be queued.";
    else
      update();
  }
  return result;
}

MapView::ScopedTileResult MapView::reloadSelectedTiles(std::vector<TileIndex> const& requested)
{
  auto result = inspectSelectedTiles(requested, false);
  if (!result.error.empty())
  {
    result.tiles.clear();
    return result;
  }
  makeCurrent();
  OpenGL::context::scoped_setter const contextScope(::gl, context());
  auto& index = _world->mapIndex;
  auto tiles = std::move(result.tiles);
  for (auto const& tile : tiles)
    if (auto* current = index.getTile(tile))
      current->wait_until_loaded();
  _world->wait_for_all_tile_updates();
  for (auto const& tile : tiles)
    if (index.has_unsaved_changes(tile))
      result.blocked.push_back(tile);
  if (!result.blocked.empty())
  {
    result.error = "Selected tiles acquired unsaved edits. Review them before reloading.";
    return result;
  }
  std::unordered_set<MapTile*> previousTiles;
  std::unordered_set<MapChunk*> previousChunks;
  for (auto const& tile : tiles)
    if (index.tileLoaded(tile) && !index.getTile(tile)->loading_failed())
    {
      auto* previous = index.getTile(tile);
      previousTiles.insert(previous);
      for (unsigned z = 0; z < 16; ++z)
        for (unsigned x = 0; x < 16; ++x)
          previousChunks.insert(previous->getChunk(x, z));
    }
  previousChunks.erase(nullptr);

  std::vector<std::uint32_t> selectedObjects;
  struct TerrainSelection
  {
    TileIndex tile;
    unsigned x, z;
    std::tuple<int, int, int> triangle;
    glm::vec3 position;
  };
  std::vector<TerrainSelection> selectedTerrain;
  for (auto const& selection : _world->current_selection())
    if (auto* object = std::get_if<selected_object_type>(&selection))
      selectedObjects.push_back((*object)->uid);
    else if (auto* land = std::get_if<selected_chunk_type>(&selection))
      selectedTerrain.push_back({land->chunk->mt->index, static_cast<unsigned>(land->chunk->px),
        static_cast<unsigned>(land->chunk->py), land->triangle, land->position});

  auto vertexSelection = _world->getVertexSelectionCache();
  for (auto* chunk : previousChunks)
    if (vertexSelection.vertex_chunks.erase(chunk))
      for (auto& vertex : chunk->mVertices)
        vertexSelection.vertices_selected.erase(&vertex);
  for (auto* tile : previousTiles)
    vertexSelection.vertex_tiles.erase(tile);
  for (auto* chunk : previousChunks)
    vertexSelection.vertex_border_chunks.erase(chunk);
  _world->setVertexSelectionCache(vertexSelection);
  NOGGIT_ACTION_MGR->forgetReloadedTerrain(previousChunks, previousTiles);
  _world->reset_selection();

  // Release old instances across the entire selection before loading any
  // replacements, so a shared UID cannot collide with a stale neighbour.
  for (auto const& tile : tiles)
    index.unloadTile(tile);
  for (auto const& tile : tiles)
  {
    auto* current = index.loadTile(tile, true);
    if (current)
      current->wait_until_loaded();
    if (!current || current->loading_failed())
      result.blocked.push_back(tile);
    else
      result.tiles.push_back(tile);
  }
  _world->wait_for_all_tile_updates();
  for (auto uid : selectedObjects)
    if (auto* object = _world->getObjectInstance(uid))
      _world->add_to_selection(object, true);
  for (auto const& land : selectedTerrain)
    if (index.tileLoaded(land.tile) && !index.getTile(land.tile)->loading_failed())
      if (auto* chunk = index.getTile(land.tile)->getChunk(land.x, land.z))
        _world->add_to_selection(selected_chunk_type(chunk, land.triangle, land.position), true);

  if (!result.blocked.empty())
    result.error = "Some selected tiles could not be reloaded. Check the editor log.";
  emit rotationChanged();
  update();
  return result;
}

void MapView::selectTileOperation(bool saving)
{
  QDialog dialog(this);
  dialog.setWindowTitle(saving ? "Save selected tiles" : "Reload selected tiles");
  auto* layout = new QVBoxLayout(&dialog);
  auto* list = new QListWidget(&dialog);
  auto const current = TileIndex(_camera.position);
  auto& index = _world->mapIndex;
  for (unsigned z = 0; z < 64; ++z)
    for (unsigned x = 0; x < 64; ++x)
    {
      TileIndex const tile{x, z};
      if (!index.hasTile(tile) || (saving && !index.tileLoaded(tile)))
        continue;
      bool const dirty = index.has_unsaved_changes(tile);
      auto* entry = new QListWidgetItem(QString("%1_%2%3").arg(x).arg(z)
        .arg(dirty ? "  (unsaved edits)" : ""), list);
      entry->setData(Qt::UserRole, z * 64 + x);
      entry->setCheckState(tile == current ? Qt::Checked : Qt::Unchecked);
    }
  layout->addWidget(list);
  auto* includeRelated = new QCheckBox(QObject::tr("Include tiles with related object edits"), &dialog);
  if (saving)
    layout->addWidget(includeRelated);
  else
    includeRelated->hide();
  auto* actions = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
  connect(actions, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
  connect(actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  layout->addWidget(actions);
  dialog.resize(360, 500);
  if (dialog.exec() != QDialog::Accepted)
    return;

  std::vector<TileIndex> selected;
  for (int row = 0; row < list->count(); ++row)
    if (auto* entry = list->item(row); entry->checkState() == Qt::Checked)
    {
      auto const encoded = entry->data(Qt::UserRole).toUInt();
      selected.emplace_back(encoded % 64, encoded / 64);
    }
  auto result = saving ? saveSelectedTiles(selected, includeRelated->isChecked()) : reloadSelectedTiles(selected);
  if (!result.error.empty())
  {
    QStringList blocked;
    for (auto const& tile : result.blocked)
      blocked << QString("%1_%2").arg(static_cast<unsigned>(tile.x)).arg(static_cast<unsigned>(tile.z));
    auto message = QString::fromStdString(result.error);
    if (!blocked.empty())
      message += "\n" + blocked.join(", ");
    QMessageBox::warning(this, dialog.windowTitle(), message);
  }
  else if (saving)
  {
    showPendingTerrain(_main_window->statusBar(), _world->basename, true);
    showObjectWarnings(this, result.object_warnings);
  }
  else
    _main_window->statusBar()->showMessage(
      QString("Reloaded %1 tile(s)").arg(result.tiles.size()), 5000);
}

bool MapView::save(save_mode mode, bool interactive, QStringList* objectWarnings)
{
  bool save = true;

  activeTool()->saveSettings();

  bool const retail = usesRetailMapWorkflow();
  auto* terrain_export = retail
    ? static_cast<Noggit::MinimapTool*>(_tools[static_cast<int>(editing_mode::minimap)].get()) : nullptr;
  if (terrain_export && terrain_export->isExportActive())
  {
    _main_window->statusBar()->showMessage("Finish or cancel the terrain export before saving.", 10000);
    return false;
  }
  if (retail)
  {
    auto const failures = AsyncLoader::instance->loading_failures();
    if (!failures.empty())
    {
      if (!interactive) {
        _main_window->statusBar()->showMessage("Map save needs review. Check unresolved loading errors.", 10000);
        return false;
      }
      QStringList details;
      for (auto const& failure : failures)
        details << QString::fromStdString(failure.asset) + "\n" + QString::fromStdString(failure.reason);
      QMessageBox warning(QMessageBox::Warning, "Unresolved loading errors",
        QString("%1 loaded objects have unresolved errors. Saving may produce incomplete bounds or tile references.\n"
                "Fix UID checks placement bounds only, not skins, textures or WMO groups.\n\n"
                "Details lists the files and loader errors. Report:\n%2")
          .arg(failures.size()).arg(QString::fromStdString(AsyncLoader::instance->failure_report_path())),
        QMessageBox::NoButton, this);
      warning.setTextFormat(Qt::PlainText);
      warning.setDetailedText(details.join("\n\n"));
      auto cancel = warning.addButton(QMessageBox::Cancel);
      auto proceed = warning.addButton(QObject::tr("Save anyway"), QMessageBox::AcceptRole);
      warning.setDefaultButton(cancel);
      warning.setEscapeButton(cancel);
      warning.exec();
      save = warning.clickedButton() == proceed;
    }
  }
  else
  {
    if (AsyncLoader::instance->important_object_failed_loading())
    {
      if (!interactive) {
        _main_window->statusBar()->showMessage("Map save needs review. Check model loading errors.", 10000);
        return false;
      }
      save = false;
      QPushButton *yes, *no;

      QMessageBox first_warning;
      first_warning.setIcon(QMessageBox::Critical);
      first_warning.setWindowIcon(QIcon (":/icon"));
      first_warning.setWindowTitle(QObject::tr("Some models couldn't be loaded"));
      first_warning.setText(QObject::tr("Error:\nSome models could not be loaded and saving will cause collision and culling issues,"
        " this is most likely caused by missing or corrupted models."
        "\nCheck the log file for the list of model errors and fix them."
        "\nWould you still like to save ?"));
      // roles are swapped to force the user to pay attention and both are "accept" roles so that escape does nothing
      no = first_warning.addButton(QObject::tr("No"), QMessageBox::ButtonRole::AcceptRole);
      yes = first_warning.addButton(QObject::tr("Yes"), QMessageBox::ButtonRole::YesRole);
      first_warning.setDefaultButton(no);

      first_warning.exec();

      if (first_warning.clickedButton() == yes)
      {
        QMessageBox second_warning;
        second_warning.setIcon(QMessageBox::Warning);
        second_warning.setWindowIcon(QIcon (":/icon"));
        second_warning.setWindowTitle(QObject::tr("Are you sure ?"));
        second_warning.setText( QObject::tr("If you save you will have to save again all the adt containing the defective/missing models once you've fixed said models to correct all the issues.\n"
                                "By clicking yes you accept to bear all the consequences of your action and forfeit the right to complain to the developers about any culling and collision issues.\n\n"
                                "So... do you REALLY want to save ?")
                              );
        no = second_warning.addButton(QObject::tr("No"), QMessageBox::ButtonRole::YesRole);
        yes = second_warning.addButton(QObject::tr("Yes"), QMessageBox::ButtonRole::AcceptRole);
        second_warning.setDefaultButton(no);

        second_warning.exec();

        if (second_warning.clickedButton() == yes)
        {
          save = true;
        }
      }
    }
  }

  if (!interactive && mode == save_mode::current) return false;
  if (!retail && mode == save_mode::current
    && save 
    && (QMessageBox::warning
          (nullptr
          , QObject::tr("Save current map tile only")
          , QObject::tr("This can cause a collision bug when placing objects between two ADT borders!\n\n"
            "We recommend you to use the normal save function rather than "
            "this one to get the collisions right.")
          , QMessageBox::Save | QMessageBox::Cancel
          , QMessageBox::Cancel
          ) == QMessageBox::Cancel
       )
     )
  {
    save = false;
  }

  if (save)
  {
    makeCurrent();
    OpenGL::context::scoped_setter const _ (::gl, context());

    bool tiles_saved = false;
    std::vector<TileIndex> saved_tiles;
    try
    {
      if (retail)
      {
        _world->wait_for_all_tile_updates();
        if (mode == save_mode::current)
          saved_tiles.emplace_back(_camera.position);
        else
          for (auto* tile : _world->mapIndex.loaded_tiles())
            if (mode == save_mode::all || tile->changed.load()) saved_tiles.push_back(tile->index);
        saved_tiles = _world->mapIndex.relatedDirtyTiles(saved_tiles);
        std::vector<std::string> written;
        _world->mapIndex.saveTileGroup(saved_tiles, _world.get(), written);
        tiles_saved = true;
      }
      // Required source writes finish before any optional rendering/generation.
      else switch (mode)
      {
      case save_mode::current: tiles_saved = _world->mapIndex.saveTile(TileIndex(_camera.position), _world.get()); break;
      case save_mode::changed: tiles_saved = _world->mapIndex.saveChanged(_world.get()); break;
      case save_mode::all:     tiles_saved = _world->mapIndex.saveall(_world.get()); break;
      }
      if (!tiles_saved)
      {
        _main_window->statusBar()->showMessage("Map save incomplete", 10000);
        if (interactive) QMessageBox::warning(this, QObject::tr("Map save incomplete"),
          QObject::tr("One or more tiles could not be saved. Failed tiles remain marked as changed.\n\n"
          "Keep the map open and check log.txt for the failing tile and reason before retrying."));
        return false;
      }
      // Update the WDL only after every requested tile has been saved.
      if (!retail) _world->horizon.save_wdl(_world.get());

      for (auto&& dbc : _dirty_dbcs)
      {
        dbc->save();
      }
    }
    catch (std::exception const& error)
    {
      LogError << "[Map Save] Save incomplete: " << error.what() << std::endl;
      _main_window->statusBar()->showMessage("Map save incomplete", 10000);
      if (interactive) QMessageBox::warning(this, QObject::tr("Map save incomplete"),
        QString("Saving failed: %1\n\nKeep the map open and retry after resolving the error.")
          .arg(QString::fromUtf8(error.what())));
      return false;
    }

    NOGGIT_ACTION_MGR->purge();
    if (mode != save_mode::current)
    {
      try
      {
        int copies = Noggit::Project::MapCopies::onSave(_world->getMapID());
        if (copies) Log << "[Map Copy] Updated " << copies << " linked map(s)." << std::endl;
      }
      catch (std::exception const& error)
      {
        LogError << "[Map Copy] " << error.what() << std::endl;
        QMessageBox::warning(this, QObject::tr("Source saved; map sync incomplete"), QString::fromUtf8(error.what()));
      }
    }
    if (!retail)
    {
      AsyncLoader::instance->reset_object_fail();
      _main_window->statusBar()->showMessage("Map saved", 2000);
      return true;
    }

    auto const warnings = savedObjectWarnings(_world->mapIndex, saved_tiles);
    if (objectWarnings) *objectWarnings = warnings;
    if (interactive) showObjectWarnings(this, warnings);

    if (!saved_tiles.empty() && QSettings().value("retail/generate_derived_on_save", false).toBool())
    {
      if (terrain_export->queueSavedTerrain(saved_tiles))
      {
        _main_window->statusBar()->showMessage(
          QString("Map saved. Updating terrain results for %1 saved tile(s)...").arg(saved_tiles.size()), 15000);
        return true;
      }
      // Source files and DB changes are already saved. Queue setup failures
      // leave the persistent flags available for a later manual retry.
      _main_window->statusBar()->showMessage("Map saved; terrain update was not started. Results remain pending.", 15000);
      return true;
    }

    showPendingTerrain(_main_window->statusBar(), _world->basename, true);
    return true;
  }
  if (interactive)
  {
    QMessageBox::warning
      ( nullptr
      , QObject::tr("Map NOT saved")
      , QObject::tr("The map was NOT saved, don't forget to save before leaving")
      , QMessageBox::Ok
      );
  }
  return false;
}

void MapView::addHotkey(Qt::Key key, size_t modifiers, std::function<void()> function, std::function<bool()> condition)
{
  hotkeys.emplace_front (key, modifiers, function, condition);
}

void MapView::addHotkey(Qt::Key key, size_t modifiers, StringHash hotkeyName)
{
  hotkeys.emplace_front (key, modifiers
      , [=] { activeTool()->onHotkeyPress(hotkeyName); }
      , [=] { return activeTool()->hotkeyCondition(hotkeyName); }
      , [=] { activeTool()->onHotkeyRelease(hotkeyName); });
}

void MapView::unloadOpenglData()
{
  makeCurrent();

  if (!context() || !context()->isValid() || QOpenGLContext::currentContext() != context())
  {
    LogError << "Map view cleanup was skipped because its OpenGL context could not be made current." << std::endl;
    _gl_initialized = false;
    return;
  }

  OpenGL::context::scoped_setter const _ (::gl, context());

  ModelManager::unload_all(_context);
  WMOManager::unload_all(_context);
  TextureManager::unload_all(_context);

  for (MapTile* tile : _world->mapIndex.loaded_tiles())
  {
    tile->renderer()->unload();
    tile->Water.renderer()->unload();

    for (int i = 0; i < 16; ++i)
    {
      for (int j = 0; j < 16; ++j)
      {
        tile->getChunk(i, j)->unload();
      }
    }
  }

  _world->renderer()->unload();

  _buffers.unload();
  _gl_initialized = false;
}

QWidget* MapView::getSecondaryToolBar()
{
    return _viewport_overlay_ui->secondaryToolbarHolder;
}

QWidget* MapView::getLeftSecondaryToolbar()
{
    return _viewport_overlay_ui->leftSecondaryToolbarHolder;
}

[[nodiscard]]
Noggit::NoggitRenderContext MapView::getRenderContext()
{
  return _context;
}

[[nodiscard]]
World* MapView::getWorld() const
{
  return _world.get();
}

[[nodiscard]]
QDockWidget* MapView::getAssetBrowser()
{
  return _asset_browser_dock;
}

[[nodiscard]]
Noggit::Ui::Tools::AssetBrowser::Ui::AssetBrowserWidget* MapView::getAssetBrowserWidget()
{
  return _asset_browser;
}

Noggit::Ui::Tools::LightEditor* MapView::getLightEditor() const
{
  auto const index = static_cast<std::size_t>(editing_mode::light);
  if (index >= _tools.size() || !_tools[index]) return nullptr;
  return static_cast<Noggit::LightTool*>(_tools[index].get())->editor();
}

glm::vec3 MapView::cursorPosition() const
{
    return _cursor_pos;
}

void MapView::cursorPosition(glm::vec3 position)
{
    _cursor_pos = position;
}

void MapView::enableGizmoBar()
{
  _viewport_overlay_ui->gizmoBar->show();
}

void MapView::disableGizmoBar()
{
  _viewport_overlay_ui->gizmoBar->hide();
}

void MapView::setDbcDirty(DBCFile* dbc)
{
  for (auto&& dirty_dbc : _dirty_dbcs)
  {
    if (dirty_dbc == dbc)
    {
      return;
    }
  }

  _dirty_dbcs.emplace_back(dbc);
}

// also called when loading world/viewport in MapView::initializeGL()
void MapView::onSettingsSave()
{
  if (usesRetailMapWorkflow())
    _draw_model_animations.set(true);
  _classic_ui = _settings->value("classicUI", false).toBool();

  OpenGL::TerrainParamsUniformBlock* params = _world->renderer()->getTerrainParamsUniformBlock();
  params->draw_shadows = _draw_baked_shadows.get();
  params->wireframe_type = _settings->value("wireframe/type", false).toBool();
  params->wireframe_radius = _settings->value("wireframe/radius", 1.5f).toFloat();
  params->wireframe_width = _settings->value ("wireframe/width", 1.f).toFloat();

  /* temporaryyyyyy */
  params->climb_value = 1.0f;

  QColor c = _settings->value("wireframe/color").value<QColor>();
  glm::vec4 wireframe_color(c.redF(), c.greenF(), c.blueF(), c.alphaF());
  params->wireframe_color = wireframe_color;

  _world->renderer()->directional_lightning = _settings->value("directional_lightning", true).toBool();
  _world->renderer()->local_lightning = _settings->value("local_lightning", true).toBool();

  // refresh rendering
  _world->renderer()->markTerrainParamsUniformBlockDirty();
  _world->renderer()->skies()->force_update();

  _world->renderer()->_view_distance = _settings->value("view_distance", 2000.f).toFloat() + TILE_RADIUS;
  _world.get()->mapIndex.setLoadingRadius(_settings->value("loading_radius", 2).toInt());
  _world.get()->mapIndex.setUnloadDistance(_settings->value("unload_dist", 5).toInt());
  _world.get()->mapIndex.setUnloadInterval(_settings->value("unload_interval", 30).toInt());

  _camera.fov(math::degrees(_settings->value("fov", 54.f).toFloat()));
  _debug_cam.fov(math::degrees(_settings->value("fov", 54.f).toFloat()));

  int _fps_limit = _settings->value("fps_limit", 60).toInt();
  int _frametime = static_cast<int>((1.f / static_cast<float>(_fps_limit)) * 1000.f);
  // _update_every_event_loop.start(_frametime);
  _update_every_event_loop.setInterval(_frametime);

  bool vsync = _settings->value("vsync", false).toBool();
  format().setSwapInterval(vsync ? 1 
                           : Noggit::Application::NoggitApplication::instance()->getConfiguration()->GraphicsConfiguration.SwapChainInternal);

  bool doAntiAliasing = _settings->value("anti_aliasing", false).toBool();
  format().setSamples(doAntiAliasing ? 4 
                      : Noggit::Application::NoggitApplication::instance()->getConfiguration()->GraphicsConfiguration.SamplesCount);

  _render_m2_aabb = _settings->value("render/m2_aabb", false).toBool();
  _render_m2_collission_bbox = _settings->value("render/m2_coll_bb", false).toBool();
  _render_wmo_aabb = _settings->value("render/wmo_aabb", false).toBool();
  _render_wmo_groups_bounds = _settings->value("render/wmo_groups_bounds", false).toBool();

  // force updating rendering
  _camera_moved_since_last_draw = true;

  auto app_config = Noggit::Application::NoggitApplication::instance()->getConfiguration();
  app_config->modern_features = _settings->value("modern_features", false).toBool();

}

void MapView::setCameraDirty()
{
  _camera_moved_since_last_draw = true;
}

[[nodiscard]]
Noggit::Ui::minimap_widget* MapView::getMinimapWidget() const
{
  return _minimap;
}

void MapView::ShowContextMenu(QPoint pos) 
{
    // QApplication::startDragDistance() is 10
    bool mouse_moved = (QApplication::startDragDistance() / 5) < (_right_click_pos - pos).manhattanLength();

    // don't show context menu if dragging mouse
    if (mouse_moved || ImGuizmo::IsUsing())
        return;

    // TODO : build the menu only once, store it and instead use setVisible ?

    QMenu* menu = new QMenu(this);

    // Undo
    QAction action_undo(QObject::tr("Undo"), this);
    menu->addAction(&action_undo);
    action_undo.setShortcut(QKeySequence::Undo);
    QObject::connect(&action_undo, &QAction::triggered, [=]()
        {
            editHistory(*this, activeTool().get(), false);
        });
    // Redo
    QAction action_redo(QObject::tr("Redo"), this);
    menu->addAction(&action_redo);
    action_redo.setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z));
    QObject::connect(&action_redo, &QAction::triggered, [=]()
        {
            editHistory(*this, activeTool().get(), true);
        });

    activeTool()->registerContextMenuItems(menu);

    menu->exec(mapToGlobal(pos)); // synch
    // menu->popup(mapToGlobal(pos)); // asynch, needs to be preloaded to work
}

void MapView::onApplicationStateChanged(Qt::ApplicationState state)
{
    // auto interval = _update_every_event_loop.interval();

    if (!_settings->value("background_fps_limit", true).toBool())
        return;

    int fps_limit = _settings->value("fps_limit", 60).toInt();
    int fps_calcul = (int)((1.f / (float)fps_limit) * 1000.f);

    switch (state)
    {
    case Qt::ApplicationState::ApplicationHidden:
    {
        // The application is hidden and runs in the background.
        // this isn't minimized, it's when the window is entirely hidden, should never happen on noggit
        _update_every_event_loop.setInterval(1000); // set to 1fps
        break;
    }
    case Qt::ApplicationState::ApplicationActive:
    {
        _update_every_event_loop.setInterval(fps_calcul); // normal
        break;
    }
    case Qt::ApplicationState::ApplicationInactive:
    {
        // The application is visible, but not selected to be in front.
        _update_every_event_loop.setInterval(fps_calcul * 2); // half fps if inactive
        break;
    }
    case Qt::ApplicationState::ApplicationSuspended:
    {
        // don't run updates ?
        _update_every_event_loop.setInterval(1000);
        break;
    }
    default:
        break;
    }
}
