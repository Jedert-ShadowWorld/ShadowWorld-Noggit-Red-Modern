// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/rendering/Primitives.hpp>
#include <QJsonObject>
#include <QWidget>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class MapView;
class QCheckBox;
class QDoubleSpinBox;
class QLabel;
class QListWidget;
class QPushButton;
class QSpinBox;
class QTimer;

namespace Noggit
{
  namespace Ui { class object_editor; class ModelSourceButton; }
  namespace Rendering { class ScatterPreview; }

  class ScatterBrush final : public QWidget
  {
  public:
    ScatterBrush(MapView& view, Ui::object_editor& editor, QWidget* parent);
    ~ScatterBrush() override;
    void pasteSource();
    bool useSelection();
    void selectSource(std::string const& path);
    void beginDrag(QPoint const& screen, bool sample = false);
    void dragTo(QPoint const& screen);
    void endDrag(QPoint const& screen);
    void stopDrag();
    void cancel();
    void setActive(bool active);
    bool draftKey(int key, Qt::KeyboardModifiers mods);
    void render();
    void unload();
    float cursorRadius() const;

  protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

  private:
    void addSource();
    void paletteChanged();
    std::optional<glm::vec3> terrainPoint(QPoint const& screen) const;
    void moveOverlay(glm::vec3 const& position);
    void invalidatePreview();
    void rememberPosition();
    void restorePosition(std::optional<glm::vec3> position);
    void preview();
    void apply();
    void buildRing(int steps);
    void buildMarkers(QJsonArray const& placements);
    QJsonObject command(QJsonObject const& args);

    MapView& _view;
    QListWidget* _palette;
    Ui::ModelSourceButton* _from;
    bool _sampling = false;
    bool _sampleOnRelease = false;
    QPushButton* _add;
    QPushButton* _apply;
    QPushButton* _cancel;
    QLabel* _status;
    QSpinBox* _count;
    QSpinBox* _seed;
    QDoubleSpinBox* _radius;
    QDoubleSpinBox* _spacing;
    QDoubleSpinBox* _slope;
    QDoubleSpinBox* _minScale;
    QDoubleSpinBox* _maxScale;
    QDoubleSpinBox* _sink;
    QCheckBox* _yaw;
    QCheckBox* _models;
    QCheckBox* _guides;
    std::unique_ptr<Rendering::ScatterPreview> _ghosts;
    QTimer* _refresh;
    QString _source;
    bool _active = false;
    bool _dragging = false;
    std::optional<glm::vec3> _dragStart;
    std::optional<glm::vec3> _accepted;
    std::vector<std::optional<glm::vec3>> _undo, _redo;
    std::optional<QPoint> _pendingScreen;
    std::optional<glm::vec3> _center;
    glm::vec3 _previewOrigin{0.f};
    QString _readyMessage;
    QJsonObject _commit;
    struct Marker
    {
      std::vector<glm::vec3> points;
      glm::vec4 color;
      unsigned modelBit = 0;
    };
    std::vector<Marker> _markers;
    std::vector<std::vector<glm::vec3>> _rings;
    Rendering::Primitives::Line _line;
  };
}
