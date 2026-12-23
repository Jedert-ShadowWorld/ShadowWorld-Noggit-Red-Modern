// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/mapping/PathLayout.hpp>
#include <noggit/rendering/Primitives.hpp>
#include <QJsonArray>
#include <QWidget>
#include <memory>
#include <optional>

class MapView;
class QCheckBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTimer;

namespace Noggit
{
  namespace Mapping { class PathAssets; }
  namespace Ui { class object_editor; class ModelSourceButton; }
  namespace Rendering { class ScatterPreview; }

  class ObjectPath final : public QWidget
  {
  public:
    ObjectPath(MapView& view, Ui::object_editor& editor, QWidget* parent);
    ~ObjectPath() override;
    void pasteSource();
    bool useSelection(Mapping::PathLayout::Role role);
    void selectSource(std::string const& path);
    void press(QPoint point, bool sample, bool insertOnly = false);
    bool draftKey(int key, Qt::KeyboardModifiers mods);
    void moveNode(QPoint point);
    void release(QPoint point);
    void stopDrag();
    void removeNode();
    void render();
    void unload();
    QString hint() const;
  protected:
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;
  private:
    void refreshSlot(int role);
    glm::vec3 handle(size_t index) const;
    void updateNodeInfo(bool integrated);
    void setSource(int role, QString path, float scale = 1.f);
    void pick(int role);
    void changed();
    void updatePlan();
    void apply();
    void reset();
    struct Draft
    {
      std::vector<Mapping::PathLayout::Node> nodes;
      int selected;
    };
    void checkpoint(Draft draft);
    void restore(Draft draft);
    void clearDraft();
    void retry();
    std::vector<Draft> _undo, _redo;
    std::optional<Draft> _gesture;
    std::optional<glm::vec3> terrain(QPoint point);
    void drawLine(std::vector<glm::vec3> const& points, glm::vec4 color);

    struct Slot
    {
      QString file;
      Ui::ModelSourceButton* source;
      QPushButton* button;
      QPushButton* rotate;
      QPushButton* clear;
      QDoubleSpinBox *size, *embed = nullptr;
      int turns = 0;
      float scale = 1.f;
    };
    MapView& _view;
    std::unique_ptr<Mapping::PathAssets> _assets;
    std::unique_ptr<Rendering::ScatterPreview> _models;
    std::array<Slot, Mapping::PathLayout::Roles> _parts{};
    std::vector<Mapping::PathLayout::Node> _nodes;
    std::vector<Mapping::PathLayout::Copy> _copies;
    QJsonArray _plan;
    Rendering::Primitives::Line _line;
    QTimer* _refresh;
    QDoubleSpinBox *_gap, *_height;
    QSpinBox* _interval;
    QCheckBox *_preview, *_guides;
    QCheckBox *_lock, *_snap, *_joint, *_base, *_builtIn;
    QLabel *_status, *_nodeInfo;
    QPushButton *_retry, *_remove, *_clear, *_reverse, *_place;
    int _selected = -1;
    int _picking = -1;
    int _sampling = -1;
    int _sampleOnRelease = -1;
    std::vector<glm::vec3> _fitted;
    bool _dragging = false, _stretch = false, _moved = false, _dirty = false;
    QPoint _press;
  };
}

