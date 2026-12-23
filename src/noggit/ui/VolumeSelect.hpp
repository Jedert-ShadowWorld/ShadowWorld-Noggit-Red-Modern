// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/rendering/Primitives.hpp>
#include "VolumeRegion.hpp"
#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>
#include <cstdint>
#include <optional>
#include <vector>

class MapView;
class QCheckBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;

namespace Noggit::Ui
{
  class VolumeSelect final : public QWidget
  {
  public:
    VolumeSelect(MapView& view, QWidget* parent);
    void render();
    void unload();
    void cancelPick();

  protected:
    bool eventFilter(QObject* object, QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

  private:
    void reset();
    void updateSelection();
    void preview();
    void recount(bool force = false);
    void apply(bool append);
    void buildOutline();

    MapView& _view;
    QPushButton* _pick;
    QPushButton* _clear;
    QLabel* _selection;
    QPushButton* _replace;
    QPushButton* _add;
    QLabel* _status;
    QDoubleSpinBox* _radius;
    QDoubleSpinBox* _below;
    QDoubleSpinBox* _above;
    QCheckBox* _m2;
    QCheckBox* _wmo;
    QTimer _delay;
    QElapsedTimer _age;
    std::optional<VolumeOrigins> _origins;
    bool _pressed = false;
    std::optional<glm::vec3> _center;
    std::vector<std::uint32_t> _matches;
    std::vector<std::vector<glm::vec3>> _outline;
    Rendering::Primitives::Line _line;
  };
}
