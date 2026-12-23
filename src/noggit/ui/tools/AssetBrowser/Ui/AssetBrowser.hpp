#ifndef NOGGIT_ASSETBROWSER_HPP
#define NOGGIT_ASSETBROWSER_HPP

#include <cstdint>
#include <unordered_map>

#include <QWidget>
#include <QSortFilterProxyModel>
#include <QRegularExpression>
#include <QMainWindow>
#include <QMap>

namespace Ui
{
  class AssetBrowser;
  class AssetBrowserOverlay;
}

class MapView;

class QStandardItemModel;

class QCheckBox;
class QLabel;
class QPushButton;
class QStringListModel;
class QTabBar;
class QTimer;

namespace Noggit::Ui::Tools::AssetBrowser
{
    enum class asset_browse_mode
    {
        world, // any wmo and m2 in world folder. exclude detail doodads?
        detail_doodads, // "world/nodxt/detail/
        skybox, // environements folder. used by LightSkybox
        creatures,
        characters,
        particles,
        cameras,
        items,
        spells,
        ALL
    };
}

namespace Noggit
{
  namespace Ui::Tools
  {
    class PreviewRenderer;
  namespace AssetBrowser::Ui
  {
    namespace Model
    {
      class TreeManager;
      class CatalogProxy;
    }

    class AssetBrowserWidget : public QMainWindow
    {
      Q_OBJECT
    public:
      AssetBrowserWidget(MapView* map_view, QWidget* parent = nullptr);
      ~AssetBrowserWidget();
      std::string const& getFilename() const;;

      void set_browse_mode(asset_browse_mode browse_mode);

      asset_browse_mode _browse_mode = asset_browse_mode::world;
    signals:
        void gl_data_unloaded();
        void selectionChanged(std::string const& path);

    private:
      ::Ui::AssetBrowser* ui;
      ::Ui::AssetBrowserOverlay* viewport_overlay_ui;
      QStandardItemModel* _model;
      Model::CatalogProxy* _sort_model;
      QStringListModel* _results;
      QTabBar* _collections;
      QPushButton* _favorite;
      QCheckBox* _thumbnails;
      QLabel* _summary;
      QTimer* _searchDelay;
      QTimer* _previewDelay;
      QString _settingsKey;
      QStringList _favorites;
      QStringList _recent;
      QStringList _paths;
      PreviewRenderer* _preview_renderer;
      QRegularExpression _wmo_group_and_lod_regex;
      MapView* _map_view;
      std::string _selected_path;
      std::unordered_map<std::uint32_t, bool> _available_client_assets;

      void setupCatalog();
      void updateResults();
      void updateFavoriteButton();
      void renderNextVisibleAsset();
      void updateModelData();
      void recurseDirectory(Model::TreeManager& tree_mgr, const QString& s_dir, const QString& project_dir);
      bool validateBrowseMode(const QString& wow_file_path);

      // commented objects that shouldn't be placed on the map, still accessible through Show all
      const QMap<QString, asset_browse_mode> brosweModeLabels =  {
      { "World Objects", asset_browse_mode::world },
      { "Detail Doodads", asset_browse_mode::detail_doodads },
      // { "Skybox", asset_browse_mode::skybox },
      // { "Creatures", asset_browse_mode::creatures },
      // { "Characters", asset_browse_mode::characters },
      // {"Particles", asset_browse_mode::particles },
      // {"Cameras", asset_browse_mode::cameras },
      { "Items", asset_browse_mode::items },
      { "Spells", asset_browse_mode::spells },
      { "Show All", asset_browse_mode::ALL },
      };

    protected:
      bool eventFilter(QObject* object, QEvent* event) override;

      void setupConnectsCommon();

    };
  }
  }
}


#endif //NOGGIT_ASSETBROWSER_HPP
