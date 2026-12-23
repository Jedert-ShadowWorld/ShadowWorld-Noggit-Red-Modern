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
#include <QtGui/QStandardItemModel>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QLineEdit>
#include <QtWidgets/QVBoxLayout>

#include <string>
#include <exception>
#include <unordered_set>
#include <vector>

namespace Noggit
{
  namespace Ui
  {
    struct model_item : QStandardItem
    {
      model_item (QString const& display_role)
        : QStandardItem (display_role)
      {}

      virtual QVariant data (int role) const
      {
        if (role == Qt::DecorationRole)
        {
          if (!_rendered)
          {
            //! \note The one time Qt is const correct and we don't want that.
            auto that (const_cast<model_item*> (this));
            that->_rendered = true;
            try
            {
              that->_pixmap = *BLPRenderer::getInstance().render_blp_to_pixmap (
                data (Qt::DisplayRole).toString().prepend ("tileset/").toStdString(), 256, 256);
            }
            catch (std::exception const& error)
            {
              LogError << "Texture preview unavailable: " << error.what() << std::endl;
            }
          }
          return QIcon(_pixmap);
        }

        return QStandardItem::data (role);
      }

      bool _rendered = false;
      QPixmap _pixmap;
    };

    tileset_chooser::tileset_chooser (QWidget* parent)
      : widget (parent, Qt::Window)
    {
      setWindowTitle ("Texture palette");
      setWindowIcon (QIcon (":/icon"));
      setMinimumHeight(490);

      std::vector<std::string> tilesets;
      std::unordered_set<std::string> tilesets_with_specular_variant;

      // If modern features are enabled, set filtering to height textures (_h), otherwise specular (_s).
      bool modern_features = Noggit::Application::NoggitApplication::instance()->getConfiguration()->modern_features;

      auto* client_data = Application::NoggitApplication::instance()->clientData();

      for (auto const& entry_pair : client_data->listfile()->pathToFileDataIDMap())
      {
        std::string const& filepath = entry_pair.first;
        BlizzardArchive::Listfile::FileKey const file_key(filepath, entry_pair.second);

        if ( filepath.find ("tileset") != std::string::npos
          && filepath.ends_with (".blp")
          && client_data->exists(file_key)
           )
        {
          auto suffix_pos (filepath.find (modern_features ? "_h.blp" : "_s.blp"));
          if (suffix_pos == std::string::npos)
          {
            tilesets.emplace_back (filepath);
          }
          else
          {
            std::string specular (filepath);
            specular.erase (suffix_pos, strlen (modern_features ? "_h" : "_s"));
            tilesets_with_specular_variant.emplace (specular);
          }
        }
      }

      {

        auto const prefix (std::filesystem::path ( Noggit::Project::CurrentProject::get()->ProjectPath ));
        auto const prefix_size (prefix.string().length());

        if (std::filesystem::exists (prefix))
        {
          for ( auto const& entry_abs : std::filesystem::recursive_directory_iterator (prefix))
          {
            if (!entry_abs.is_regular_file())
              continue;

            auto entry ( BlizzardArchive::ClientData::normalizeFilenameInternal(
                entry_abs.path().string().substr(prefix_size))
                       );

            if ( entry.find ("tileset") != std::string::npos
              && entry.ends_with (".blp")
              && entry.find("_h.blp") == std::string::npos // skip _h textures
               )
            {
              auto suffix_pos (entry.find (modern_features ? "_h.blp" : "_s.blp"));
              if (suffix_pos == std::string::npos)
              {
                tilesets.emplace_back (entry);
              }
              else
              {
                std::string specular (entry);
                specular.erase (suffix_pos, strlen (modern_features ? "_h" : "_s"));
                tilesets_with_specular_variant.emplace (specular);
              }
            }
          }
        }
      }


      auto model (new QStandardItemModel);
      constexpr int const has_specular_role = Qt::UserRole;

      for (auto const& texture : tilesets)
      {
        auto item ( new model_item
                      (QString::fromStdString (texture).remove ("tileset/"))
                  );
        item->setData ( tilesets_with_specular_variant.count (texture) ? "true" : "false"
                      , has_specular_role
                      );
        model->appendRow (item);
      }

      auto texture_filter (new QSortFilterProxyModel);
      texture_filter->setSourceModel (model);
      texture_filter->setFilterRole (has_specular_role);

      auto search_filter (new QSortFilterProxyModel);
      search_filter->setSourceModel (texture_filter);
      search_filter->sort (0, Qt::AscendingOrder);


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
      for (auto* search : {_search, _roadSearch})
        connect(search, &QComboBox::currentTextChanged, this, [this, search_filter, search](QString const& text)
        {
          if (!search->isHidden())
            search_filter->setFilterRegExp(text);
        });

      auto texture_filter_box(new QCheckBox("only with specular texture variant"));

      if (modern_features)
          texture_filter_box->setText("only with height texture variant");

      connect(texture_filter_box, &QCheckBox::toggled
          , [=](bool on)
          {
              texture_filter->setFilterRegExp(on ? "true" : "");
          }
      );

      texture_filter_box->setChecked(true);

      auto list = new TextureList(this);
      _textures = list;
      list->setEditTriggers (QAbstractItemView::NoEditTriggers);
      list->setViewMode (QListView::IconMode);
      list->setMovement (QListView::Static);
      list->setResizeMode (QListView::Adjust);
      list->setUniformItemSizes (true);
      list->setIconSize ({128, 128});
      list->setWrapping (true);
      list->setModel (search_filter);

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
      top_bar->addWidget (texture_filter_box);
      top_bar->addWidget (filter);
      top_bar->addWidget(_roadSearch);
      layout->addWidget (list);

      resize(155 * 5 + 35, height());
    }

    void tileset_chooser::setRoadMode(bool enabled)
    {
      if (enabled == !_roadSearch->isHidden())
        return;
      _textures->clearSelection();
      _search->setVisible(!enabled);
      _roadSearch->setVisible(enabled);
      setMinimumHeight(enabled ? 220 : 490);
      auto* proxy = qobject_cast<QSortFilterProxyModel*>(_textures->model());
      proxy->setFilterCaseSensitivity(enabled ? Qt::CaseInsensitive : Qt::CaseSensitive);
      proxy->setFilterRegExp((enabled ? _roadSearch : _search)->currentText());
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
