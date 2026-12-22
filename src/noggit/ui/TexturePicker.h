// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#pragma once

#include <noggit/scoped_blp_texture_reference.hpp>
#include <noggit/Selection.h>
#include <noggit/ui/widget.hpp>

#include <vector>

class MapChunk;
class QGridLayout;
class QLabel;
class QComboBox;

namespace Noggit
{
  namespace Ui
  {
    class current_texture;

    class texture_picker : public widget
    {
      Q_OBJECT

    public:
      texture_picker (current_texture*, QWidget* parent = nullptr);

      void updateSelection();
      void setMainTexture(current_texture* tex);
      void getTextures(selection_type lSelection);
      // update() rebuilds the alphamap preview of every layer, it is not cheap
      // enough to be called on every paint stroke
      void refreshIfTexturesChanged();
      void setTexture(size_t id, current_texture*);
      enum class Edit { Add, Remove, Replace, Left, Right, Swap };
      void refreshLayers(int layer);
      MapChunk* chunk() const { return _chunk; }

    private:
      void update(bool set_changed = true);

      QGridLayout* layout;
      QComboBox* _layer = nullptr;
      bool _display_alphamaps = true;

      std::vector<current_texture*> _labels;
      std::vector<scoped_blp_texture_reference> _textures;
      std::vector<QLabel*> _alphamap_preview_labels;
      // Red ">8" markers over slots that the Retail client cannot show.
      std::vector<QLabel*> _overflow_badges;
      QWidget* _overflow_box = nullptr;
      QLabel* _overflow_label = nullptr;
      MapChunk* _chunk;
      current_texture* _main_texture_window;

    signals:
      void set_texture(scoped_blp_texture_reference texture);
      void editLayer(Edit operation, int layer, int destination);
      void remove_unused_hidden_layers();
      void compact_hidden_layers();
    };
  }
}
