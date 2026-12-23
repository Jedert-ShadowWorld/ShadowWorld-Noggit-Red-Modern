// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <QElapsedTimer>
#include <QLabel>
#include <glm/vec3.hpp>
#include <optional>
#include <cstdint>

class MapView;
class QCheckBox;
class QComboBox;
class QTabBar;
class QListWidget;
class QPushButton;
class SceneObject;

namespace Noggit { class ObjectPath; }
namespace Noggit::Ui
{
  class ObjectHints final : public QLabel
  {
  public:
    ObjectHints(MapView& view, QTabBar& pages, QWidget& scatter, ObjectPath& path, QComboBox& operation, QCheckBox& enabled);
    void refresh(bool rotateAroundPivot);

  private:
    struct Start
    {
      std::uint32_t uid;
      glm::vec3 position, angles;
      float scale;
    };
    SceneObject const* firstSelected() const;
    QString transformText(SceneObject const& model) const;
    QString message(bool rotateAroundPivot);
    MapView& _view;
    QTabBar& _pages;
    ObjectPath& _path;
    QComboBox& _operation;
    QCheckBox& _enabled;
    QListWidget* _palette;
    QPushButton* _apply;
    QComboBox* _move = nullptr;
    QComboBox* _turn = nullptr;
    QComboBox* _pivot = nullptr;
    QElapsedTimer _lastUpdate;
    std::optional<Start> _start;
  };
}
