#include <noggit/BoolToggleProperty.hpp>
#include <noggit/formats/wdt/RetailMapLights.hpp>
#include <noggit/MapHeaders.h>
#include <noggit/TileIndex.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <QApplication>
#include <QKeyEvent>
#include <QJsonArray>
#include <QJsonObject>
#include <QCursor>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <memory>
#include <QAbstractSpinBox>
#include <QSlider>
#include <QWheelEvent>
#include <QCheckBox>
#include <QClipboard>
#include <QColorDialog>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QPixmap>
#include <QSettings>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <functional>
#include <limits>
#include <optional>
#include <utility>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>
#include <variant>

namespace BlizzardArchive::Listfile
{
  struct FileKey
  {
    explicit FileKey(std::string value) : path(std::move(value)) {}
    explicit FileKey(std::uint32_t id) : path("unknown_files/" + std::to_string(id)) {}
    std::string path;
    std::string const& stringRepr() const { return path; }
  };
}
struct Client
{
  std::string root;
  std::string getDiskPath(BlizzardArchive::Listfile::FileKey const& key)
  {
    return QDir(QString::fromStdString(root)).filePath(QString::fromStdString(key.path)).toStdString();
  }
};
namespace Noggit::Project
{
  struct Project { std::string ProjectPath; Client* ClientData; };
  struct CurrentProject
  {
    static Project* get()
    {
      static Client client;
      static Project project{"", &client};
      return &project;
    }
  };
}
namespace Noggit::ClientData
{
  struct RetailMapLightFile
  {
    using PointLight = Formats::RetailMapLights::PointLight;
    std::optional<std::vector<PointLight>> lights{std::vector<PointLight>{}};
    std::vector<PointLight> saved;
    std::size_t spotCount = 2;
    std::string error;
    QString path;
    unsigned nextId = 1;
    int saveCalls = 0;
    QString const& projectPath() const { return path; }
    bool fromProject() const { return false; }
    unsigned fileDataId() const { return 11; }
    std::string virtualPath() const { return "world/maps/testmap/testmap_lgt.wdt"; }
    Formats::RetailMapLights::PointChanges pendingChanges() const
    {
      Formats::RetailMapLights::PointChanges changes;
      for (auto const& point : *lights)
      {
        auto old = std::ranges::find(saved, point.id, &PointLight::id);
        if (old == saved.end()) ++changes.added;
        else if (old->position != point.position || old->intensity != point.intensity) ++changes.updated;
      }
      for (auto const& point : saved)
        if (std::ranges::find(*lights, point.id, &PointLight::id) == lights->end()) ++changes.removed;
      return changes;
    }
    bool hasUnsavedChanges() const { return !pendingChanges().empty(); }
    void discardChanges() { *lights = saved; }
    void reload(Client&) { discardChanges(); }
    unsigned allocatePointId() { return nextId++; }
    void save(std::vector<PointLight> points)
    {
      saved = points;
      *lights = std::move(points);
      ++saveCalls;
    }
  };
}
namespace ClientData = Noggit::ClientData;
namespace Project = Noggit::Project;
struct Skies
{
  struct Zone { unsigned playerConditionId; std::string name; };
  std::vector<Zone> zoneLightsWotlk{{0, "Base"}, {123, "Shore"}, {123, "Forest"}};
  unsigned condition = 0;
  unsigned previewCondition() const { return condition; }
  std::map<unsigned,std::vector<unsigned>> sceneConditions() const { return {{42,{123,456}}}; }
  QString previewDescription() const { return QString("PlayerCondition %1").arg(condition); }
  bool drawSkyScenes = true;
  void setDrawSkyScenes(bool enabled) { drawSkyScenes = enabled; }
  void setPreviewCondition(unsigned id) { condition = id; }
  void force_update() {}
};
struct Renderer
{
  Noggit::ClientData::RetailMapLightFile file;
  bool previewLocalDb2Lights = true;
  bool previewMapLights = true;
  bool previewSelectedMapLightOnly = false;
  bool showAllMapLightRadii = false;
  bool mapEditing = false;
  bool showAtmosphereVolumes = true;
  std::optional<glm::vec3> inspectedShadowPosition;
  std::optional<unsigned> selectedZoneLightVertex;
  std::optional<std::uint32_t> selected;
  std::unique_ptr<Skies> sky;
  auto* mapLights() { return &file; }
  auto& skies() { return sky; }
  void setMapLightEditorActive(bool value) { mapEditing = value; }
  void selectMapLight(std::optional<std::uint32_t> id) { selected = id; }
};
struct MapTile;
enum ChunkUpdateFlags { SHADOW = 1 };
struct MapChunk
{
  MapTile* mt = nullptr;
  int px = 0, py = 0;
  float xbase = 100, zbase = 100;
  std::uint8_t _shadow_map[4096]{};
  bool dirty = false;
  bool rootShadow = false;
  bool shadowsInRoot() const { return rootShadow; }
  void registerChunkUpdate(unsigned) { dirty = true; }
};
struct MapTile
{
  TileIndex index{0, 0};
  MapChunk chunk;
  MapChunk* getChunk(unsigned, unsigned) { return &chunk; }
};
struct SceneObject
{
  struct Model
  {
    BlizzardArchive::Listfile::FileKey key{"world/generic/lamp.m2"};
    auto const& file_key() const { return key; }
  } model;
  unsigned uid = 24;
  glm::vec3 pos{120.f, 25.f, 140.f};
  glm::mat4 transform{1.f};
  glm::mat4 transformMatrix() const { return transform; }
  Model* instance_model() { return &model; }
};
struct World
{
  std::string basename = "testmap";
  struct Index
  {
    MapTile tile;
    bool loaded = true;
    bool tileLoaded(TileIndex const&) const { return loaded; }
    MapTile* getTile(TileIndex const&) { return &tile; }
    unsigned retailMapLightFileDataId() const { return 11; }
    unsigned retailMapOcclusionFileDataId() const { return 12; }
    unsigned retailMapFogFileDataId() const { return 13; }
    unsigned retailMapWdlFileDataId() const { return 14; }
  } mapIndex;
  Renderer render;
  std::vector<SceneObject*> selectedObjects;
  auto const& get_selected_objects() const { return selectedObjects; }
  Renderer* renderer() { return &render; }
};
enum class editing_mode { mccv, light };
using selected_object_type = SceneObject*;
enum { eEntry_Object, eEntry_MapChunk };
class LightEditor;
struct MapView : QWidget
{
  World* world = nullptr;
  LightEditor* editor = nullptr;
  World* getWorld() const { return world; }
  LightEditor* getLightEditor() const { return editor; }
  QPoint pointer{20, 20};
  glm::vec3 surface{112, 29, 118};
  SceneObject* hitObject = nullptr;
  float hitDistance = 1.f;
  bool hasHit = true;
  QPoint mapFromGlobal(QPoint const&) const { return pointer; }
  using Hit = std::pair<float, std::variant<SceneObject*, MapChunk*>>;
  std::vector<Hit> intersect_result(bool, QPoint, bool)
  {
    if (!hasHit) return {};
    if (hitObject) return {{hitDistance, hitObject}};
    return {{hitDistance, static_cast<MapChunk*>(nullptr)}};
  }
  struct Ray { glm::vec3 target; glm::vec3 position(float) const { return target; } };
  Ray intersect_ray(QPoint) const { return {surface}; }
  struct Tool { editing_mode editingMode() const { return editing_mode::light; } } tool;
  Tool* activeTool() { return &tool; }
  Noggit::BoolToggleProperty _draw_vertex_color{true};
  Noggit::BoolToggleProperty _draw_fog{false};
  Noggit::BoolToggleProperty _draw_skybox{true};
  Noggit::BoolToggleProperty _draw_baked_shadows{false};
  Noggit::BoolToggleProperty _draw_dynamic_shadows{false};
  struct Camera { glm::vec3 position{100, 20, 100}; } camera;
  Camera* getCamera() { return &camera; }
  editing_mode mode = editing_mode::mccv;
  editing_mode get_editing_mode() const { return mode; }
  void set_editing_mode(editing_mode value) { mode = value; }
};
class LightEditor : public QWidget
{
public:
  World* _world;
  MapView* _map_view;
  QTabWidget* lightning_tabs;
  bool _retail = true;
  bool isRetailLighting() const { return _retail; }
  struct TestSky { bool global; int Id; glm::vec3 pos; };
  TestSky* activeSky = nullptr;
  TestSky* get_selected_sky() const { return activeSky; }
  QDoubleSpinBox *pos_x_spin, *pos_y_spin, *pos_z_spin;
  void updateLightning() {}
  void clearAtmosphereSelection() { activeSky = nullptr; clearAtmospherePin(); }
  std::function<void()> _clear_map_point;
  std::function<std::optional<std::uint32_t>(Noggit::Formats::RetailMapLights::PointLight, bool)> _apply_map_point;
  std::function<void()> _save_map_points;
  void clearViewportSelection();
  std::optional<glm::vec3> movableLightPosition(std::uint64_t* selectionKey = nullptr) const;
  void moveSelectedLight(glm::vec3 const&);
  void queueSelectedLightMove(glm::vec3 const&);
  std::optional<std::pair<std::uint64_t, glm::vec3>> _queued_light_move;
  bool _light_move_scheduled = false;
  QWidget* createLightPlacementControls(QWidget*);
  void refreshLightPlacement();
  std::optional<glm::vec3> lightPositionAtCursor(SceneObject** reference = nullptr) const;
  bool eventFilter(QObject*, QEvent*) override;
  std::function<void()> _copy_light, _cut_light, _paste_light, _undo_light, _delete_light;
  QPushButton* _delete_retail_light = nullptr;
  bool zoneUndoAvailable = false;
  bool canUndoZoneLightVertex() const { return zoneUndoAvailable; }
  bool undoZoneLightVertex() { return std::exchange(zoneUndoAvailable, false); }
  struct LightObjectReference { std::uint64_t lightKey; unsigned uid; glm::mat4 transform; QString name; };
  std::optional<LightObjectReference> _light_object_reference;
  int _object_placement_mode = 0;
  std::vector<QWidget*> _placement_controls;
  bool useLightObjectReference(SceneObject&, glm::vec3 const&);
  QComboBox* _retail_source = nullptr;
  QComboBox* _zoneCondition = nullptr;
  QLabel* _skyDetails = nullptr;
  QStackedWidget* _retail_source_pages = nullptr;
  QLabel* _retail_source_path = nullptr;
  QLabel* _retail_source_help = nullptr;
  QWidget* _retail_adt_controls = nullptr;
  QPushButton* _retail_export = nullptr;
  QString _retail_output_path;
  struct TerrainLightTarget { TileIndex tile; int chunkX, chunkZ, sample; glm::vec3 position; bool rootShadow; };
  std::optional<TerrainLightTarget> _terrain_target;
  QLabel* _terrain_sample_label = nullptr;
  QPushButton* _paint_shadow = nullptr;
  QPushButton* _erase_shadow = nullptr;
  QPushButton* _clear_terrain_selection = nullptr;
  bool isTerrainLightingEditing() const;
  bool isAtmosphereEditing() const;
  void clearAtmospherePin() {}
  void inspectTerrainLight(MapChunk const&, glm::vec3);
  static int shadowSampleAt(MapChunk const&, glm::vec3);
  MapChunk* inspectedTerrainChunk() const;
  void refreshTerrainSample();
  void editTerrainShadow(bool);
  std::function<void(std::uint32_t)> _select_map_point;
  std::function<std::optional<glm::vec3>()> _map_point_position;
  std::function<void(glm::vec3 const&)> _move_map_point;
  std::size_t _inspected_map_point_index = 0;
  std::optional<std::uint32_t> _inspected_map_point;
  int exportCalls = 0;
  void exportRetailLighting() { ++exportCalls; }
  void setupRetailLightingSources(QVBoxLayout*);
  void refreshRetailLightingSource();
  void setupMapLightsTab(QWidget*);
  void selectMapPointLight(std::uint32_t);
  std::optional<std::uint32_t> applyMapPoint(Noggit::Formats::RetailMapLights::PointLight const&, bool);
  void saveMapPoints();
  bool isMapPointEditing() const;
};

// Qt 5.15's offscreen QMessageBox::showEvent dereferences a missing platform
// window on this SDK. The confirmation boundary is substituted, while the
// source widgets and production callbacks below execute without replacement.
struct FixtureMessageBox
{
  enum StandardButton { Yes, No };
  static inline StandardButton answer = Yes;
  static inline int questions = 0;
  static inline QString lastWarning;
  static StandardButton question(QWidget*, QString const&, QString const&) { ++questions; return answer; }
  static void warning(QWidget*, QString const&, QString const& text) { lastWarning = text; }
  static void information(QWidget*, QString const&, QString const&) {}
};

namespace Noggit::ActionFlags { constexpr int eCHUNK_SHADOWS = 1; }
struct FixtureAction
{
  int registrations = 0;
  void registerChunkShadowChange(MapChunk*) { ++registrations; }
};
struct FixtureActions
{
  FixtureAction action;
  bool active = false;
  FixtureAction* beginAction(MapView*, int) { active = true; return &action; }
  void endAction() { active = false; }
} fixtureActions;
#define NOGGIT_ACTION_MGR (&fixtureActions)
#define NOGGIT_CUR_ACTION (fixtureActions.active ? &fixtureActions.action : nullptr)

// PRODUCTION_CODE

void require(bool condition, char const* message)
{
  if (!condition) throw std::runtime_error(message);
}

int main(int argc, char** argv)
{
  QApplication app(argc, argv);
  try
  {
    auto const screenshotPath = qEnvironmentVariable("NOGGIT_LIGHT_PLACEMENT_SCREENSHOT");
    if (!screenshotPath.isEmpty())
    {
      auto const fontPath = qEnvironmentVariable("NOGGIT_LIGHT_PLACEMENT_FONT", "C:/Windows/Fonts/segoeui.ttf");
      auto const fontId = QFontDatabase::addApplicationFont(fontPath);
      require(fontId >= 0, "load inspector capture font");
      auto const families = QFontDatabase::applicationFontFamilies(fontId);
      require(!families.isEmpty(), "inspector capture font has a family");
      app.setFont(QFont(families.front(), 9));
    }
    QTemporaryDir project;
    require(project.isValid(), "temporary project");
    auto* activeProject = Noggit::Project::CurrentProject::get();
    activeProject->ProjectPath = project.path().toStdString();
    activeProject->ClientData->root = activeProject->ProjectPath;
    require(QDir(project.path()).mkpath("dbfilesclient"), "native DB2 directory");

    World world;
    auto& file = world.render.file;
    file.path = project.filePath("world/maps/testmap/testmap_lgt.wdt");
    Noggit::ClientData::RetailMapLightFile::PointLight point;
    point.position = {100, 20, 100};
    point.attenuationEnd = 10;
    file.lights->push_back(point);
    file.saved = *file.lights;
    MapView view;
    LightEditor editor;
    editor._world = &world;
    editor._map_view = &view;
    view.world = &world;
    view.editor = &editor;
    auto* layout = new QVBoxLayout(&editor);
    editor.lightning_tabs = new QTabWidget(&editor);
    editor.lightning_tabs->addTab(new QWidget, "Selection");
    editor.lightning_tabs->addTab(new QWidget, "Edit");
    layout->addWidget(editor.lightning_tabs);
    editor.setupRetailLightingSources(layout);
    editor.show();
    app.processEvents();

    require(editor._zoneCondition->count() == 0, "Atmosphere queried before world initialization");
    world.render.sky = std::make_unique<Skies>();
    editor.refreshRetailLightingSource();
    require(editor._zoneCondition->count() == 3 && editor._zoneCondition->itemData(2).toUInt() == 456,
            "Duplicate or missing ZoneLight or sky scene condition");
    editor._zoneCondition->setCurrentIndex(1);
    editor._zoneCondition->activated(1);
    require(world.render.sky->previewCondition() == 123, "Condition preview not applied");
    auto* skyDetails = editor.findChild<QCheckBox*>("lightingSkyDetails");
    require(skyDetails && !skyDetails->isChecked(), "Unexpected atmosphere diagnostics state");
    skyDetails->click();
    require(editor._skyDetails->text().contains("123"), "Atmosphere omitted current condition");
    skyDetails->click();
    auto* sceneToggle = editor.findChild<QCheckBox*>("lightingSkyScenes");
    require(sceneToggle && sceneToggle->isChecked(), "Missing sky scenes preview");
    sceneToggle->click();
    require(!world.render.sky->drawSkyScenes, "Sky scenes toggle did not reach renderer");
    sceneToggle->click();
    editor._zoneCondition->setCurrentIndex(0);
    editor._zoneCondition->activated(0);
    require(world.render.sky->previewCondition() == 0, "Condition preview not cleared");
    require(editor._retail_source->count() == 6, "source switcher covers map and DB2 layers");
    require(editor._retail_source_pages->currentIndex() == 0 && !world.render.mapEditing, "DB2 initial source");
    editor._retail_export->click();
    require(editor.exportCalls == 1, "export action routed");
    using Noggit::Mapping::lightCommand;
    QJsonArray const nearPoint{100, 20, 100};
    auto nearby = lightCommand(view, "list_lights", {{"position", nearPoint}});
    require(nearby["lights"].toArray().size() == 1 && nearby["total_in_radius"].toInt() == 1
      && nearby["source"].toString().endsWith("_lgt.wdt") && !editor.isMapPointEditing(),
      "nearby point list finds the correct file without changing mode or selection");
    for (QJsonObject const invalid : {QJsonObject{{"id", 0}, {"position", QJsonArray{-1, 20, 100}}},
                                      QJsonObject{{"id", 0}, {"color", QJsonArray{1.5, 0, 0}}},
                                      QJsonObject{{"id", 0}, {"inner_radius", 15}},
                                      QJsonObject{{"id", 16}, {"intensity", 1}}})
    {
      bool rejected = false;
      try { lightCommand(view, "update_light", invalid); }
      catch (std::invalid_argument const&) { rejected = true; }
      require(rejected && !file.hasUnsavedChanges() && !editor.isMapPointEditing(), "bad light request leaves editor untouched");
    }
    lightCommand(view, "update_light", {{"id", 0}, {"intensity", 3}});
    require(world.render.selected == 0 && view.mode == editing_mode::light
      && editor.isMapPointEditing() && file.lights->front().intensity == 3.f && file.saveCalls == 0,
      "external edit opens the correct inspector from DB2 and updates live point zero without saving");
    auto const copy = lightCommand(view, "copy_light", {{"id", 0}, {"position", QJsonArray{110, 20, 100}}});
    auto const copyId = copy["light"].toObject()["id"].toInt();
    require(copyId != 0 && world.render.selected == copyId && file.lights->size() == 2
      && file.lights->back().position.x == 110 && file.lights->back().intensity == 3.f,
      "external point creation selects a new ID");
    editor._undo_light();
    require(file.lights->size() == 1 && world.render.selected == 0 && file.lights->front().intensity == 3.f,
      "editor undo reverses external creation as one action");
    editor._undo_light();
    require(!file.hasUnsavedChanges() && file.lights->front().intensity == point.intensity,
      "editor undo restores point properties from before the external edit");
    require(!lightCommand(view, "save_lights", {})["saved"].toBool() && file.saveCalls == 0,
      "saving unchanged light data performs no write");
    editor.selectMapPointLight(0);
    require(editor._retail_source_pages->currentIndex() == 1 && world.render.mapEditing, "map source activates viewport tool");
    require(editor.isMapPointEditing(), "external selection activates point source");
    auto* list = editor.findChild<QListWidget*>("mapLightingPoints");
    require(list && list->count() == 1, "map list populated");
    auto* browser = editor.findChild<QWidget*>("mapLightingBrowser");
    auto* details = editor.findChild<QWidget*>("mapLightingDetails");
    auto* back = editor.findChild<QPushButton*>("mapLightingBack");
    auto* scope = editor.findChild<QComboBox*>("mapLightingScope");
    auto* filter = editor.findChild<QLineEdit*>("mapLightingFilter");
    auto* title = editor.findChild<QLabel*>("mapLightingSelection");
    require(details->isVisible() && !browser->isVisible() && title->text().contains("#0"),
      "world selection immediately opens the named point inspector");
    require(world.render.selected == 0 && !file.hasUnsavedChanges(), "external ID zero selection is read-only");
    auto* placement = details->findChild<QWidget*>("lightObjectPlacement");
    require(placement, "map point inspector includes object placement controls");
    auto* pickObject = placement->findChild<QPushButton*>("pickLightObject");
    auto* useSelectedObject = placement->findChild<QPushButton*>("useSelectedLightObject");
    auto* placementMode = placement->findChild<QComboBox*>("lightObjectPlacementMode");
    auto* reference = placement->findChild<QLabel*>("lightObjectReference");
    auto* localX = placement->findChild<QDoubleSpinBox*>("lightObjectOffset0");
    auto* localHeight = placement->findChild<QDoubleSpinBox*>("lightObjectOffset1");
    require(!pickObject && !file.hasUnsavedChanges(), "no Pick button or pending placement step");
    require(!useSelectedObject->isEnabled(), "object pivot needs exactly one object selection");
    {
      SceneObject object;
      object.transform = glm::scale(glm::rotate(glm::translate(glm::mat4(1.f), object.pos),
        glm::radians(90.f), glm::vec3(0, 1, 0)), glm::vec3(2.f));
      auto const originalTransform = object.transform;
      auto const originalPivot = object.pos;
      auto const surface = glm::vec3(object.transform * glm::vec4(1.f, 3.f, -2.f, 1.f));
      require(editor.useLightObjectReference(object, surface), "point zero can be placed on object surface");
      require(glm::distance(file.lights->front().position, surface) < 0.001f,
        "surface reference moves the selected source");
      require(std::abs(localX->value() - 1.f) < 0.001f && std::abs(localHeight->value() - 3.f) < 0.001f,
        "surface coordinates are converted to rotated scaled object axes");
      require(reference->text().contains("UID 24") && reference->text().contains("lamp.m2"),
        "placement reference identifies the object and model");
      localHeight->setValue(3.25);
      auto const raised = glm::vec3(object.transform * glm::vec4(1.f, 3.25f, -2.f, 1.f));
      require(glm::distance(file.lights->front().position, raised) < 0.001f,
        "local height adjustment respects object rotation and scale");
      require(placement->findChild<QLabel*>("lightGamePosition")->text().contains("31.500"),
        "game coordinates reflect the new light height");
      if (!screenshotPath.isEmpty())
      {
        auto* originalParent = placement->parentWidget();
        auto* originalLayout = qobject_cast<QVBoxLayout*>(originalParent->layout());
        auto const originalIndex = originalLayout->indexOf(placement);
        auto const minimumSize = placement->minimumSize();
        auto const maximumSize = placement->maximumSize();
        QScrollArea capture;
        capture.setWidgetResizable(true);
        auto* content = new QWidget;
        auto* captureLayout = new QVBoxLayout(content);
        captureLayout->setContentsMargins(0, 0, 0, 0);
        captureLayout->setAlignment(Qt::AlignTop);
        captureLayout->addWidget(placement);
        placement->setFixedWidth(250);
        capture.setWidget(content);
        capture.resize(280, 900);
        capture.show();
        app.processEvents();
        require(placement->width() == 250, "placement group fits the narrow tool panel");
        require(capture.grab().save(screenshotPath), "save narrow object placement inspector capture");
        placement->setParent(originalParent);
        placement->setMinimumSize(minimumSize);
        placement->setMaximumSize(maximumSize);
        originalLayout->insertWidget(originalIndex, placement);
        placement->show();
      }
      world.selectedObjects = {&object};
      editor.refreshLightPlacement();
      require(useSelectedObject->isEnabled(), "selected object pivot action enables for one object");
      useSelectedObject->click();
      require(file.lights->front().position == originalPivot && localX->value() == 0 && localHeight->value() == 0,
        "selected object pivot starts with zero local offsets");
      placementMode->setCurrentIndex(1);
      view.hitObject = &object;
      view.surface = surface;
      require(editor.lightPositionAtCursor() == originalPivot,
        "cursor pivot mode uses object origin instead of surface");
      require(object.pos == originalPivot && object.transform == originalTransform && file.saveCalls == 0,
        "placement does not modify the reference object or save automatically");
      placementMode->setCurrentIndex(0);
      view.hitObject = nullptr;
      require(!editor.useLightObjectReference(object, {0, std::numeric_limits<float>::quiet_NaN(), 0})
        && file.lights->front().position == originalPivot, "invalid hit keeps the current light");
      object.transform = glm::mat4(0.f);
      require(!editor.useLightObjectReference(object, surface)
        && file.lights->front().position == originalPivot, "singular object transform rejects placement");
      world.selectedObjects.clear();
    }
    localHeight->setValue(0.5);
    require(glm::distance(file.lights->front().position, glm::vec3(120.f, 26.f, 140.f)) < 0.001f,
      "reference offsets remain safe after the picked object is released");
    SceneObject minimumScaleObject;
    minimumScaleObject.transform = glm::scale(glm::translate(glm::mat4(1.f), minimumScaleObject.pos),
      glm::vec3(1.f / 1024.f));
    require(editor.useLightObjectReference(minimumScaleObject, minimumScaleObject.pos),
      "smallest supported object scale remains valid for placement");
    auto otherPoint = point;
    otherPoint.id = 55;
    file.lights->push_back(otherPoint);
    editor.selectMapPointLight(55);
    SceneObject otherObject;
    require(file.lights->back().position == point.position && !editor._light_object_reference,
      "switching target cannot reuse the previous object reference");
    file.lights->pop_back();
    editor.selectMapPointLight(0);
    editor.moveSelectedLight(point.position);
    require(!file.hasUnsavedChanges(), "placement draft can return exactly to original position");
    auto* wheelField = editor.findChild<QWidget*>("mapLightingProperties")->findChild<QDoubleSpinBox*>();
    auto oldValue = wheelField->value();
    QWheelEvent wheel(QPointF(5,5), QPointF(5,5), QPoint(), QPoint(0,120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(wheelField, &wheel);
    require(wheelField->value() == oldValue && !file.hasUnsavedChanges(), "wheel over property leaves light unchanged");
    auto pressKey = [&](int code, Qt::KeyboardModifiers modifiers)
    {
      QKeyEvent key(QEvent::KeyPress, code, modifiers);
      QApplication::sendEvent(&view, &key);
    };
    pressKey(Qt::Key_C, Qt::ControlModifier);
    view.surface = {112, 29, 118};
    QKeyEvent overridePaste(QEvent::ShortcutOverride, Qt::Key_V, Qt::ControlModifier);
    QApplication::sendEvent(&view, &overridePaste);
    require(overridePaste.isAccepted() && file.lights->size() == 1,
      "shortcut override reserves paste without performing it twice");
    pressKey(Qt::Key_V, Qt::ControlModifier);
    require(file.lights->size() == 2 && file.lights->back().position == view.surface
      && file.lights->back().id != point.id && file.lights->front().position == point.position,
      "Ctrl+V immediately copies to the fresh mouse hit with a new ID");
    QKeyEvent repeatPaste(QEvent::KeyPress, Qt::Key_V, Qt::ControlModifier, QString(), true);
    QApplication::sendEvent(&view, &repeatPaste);
    require(file.lights->size() == 2, "holding Ctrl+V does not create repeated lights");
    pressKey(Qt::Key_Z, Qt::ControlModifier);
    require(file.lights->size() == 1 && file.lights->front().position == point.position, "Ctrl+Z removes pasted copy");
    // No destination must not allocate an ID, mutate selection or overwrite clipboard.
    auto const nextId = file.nextId;
    for (int failure = 0; failure < 5; ++failure)
    {
      view.pointer = failure == 0 ? QPoint(-5, -5) : QPoint(20, 20);
      view.hasHit = failure != 1;
      view.hitDistance = failure == 2 ? -1.f : 1.f;
      view.surface = failure == 3 ? glm::vec3(0, std::numeric_limits<float>::quiet_NaN(), 0)
        : failure == 4 ? glm::vec3(-1, 10, 20) : glm::vec3(112, 29, 118);
      pressKey(Qt::Key_V, Qt::ControlModifier);
      require(file.lights->size() == 1 && file.nextId == nextId && editor._inspected_map_point == 0,
        "invalid cursor target leaves data, selection and ID allocation unchanged");
    }
    view.surface = {114, 30, 119};
    view.hasHit = true;
    pressKey(Qt::Key_V, Qt::ControlModifier);
    require(file.lights->size() == 2 && file.lights->back().position == view.surface,
      "clipboard remains usable after failed paste");
    pressKey(Qt::Key_Z, Qt::ControlModifier);
    // Cut and delete are single undoable actions and never ask for confirmation.
    int const confirmations = FixtureMessageBox::questions;
    FixtureMessageBox::answer = FixtureMessageBox::No;
    pressKey(Qt::Key_X, Qt::ControlModifier);
    require(file.lights->empty() && !world.render.selected && FixtureMessageBox::questions == confirmations,
      "Ctrl+X cuts the selected source without a confirmation");
    view.surface = {120, 32, 125};
    pressKey(Qt::Key_V, Qt::ControlModifier);
    require(file.lights->size() == 1 && file.lights->front().position == view.surface
      && file.lights->front().attenuationEnd == point.attenuationEnd,
      "cut source pastes immediately at the mouse with its light settings");
    pressKey(Qt::Key_Z, Qt::ControlModifier);
    require(file.lights->empty(), "undo paste after cut removes the pasted source");
    pressKey(Qt::Key_Z, Qt::ControlModifier);
    require(file.lights->size() == 1 && editor._inspected_map_point == 0
      && file.lights->front().position == point.position, "undo cut restores original source and selection");
    pressKey(Qt::Key_Delete, Qt::NoModifier);
    require(file.lights->empty() && FixtureMessageBox::questions == confirmations, "Del deletes immediately");
    pressKey(Qt::Key_V, Qt::ControlModifier);
    require(file.lights->size() == 1, "clipboard supports paste after source deletion");
    pressKey(Qt::Key_Z, Qt::ControlModifier);
    pressKey(Qt::Key_Z, Qt::ControlModifier);
    require(file.lights->size() == 1 && editor._inspected_map_point == 0, "undo deletion restores light and selection");
    auto* removePoint = editor.findChild<QPushButton*>("deleteMapLight");
    removePoint->click();
    require(file.lights->empty() && FixtureMessageBox::questions == confirmations, "Delete button never asks either");
    pressKey(Qt::Key_Z, Qt::ControlModifier);
    FixtureMessageBox::answer = FixtureMessageBox::Yes;
    QLineEdit textInput(&editor);
    textInput.setText("light name");
    textInput.selectAll();
    QKeyEvent textCut(QEvent::KeyPress, Qt::Key_X, Qt::ControlModifier);
    QApplication::sendEvent(&textInput, &textCut);
    require(textInput.text().isEmpty() && file.lights->size() == 1,
      "Ctrl+X in text fields cuts text instead of the light");
    // Pasting on a model retains its reference for fine local offsets.
    view.hitObject = &minimumScaleObject;
    placementMode->setCurrentIndex(1);
    pressKey(Qt::Key_V, Qt::ControlModifier);
    require(file.lights->size() == 2 && file.lights->back().position == minimumScaleObject.pos
      && editor._light_object_reference && reference->text().contains("UID 24"),
      "immediate model paste binds its pivot and local offset inspector");
    pressKey(Qt::Key_Z, Qt::ControlModifier);
    view.hitObject = nullptr;
    placementMode->setCurrentIndex(0);
    require(file.saveCalls == 0, "clipboard edits remain in memory until explicit save");
    editor.queueSelectedLightMove({110, 24, 115});
    editor.queueSelectedLightMove({111, 25, 116});
    require(file.lights->front().position == point.position, "gizmo queues edits until after the current paint");
    app.processEvents();
    require(file.lights->front().position == glm::vec3(111, 25, 116), "queued gizmo edits apply the latest position");
    editor.moveSelectedLight(point.position);
    editor.queueSelectedLightMove({120, 40, 120});
    editor.clearViewportSelection();
    app.processEvents();
    require(file.lights->front().position == point.position, "cleared selection rejects a queued move");
    editor.selectMapPointLight(0);
    std::uint64_t pointKey, skyKey;
    require(editor.movableLightPosition(&pointKey) == point.position, "gizmo attaches to map point zero");
    glm::vec3 const moved(126.12345f, 31.23125f, 102.54321f);
    editor.moveSelectedLight(moved);
    require(file.lights->front().position == moved && file.hasUnsavedChanges(), "point drag preserves world precision");
    editor.moveSelectedLight({0, std::numeric_limits<float>::quiet_NaN(), 0});
    require(file.lights->front().position == moved, "invalid drag ignored");
    editor.moveSelectedLight(point.position);
    editor.clearViewportSelection();
    editor.moveSelectedLight(moved);
    require(editor.isMapPointEditing() && !editor.movableLightPosition() && !world.render.selected &&
      !details->isVisible() && !file.hasUnsavedChanges(), "empty click detaches the point gizmo and stays in map lights");
    editor._retail_source->setCurrentIndex(Db2);
    editor.lightning_tabs->setCurrentIndex(1);
    auto* fogPreview = editor.findChild<QCheckBox*>("lightingDistanceFog");
    require(fogPreview && !fogPreview->isChecked(), "lighting preview shows the viewport's initial fog state");
    fogPreview->setChecked(true);
    require(view._draw_fog.get(), "lighting preview toggles distance fog");
    view._draw_fog.set(false);
    require(!fogPreview->isChecked(), "viewport fog toggle updates the lighting preview");
    QPushButton deleteAtmosphere(&editor);
    editor._delete_retail_light = &deleteAtmosphere;
    int atmosphereDeletes = 0;
    QObject::connect(&deleteAtmosphere, &QPushButton::clicked, [&] { ++atmosphereDeletes; });
    QKeyEvent overrideDelete(QEvent::ShortcutOverride, Qt::Key_Delete, Qt::NoModifier);
    QApplication::sendEvent(&view, &overrideDelete);
    require(overrideDelete.isAccepted() && atmosphereDeletes == 0, "DB2 delete claims shortcut without executing it");
    pressKey(Qt::Key_Delete, Qt::NoModifier);
    QKeyEvent repeatDelete(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier, QString(), true);
    QApplication::sendEvent(&view, &repeatDelete);
    deleteAtmosphere.setEnabled(false);
    pressKey(Qt::Key_Delete, Qt::NoModifier);
    require(atmosphereDeletes == 1 && file.lights->size() == 1, "Del uses the DB2 action and honors its enabled guard");
    editor.zoneUndoAvailable = true;
    pressKey(Qt::Key_Z, Qt::ControlModifier);
    require(!editor.zoneUndoAvailable, "DB2 Ctrl+Z uses pending vertex undo");
    LightEditor::TestSky sky{false, 13, point.position};
    editor.activeSky = &sky;
    QDoubleSpinBox x, y, z;
    for (auto* field : {&x, &y, &z}) field->setRange(-1000, 1000);
    editor.pos_x_spin = &x; editor.pos_y_spin = &y; editor.pos_z_spin = &z;
    require(editor.movableLightPosition(&skyKey) == point.position && skyKey != pointKey, "atmosphere gizmo target");
    world.render.selectedZoneLightVertex = 1;
    require(!editor.movableLightPosition(), "zone vertex selection detaches the atmosphere anchor gizmo");
    world.render.selectedZoneLightVertex.reset();
    editor.moveSelectedLight(moved);
    require(sky.pos == moved && z.value() == 31.23 && y.value() == 102.54, "atmosphere drag uses world height");
    sky.global = true;
    editor.refreshLightPlacement();
    editor.moveSelectedLight(point.position);
    require(!editor.movableLightPosition() && sky.pos == moved, "global atmosphere has no move handle");
    require(!editor.useLightObjectReference(otherObject, {200, 30, 200}),
      "global atmosphere cannot be moved to an object");
    editor.clearViewportSelection();
    editor.selectMapPointLight(0);
    back->click();
    require(browser->isVisible() && !details->isVisible() && !world.render.selected, "Back returns to the point list");
    scope->setCurrentIndex(1);
    filter->setText("9999");
    require(list->count() == 0, "whole-map filter excludes point zero");
    editor.selectMapPointLight(0);
    require(details->isVisible() && world.render.selected == 0, "world click opens a filtered-out point");
    editor.selectMapPointLight(9999);
    require(world.render.selected == 0 && !file.hasUnsavedChanges(), "unknown ID keeps current selection clean");
    back->click();
    require(scope->currentIndex() == 1 && filter->text() == "9999" && list->count() == 0,
      "Back after viewport pick restores the previous whole-map search");
    filter->clear();
    scope->setCurrentIndex(0);
    auto openFirstRow = [&] { list->itemClicked(list->item(0)); };
    openFirstRow();
    require(details->isVisible() && world.render.selected == 0, "one row click opens the selected ID");
    editor.resize(280, 1500);
    app.processEvents();
    require(title->y() - back->geometry().bottom() <= 16, "inspector title stays beside navigation in a tall dock");
    back->click();
    auto fields = details->findChild<QWidget*>("mapLightingProperties")->findChildren<QDoubleSpinBox*>();
    require(fields.size() == 6, "map numeric controls");
    fields.back()->setValue(6);
    require(!file.hasUnsavedChanges(), "late control signal with empty selection is ignored");

    file.lights->front().intensity = 2;
    editor._retail_source->setCurrentIndex(Db2);
    editor._retail_source->setCurrentIndex(MapPoints);
    require(file.hasUnsavedChanges() && file.lights->front().intensity == 2, "source switch preserves draft");
    editor.refreshRetailLightingSource();
    require(editor._retail_source->currentIndex() == MapPoints, "source refresh retains selection");
    auto* discard = editor.findChild<QPushButton*>("discardMapLights");
    auto* save = editor.findChild<QPushButton*>("saveMapLights");
    // A real property edit marks the controls dirty before the discard/save actions.
    openFirstRow();
    fields.back()->setValue(3);
    require(discard->isEnabled() && save->isEnabled(), "draft state visible");
    FixtureMessageBox::answer = FixtureMessageBox::No;
    discard->click();
    require(file.hasUnsavedChanges(), "declining discard keeps draft");
    FixtureMessageBox::answer = FixtureMessageBox::Yes;
    discard->click();
    require(!file.hasUnsavedChanges() && !save->isEnabled(), "discard restores loaded points and clears dirty state");
    openFirstRow();
    fields.back()->setValue(4);
    save->click();
    require(file.saveCalls == 1 && !file.hasUnsavedChanges() && !save->isEnabled(), "save callback preserves model and resets draft");
    require(FixtureMessageBox::lastWarning.isEmpty(), "workflow emits no unexpected warning");

    for (unsigned i = 1; i <= 100; ++i)
    {
      auto additional = point;
      additional.id = i;
      additional.position.x += i;
      file.lights->push_back(additional);
    }
    auto far = point;
    far.id = 900;
    far.position.x = 10000;
    file.lights->push_back(far);
    file.nextId = far.id + 1;
    file.saved = *file.lights;
    back->click();
    require(list->count() == 64 && !world.render.selected, "nearby browser shows nearest points without selecting one");
    scope->setCurrentIndex(1);
    require(list->count() == 102, "whole-map browser includes every point");
    filter->setText("900");
    require(list->count() == 1 && list->item(0)->data(Qt::UserRole).toUInt() == 900, "whole-map search reaches far points");
    openFirstRow();
    require(details->isVisible() && world.render.selected == 900 && fields.front()->value() == 10000,
      "far point opens correct coordinates from the whole-map list");
    back->click();
    filter->clear();
    scope->setCurrentIndex(0);
    editor.selectMapPointLight(900);
    require(details->isVisible() && world.render.selected == 900 && fields.front()->value() == 10000 && list->count() == 64,
      "world pick reaches a far point independently of nearby scope");
    auto* radii = editor.findChild<QCheckBox*>("showAllMapLightRadii");
    require(radii && !radii->isChecked() && !world.render.showAllMapLightRadii, "Only focused radii by default");
    radii->click();
    require(world.render.showAllMapLightRadii && !world.render.previewSelectedMapLightOnly,
            "Radius visibility must not change point illumination");
    radii->click();
    require(!world.render.showAllMapLightRadii, "Restore focused radii");
    auto* isolate = editor.findChild<QCheckBox*>("isolateMapLight");
    isolate->setChecked(true);
    require(world.render.previewSelectedMapLightOnly, "selected-only preview toggles without data edit");
    editor._retail_source->setCurrentIndex(Db2);
    require(!editor.isMapPointEditing() && !world.render.mapEditing, "leaving map source disables map editing");
    editor.selectMapPointLight(900);
    require(world.render.selected == 900 && !file.hasUnsavedChanges(), "source switching and selection keep draft clean");
    editor.selectMapPointLight(0);
    editor.findChild<QPushButton*>("deleteMapLight")->click();
    require(browser->isVisible() && !world.render.selected && !world.render.previewSelectedMapLightOnly,
      "deleting the inspected point returns to browsing and clears isolation");
    require(std::ranges::find(*file.lights, 0, &decltype(point)::id) == file.lights->end(), "selected ID zero deleted");
    editor.selectMapPointLight(900);
    fields.back()->setValue(7);
    require(std::ranges::find(*file.lights, 900, &decltype(point)::id)->intensity == 7 && file.lights->front().intensity == 1,
      "selection resolves the surviving ID after vector reindexing");
    discard->click();
    editor.selectMapPointLight(0);
    require(world.render.selected == 0 && !file.hasUnsavedChanges(), "discard restores deleted point and fresh selection");

    editor._retail_source->setCurrentIndex(Occlusion);
    require(editor._retail_source_path->text().contains("FileDataID 12"), "occlusion reference displayed");
    require(editor._retail_source_help->text().contains("occlusion heights"), "occlusion role explained");
    editor._retail_source->setCurrentIndex(SkyScenes);
    require(editor._retail_source_path->text().contains("FileDataID 14"), "WDL reference displayed");
    require(editor._retail_source_help->text().contains("conditions"), "WDL conditional preview boundary");
    editor._retail_source->setCurrentIndex(Terrain);
    require(editor._retail_source_help->text().contains("MCLV"), "terrain lighting boundary displayed");
    auto& shadowChunk = world.mapIndex.tile.chunk;
    for (auto* toggle : editor.findChildren<QCheckBox*>())
      if (toggle->text().contains("Dynamic shadows")) toggle->setChecked(true);
    require(view._draw_dynamic_shadows.get() && !view._draw_baked_shadows.get() && !shadowChunk.dirty,
      "preview shadows do not edit the baked mask or its visibility");
    shadowChunk.mt = &world.mapIndex.tile;
    shadowChunk.px = 3; shadowChunk.py = 7;
    editor.inspectTerrainLight(shadowChunk, {100.1f, 20.f, 100.1f});
    require(editor._terrain_target->sample == 0 && !shadowChunk.dirty && editor._terrain_sample_label->text().contains("3, 7"),
      "terrain picking identifies cell and chunk without authoring");
    require(editor._retail_source_path->text().contains("_tex0.adt"), "shadow output identifies owning split file");
    editor._paint_shadow->click();
    require(shadowChunk._shadow_map[0] == 85 && fixtureActions.action.registrations == 1 && shadowChunk.dirty,
      "set shadow changes selected cell through undo registration");
    editor._erase_shadow->click();
    require(shadowChunk._shadow_map[0] == 0 && fixtureActions.action.registrations == 2, "erase last shadow cell remains undoable");
    require(LightEditor::shadowSampleAt(shadowChunk, {100.f + CHUNKSIZE, 0.f, 100.f + CHUNKSIZE}) == 4095,
      "far edge clamps to final shadow cell");
    shadowChunk.rootShadow = true;
    editor.refreshRetailLightingSource();
    auto const rootPath = editor._retail_output_path;
    require(rootPath.endsWith(".adt") && !rootPath.endsWith("_tex0.adt"), "root-owned shadow identifies the root ADT");
    world.mapIndex.loaded = false;
    editor.refreshRetailLightingSource();
    require(editor._retail_output_path == rootPath, "unloading the selected tile preserves its shadow file path");
    require(!editor._paint_shadow->isEnabled() && !editor._erase_shadow->isEnabled(), "unloaded selected chunk cannot be edited");
    editor._clear_terrain_selection->click();
    view.camera.position.x = -1;
    editor.refreshRetailLightingSource();
    require(editor._retail_source_path->text().contains("outside the terrain grid"), "outside-grid camera has safe source information");
    auto const writes = file.saveCalls;
    auto const placed = lightCommand(view, "place_light", {{"position", nearPoint}, {"color", QJsonArray{175, 32, 21}}});
    require(placed["light"].toObject()["outer_radius"].toDouble() == 12 && file.lights->back().color[0] == 175
      && file.hasUnsavedChanges() && file.saveCalls == writes, "placing a map point with defaults stays in memory");
    require(lightCommand(view, "save_lights", {})["saved"].toBool() && file.saveCalls == writes + 1
      && !file.hasUnsavedChanges(), "explicit light save commits the current point set");
    std::cout << "Retail lighting UI source switching and draft workflow passed\n";
    return 0;
  }
  catch (std::exception const& error)
  {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
