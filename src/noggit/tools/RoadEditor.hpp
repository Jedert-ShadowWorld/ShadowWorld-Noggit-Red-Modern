// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/RoadStroke.hpp>
#include <noggit/Tool.hpp>
#include <noggit/rendering/Primitives.hpp>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QShortcut;
class QWidget;

namespace Noggit
{
  class RoadEditor
  {
  public:
    RoadEditor(MapView& view, QWidget& panel);

    bool enabled() const;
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

    void clear();
    void apply(bool preview);
    void objects();
    void simplifySelected();
    void smoothSelected();
    void removeSelected();
    void updateSelection();
    void setSelectedWidth(float width);
    void grabMaterial(Material& material, QLabel& label);
    std::optional<glm::vec3> terrainPoint(QPoint const& screen) const;
    std::optional<Node> nearestNode(QPoint const& screen) const;
    std::optional<Node> insertNode(QPoint const& screen);
    std::optional<QPointF> project(glm::vec3 point) const;
    void rebuildPreview();

    MapView& _view;
    QCheckBox* _enable = nullptr;
    QComboBox* _inputMode = nullptr;
    QDoubleSpinBox* _width = nullptr;
    QDoubleSpinBox* _left = nullptr;
    QDoubleSpinBox* _right = nullptr;
    QDoubleSpinBox* _opacity = nullptr;
    QDoubleSpinBox* _nodeWidth = nullptr;
    QDoubleSpinBox* _tolerance = nullptr;
    QCheckBox* _grade = nullptr;
    QCheckBox* _pickObjects = nullptr;
    QLabel* _pickedCount = nullptr;
    QDoubleSpinBox* _from = nullptr;
    QDoubleSpinBox* _to = nullptr;
    QLabel* _status = nullptr;
    QShortcut* _applyKey = nullptr;
    QShortcut* _cancelKey = nullptr;
    Material _surface;
    Material _shoulder;
    Road::Stroke _stroke;
    std::optional<Node> _selected;
    bool _active = false;
    bool _dragging = false;
    bool _freehand = false;
    std::size_t _freehandStart = 0;
    bool _previewDirty = true;
    std::vector<std::uint32_t> _objectUids;
    std::vector<glm::vec3> _objectPreview;
    std::vector<std::pair<std::vector<glm::vec3>, glm::vec4>> _previewLines;
    Rendering::Primitives::Line _line;
  };
}
