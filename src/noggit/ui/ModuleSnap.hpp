// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include "ModuleSnapMath.hpp"
#include <noggit/rendering/Primitives.hpp>
#include <QWidget>
#include <optional>

class MapView;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;

namespace Noggit::Ui
{
  class ModuleSnap final : public QWidget
  {
  public:
    ModuleSnap(MapView& view, QWidget* parent);
    void render();
    void unload();

  protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

  private:
    void refresh(bool apply);
    void updateSelection();
    void clearPreview();
    bool stillSelected() const;

    MapView& _view;
    QComboBox* _fixedFace;
    QComboBox* _movingFace;
    QDoubleSpinBox* _gap;
    QDoubleSpinBox* _yaw;
    QDoubleSpinBox* _lift;
    QLabel* _selection;
    QPushButton* _cancel;
    QPushButton* _apply;
    QLabel* _status;
    std::optional<Joints::Joint> _preview;
    Rendering::Primitives::Line _line;
  };
}
