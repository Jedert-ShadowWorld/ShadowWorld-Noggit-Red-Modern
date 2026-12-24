#include "AssetBrowser.hpp"

#include <ui_AssetBrowser.h>
#include <ui_AssetBrowserOverlay.h>

#include <noggit/application/NoggitApplication.hpp>
#include <noggit/AsyncLoader.h>
#include <noggit/ContextObject.hpp>
#include <noggit/Log.h>
#include <noggit/MapView.h>
#include <noggit/project/CurrentProject.hpp>
#include <noggit/ui/FontNoggit.hpp>
#include <noggit/ui/FramelessWindow.hpp>
#include <noggit/ui/GroundEffectsTool.hpp>
#include <noggit/ui/texturing_tool.hpp>
#include <noggit/ui/tools/AssetBrowser/Ui/Model/TreeManager.hpp>
#include <noggit/ui/tools/PreviewRenderer/PreviewRenderer.hpp>
#include <Listfile.hpp>

#include <QDial>
#include <QDialog>
#include <QDir>
#include <QIcon>
#include <QItemSelectionModel>
#include <QEvent>
#include <QLabel>
#include <QMimeData>
#include <QTabBar>
#include <QTimer>
#include <QUrl>
#include <QStringListModel>
#include <QPixmap>
#include <QSettings>
#include <QSlider>
#include <QStandardItemModel>

#include <algorithm>
#include <exception>
#include <string>

using namespace Noggit::Ui::Tools::AssetBrowser::Ui;
using namespace Noggit::Ui;

namespace
{
  enum Collection { Library, Favorites, Recent };

  bool isAsset(QString const& path)
  {
    return path.endsWith(".m2") || path.endsWith(".wmo");
  }

  QStringList searchAssets(QStringList const& paths, QString const& search)
  {
    auto const name = search.trimmed().toLower();
    if (name.isEmpty())
      return paths;
    if (name == "skycutter" || name == "dalaran skycutter" || name == "mulgore skycutter")
    {
      QStringList result;
      for (auto const& path : paths)
        if ((name != "mulgore skycutter" && path.endsWith("world/wmo/autogen-names/unknown/21134.wmo")) ||
            (name != "dalaran skycutter" && path.endsWith("world/wmo/autogen-names/unknown/21133.wmo")))
          result.append(path);
      return result;
    }
    return paths.filter(QDir::fromNativeSeparators(name));
  }
}

namespace Noggit::Ui::Tools::AssetBrowser::Ui::Model
{
  // Both the folder tree and the flat collections keep the original file path
  // in UserRole. Existing drag, palette and viewport handlers use that role.
  class CatalogProxy final : public QSortFilterProxyModel
  {
  public:
    explicit CatalogProxy(QObject* owner) : QSortFilterProxyModel(owner) {}

    QVariant data(QModelIndex const& index, int role) const override
    {
      bool const flat = qobject_cast<QStringListModel*>(sourceModel()) != nullptr;
      if (role == Qt::DecorationRole && showPreviews)
      {
        auto path = data(index, Qt::UserRole).toString();
        if (isAsset(path))
          return previews.value(path);
      }
      if (flat && (role == Qt::DisplayRole || role == Qt::ToolTipRole || role == Qt::UserRole))
      {
        auto path = QSortFilterProxyModel::data(index, Qt::DisplayRole).toString();
        return role == Qt::DisplayRole ? path.section('/', -1) : path;
      }
      return QSortFilterProxyModel::data(index, role);
    }

    QMimeData* mimeData(QModelIndexList const& indexes) const override
    {
      auto* data = QSortFilterProxyModel::mimeData(indexes);
      if (data && indexes.size() == 1)
      {
        auto const path = indexes.first().data(Qt::UserRole).toString();
        if (isAsset(path))
          data->setText(path);
      }
      return data;
    }

    bool showPreviews = false;
    QHash<QString, QIcon> previews;
  };
}

AssetBrowserWidget::AssetBrowserWidget(MapView* map_view, QWidget *parent)
: QMainWindow(parent, Qt::Window)
, _map_view(map_view)
{
  setWindowTitle(QObject::tr("Asset Browser"));

  auto body = new QWidget(this);
  ui = new ::Ui::AssetBrowser;
  ui->setupUi(body);
  setCentralWidget(body);

  setWindowFlags(windowFlags() | Qt::Tool | Qt::WindowStaysOnTopHint);

  ui->checkBox_M2s->setChecked(true);
  ui->checkBox_WMOs->setChecked(true);
  connect(ui->checkBox_M2s, &QCheckBox::stateChanged, [&](int state)
      {
          updateModelData();
      });

  connect(ui->checkBox_WMOs, &QCheckBox::stateChanged, [&](int state)
      {
          updateModelData();
      });

  ui->comboBox_BrowseMode->addItems(brosweModeLabels.keys());

  // set combobox browse mode to World
  for (auto it = brosweModeLabels.constBegin(); it != brosweModeLabels.constEnd(); ++it) {
      if (it.value() == asset_browse_mode::world) {
          ui->comboBox_BrowseMode->setCurrentText(it.key());
          break;
      }
  }

  connect(ui->comboBox_BrowseMode, qOverload<int>(&QComboBox::currentIndexChanged)
      , [this](int index)
      {
          asset_browse_mode mode = brosweModeLabels[ui->comboBox_BrowseMode->currentText()];

          set_browse_mode(mode);
      }
  );

  _model = new QStandardItemModel(this);
  _sort_model = new Model::CatalogProxy(this);
  _results = new QStringListModel(this);

  auto overlay = new QWidget(ui->viewport);
  viewport_overlay_ui = new ::Ui::AssetBrowserOverlay();
  viewport_overlay_ui->setupUi(overlay);
  overlay->setAttribute(Qt::WA_TranslucentBackground);
  overlay->setMouseTracking(true);
  overlay->setGeometry(0,0,ui->viewport->width(),ui->viewport->height());

  connect(ui->viewport, &ModelViewer::resized
      ,[this, overlay]()
      {
        overlay->setGeometry(0,0,ui->viewport->width(),ui->viewport->height());

        if (ui->viewport->width() < 700  && !overlay->isHidden())
          overlay->hide();
        else if (ui->viewport->width() > 700 && overlay->isHidden())
          overlay->setVisible(true);
      }
  );

  viewport_overlay_ui->toggleAnimationButton->setIcon(FontNoggitIcon(FontNoggit::Icons::VISIBILITY_ANIMATION));
  viewport_overlay_ui->toggleModelsButton->setIcon(FontNoggitIcon(FontNoggit::Icons::VISIBILITY_DOODADS));
  viewport_overlay_ui->toggleParticlesButton->setIcon(FontNoggitIcon(FontNoggit::Icons::VISIBILITY_PARTICLES));
  viewport_overlay_ui->toggleBoundingBoxButton->setIcon(FontNoggitIcon(FontNoggit::Icons::VISIBILITY_WITH_BOX));
  viewport_overlay_ui->toggleWMOButton->setIcon(FontNoggitIcon(FontNoggit::Icons::VISIBILITY_WMO));
  viewport_overlay_ui->toggleGridButton->setIcon(FontNoggitIcon(FontNoggit::Icons::VISIBILITY_LINES));

  ui->viewport->installEventFilter(overlay);
  overlay->show();

  ui->viewport->setLightDirection(120.0f, 60.0f);

  // drag'n'drop
  ui->listfileTree->setDragEnabled(true);
  ui->listfileTree->setDragDropMode(QAbstractItemView::DragOnly);

  ui->listfileTree->setIconSize(QSize(90, 90));

  ui->listfileTree->setEditTriggers(QAbstractItemView::NoEditTriggers);
  ui->listfileTree->setSortingEnabled(false);
  _sort_model->setSourceModel(_model);
  ui->listfileTree->setModel(_sort_model);

  _preview_renderer = new PreviewRenderer(90, 90,
      Noggit::NoggitRenderContext::ASSET_BROWSER_PREVIEW, this);
  _preview_renderer->setVisible(false);

  setupCatalog();

  connect(ui->listfileTree->selectionModel(), &QItemSelectionModel::selectionChanged
      ,[=] (const QItemSelection& selected, const QItemSelection& deselected)
        {
            updateFavoriteButton();
            for (auto const& index : selected.indexes())
            {
              auto path = index.data(Qt::UserRole).toString();
              if (isAsset(path))
              {
                auto str_path = path.toStdString();

                ui->viewport->setModel(str_path);
                _selected_path = str_path;

                // Keep the list stable while navigating Recent with the arrow keys.
                // Its newest-first order is restored the next time it is opened.
                if (_recent.isEmpty() || _recent.first() != path)
                {
                  _recent.removeAll(path);
                  _recent.prepend(path);
                  if (_recent.size() > 40)
                    _recent.removeLast();
                  QSettings().setValue(_settingsKey + "recent", _recent);
                }
                emit selectionChanged(str_path);
              }
            }

        }

  );

  connect(ui->viewport, &ModelViewer::model_set
      , [=](const std::string& filename)
      {
        viewport_overlay_ui->doodadSetSelector->clear();
        viewport_overlay_ui->doodadSetSelector->insertItems(0, ui->viewport->getDoodadSetNames(filename));

        bool is_wmo = QString::fromStdString(filename).endsWith(".wmo");
        viewport_overlay_ui->doodadSetSelector->setVisible(is_wmo);
        viewport_overlay_ui->doodadSetLabel->setVisible(is_wmo);
      }
  );

  connect(ui->viewport, &ModelViewer::gl_data_unloaded,[=] () { emit gl_data_unloaded(); });

  setupConnectsCommon();

  _wmo_group_and_lod_regex = QRegularExpression(".+_\\d{3}(_lod.+)*.wmo");

  updateModelData();


}

void AssetBrowserWidget::setupConnectsCommon()
{
  connect(viewport_overlay_ui->lightDirY, &QDial::valueChanged
      ,[this]()
          {
              ui->viewport->setLightDirection(viewport_overlay_ui->lightDirY->value(),
                                              viewport_overlay_ui->lightDirZ->value());
          }
  );

  connect(viewport_overlay_ui->lightDirZ, &QSlider::valueChanged
      ,[this]()
          {
              ui->viewport->setLightDirection(viewport_overlay_ui->lightDirY->value(),
                                              viewport_overlay_ui->lightDirZ->value());
          }
  );

  connect(viewport_overlay_ui->moveSensitivitySlider, &QSlider::valueChanged
      ,[this]()
          {
              ui->viewport->setMoveSensitivity(static_cast<float>(viewport_overlay_ui->moveSensitivitySlider->value()));
          }
  );

  connect(ui->viewport, &ModelViewer::sensitivity_changed
      ,[this]()
          {
              viewport_overlay_ui->moveSensitivitySlider->setValue(ui->viewport->getMoveSensitivity() * 30.0f);
          }
  );

  connect(viewport_overlay_ui->cameraXButton, &QPushButton::clicked
      ,[this]()
          {
              ui->viewport->resetCamera(0.f, 0.f, 0.f, 0.f, -90.f, 0.f);
          }
  );

  connect(viewport_overlay_ui->cameraYButton, &QPushButton::clicked
      ,[this]()
          {
              ui->viewport->resetCamera(0.f, 0.f, 0.f, 0.f, 0, 90.f);
          }
  );

  connect(viewport_overlay_ui->cameraZButton, &QPushButton::clicked
      ,[this]()
          {
              ui->viewport->resetCamera(0.f, 0.f, 0.f, 0.f, 0.f, 0.f);
          }
  );

  connect(viewport_overlay_ui->cameraResetButton, &QPushButton::clicked
      ,[this]()
          {
              ui->viewport->resetCamera();
          }
  );

  connect(viewport_overlay_ui->doodadSetSelector, qOverload<int>(&QComboBox::currentIndexChanged)
      ,[this](int index)
          {
              ui->viewport->setActiveDoodadSet(ui->viewport->getLastSelectedModel(),
                                               viewport_overlay_ui->doodadSetSelector->currentText().toStdString());
          }
  );

  // Render toggles
  connect(viewport_overlay_ui->toggleWMOButton, &QPushButton::clicked,
          [this]() {ui->viewport->_draw_wmo.toggle();});
  connect(viewport_overlay_ui->toggleBoundingBoxButton, &QPushButton::clicked,
          [this]() {ui->viewport->_draw_boxes.toggle();});
  connect(viewport_overlay_ui->toggleParticlesButton, &QPushButton::clicked,
          [this]() {ui->viewport->_draw_particles.toggle();});
  connect(viewport_overlay_ui->toggleModelsButton, &QPushButton::clicked,
          [this]() {ui->viewport->_draw_models.toggle();});
  connect(viewport_overlay_ui->toggleAnimationButton, &QPushButton::clicked,
          [this]() {ui->viewport->_draw_animated.toggle();});
  connect(viewport_overlay_ui->toggleGridButton, &QPushButton::clicked,
          [this]() {ui->viewport->_draw_grid.toggle();});

  connect(&ui->viewport->_draw_wmo, &BoolToggleProperty::changed,
          [this](bool state) {ui->viewport->_draw_wmo.set(state);});
  connect(&ui->viewport->_draw_boxes, &BoolToggleProperty::changed,
          [this](bool state) {ui->viewport->_draw_boxes.set(state);});
  connect(&ui->viewport->_draw_particles, &BoolToggleProperty::changed,
          [this](bool state) {ui->viewport->_draw_particles.set(state);});
  connect(&ui->viewport->_draw_models, &BoolToggleProperty::changed,
          [this](bool state) {ui->viewport->_draw_models.set(state);});
  connect(&ui->viewport->_draw_animated, &BoolToggleProperty::changed,
          [this](bool state) {ui->viewport->_draw_animated.set(state);});
  connect(&ui->viewport->_draw_grid, &BoolToggleProperty::changed,
          [this](bool state) {ui->viewport->_draw_grid.set(state);});
}

bool AssetBrowserWidget::validateBrowseMode(const QString& wow_file_path)
{
    // if (_browse_mode == asset_browse_mode::detail_doodads)
    // {
    //     _sort_model->setFilterFixedString("world/nodxt/detail");
    // }


    // TODO : do it in sort model instead?
    switch (_browse_mode)
    {
    case asset_browse_mode::ALL:
        return true;
    case asset_browse_mode::world:
    {
        if (wow_file_path.startsWith("World", Qt::CaseInsensitive) /*&& !wow_file_path.startsWith("world/nodxt/detail/", Qt::CaseInsensitive)*/)
            return true;
        return false;
    }
    case asset_browse_mode::detail_doodads:
    {
        if (wow_file_path.startsWith("world/nodxt/detail/", Qt::CaseInsensitive) 
            && wow_file_path.endsWith(".m2"))
            return true;
        return false;
    }
    case asset_browse_mode::skybox:
    {
        if (wow_file_path.startsWith("environments/stars", Qt::CaseInsensitive)
            && wow_file_path.endsWith(".m2"))
            return true;
        return false;
    }
    case asset_browse_mode::creatures:
    {
        if (wow_file_path.startsWith("creature", Qt::CaseInsensitive)
            && wow_file_path.endsWith(".m2"))
            return true;
        return false;
    }
    case asset_browse_mode::characters:
    {
        if (wow_file_path.startsWith("character", Qt::CaseInsensitive)
            && wow_file_path.endsWith(".m2"))
            return true;
        return false;
    }
    case asset_browse_mode::particles:
    {
        if (wow_file_path.startsWith("particles", Qt::CaseInsensitive)
            && wow_file_path.endsWith(".m2"))
            return true;
        return false;
    }
    case asset_browse_mode::cameras:
    {
        if (wow_file_path.startsWith("cameras", Qt::CaseInsensitive)
            && wow_file_path.endsWith(".m2"))
            return true;
        return false;
    }
    case asset_browse_mode::items:
    {
        if (wow_file_path.startsWith("item", Qt::CaseInsensitive)
            && wow_file_path.endsWith(".m2"))
            return true;
        return false;
    }
    case asset_browse_mode::spells:
    {
        if (wow_file_path.startsWith("SPELLS", Qt::CaseInsensitive)
            && wow_file_path.endsWith(".m2"))
            return true;
        return false;
    }
    default:
        return false; // ?
    }
}

// Add WMOs and M2s from project directory recursively
void AssetBrowserWidget::recurseDirectory(Model::TreeManager& tree_mgr, const QString& s_dir, const QString& project_dir)
{
  QDir dir(s_dir);
  QFileInfoList list = dir.entryInfoList();
  for (int i = 0; i < list.count(); ++i)
  {
    QFileInfo info = list[i];

    QString q_path = info.filePath();
    if (info.isDir())
    {
      if (info.fileName() != ".." && info.fileName() != ".")
      {
        recurseDirectory(tree_mgr, q_path, project_dir);
      }
    }
    else
    {
      if (!((ui->checkBox_WMOs->isChecked() && q_path.endsWith(".wmo") && !_wmo_group_and_lod_regex.match(q_path).hasMatch())
          || (ui->checkBox_M2s->isChecked() && q_path.endsWith(".m2"))))
        continue;

      QString rel_path = QDir(project_dir).relativeFilePath(q_path.toStdString().c_str());

      if (!validateBrowseMode(rel_path))
          continue;

      _paths.append(tree_mgr.addItem(rel_path)->data(Qt::UserRole).toString());
    }
  }
}

void AssetBrowserWidget::updateModelData()
{
  _paths.clear();
  _model->clear();
  Model::TreeManager tree_mgr =  Model::TreeManager(_model);
  auto* client_data = Noggit::Application::NoggitApplication::instance()->clientData();
  for (auto const& key_pair : client_data->listfile()->pathToFileDataIDMap())
  {
    // std::string const& filename = key_pair.first;

    QString const q_path = QString(key_pair.first.c_str());

    if (!( (ui->checkBox_WMOs->isChecked() && q_path.endsWith(".wmo")  && !_wmo_group_and_lod_regex.match(q_path).hasMatch())
        || (ui->checkBox_M2s->isChecked() && q_path.endsWith(".m2")) 
        ))
      continue;

    if (!validateBrowseMode(q_path))
        continue;

    if (client_data->version() == BlizzardArchive::ClientVersion::FOREVER)
    {
      auto const cached = _available_client_assets.find(key_pair.second);
      bool const available = cached != _available_client_assets.end()
        ? cached->second
        : client_data->exists(BlizzardArchive::Listfile::FileKey(key_pair.first, key_pair.second));
      if (cached == _available_client_assets.end() && key_pair.second != 0)
        _available_client_assets.emplace(key_pair.second, available);
      if (!available)
        continue;
    }

    _paths.append(tree_mgr.addItem(q_path)->data(Qt::UserRole).toString());
  }


  QString project_dir = QString::fromStdString(Noggit::Project::CurrentProject::get()->ProjectPath);
  recurseDirectory(tree_mgr, project_dir, project_dir);
  _paths.sort();
  _paths.erase(std::unique(_paths.begin(), _paths.end()), _paths.end());
  updateResults();
}

AssetBrowserWidget::~AssetBrowserWidget()
{
  _previewDelay->stop();
  ui->listfileTree->viewport()->removeEventFilter(this);
  if (ui && ui->viewport)
  {
    ui->viewport->unloadOpenglData();
  }

  if (_preview_renderer)
  {
    _preview_renderer->unloadOpenglData();
    delete _preview_renderer;
    _preview_renderer = nullptr;
  }

  delete viewport_overlay_ui;
  delete ui;
}

std::string const& Noggit::Ui::Tools::AssetBrowser::Ui::AssetBrowserWidget::getFilename() const
{
  return _selected_path;
}

void AssetBrowserWidget::set_browse_mode(asset_browse_mode browse_mode)
{    
    if (_browse_mode == browse_mode)
        return;

    {
        QSignalBlocker const combobox_blocker(ui->comboBox_BrowseMode);

        QString key_text = "";

        for (auto it = brosweModeLabels.constBegin(); it != brosweModeLabels.constEnd(); ++it) {
            if (it.value() == browse_mode) {
                key_text = it.key();
                break; 
            }
        }
        // if (key_text.isEmpty())

        ui->comboBox_BrowseMode->setCurrentText(key_text);
    }

    _browse_mode = browse_mode;
    updateModelData();
}

void AssetBrowserWidget::setupCatalog()
{
  QDir const project(QString::fromStdString(Noggit::Project::CurrentProject::get()->ProjectPath));
  auto path = project.canonicalPath();
  if (path.isEmpty())
    path = project.absolutePath();
#ifdef Q_OS_WIN
  path = path.toCaseFolded();
#endif
  _settingsKey = "assetBrowser/projects/" + QString::fromLatin1(QUrl::toPercentEncoding(path)) + "/";
  QSettings settings;
  _favorites = settings.value(_settingsKey + "favorites").toStringList();
  _recent = settings.value(_settingsKey + "recent").toStringList();

  auto* actions = new QHBoxLayout();
  _collections = new QTabBar(this);
  _collections->setObjectName("assetCollections");
  _collections->addTab(tr("Library"));
  _collections->addTab(tr("Favorites"));
  _collections->addTab(tr("Recent"));
  actions->addWidget(_collections, 1);
  _favorite = new QPushButton(tr("Add favorite"), this);
  _favorite->setObjectName("assetFavorite");
  _favorite->setEnabled(false);
  actions->addWidget(_favorite);
  ui->verticalLayout_6->insertLayout(0, actions);

  _summary = new QLabel(this);
  _summary->setObjectName("assetResultCount");
  _summary->setWordWrap(true);
  ui->verticalLayout_6->insertWidget(2, _summary);
  _thumbnails = new QCheckBox(tr("Thumbnails"), this);
  _thumbnails->setObjectName("assetThumbnails");
  _thumbnails->setChecked(settings.value("assetBrowser/render_asset_preview", false).toBool());
  _sort_model->showPreviews = _thumbnails->isChecked();
  ui->horizontalLayout_5->addWidget(_thumbnails);

  _searchDelay = new QTimer(this);
  _searchDelay->setSingleShot(true);
  _searchDelay->setInterval(230);
  ui->searchField->setPlaceholderText(tr("Search names or paths"));
  ui->searchField->setClearButtonEnabled(true);
  connect(ui->searchField, &QLineEdit::textChanged, this, [this] { _searchDelay->start(); });
  connect(_searchDelay, &QTimer::timeout, this, &AssetBrowserWidget::updateResults);
  connect(ui->searchField, &QLineEdit::returnPressed, this, &AssetBrowserWidget::updateResults);
  connect(ui->searchButton, &QPushButton::clicked, this, &AssetBrowserWidget::updateResults);
  connect(_collections, &QTabBar::currentChanged, this, &AssetBrowserWidget::updateResults);
  connect(_favorite, &QPushButton::clicked, this, [this]
  {
    auto const rows = ui->listfileTree->selectionModel()->selectedRows();
    if (rows.size() != 1)
      return;
    auto const path = rows.first().data(Qt::UserRole).toString();
    if (!isAsset(path))
      return;
    if (!_favorites.removeAll(path))
      _favorites.prepend(path);
    QSettings().setValue(_settingsKey + "favorites", _favorites);
    if (_collections->currentIndex() == Favorites)
      updateResults();
    else
      updateFavoriteButton();
  });

  // Painting or scrolling only schedules work. Resolve the visible rows again
  // on every tick, so filtering cannot deliver thumbnails to stale indices.
  _previewDelay = new QTimer(this);
  _previewDelay->setSingleShot(true);
  _previewDelay->setInterval(40);
  connect(_previewDelay, &QTimer::timeout, this, &AssetBrowserWidget::renderNextVisibleAsset);
  ui->listfileTree->viewport()->installEventFilter(this);
  connect(_thumbnails, &QCheckBox::toggled, this, [this](bool on)
  {
    QSettings().setValue("assetBrowser/render_asset_preview", on);
    _sort_model->showPreviews = on;
    ui->listfileTree->doItemsLayout();
    ui->listfileTree->viewport()->update();
  });
}

void AssetBrowserWidget::updateFavoriteButton()
{
  auto const rows = ui->listfileTree->selectionModel()->selectedRows();
  auto const path = rows.size() == 1 ? rows.first().data(Qt::UserRole).toString() : QString();
  _favorite->setEnabled(isAsset(path));
  _favorite->setText(_favorites.contains(path) ? tr("Remove favorite") : tr("Add favorite"));
}

void AssetBrowserWidget::updateResults()
{
  _searchDelay->stop();
  auto* tree = ui->listfileTree;
  auto const query = ui->searchField->text().trimmed();
  auto const tab = _collections->currentIndex();
  bool const folders = tab == Library && query.isEmpty();
  tree->setRootIsDecorated(folders);
  tree->setItemsExpandable(folders);
  if (folders)
  {
    _sort_model->setSourceModel(_model);
    _results->setStringList({});
    _sort_model->setSortRole(Qt::UserRole);
    _sort_model->sort(0);
    if (_browse_mode == asset_browse_mode::detail_doodads || _browse_mode == asset_browse_mode::spells
        || _browse_mode == asset_browse_mode::skybox || _browse_mode == asset_browse_mode::cameras
        || _browse_mode == asset_browse_mode::particles)
      tree->expandAll();
  }
  else
  {
    QStringList matches;
    if (tab == Library)
      matches = searchAssets(_paths, query);
    else
    {
      // Only offer paths still present in this project's filtered model.
      for (auto const& path : searchAssets(tab == Favorites ? _favorites : _recent, query))
        if (std::binary_search(_paths.cbegin(), _paths.cend(), path))
          matches.append(path);
    }
    _sort_model->sort(-1);
    _results->setStringList(matches);
    _sort_model->setSourceModel(_results);
  }
  int count = folders ? _paths.size() : _results->rowCount();
  if (tab == Favorites && _favorites.isEmpty())
    _summary->setText(tr("Select an asset in Library and click Add favorite."));
  else if (tab == Recent && _recent.isEmpty())
    _summary->setText(tr("The last 40 assets you select in this project will appear here."));
  else if (count == 1)
    _summary->setText(tr("1 asset"));
  else
    _summary->setText(count ? tr("%1 assets").arg(count) : tr("No matches. Check search, category and file types."));
  updateFavoriteButton();
  tree->scrollToTop();
}

bool AssetBrowserWidget::eventFilter(QObject* object, QEvent* event)
{
  if (event->type() == QEvent::Paint && object == ui->listfileTree->viewport()
      && _sort_model->showPreviews && !_previewDelay->isActive())
    _previewDelay->start();
  return QMainWindow::eventFilter(object, event);
}

void AssetBrowserWidget::renderNextVisibleAsset()
{
  auto* tree = ui->listfileTree;
  if (!_sort_model->showPreviews || !tree->isVisible() || _searchDelay->isActive())
    return;
  auto const rect = tree->viewport()->rect();
  for (auto index = tree->indexAt(QPoint(rect.center().x(), 0)); index.isValid(); index = tree->indexBelow(index))
  {
    if (tree->visualRect(index).top() > rect.bottom())
      break;
    auto const path = index.data(Qt::UserRole).toString();
    if (!isAsset(path) || _sort_model->previews.contains(path))
      continue;

    if (AsyncLoader::instance && AsyncLoader::instance->is_loading())
    {
      _previewDelay->start();
      return;
    }
    QIcon thumbnail;
    try
    {
      _preview_renderer->setModelOffscreen(path.toStdString());
      thumbnail = QIcon(*_preview_renderer->renderToPixmap());
    }
    catch (std::exception const& error)
    {
      LogError << "Asset preview failed for " << path.toStdString() << ": " << error.what() << std::endl;
    }
    catch (...)
    {
      LogError << "Asset preview failed for " << path.toStdString() << std::endl;
    }
    // A failed asset is remembered too. Do not retry every frame.
    _sort_model->previews.insert(path, thumbnail);
    emit _sort_model->dataChanged(index, index, {Qt::DecorationRole});
    _previewDelay->start();
    return;
  }
}
