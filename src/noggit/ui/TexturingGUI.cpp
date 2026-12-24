// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <noggit/ui/TexturingGUI.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/application/Configuration/NoggitApplicationConfiguration.hpp>
#include <noggit/project/CurrentProject.hpp>
#include <noggit/TextureManager.h> // TextureManager, Texture
#include <noggit/Log.h>
#include <noggit/ui/TextureList.hpp>

#include <ClientData.hpp>

#include <QtCore/QSortFilterProxyModel>
#include <QAbstractListModel>
#include <QIcon>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QLineEdit>
#include <QLabel>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSlider>
#include <QToolButton>
#include <QtWidgets/QVBoxLayout>

#include <string>
#include <exception>
#include <unordered_set>
#include <filesystem>
#include <memory>
#include <algorithm>
#include <vector>

namespace Noggit
{
  namespace Ui
  {
    namespace
    {
      // Only the source and its lazy thumbnails are shared. Each browser owns
      // its proxies, so filtering in Brush Stack cannot change the painter.
      struct TilesetCatalog final : QAbstractListModel
      {
        struct Row
        {
          QString name;
          bool variant;
          mutable std::optional<QIcon> icon;
        };

        std::vector<Row> rows;

        int rowCount(QModelIndex const& parent = {}) const override
        {
          return parent.isValid() ? 0 : static_cast<int>(rows.size());
        }

        QVariant data(QModelIndex const& index, int role) const override
        {
          if (!index.isValid() || index.row() >= rowCount()) return {};
          auto const& row = rows[index.row()];
          if (role == Qt::DisplayRole) return row.name;
          if (role == Qt::UserRole) return row.variant;
          if (role != Qt::DecorationRole) return {};
          if (!row.icon)
          {
            row.icon.emplace();
            try
            {
              auto const path = "tileset/" + row.name.toStdString();
              row.icon.emplace(*BLPRenderer::getInstance().render_blp_to_pixmap(path, 256, 256));
            }
            catch (std::exception const& error)
            {
              LogError << "Texture preview unavailable: " << error.what() << std::endl;
            }
          }
          return *row.icon;
        }

        std::weak_ptr<BlizzardArchive::ClientData> owner;
        std::string path;
        std::size_t entries = 0;
        bool modern = false;

        void sync(bool force)
        {
          auto* project = Noggit::Project::CurrentProject::get();
          auto* app = Application::NoggitApplication::instance();
          auto* client = app->clientData();
          auto const& files = client->listfile()->pathToFileDataIDMap();
          bool const height = app->getConfiguration()->modern_features;
          if (!force && owner.lock().get() == client && path == project->ProjectPath
              && entries == files.size() && modern == height)
            return;

          std::unordered_set<std::string> textures, variants;
          auto collect = [&](std::string const& file) {
            if (file.ends_with(height ? "_h.blp" : "_s.blp"))
              variants.insert(file.substr(0, file.size() - 6) + ".blp");
            else if (!file.ends_with("_h.blp"))
              textures.insert(file);
          };
          for (auto const& [file, id] : files)
            if (file.starts_with("tileset/") && file.ends_with(".blp")
                && client->exists(BlizzardArchive::Listfile::FileKey(file, id)))
              collect(file);

          // Project paths are relative to the project root, without a leading
          // slash. A local height map can also supply a variant for a CASC file.
          namespace fs = std::filesystem;
          fs::path const root(project->ProjectPath);
          std::error_code ec;
          for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
               !ec && it != end; it.increment(ec))
          {
            if (!it.depth() && it->is_directory(ec))
            {
              if (BlizzardArchive::ClientData::normalizeFilenameInternal(it->path().filename().string()) != "tileset")
                it.disable_recursion_pending();
              continue;
            }
            if (!it->is_regular_file(ec)) continue;
            auto file = BlizzardArchive::ClientData::normalizeFilenameInternal(it->path().lexically_relative(root).string());
            if (file.starts_with("tileset/") && file.ends_with(".blp")) collect(file);
          }
          if (ec) LogError << "Texture directory scan incomplete: " << ec.message() << std::endl;

          std::vector<Row> next;
          next.reserve(textures.size());
          for (auto const& file : textures)
            next.push_back({QString::fromStdString(file.substr(8)), variants.contains(file), {}});
          std::sort(next.begin(), next.end(), [](Row const& a, Row const& b) { return a.name < b.name; });
          beginResetModel();
          rows.swap(next);
          owner = project->ClientData;
          entries = files.size();
          path = project->ProjectPath;
          modern = height;
          endResetModel();
        }
      };

      std::shared_ptr<TilesetCatalog> sharedCatalog()
      {
        static std::weak_ptr<TilesetCatalog> cache;
        if (auto catalog = cache.lock()) return catalog;
        auto catalog = std::make_shared<TilesetCatalog>();
        cache = catalog;
        return catalog;
      }
    }

    tileset_chooser::tileset_chooser (QWidget* parent)
      : widget (parent, Qt::Window)
    {
      setWindowTitle (QObject::tr("Texture palette"));
      setWindowIcon (QIcon (":/icon"));
      setMinimumHeight(490);

      auto catalog = sharedCatalog();
      auto* texture_filter = new QSortFilterProxyModel(this);
      texture_filter->setSourceModel(catalog.get());
      texture_filter->setFilterRole(Qt::UserRole);

      _searchFilter = new QSortFilterProxyModel(this);
      _searchFilter->setSourceModel(texture_filter);

      auto filter = _search = new QComboBox(this);
      filter->setEditable (true);
      filter->addItems ( { "", "base", "brick", "brush", "bush", "cobblestone"
                         , "crack", "creep", "crop", "crystal", "dark", "dead"
                         , "dirt", "fern", "floor", "flower", "footprints"
                         , "grass", "ice", "ivy", "lava", "leaf", "light"
                         , "mineral", "moss", "mud", "needle", "pebbl", "road"
                         , "rock", "root", "rubble", "sand", "shore", "slime"
                         , "smooth", "snow", "water", "waves", "web", "weed"
                         }
                       );
      // Preserve the painter's search when looking for road materials.
      _roadSearch = new QComboBox(this);
      _roadSearch->setEditable(true);
      _roadSearch->setObjectName("roadMaterialSearch");
      _roadSearch->setInsertPolicy(QComboBox::NoInsert);
      _roadSearch->addItems({"", "road", "path", "pavement", "cobble", "brick", "stone", "gravel", "dirt", "sand", "mud", "grass"});
      _roadSearch->lineEdit()->setPlaceholderText(tr("Search road materials"));
      _roadSearch->lineEdit()->setClearButtonEnabled(true);
      _roadSearch->setMinimumContentsLength(20);
      _roadSearch->hide();
      _search->setObjectName("textureMaterialSearch");
      _search->setInsertPolicy(QComboBox::NoInsert);
      _search->lineEdit()->setPlaceholderText(tr("Search textures"));
      _search->lineEdit()->setClearButtonEnabled(true);
      _regex = new QCheckBox(tr("Regex"), this);
      _regex->setObjectName("textureRegex");
      _regex->setToolTip(tr("Use a regular expression instead of a literal filename."));
      _error = new QLabel(this);
      _error->setTextFormat(Qt::PlainText);
      _error->setWordWrap(true);
      _error->hide();
      for (auto* search : {_search, _roadSearch})
        connect(search, &QComboBox::currentTextChanged, this, [this, search] {
          if (search == (_roadMode ? _roadSearch : _search)) updateSearch();
        });
      connect(_regex, &QCheckBox::toggled, this, &tileset_chooser::updateSearch);

      _variant = new QCheckBox(this);
      _variant->setObjectName("textureVariant");
      connect(_variant, &QCheckBox::toggled, this, [texture_filter](bool on) {
        texture_filter->setFilterFixedString(on ? "true" : "");
      });
      _variant->setChecked(true);

      auto* refresh = new QToolButton(this);
      refresh->setObjectName("textureRefresh");
      refresh->setText(tr("Refresh"));
      refresh->setToolTip(tr("Rescan project textures and the client list, including newly added files."));
      auto sync = [this, catalog](bool force) {
        catalog->sync(force);
        _variant->setText(catalog->modern ? tr("With height map") : tr("With specular map"));
      };
      connect(refresh, &QToolButton::clicked, this, [sync] { sync(true); });
      connect(this, &widget::visibilityChanged, this, [sync](bool visible) {
        if (visible) sync(false);
      });
      sync(false);

      auto list = new TextureList(this);
      _textures = list;
      list->setEditTriggers (QAbstractItemView::NoEditTriggers);
      list->setViewMode (QListView::IconMode);
      list->setMovement (QListView::Static);
      list->setResizeMode (QListView::Adjust);
      list->setUniformItemSizes (true);
      list->setIconSize ({128, 128});
      list->setWrapping (true);
      list->setModel (_searchFilter);

      connect(list->selectionModel(), &QItemSelectionModel::selectionChanged,
        [=]() 
        {
          QModelIndexList selectedIndexes = list->selectionModel()->selectedIndexes();
          if (!selectedIndexes.isEmpty()) 
          {
            QModelIndex index = selectedIndexes.first();
            emit selected("tileset/" + index.data().toString().toStdString());
          }
        });

      auto size_slider (new QSlider (Qt::Horizontal));
      size_slider->setRange (64, 256);
      size_slider->setValue (128);
      connect ( size_slider, &QSlider::valueChanged
              , [=] (int size)
                {
                  list->setIconSize ({size, size});
                }
              );


      auto layout (new QVBoxLayout (this));
      auto top_bar (new QHBoxLayout);
      layout->addLayout (top_bar);
      top_bar->addWidget (size_slider);
      top_bar->addStretch();
      top_bar->addWidget(refresh);
      top_bar->addWidget(_variant);
      top_bar->addWidget(_regex);
      top_bar->addWidget (filter);
      top_bar->addWidget(_roadSearch);
      layout->addWidget(_error);
      layout->addWidget (list);

      resize(155 * 5 + 35, height());
    }

    void tileset_chooser::updateSearch()
    {
      auto text = (_roadMode ? _roadSearch : _search)->currentText();
      if (!_regex->isChecked())
        text = QRegularExpression::escape(text.replace(QChar('\\'), '/'));
      QRegularExpression const expression(text, QRegularExpression::CaseInsensitiveOption);
      _error->setVisible(!expression.isValid());
      if (!expression.isValid()) _error->setText(tr("Invalid pattern — %1").arg(expression.errorString()));
      _searchFilter->setFilterRegularExpression(expression.isValid() ? expression : QRegularExpression("(?!)"));
    }

    void tileset_chooser::setRoadMode(bool enabled)
    {
      if (_roadMode == enabled) return;
      _textures->clearSelection();
      _filters[_roadMode] = {_variant->isChecked(), _regex->isChecked()};
      _roadMode = enabled;
      _search->setVisible(!enabled);
      _roadSearch->setVisible(enabled);
      setMinimumHeight(enabled ? 220 : 490);
      _variant->setChecked(_filters[enabled].variant);
      QSignalBlocker guard(_regex);
      _regex->setChecked(_filters[enabled].regex);
      updateSearch();
    }

    // selected_texture:
    std::optional<scoped_blp_texture_reference> selected_texture::texture = std::nullopt;
    std::optional<texture_heightmapping_data> selected_texture::height_mapping_sample;

    std::optional<scoped_blp_texture_reference> selected_texture::get()
    {
      return selected_texture::texture; // TODO: something performance-hungry is going on here
    }

    void selected_texture::set (scoped_blp_texture_reference t)
    {
      selected_texture::texture = std::move (t);
      height_mapping_sample.reset();
    }

    void selected_texture::setSampleHeightMapping(texture_heightmapping_data data)
    {
      height_mapping_sample = data;
    }

    std::optional<texture_heightmapping_data> selected_texture::sampleHeightMapping(scoped_blp_texture_reference const& candidate)
    {
      return texture && *texture == candidate ? height_mapping_sample : std::nullopt;
    }
  }
}
