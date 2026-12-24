// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#pragma once
#include <noggit/TextureManager.h>
#include <noggit/ui/widget.hpp>
#include <optional>

class QMouseEvent;
class QListView;
class QComboBox;
class QCheckBox;
class QLabel;
class QSortFilterProxyModel;

namespace Noggit
{
  namespace Ui
  {
    class current_texture;

    struct tileset_chooser : public widget
    {
      Q_OBJECT

    public:
      tileset_chooser (QWidget* parent = nullptr);

      void setRoadMode(bool enabled);

    signals:
      void selected (std::string);

    private:
      void updateSearch();
      struct Filters { bool variant = true; bool regex = false; };
      Filters _filters[2];
      bool _roadMode = false;
      QSortFilterProxyModel* _searchFilter = nullptr;
      QCheckBox* _variant = nullptr;
      QCheckBox* _regex = nullptr;
      QLabel* _error = nullptr;
      QComboBox* _search = nullptr;
      QComboBox* _roadSearch = nullptr;
      QListView* _textures = nullptr;

    };

    class selected_texture
    {
    public:
      static void set(scoped_blp_texture_reference t);
      static std::optional<scoped_blp_texture_reference> get();
      static void setSampleHeightMapping(texture_heightmapping_data data);
      static std::optional<texture_heightmapping_data> sampleHeightMapping(scoped_blp_texture_reference const& texture);
      static std::optional<scoped_blp_texture_reference> texture;

    private:
      static std::optional<texture_heightmapping_data> height_mapping_sample;
    };
  }
}
