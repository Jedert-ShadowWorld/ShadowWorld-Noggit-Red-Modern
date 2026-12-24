// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <QPushButton>
#include <functional>
#include <optional>
#include <vector>

class MapView;
class SceneObject;

namespace Noggit::Ui
{
  class object_editor;

  class ModelSourceButton final : public QPushButton
  {
  public:
    struct Source { QString file; float scale; };
    using Assign = std::function<void(Source const&)>;

    ModelSourceButton(MapView& view, object_editor& editor, QWidget* parent, bool m2Only,
                      Assign assign, std::function<void()> pick);
    void paste();
    bool useSelection();
    bool sample(QPoint point);

  private:
    std::optional<Source> read(SceneObject* model) const;
    std::vector<Source> sources(bool clipboard) const;
    void populate();
    MapView& _view;
    object_editor& _editor;
    bool _m2Only;
    Assign _assign;
    std::function<void()> _pick;
  };
}
