// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/RoadStroke.hpp>
#include <functional>
#include <noggit/Tool.hpp>
#include <noggit/rendering/Primitives.hpp>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QSpinBox;
class QTimer;
class QPushButton;
class QWidget;

namespace Noggit
{
  class RoadEditor
  {
  public:
    RoadEditor(MapView& view, QWidget& panel, std::function<void(bool)> openTextures);
    void chooseTexture(std::string const& filename);

    bool enabled() const;
    bool draftKey(int key, Qt::KeyboardModifiers mods);
    bool hasDraft() const;
    void setActive(bool active);
    void press(MousePressParameters const& params);
    void move(MouseMoveParameters const& params);
    void release(MouseReleaseParameters const& params);
    void render();
    void unload();

  private:
    struct Material
    {
      std::optional<scoped_blp_texture_reference> texture;
      std::optional<texture_heightmapping_data> settings;
    };

    struct Node
    {
      std::size_t branch;
      std::size_t point;
    };

    struct Snapshot
    {
      std::vector<Road::Branch> branches;
      std::optional<Node> selected;
    };

    Snapshot snapshot() const;
    void checkpoint(Snapshot before);
    void restore(Snapshot state);
    bool unfinished() const;
    void changed();
    Road::Branch guide(std::size_t branch, std::vector<std::size_t>* incoming = nullptr) const;
    void clear();
    void apply(bool preview);
    void objects();
    void straightenSelected();
    void smoothSelected();
    void removeSelected();
    void updateSelection();
    void setSelectedWidth(float width);
    void assignMaterial(scoped_blp_texture_reference texture);
    void refreshMaterial(bool shoulder);
    std::optional<glm::vec3> terrainPoint(QPoint const& screen) const;
    std::optional<Node> nearestNode(QPoint const& screen) const;
    std::optional<Node> insertNode(QPoint const& screen);
    std::optional<QPointF> project(glm::vec3 point) const;
    void rebuildPreview();

    MapView& _view;
    QPushButton* _surfaceButton = nullptr;
    QPushButton* _shoulderButton = nullptr;
    QLabel* _lineInfo = nullptr;
    QComboBox* _inputMode = nullptr;
    QDoubleSpinBox* _width = nullptr;
    QDoubleSpinBox* _left = nullptr;
    QDoubleSpinBox* _right = nullptr;
    QDoubleSpinBox* _opacity = nullptr;
    QDoubleSpinBox* _nodeWidth = nullptr;
    QDoubleSpinBox* _tolerance = nullptr;
    enum Operation { Paint, Grade, Objects };
    QComboBox* _operation = nullptr;
    QCheckBox* _pickObjects = nullptr;
    QLabel* _pickedCount = nullptr;
    QDoubleSpinBox* _from = nullptr;
    QDoubleSpinBox* _to = nullptr;
    QLabel* _status = nullptr;
    QPushButton* _cancelBranch = nullptr;
    std::vector<Snapshot> _undo, _redo;
    std::optional<Snapshot> _gesture;
    std::optional<Node> _hover;
    Material _surface;
    Material _shoulder;
    QTimer* _refresh = nullptr;
    QCheckBox* _live = nullptr;
    QCheckBox* _guides = nullptr;
    QCheckBox* _loop = nullptr;
    QPushButton* _corner = nullptr;
    QDoubleSpinBox* _round = nullptr;
    QDoubleSpinBox* _spray = nullptr;
    QDoubleSpinBox* _spread = nullptr;
    QDoubleSpinBox* _patch = nullptr;
    QSpinBox* _seed = nullptr;
    Road::Preview _draft;
    Road::Stroke _stroke;
    std::optional<Node> _selected;
    bool _active = false;
    bool _dragging = false;
    bool _freehand = false;
    std::size_t _freehandStart = 0;
    bool _previewDirty = true;
    std::vector<std::uint32_t> _objectUids;
    std::vector<std::pair<std::vector<glm::vec3>, glm::vec4>> _objectPreview;
    std::vector<std::pair<std::vector<glm::vec3>, glm::vec4>> _previewLines;
    Rendering::Primitives::Line _line;
  };
}
