// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "RoadEditor.hpp"

#include <noggit/ActionManager.hpp>
#include <noggit/MapChunk.h>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/SceneObject.hpp>
#include <noggit/World.h>
#include <noggit/Selection.h>
#include <noggit/texture_set.hpp>
#include <noggit/mapping/MappingTerrain.hpp>
#include <noggit/ui/TexturingGUI.h>
#include <glm/geometric.hpp>

#include <QButtonGroup>
#include <QCheckBox>
#include <QIcon>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTimer>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace Noggit
{
  namespace
  {
    QDoubleSpinBox* roadNumber(QWidget* parent, double low, double high, double value)
    {
      auto* field = new QDoubleSpinBox(parent);
      field->setRange(low, high);
      field->setValue(value);
      field->setSingleStep(.25);
      return field;
    }

    float roadDistance(glm::vec3 a, glm::vec3 b)
    {
      return glm::length(glm::vec2(a.x - b.x, a.z - b.z));
    }
  }

  RoadEditor::RoadEditor(MapView& view, QWidget& panel, std::function<void(bool)> openTextures) : _view(view)
  {
    auto* layout = new QVBoxLayout(&panel);
    layout->setAlignment(Qt::AlignTop);
    layout->setContentsMargins(4, 4, 4, 4);
    _operation = new QComboBox(&panel);
    _operation->setObjectName("roadOperation");
    _operation->addItems({QObject::tr("Paint road"), QObject::tr("Shape terrain height"), QObject::tr("Place objects along line")});
    layout->addWidget(_operation);
    _refresh = new QTimer(&panel);
    _refresh->setSingleShot(true);
    auto* display = new QHBoxLayout;
    _live = new QCheckBox(QObject::tr("Live preview"), &panel);
    _live->setObjectName("roadPreview");
    _live->setToolTip(QObject::tr("Show the textures on terrain. Only Apply changes the map."));
    _live->setChecked(true);
    _guides = new QCheckBox(QObject::tr("Guides"), &panel);
    _guides->setObjectName("roadGuides");
    _guides->setChecked(true);
    _guides->setToolTip(QObject::tr("Hide the line over painted terrain. Hover to reveal a node. Dragging shows the line."));
    display->addWidget(_live);
    display->addWidget(_guides);
    layout->addLayout(display);
    auto section = [&](QString const& title)
    {
      auto* group = new QGroupBox(title, &panel);
      auto* form = new QFormLayout(group);
      form->setContentsMargins(7, 5, 7, 6);
      form->setVerticalSpacing(4);
      form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
      form->setRowWrapPolicy(QFormLayout::WrapLongRows);
      layout->addWidget(group);
      return form;
    };
    auto note = [&](QString const& text)
    {
      auto* label = new QLabel(text, &panel);
      label->setWordWrap(true);
      label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
      return label;
    };
    auto* fields = section(QObject::tr("Draw a line"));
    _inputMode = new QComboBox(&panel);
    _inputMode->addItems({QObject::tr("Click to add nodes"), QObject::tr("Draw freehand")});
    fields->addRow(_inputMode);
    auto* help = note({});
    help->setMinimumHeight(panel.fontMetrics().lineSpacing() * 3);
    help->setToolTip(QObject::tr("Ctrl+click projects an object onto terrain."));
    fields->addRow(help);
    _lineInfo = note({});
    _lineInfo->setToolTip(QObject::tr("Ctrl+Z undoes a node edit. Ctrl+Shift+Z redoes it. Delete removes a node. Enter applies."));
    fields->addRow(_lineInfo);
    _cancelBranch = new QPushButton(QObject::tr("Cancel branch (Esc)"), &panel);
    _cancelBranch->setObjectName("roadCancelBranch");
    fields->addRow(_cancelBranch);
    QObject::connect(_cancelBranch, &QPushButton::clicked, &panel, [this] {
      if (unfinished()) removeSelected();
    });

    _width = roadNumber(&panel, .25, 160, 6);
    _left = roadNumber(&panel, 0, 80, 1.5);
    _right = roadNumber(&panel, 0, 80, 1.5);
    _opacity = roadNumber(&panel, 1, 100, 100);
    _opacity->setSingleStep(5);
    _nodeWidth = roadNumber(&panel, 0, 160, 0);
    _nodeWidth->setSpecialValueText(QObject::tr("Default"));
    _tolerance = roadNumber(&panel, .1, 20, .6);
    auto* toleranceLabel = new QLabel(QObject::tr("Simplify (yd)"), &panel);
    fields->addRow(toleranceLabel, _tolerance);
    auto inputChanged = [this, help, toleranceLabel](int input)
    {
      toleranceLabel->setVisible(input == 1);
      _tolerance->setVisible(input == 1);
      help->setText(input == 1
        ? QObject::tr("Drag on terrain. Higher tolerance keeps fewer nodes.")
        : QObject::tr("Drag nodes to move. Alt+click a line to insert, Shift+click to branch."));
    };
    QObject::connect(_inputMode, qOverload<int>(&QComboBox::currentIndexChanged), &panel, inputChanged);
    inputChanged(0);

    fields = section(QObject::tr("Road materials"));
    auto* materials = fields->parentWidget();
    auto* targets = new QButtonGroup(materials);
    _surfaceButton = new QPushButton(materials);
    _shoulderButton = new QPushButton(materials);
    _surfaceButton->setObjectName("roadSurface");
    _shoulderButton->setObjectName("roadShoulder");
    for (auto* target : {_surfaceButton, _shoulderButton})
    {
      target->setCheckable(true);
      target->setStyleSheet("QPushButton {text-align: left; padding-left: 6px;}"
                            "QPushButton:checked {border: 2px solid palette(highlight); background: palette(alternate-base);}");
      target->setIconSize(QSize(36, 36));
      target->setMinimumHeight(46);
      target->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
      targets->addButton(target);
      fields->addRow(target);
      QObject::connect(target, &QPushButton::clicked, materials, [openTextures] { openTextures(false); });
    }
    _surfaceButton->setChecked(true);
    refreshMaterial(false);
    refreshMaterial(true);
    auto* choices = new QHBoxLayout;
    auto* palette = new QPushButton(QObject::tr("Palette"), materials);
    auto* current = new QPushButton(QObject::tr("Use current"), materials);
    auto* reset = new QPushButton(QObject::tr("Reset slot"), materials);
    choices->addWidget(palette);
    choices->addWidget(current);
    choices->addWidget(reset);
    fields->addRow(choices);
    QObject::connect(palette, &QPushButton::clicked, materials, [openTextures] { openTextures(true); });
    QObject::connect(current, &QPushButton::clicked, materials, [this]
    {
      auto texture = Ui::selected_texture::get();
      if (texture)
        assignMaterial(*texture);
      else
        _status->setText(QObject::tr("No texture selected in Texture. Click a road slot to browse."));
    });
    QObject::connect(reset, &QPushButton::clicked, materials, [this]
    {
      bool const shoulder = _shoulderButton->isChecked();
      (shoulder ? _shoulder : _surface) = {};
      refreshMaterial(shoulder);
      changed();
    });
    fields->addRow(QObject::tr("Opacity (%)"), _opacity);
    auto* style = new QComboBox(materials);
    style->setObjectName("roadStyle");
    style->addItems({QObject::tr("Clean edges"), QObject::tr("Worn cobbles"), QObject::tr("Dirt trail"), QObject::tr("Custom")});
    style->setToolTip(QObject::tr("Changes the edge treatment. Keeps your surface and shoulder textures."));
    auto* tune = new QPushButton(QObject::tr("Tune"), materials);
    tune->setCheckable(true);
    auto* preset = new QHBoxLayout;
    preset->addWidget(style, 1);
    preset->addWidget(tune);
    fields->addRow(QObject::tr("Spray"), preset);
    auto* custom = new QWidget(materials);
    auto* settings = new QFormLayout(custom);
    settings->setContentsMargins(0, 0, 0, 0);
    settings->setVerticalSpacing(4);
    settings->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    _spray = roadNumber(custom, 0, 100, 0);
    _spray->setObjectName("roadSpray");
    _spray->setSingleStep(5);
    _spray->setSpecialValueText(QObject::tr("Off"));
    _spread = roadNumber(custom, 0, 12, 1.5);
    _patch = roadNumber(custom, .5, 32, 3);
    _seed = new QSpinBox(custom);
    _seed->setRange(1, 999999);
    _seed->setObjectName("roadSeed");
    settings->addRow(QObject::tr("Strength (%)"), _spray);
    settings->addRow(QObject::tr("Spread (yd)"), _spread);
    settings->addRow(QObject::tr("Patch size (yd)"), _patch);
    settings->addRow(QObject::tr("Pattern"), _seed);
    fields->addRow(custom);
    custom->hide();
    QObject::connect(tune, &QPushButton::toggled, custom, &QWidget::setVisible);
    QObject::connect(style, qOverload<int>(&QComboBox::currentIndexChanged), materials, [this, tune](int index)
    {
      if (index == 3)
      {
        tune->setChecked(true);
        return;
      }
      QSignalBlocker const strength(_spray), spread(_spread), patch(_patch);
      _spray->setValue(index == 0 ? 0 : index == 1 ? 55 : 85);
      _spread->setValue(index == 0 ? 1.5 : index == 1 ? 1.2 : 2.5);
      _patch->setValue(index == 1 ? 2 : index == 2 ? 4 : 3);
      changed();
    });
    for (auto* field : {_spray, _spread, _patch})
      QObject::connect(field, qOverload<double>(&QDoubleSpinBox::valueChanged), materials, [this, style] {
        style->setCurrentIndex(3);
        changed();
      });
    QObject::connect(_seed, qOverload<int>(&QSpinBox::valueChanged), materials, [this] { changed(); });

    fields = section(QObject::tr("Shape (yards)"));
    auto* shape = fields->parentWidget();
    auto* shapeFields = fields;
    fields->addRow(QObject::tr("Road width"), _width);
    fields->addRow(QObject::tr("Left shoulder"), _left);
    fields->addRow(QObject::tr("Right shoulder"), _right);
    fields->addRow(QObject::tr("Node width"), _nodeWidth);
    _round = roadNumber(&panel, 0, 80, 6);
    _round->setObjectName("roadRounding");
    _round->setSpecialValueText(QObject::tr("Off"));
    _round->setToolTip(QObject::tr("Distance before each corner where the bend starts. Short edges limit it automatically."));
    fields->addRow(QObject::tr("Round corners"), _round);
    _loop = new QCheckBox(QObject::tr("Close loop"), &panel);
    _loop->setObjectName("roadLoop");
    fields->addRow(_loop);
    auto* editing = new QHBoxLayout;
    for (auto const& [label, action] : std::initializer_list<std::pair<QString, void (RoadEditor::*)()>>{
         {QObject::tr("Straighten"), &RoadEditor::straightenSelected}, {QObject::tr("Smooth"), &RoadEditor::smoothSelected},
         {QObject::tr("Delete node"), &RoadEditor::removeSelected}})
    {
      auto* button = new QPushButton(label, &panel);
      if (action == &RoadEditor::smoothSelected)
      {
        _corner = button;
        button->setToolTip(QObject::tr("Toggle rounding at the selected corner without moving the node."));
      }
      editing->addWidget(button);
      QObject::connect(button, &QPushButton::clicked, &panel, [this, action] { (this->*action)(); });
    }
    fields->addRow(editing);


    _from = roadNumber(&panel, -10000, 10000, 0);
    _to = roadNumber(&panel, -10000, 10000, 0);
    auto* profile = new QWidget(&panel);
    auto* profileFields = new QFormLayout(profile);
    profileFields->setContentsMargins(0, 0, 0, 0);
    profileFields->addRow(QObject::tr("Start height"), _from);
    profileFields->addRow(QObject::tr("End height"), _to);
    fields->addRow(profile);
    fields = section(QObject::tr("Apply to terrain"));
    auto* terrain = fields->parentWidget();
    auto* buttons = new QHBoxLayout;
    auto* preview = new QPushButton(QObject::tr("Check"), &panel);
    auto* apply = new QPushButton(QObject::tr("Apply"), &panel);
    auto* clearButton = new QPushButton(QObject::tr("Clear"), &panel);
    apply->setObjectName("roadApply");
    clearButton->setObjectName("roadClear");
    buttons->addWidget(preview);
    buttons->addWidget(apply);
    buttons->addWidget(clearButton);
    fields->addRow(buttons);
    preview->setToolTip(QObject::tr("Check affected tiles and chunks without editing the map."));
    apply->setToolTip(QObject::tr("Apply the line to terrain (Enter)."));
    clearButton->setToolTip(QObject::tr("Discard the draft line (Esc)."));


    fields = section(QObject::tr("Objects along the line"));
    auto* objectTools = fields->parentWidget();
    _pickObjects = new QCheckBox(QObject::tr("Pick objects instead of nodes"), &panel);
    _pickedCount = new QLabel(QObject::tr("0 source objects"), &panel);
    fields->addRow(_pickObjects);
    fields->addRow(_pickedCount);
    auto* objectsButton = new QPushButton(QObject::tr("Space objects along line…"), &panel);
    objectsButton->setObjectName("roadSpaceObjects");
    fields->addRow(objectsButton);
    QObject::connect(objectsButton, &QPushButton::clicked, &panel, [this] { objects(); });
    _status = note({});
    layout->addWidget(_status);
    auto operationChanged = [this, materials, profile, shape, terrain, objectTools, preview, shapeFields](int operation)
    {
      materials->setVisible(operation == Paint);
      shape->setVisible(operation != Objects);
      _live->setVisible(operation == Paint);
      preview->setVisible(operation == Grade);
      _loop->setVisible(operation == Paint);
      _corner->setVisible(operation == Paint);
      _round->setVisible(operation == Paint);
      shapeFields->labelForField(_round)->setVisible(operation == Paint);
      profile->setVisible(operation == Grade);
      terrain->setVisible(operation != Objects);
      objectTools->setVisible(operation == Objects);
      _pickObjects->setChecked(false);
      changed();
      updateSelection();
    };
    // Retain brush preferences only. Materials and drafts belong to this map.
    QSettings prefs;
    prefs.beginGroup("road");
    auto number = [&](QDoubleSpinBox* field, QString const& name) {
      QSignalBlocker const guard(field);
      field->setValue(prefs.value(name, field->value()).toDouble());
      QObject::connect(field, qOverload<double>(&QDoubleSpinBox::valueChanged), &panel,
                       [name](double value) { QSettings().setValue("road/" + name, value); });
    };
    number(_width, "width");
    number(_left, "left");
    number(_right, "right");
    number(_opacity, "opacity");
    number(_tolerance, "tolerance");
    number(_round, "rounding");
    number(_spray, "spray");
    number(_spread, "spread");
    number(_patch, "patch");
    _seed->setValue(prefs.value("seed", _seed->value()).toInt());
    _live->setChecked(prefs.value("preview", true).toBool());
    _guides->setChecked(prefs.value("guides", true).toBool());
    _inputMode->setCurrentIndex(std::clamp(prefs.value("input", 0).toInt(), 0, 1));
    style->setCurrentIndex(std::clamp(prefs.value("style", 0).toInt(), 0, 3));
    QObject::connect(_seed, qOverload<int>(&QSpinBox::valueChanged), &panel,
                     [](int value) { QSettings().setValue("road/seed", value); });
    QObject::connect(_inputMode, qOverload<int>(&QComboBox::currentIndexChanged), &panel,
                     [](int value) { QSettings().setValue("road/input", value); });
    QObject::connect(style, qOverload<int>(&QComboBox::currentIndexChanged), &panel, [this](int value) {
      QSettings saved;
      saved.setValue("road/style", value);
      saved.setValue("road/spray", _spray->value());
      saved.setValue("road/spread", _spread->value());
      saved.setValue("road/patch", _patch->value());
    });
    QObject::connect(_live, &QCheckBox::toggled, &panel,
                     [](bool value) { QSettings().setValue("road/preview", value); });
    QObject::connect(_guides, &QCheckBox::toggled, &panel,
                     [](bool value) { QSettings().setValue("road/guides", value); });
    QObject::connect(_operation, qOverload<int>(&QComboBox::currentIndexChanged), &panel, operationChanged);
    operationChanged(Paint);
    QObject::connect(preview, &QPushButton::clicked, &panel, [this] { this->apply(true); });
    QObject::connect(apply, &QPushButton::clicked, &panel, [this] { this->apply(false); });
    QObject::connect(clearButton, &QPushButton::clicked, &panel, [this] { clear(); });
    QObject::connect(_refresh, &QTimer::timeout, &panel, [this] { this->apply(true); });
    QObject::connect(_live, &QCheckBox::toggled, &panel, [this] { changed(); });
    QObject::connect(_guides, &QCheckBox::toggled, &panel, [this] {
      _hover.reset();
      _view.update();
    });
    QObject::connect(_loop, &QCheckBox::toggled, &panel, [this](bool on) {
      if (!_selected) return;
      checkpoint(snapshot());
      _stroke.branches[_selected->branch].closed = on;
      updateSelection();
      changed();
    });
    QObject::connect(_round, qOverload<double>(&QDoubleSpinBox::valueChanged), &panel, [this] {
      updateSelection();
      changed();
    });
    QObject::connect(NOGGIT_ACTION_MGR, &ActionManager::currentActionChanged, &panel, [this](unsigned) {
      if (!_draft.chunks.empty())
      {
        _draft.clear(_view);
        changed();
      }
    });
    for (auto* spin : {_width, _left, _right, _opacity})
      QObject::connect(spin, qOverload<double>(&QDoubleSpinBox::valueChanged), &panel, [this] { changed(); });
    QObject::connect(_nodeWidth, qOverload<double>(&QDoubleSpinBox::valueChanged), &panel,
                     [this](double width) { setSelectedWidth(static_cast<float>(width)); });
  }

  bool RoadEditor::enabled() const { return _active; }

  void RoadEditor::setActive(bool active)
  {
    _active = active;
    if (active && !_surface.texture)
      refreshMaterial(false);
    if (_gesture) restore(std::move(*_gesture));
    _hover.reset();
    _dragging = _freehand = false;
    changed();
  }

  void RoadEditor::changed()
  {
    _hover.reset();
    _previewDirty = true;
    _status->clear();
    bool const hasLine = std::any_of(_stroke.branches.begin(), _stroke.branches.end(),
                                    [](auto const& branch) { return branch.vertices.size() >= 2; });
    if (_active && _operation->currentIndex() == Paint && _live->isChecked() && hasLine)
    {
      // Throttle long drags, but always flush the final position after release.
      if (!_dragging && !_freehand) _refresh->start(30);
      else if (!_refresh->isActive()) _refresh->start(75);
    }
    else
    {
      _refresh->stop();
      if (!_draft.chunks.empty()) _draft.clear(_view);
    }
    if (_active) _view.update();
  }

  Road::Branch RoadEditor::guide(std::size_t branch, std::vector<std::size_t>* incoming) const
  {
    if (_operation->currentIndex() == Paint)
      return Road::rounded(_stroke.branches, branch, float(_width->value()), float(_round->value()), incoming);
    auto const& line = _stroke.branches[branch];
    if (incoming)
    {
      incoming->clear();
      for (std::size_t i = 0; i < line.vertices.size(); ++i) incoming->push_back(i);
    }
    return {line.vertices};
  }

  RoadEditor::Snapshot RoadEditor::snapshot() const
  {
    return {_stroke.branches, _selected};
  }

  void RoadEditor::checkpoint(Snapshot before)
  {
    if (_undo.size() >= 64) _undo.erase(_undo.begin());
    _undo.push_back(std::move(before));
    _redo.clear();
  }

  void RoadEditor::restore(Snapshot state)
  {
    _gesture.reset();
    _dragging = _freehand = false;
    _stroke.branches = std::move(state.branches);
    _selected = state.selected;
    changed();
    updateSelection();
  }

  bool RoadEditor::unfinished() const
  {
    return _selected && _stroke.branches.size() > 1
        && _stroke.branches[_selected->branch].vertices.size() == 1;
  }

  bool RoadEditor::hasDraft() const
  {
    return !_stroke.branches.empty() || !_redo.empty() || !_undo.empty();
  }

  bool RoadEditor::draftKey(int key, Qt::KeyboardModifiers mods)
  {
    if (!_active) return false;
    mods.setFlag(Qt::KeypadModifier, false);
    if (key == Qt::Key_Z && (mods == Qt::ControlModifier || mods == (Qt::ControlModifier | Qt::ShiftModifier)))
    {
      if (!hasDraft()) return false;
      if (_gesture)
      {
        restore(std::move(*_gesture));
        return true;
      }
      bool const redo = mods.testFlag(Qt::ShiftModifier);
      auto& source = redo ? _redo : _undo;
      auto& target = redo ? _undo : _redo;
      if (!source.empty())
      {
        target.push_back(snapshot());
        restore(std::move(source.back()));
        source.pop_back();
      }
      else
        _status->setText(QObject::tr("No more node edits. Clear the draft to use map history."));
      return true;
    }
    if (mods != Qt::NoModifier) return false;
    if (key == Qt::Key_Escape)
    {
      if (_gesture) restore(std::move(*_gesture));
      else if (_pickObjects->isChecked()) _pickObjects->setChecked(false);
      else if (unfinished()) removeSelected();
      else clear();
      return true;
    }
    if (key == Qt::Key_Delete)
    {
      if (!_gesture && _selected) removeSelected();
      return true;
    }
    if (key == Qt::Key_Return || key == Qt::Key_Enter)
    {
      if (!_gesture) apply(false);
      return true;
    }
    return false;
  }

  void RoadEditor::clear()
  {
    _undo.clear();
    _redo.clear();
    _gesture.reset();
    _stroke.branches.clear();
    _selected.reset();
    _dragging = _freehand = false;
    changed();
    _objectPreview.clear();
    updateSelection();
    _status->clear();
  }

  std::optional<glm::vec3> RoadEditor::terrainPoint(QPoint const& screen) const
  {
    auto hits = _view.intersect_result(true, screen);
    for (auto const& hit : hits)
      if (auto const* terrain = std::get_if<selected_chunk_type>(&hit.second))
        return terrain->position;
    return {};
  }

  std::optional<QPointF> RoadEditor::project(glm::vec3 point) const
  {
    glm::vec4 const p = _view.viewProjection() * glm::vec4(point, 1.f);
    if (p.w <= 0.f)
      return {};
    return QPointF((p.x / p.w + 1.f) * .5f * _view.width(),
                  (1.f - p.y / p.w) * .5f * _view.height());
  }

  std::optional<RoadEditor::Node> RoadEditor::nearestNode(QPoint const& screen) const
  {
    std::optional<Node> result;
    double best = 14.;
    for (std::size_t i = 0; i < _stroke.branches.size(); ++i)
      for (std::size_t j = 0; j < _stroke.branches[i].vertices.size(); ++j)
        if (auto p = project(_stroke.branches[i].vertices[j].position))
        {
          double const distance = QLineF(*p, screen).length();
          if (distance < best)
          {
            best = distance;
            result = Node{i, j};
          }
        }
    return result;
  }

  std::optional<RoadEditor::Node> RoadEditor::insertNode(QPoint const& screen)
  {
    if (auto node = nearestNode(screen))
      return node;
    std::optional<Node> result;
    auto const hit = terrainPoint(screen);
    if (!hit)
      return {};
    float best = 14.f;
    Road::Vertex inserted{};
    std::vector<std::size_t> incoming;
    for (std::size_t i = 0; i < _stroke.branches.size(); ++i)
    {
      auto const sampled = guide(i, &incoming);
      auto const& points = sampled.vertices;
      for (std::size_t j = 1; j < points.size(); ++j)
      {
        // A straight line between screen projections can drift off the guide
        // over hills. Match the horizontal road, then test the ground point.
        auto const a = points[j - 1].position, b = points[j].position;
        float const t = Road::project(Road::horizontal(*hit), Road::horizontal(a), Road::horizontal(b));
        auto const p = _view.getWorld()->get_ground_height(glm::mix(a, b, t));
        auto const projected = project(p);
        if (!projected) continue;
        auto const distance = QLineF(*projected, screen).length();
        if (distance < best)
        {
          best = static_cast<float>(distance);
          result = Node{i, incoming[j]};
          inserted.position = p;
          auto const& nodes = _stroke.branches[i].vertices;
          auto width = [this](Road::Vertex const& p) { return p.width ? p.width : float(_width->value()); };
          inserted.width = nodes[incoming[j]-1].width || nodes[incoming[j] % nodes.size()].width
                         ? std::lerp(width(points[j-1]), width(points[j]), float(t)) : 0.f;
        }
      }
    }
    if (result)
    {
      auto& points = _stroke.branches[result->branch].vertices;
      if (points.size() >= 1024) return {};
      auto const next = result->point % points.size();
      for (auto neighbor : {result->point - 1, next})
        if (roadDistance(points[neighbor].position, inserted.position) < .01f)
          return Node{result->branch, neighbor};
      points.insert(points.begin() + result->point, inserted);
    }
    return result;
  }

  void RoadEditor::press(MousePressParameters const& params)
  {
    if (params.button != Qt::LeftButton)
      return;
    if (_pickObjects->isChecked())
    {
      auto results = _view.intersect_result(false, params.mouse_position, true);
      if (!results.empty())
        if (auto hit = std::get_if<selected_object_type>(&results.front().second))
        {
          auto const uid = (*hit)->uid;
          auto const it = std::find(_objectUids.begin(), _objectUids.end(), uid);
          if (it == _objectUids.end())
            _objectUids.push_back(uid);
          else
            _objectUids.erase(it);
          _pickedCount->setText(QObject::tr("%1 source objects").arg(_objectUids.size()));
        }
      return;
    }
    if (unfinished() && (params.mod_shift_down || params.mod_alt_down || nearestNode(params.mouse_position)))
    {
      _status->setText(QObject::tr("Click terrain to extend the branch or press Esc to cancel it."));
      return;
    }
    auto before = snapshot();
    if (params.mod_shift_down || params.mod_alt_down)
    {
      if (params.mod_shift_down && _selected && _stroke.branches[_selected->branch].vertices.size() < 2)
        return;
      auto anchor = insertNode(params.mouse_position);
      if (!anchor)
        return;
      if (params.mod_shift_down)
      {
        _stroke.branches.push_back({{_stroke.branches[anchor->branch].vertices[anchor->point]}});
        _selected = Node{_stroke.branches.size() - 1, 0};
      }
      else
        _selected = anchor;
      if (params.mod_shift_down || before.branches[anchor->branch].vertices.size()
                              != _stroke.branches[anchor->branch].vertices.size())
        checkpoint(std::move(before));
    }
    else if (auto node = nearestNode(params.mouse_position))
    {
      _selected = node;
      _gesture = std::move(before);
      _dragging = true;
    }
    else if (auto position = terrainPoint(params.mouse_position))
    {
      if (params.mod_ctrl_down)
      {
        auto hits = _view.intersect_result(false, params.mouse_position, true);
        if (!hits.empty() && std::holds_alternative<selected_object_type>(hits.front().second))
        {
          auto const hit = _view.intersect_ray(params.mouse_position).position(hits.front().first);
          if (roadDistance(hit, *position) < 30.f)
            *position = _view.getWorld()->get_ground_height(hit);
        }
      }
      if (!_selected)
      {
        _stroke.branches.emplace_back();
        _selected = Node{_stroke.branches.size() - 1, 0};
      }
      auto& vertices = _stroke.branches[_selected->branch].vertices;
      if (vertices.size() >= 1024)
        return;
      _freehandStart = vertices.empty() ? 0 : vertices.size() - 1;
      vertices.push_back({*position});
      _selected->point = vertices.size() - 1;
      _freehand = _inputMode->currentIndex() == 1;
      if (_freehand) _gesture = std::move(before);
      else checkpoint(std::move(before));
    }
    changed();
    updateSelection();
  }

  void RoadEditor::move(MouseMoveParameters const& params)
  {
    if (!_guides->isChecked() && !_draft.chunks.empty() && !params.left_mouse)
    {
      _hover = nearestNode(params.mouse_position);
      _view.update();
    }
    if (!params.left_mouse || !_selected || (!_dragging && !_freehand))
      return;
    auto position = terrainPoint(params.mouse_position);
    if (!position)
      return;
    auto& points = _stroke.branches[_selected->branch].vertices;
    if (_dragging)
    {
      auto const source = points[_selected->point].position;
      for (auto& branch : _stroke.branches)
        for (auto& point : branch.vertices)
          if (roadDistance(source, point.position) < .01f)
            point.position = *position;
    }
    else if (points.size() < 1024 && roadDistance(points.back().position, *position) >= .4f)
    {
      points.push_back({*position});
      _selected->point = points.size() - 1;
    }
    changed();
  }

  void RoadEditor::release(MouseReleaseParameters const& params)
  {
    if (params.button != Qt::LeftButton)
      return;
    if (!_gesture || !_selected) return;
    if (_freehand)
    {
      auto& points = _stroke.branches[_selected->branch].vertices;
      Road::Branch freehand;
      freehand.vertices.assign(points.begin() + _freehandStart, points.end());
      Road::simplify(freehand, static_cast<float>(_tolerance->value()));
      points.erase(points.begin() + _freehandStart, points.end());
      points.insert(points.end(), freehand.vertices.begin(), freehand.vertices.end());
      _selected->point = points.size() - 1;
    }
    auto const node = *_selected;
    if (_freehand || _gesture->branches[node.branch].vertices[node.point].position
                  != _stroke.branches[node.branch].vertices[node.point].position)
      checkpoint(std::move(*_gesture));
    _gesture.reset();
    _dragging = _freehand = false;
    changed();
    updateSelection();
  }

  void RoadEditor::updateSelection()
  {
    _lineInfo->setText(QObject::tr("Start with two points on terrain."));
    _cancelBranch->setVisible(unfinished());
    QSignalBlocker const block(_nodeWidth);
    QSignalBlocker const blockLoop(_loop);
    _loop->setChecked(false);
    _loop->setEnabled(false);
    _corner->setEnabled(false);
    _corner->setText(QObject::tr("Round"));
    _nodeWidth->setEnabled(_selected.has_value());
    if (_selected)
    {
      auto& branch = _stroke.branches[_selected->branch];
      auto const& vertices = branch.vertices;
      if (vertices.size() < 3) branch.closed = false;
      _loop->setEnabled(vertices.size() >= 3);
      _loop->setChecked(branch.closed);
      auto const index = _selected->point;
      _corner->setEnabled(branch.closed || (index > 0 && index + 1 < vertices.size()));
      auto const reach = vertices[index].rounding;
      if ((reach < 0.f ? _round->value() : reach) > 0 && _corner->isEnabled())
        _corner->setText(QObject::tr("Sharpen"));
      auto const curve = guide(_selected->branch);
      float length = 0.f;
      for (std::size_t i = 1; i < curve.vertices.size(); ++i)
        length += roadDistance(curve.vertices[i-1].position, curve.vertices[i].position);
      auto const label = vertices.size() == 1 ? QObject::tr("Branch %1 · add a second node")
                                              : QObject::tr("Branch %1 · %2 nodes · %3 yd");
      auto text = label.arg(_selected->branch + 1);
      if (vertices.size() > 1) text = text.arg(vertices.size()).arg(length, 0, 'f', 1);
      _lineInfo->setText(text);
      _nodeWidth->setValue(vertices[_selected->point].width);
      _from->setValue(vertices.front().position.y);
      _to->setValue(vertices.back().position.y);
    }
  }

  void RoadEditor::setSelectedWidth(float width)
  {
    if (!_selected)
      return;
    checkpoint(snapshot());
    _stroke.branches[_selected->branch].vertices[_selected->point].width = width <= 0.f ? 0.f : std::max(.25f, width);
    changed();
  }

  void RoadEditor::straightenSelected()
  {
    if (!_selected)
      return;
    auto& vertices = _stroke.branches[_selected->branch].vertices;
    auto const index = _selected->point;
    if (index == 0 || index + 1 >= vertices.size())
      return;
    auto& point = vertices[index].position;
    for (auto const& branch : _stroke.branches)
      for (auto const& node : branch.vertices)
        if (&node.position != &point && roadDistance(point, node.position) < .01f)
        {
          _status->setText(QObject::tr("This node joins two branches."));
          return;
        }
    auto const a = vertices[index - 1].position;
    auto const b = vertices[index + 1].position;
    float const along = roadDistance(a, point);
    float const total = along + roadDistance(point, b);
    if (total < .01f || roadDistance(a, b) < .01f)
      return;
    checkpoint(snapshot());
    point = _view.getWorld()->get_ground_height(glm::mix(a, b, along / total));
    changed();
    updateSelection();
  }

  void RoadEditor::smoothSelected()
  {
    if (!_selected)
      return;
    auto& branch = _stroke.branches[_selected->branch];
    auto const position = branch.vertices[_selected->point].position;
    unsigned uses = 0;
    for (auto const& path : _stroke.branches)
      for (auto const& vertex : path.vertices)
        uses += roadDistance(vertex.position, position) < .01f;
    if (uses > 1)
    {
      _status->setText(QObject::tr("This node joins two branches."));
      return;
    }
    checkpoint(snapshot());
    auto& reach = branch.vertices[_selected->point].rounding;
    reach = (reach < 0.f ? _round->value() : reach) > 0 ? 0.f
          : _round->value() > 0 ? -1.f : float(_width->value());
    changed();
    updateSelection();
  }

  void RoadEditor::removeSelected()
  {
    if (!_selected)
      return;
    auto& points = _stroke.branches[_selected->branch].vertices;
    auto const position = points[_selected->point].position;
    for (std::size_t i = 0; i < _stroke.branches.size(); ++i)
      if (points.size() > 1 && i != _selected->branch)
        for (auto const& point : _stroke.branches[i].vertices)
          if (roadDistance(point.position, position) < .01f)
          {
            _status->setText(QObject::tr("This node joins two branches."));
            return;
          }
    checkpoint(snapshot());
    points.erase(points.begin() + _selected->point);
    if (points.empty())
    {
      _stroke.branches.erase(_stroke.branches.begin() + _selected->branch);
      _selected.reset();
      // Deleting an unfinished spur returns to the shared anchor.
      for (std::size_t i = 0; i < _stroke.branches.size() && !_selected; ++i)
        for (std::size_t j = 0; j < _stroke.branches[i].vertices.size(); ++j)
          if (roadDistance(position, _stroke.branches[i].vertices[j].position) < .01f)
          {
            _selected = Node{i, j};
            break;
          }
    }
    else
      _selected->point = std::min(_selected->point, points.size() - 1);
    changed();
    updateSelection();
  }

  void RoadEditor::refreshMaterial(bool shoulder)
  {
    auto* button = shoulder ? _shoulderButton : _surfaceButton;
    auto const& material = shoulder ? _shoulder : _surface;
    auto title = shoulder ? QObject::tr("Shoulder") : QObject::tr("Surface");
    auto texture = (shoulder || material.texture) ? material.texture : Ui::selected_texture::get();
    if (!texture)
    {
      button->setIcon(QIcon());
      button->setText(shoulder ? QObject::tr("Shoulder · blend into terrain") : QObject::tr("Surface · choose texture"));
      button->setToolTip(button->text());
      return;
    }
    if (!material.texture)
      title = QObject::tr("Surface · current");
    auto const& key = (*texture)->file_key();
    auto path = key.hasFilepath() ? key.filepath() : key.stringRepr();
    auto name = QString::fromStdString(path).replace('\\', '/');
    button->setToolTip(name);
    button->setText(title + "\n" + button->fontMetrics().elidedText(name.section('/', -1), Qt::ElideMiddle, 156));
    try
    {
      button->setIcon(QIcon(*BLPRenderer::getInstance().render_blp_to_pixmap(path, 64, 64)));
    }
    catch (std::exception const& error)
    {
      button->setIcon(QIcon());
      button->setToolTip(name + "\n" + QString::fromUtf8(error.what()));
    }
  }

  void RoadEditor::chooseTexture(std::string const& filename)
  {
    assignMaterial(scoped_blp_texture_reference{filename, _view.getRenderContext()});
  }

  void RoadEditor::assignMaterial(scoped_blp_texture_reference texture)
  {
    if (_operation->currentIndex() != Paint)
    {
      _status->setText(QObject::tr("Choose Paint road to set materials."));
      return;
    }
    bool const shoulder = _shoulderButton->isChecked();
    auto& material = shoulder ? _shoulder : _surface;
    material.texture = std::move(texture);
    material.settings = Ui::selected_texture::sampleHeightMapping(*material.texture);
    if (_selected && !material.settings)
    {
      auto const position = _stroke.branches[_selected->branch].vertices[_selected->point].position;
      auto* tile = _view.getWorld()->mapIndex.getTile(TileIndex(position));
      if (tile && tile->finishedLoading() && !tile->loading_failed())
        for (unsigned z = 0; z < 16 && !material.settings; ++z)
          for (unsigned x = 0; x < 16 && !material.settings; ++x)
          {
            auto& set = *tile->getChunk(x, z)->texture_set;
            if (int layer = set.texture_id(*material.texture); layer >= 0)
              material.settings = set.effectiveHeightMappingData(layer);
          }
    }
    refreshMaterial(shoulder);
    changed();
  }

  void RoadEditor::apply(bool preview)
  {
    if (_operation->currentIndex() == Objects)
    {
      objects();
      return;
    }
    _refresh->stop();
    _previewDirty = true;
    if (!preview && unfinished())
    {
      _status->setText(QObject::tr("Finish the branch or cancel it with Esc before applying."));
      return;
    }
    auto stroke = _stroke;
    stroke.width = static_cast<float>(_width->value());
    stroke.leftShoulder = static_cast<float>(_left->value());
    stroke.rightShoulder = static_cast<float>(_right->value());
    stroke.opacity = static_cast<float>(_opacity->value() / 100.);
    stroke.grade = _operation->currentIndex() == Grade;
    if (!stroke.grade)
    {
      // A new branch starts as a single anchor. Keep the rest of the road
      // visible until it has a second point. Apply still validates every branch.
      if (preview)
        std::erase_if(stroke.branches, [](auto const& branch) { return branch.vertices.size() < 2; });
      stroke.cornerReach = float(_round->value());
      stroke.spray = {float(_spray->value() / 100.), float(_spread->value()), float(_patch->value()),
                      std::uint32_t(_seed->value())};
    }
    float gradeLength = 0.f;
    if (stroke.grade && !_selected)
    {
      _status->setText(QObject::tr("Select a branch to change its height."));
      return;
    }
    if (stroke.grade)
    {
      auto activeBranch = stroke.branches[_selected->branch];
      activeBranch.closed = false;
      for (auto& vertex : activeBranch.vertices) vertex.rounding = 0.f;
      stroke.branches = {std::move(activeBranch)};
      auto& nodes = stroke.branches.front().vertices;
      std::vector<float> distance(nodes.size(), 0.f);
      for (std::size_t i = 1; i < nodes.size(); ++i)
        distance[i] = gradeLength += roadDistance(nodes[i - 1].position, nodes[i].position);
      if (gradeLength > 0.f)
        for (std::size_t i = 0; i < nodes.size(); ++i)
          nodes[i].position.y = static_cast<float>(std::lerp(_from->value(), _to->value(), distance[i] / gradeLength));
    }
    auto surface = _surface.texture ? _surface.texture : Ui::selected_texture::get();
    stroke.surfaceSettings = _surface.texture ? _surface.settings
                           : surface ? Ui::selected_texture::sampleHeightMapping(*surface) : std::nullopt;
    stroke.shoulderSettings = _shoulder.settings;
    auto result = Road::edit(_view, stroke, surface && !stroke.grade ? &*surface : nullptr,
                             _shoulder.texture ? &*_shoulder.texture : nullptr, !preview,
                             !stroke.grade ? &_draft : nullptr);
    if (result.pending && !stroke.grade)
    {
      _status->setText(preview ? QObject::tr("Loading road materials…")
                               : QObject::tr("Loading road materials. Click Apply again when ready."));
      if (_live->isChecked()) _refresh->start(100);
      return;
    }
    _view.update();
    if (!result.ok)
    {
      _status->setText(QString::fromStdString(result.error));
      return;
    }
    if (result.changed)
      clear();
    auto summary = QObject::tr("%1 ADT, %2 chunks").arg(result.tiles.size()).arg(result.changedChunks);
    if (stroke.grade)
      summary += QObject::tr("\nMaximum raise %1, cut %2 yards").arg(result.maxRaise, 0, 'f', 2).arg(result.maxCut, 0, 'f', 2);
    if (gradeLength > 0.f)
      summary += QObject::tr("\nActive line grade %1%").arg((_to->value() - _from->value()) * 100. / gradeLength, 0, 'f', 1);
    if (!result.scaleConflicts.empty())
      summary += QObject::tr("\n%1 ADT with different UV scale. Use Compare ADT Settings to match the sample.")
        .arg(result.scaleConflicts.size());
    _status->setText(preview && !stroke.grade ? QObject::tr("Preview · %1").arg(summary) : summary);
  }

  void RoadEditor::objects()
  {
    if (!_selected || _stroke.branches[_selected->branch].vertices.size() < 2)
    {
      _status->setText(QObject::tr("Draw a line with at least two points."));
      return;
    }
    QDialog dialog(&_view);
    dialog.setWindowTitle(QObject::tr("Objects along line"));
    dialog.setObjectName("rowDialog");
    dialog.setMinimumWidth(365);
    QFormLayout fields(&dialog);
    QComboBox mode(&dialog);
    mode.addItems({QObject::tr("Move selected objects"), QObject::tr("Copy selected object")});
    mode.setObjectName("rowMode");
    auto const sourceCount = _objectUids.empty() ? _view.getWorld()->get_selected_model_count() : _objectUids.size();
    mode.setCurrentIndex(sourceCount == 1 ? 1 : 0);
    fields.addRow(QObject::tr("Operation"), &mode);
    QComboBox spacing(&dialog);
    spacing.setObjectName("rowSpacingMode");
    spacing.addItems({QObject::tr("Manual step"), QObject::tr("Fit model bounds")});
    fields.addRow(QObject::tr("Spacing"), &spacing);
    auto* gap = roadNumber(&dialog, 0, 500, 0);
    gap->setObjectName("rowGap");
    gap->setToolTip(QObject::tr("Distance between projected model edges. Only complete sections are placed."));
    auto* step = roadNumber(&dialog, .25, 500, 8);
    auto* side = roadNumber(&dialog, -100, 100, 0);
    auto* height = roadNumber(&dialog, -100, 100, 0);
    auto* yaw = roadNumber(&dialog, -360, 360, 0);
    QCheckBox orient(&dialog), snap(&dialog);
    orient.setChecked(true);
    snap.setChecked(true);
    step->setObjectName("rowStep");
    yaw->setObjectName("rowYaw");
    orient.setObjectName("rowOrient");
    snap.setObjectName("rowSnap");
    fields.addRow(QObject::tr("Step (yd)"), step);
    fields.addRow(QObject::tr("Edge gap (yd)"), gap);
    fields.addRow(QObject::tr("Side offset"), side);
    fields.addRow(QObject::tr("Height offset"), height);
    fields.addRow(QObject::tr("Yaw offset"), yaw);
    fields.addRow(QObject::tr("Follow line direction"), &orient);
    fields.addRow(QObject::tr("Snap to ground"), &snap);
    QLabel feedback(&dialog);
    feedback.setWordWrap(true);
    feedback.setTextFormat(Qt::PlainText);
    feedback.setObjectName("rowFeedback");
    feedback.setMinimumHeight(4 * feedback.fontMetrics().lineSpacing());
    fields.addRow(&feedback);
    QDialogButtonBox buttons(QDialogButtonBox::Apply | QDialogButtonBox::Cancel, &dialog);
    auto* preview = buttons.addButton(QObject::tr("Preview"), QDialogButtonBox::ActionRole);
    fields.addRow(&buttons);
    preview->setObjectName("rowPreview");
    auto* applyButton = buttons.button(QDialogButtonBox::Apply);
    applyButton->setObjectName("rowApply");
    QJsonArray confirmed;
    auto fit = [&] { return mode.currentIndex() == 1 && spacing.currentIndex() == 1; };
    auto invalidate = [&] {
      confirmed = {};
      _objectPreview.clear();
      _view.update();
      auto visible = [&](QWidget* field, bool show) {
        field->setVisible(show);
        fields.labelForField(field)->setVisible(show);
      };
      visible(&spacing, mode.currentIndex() == 1);
      visible(step, mode.currentIndex() == 1 && !fit());
      visible(gap, fit());
      yaw->setEnabled(orient.isChecked());
      applyButton->setEnabled(!fit());
      feedback.setText(fit() ? QObject::tr("Preview to check the gap and possible overlaps at bends.")
                             : mode.currentIndex() == 1 ? QObject::tr("Copy one source at a fixed step between pivots.")
                                                        : QObject::tr("Distribute selected objects evenly between the endpoints."));
    };
    QObject::connect(&mode, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, invalidate);
    QObject::connect(&spacing, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, invalidate);
    for (auto* field : {gap, step, side, height, yaw})
      QObject::connect(field, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, invalidate);
    QObject::connect(&orient, &QCheckBox::toggled, &dialog, invalidate);
    QObject::connect(&snap, &QCheckBox::toggled, &dialog, invalidate);
    invalidate();
    auto operation = [&, this](bool dryRun) {
      QJsonArray positions;
      for (auto const& node : _stroke.branches[_selected->branch].vertices)
        positions.append(QJsonArray{node.position.x, node.position.y, node.position.z});
      QJsonObject arguments{{"positions", positions}, {"mode", mode.currentIndex() == 0 ? "move" : "copy"},
                            {"side_offset", side->value()}, {"height_offset", height->value()},
                            {"yaw_offset", yaw->value()}, {"orient", orient.isChecked()}, {"snap", snap.isChecked()}, {"preview", dryRun}};
      if (fit()) arguments["edge_gap"] = gap->value();
      else if (mode.currentIndex() == 1) arguments["step"] = step->value();
      if (!dryRun && !confirmed.isEmpty()) arguments["expected_placements"] = confirmed;
      if (!_objectUids.empty())
      {
        QJsonArray uids;
        for (auto uid : _objectUids)
          uids.append(double(uid));
        arguments["uids"] = uids;
      }
      _view.makeCurrent();
      OpenGL::context::scoped_setter const glContext(::gl, _view.context());
      try
      {
        auto const result = Mapping::objectRow(_view, arguments);
        auto message = QObject::tr("%1 objects").arg(result["count"].toInt());
        if (fit())
          message += QObject::tr(" · edge gap %1 yd on straight runs").arg(gap->value(), 0, 'f', 2);
        else
          message += QObject::tr(" · step %1 yd").arg(result["step"].toDouble(), 0, 'f', 2);
        if (int pairs = result["overlap_count"].toInt())
          message += QObject::tr("\nPossible overlaps in %1 pairs. Check red outlines.").arg(pairs);
        feedback.setText(message);
        _objectPreview.clear();
        if (dryRun)
        {
          confirmed = result["placements"].toArray();
          applyButton->setEnabled(!confirmed.isEmpty());
          for (auto const& entry : confirmed)
          {
            auto const item = entry.toObject();
            auto const p = item["position"].toArray();
            glm::vec3 center(p[0].toDouble(), p[1].toDouble(), p[2].toDouble());
            glm::vec4 const color = item["overlap"].toBool() ? glm::vec4(1.f, .16f, .12f, 1.f)
                                                               : glm::vec4(.38f, .88f, 1.f, 1.f);
            std::vector<glm::vec3> outline;
            for (auto const& corner : item["footprint"].toArray())
            {
              auto const point = corner.toArray();
              outline.emplace_back(point[0].toDouble(), center.y + .3f, point[1].toDouble());
            }
            outline.push_back(outline.front());
            _objectPreview.emplace_back(std::move(outline), color);
            _objectPreview.emplace_back(std::vector{center, center + glm::vec3(0.f, 2.f, 0.f)}, color);
          }
        }
        _view.update();
        if (!dryRun)
          dialog.accept();
      }
      catch (std::exception const& error)
      {
        invalidate();
        feedback.setText(QString::fromUtf8(error.what()));
      }
    };
    QObject::connect(preview, &QPushButton::clicked, &dialog, [&] { operation(true); });
    QObject::connect(buttons.button(QDialogButtonBox::Apply), &QPushButton::clicked, &dialog, [&] { operation(false); });
    QObject::connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.exec();
    _objectPreview.clear();
    _view.update();
  }

  void RoadEditor::rebuildPreview()
  {
    _previewDirty = false;
    _previewLines.clear();
    auto ground = [this](glm::vec3 point) {
      point.y = _view.getWorld()->get_ground_height(point).y + .12f;
      return point;
    };
    constexpr glm::vec4 axis(1.f, .82f, .3f, 1.f), pavement(.9f, .9f, .9f, 1.f), shoulder(.45f, .88f, .64f, 1.f);
    auto width = [this](Road::Vertex const& point) { return point.width > 0.f ? point.width : static_cast<float>(_width->value()); };
    for (std::size_t k = 0; k < _stroke.branches.size(); ++k)
    {
      std::array<std::vector<glm::vec3>, 5> outlines;
      auto const curve = guide(k);
      auto const& vertices = curve.vertices;
      if (vertices.size() < 2) continue;
      auto const last = vertices.size() - 1;
      bool const closed = _operation->currentIndex() == Paint && _stroke.branches[k].closed;
      auto normal = [&](std::size_t i, std::size_t j) {
        auto const d = vertices[j].position - vertices[i].position;
        return glm::vec3(d.z, 0.f, -d.x) / std::max(.01f, glm::length(glm::vec2(d.x, d.z)));
      };
      // Join adjacent offsets at one bounded miter, including the loop seam.
      auto crossSection = [&](std::size_t i) {
        auto const a = i ? normal(i-1, i) : closed ? normal(last-1, last) : normal(0, 1);
        auto const b = i < last ? normal(i, i+1) : closed ? normal(0, 1) : a;
        auto const side = (a + b) / std::max(.5f, 1.f + glm::dot(a, b));
        auto const p = vertices[i].position;
        float const r = .5f * width(vertices[i]);
        return std::array<glm::vec3,5>{p, p + side*r, p - side*r,
                      p + side*(r + float(_left->value())), p - side*(r + float(_right->value()))};
      };
      auto prev = crossSection(0);
      for (std::size_t i = 1; i <= last; ++i)
      {
        auto const next = crossSection(i);
        auto const steps = std::clamp(int(std::ceil(roadDistance(prev[0], next[0]) / 2.f)), 1, 64);
        auto const count = _draft.chunks.empty() && _operation->currentIndex() != Objects ? outlines.size() : 1u;
        for (std::size_t line = 0; line < count; ++line)
          for (int j = i == 1 ? 0 : 1; j <= steps; ++j)
            outlines[line].push_back(ground(glm::mix(prev[line], next[line], float(j) / steps)));
        prev = next;
      }
      for (std::size_t i = 0; i < outlines.size(); ++i)
        if (outlines[i].size() > 1)
          _previewLines.emplace_back(std::move(outlines[i]), i == 0 ? axis : i < 3 ? pavement : shoulder);
    }
  }

  void RoadEditor::render()
  {
    if (!enabled())
      return;
    auto const mvp = _view.viewProjection();
    for (auto const& [line, color] : _objectPreview)
      _line.draw(mvp, line, color, false);
    bool const show = _guides->isChecked() || _dragging || _freehand || unfinished()
                   || _draft.chunks.empty();
    if (!show && !_hover) return;
    if (show)
    {
      if (_previewDirty) rebuildPreview();
      for (auto const& [line, color] : _previewLines)
        _line.draw(mvp, line, color, false);
    }
    for (std::size_t i = 0; i < _stroke.branches.size(); ++i)
      for (std::size_t j = 0; j < _stroke.branches[i].vertices.size(); ++j)
      {
        if (!show && (_hover->branch != i || _hover->point != j)) continue;
        auto const p = _stroke.branches[i].vertices[j].position + glm::vec3(0.f, .24f, 0.f);
        auto const selected = _selected && i == _selected->branch && j == _selected->point;
        float const s = selected ? 1.1f : .65f;
        _line.draw(mvp, {p + glm::vec3(s, 0, 0), p + glm::vec3(0, 0, s), p - glm::vec3(s, 0, 0),
                        p - glm::vec3(0, 0, s), p + glm::vec3(s, 0, 0)},
                   selected ? glm::vec4(1.f, .53f, .18f, 1.f) : glm::vec4(1.f, .8f, .3f, 1.f), false);
      }
  }

  void RoadEditor::unload()
  {
    _refresh->stop();
    if (!_draft.chunks.empty()) _draft.clear(_view);
    _previewDirty = true;
    _line.unload();
  }
}
