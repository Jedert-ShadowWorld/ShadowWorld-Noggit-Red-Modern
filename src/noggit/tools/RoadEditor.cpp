// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "RoadEditor.hpp"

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

#include <QCheckBox>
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
#include <QShortcut>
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

  RoadEditor::RoadEditor(MapView& view, QWidget& panel) : _view(view)
  {
    auto* toggle = new QCheckBox(QObject::tr("Road / Line"), &panel);
    _enable = toggle;
    auto* contents = new QGroupBox(&panel);
    auto* fields = new QFormLayout(contents);
    if (auto* layout = qobject_cast<QVBoxLayout*>(panel.layout()))
    {
      layout->insertWidget(0, toggle);
      layout->insertWidget(1, contents);
    }
    else
    {
      panel.layout()->addWidget(toggle);
      panel.layout()->addWidget(contents);
    }
    contents->hide();
    _inputMode = new QComboBox(contents);
    _inputMode->addItems({QObject::tr("Nodes"), QObject::tr("Freehand")});
    fields->addRow(QObject::tr("Input"), _inputMode);
    auto* help = new QLabel(QObject::tr("Click or drag nodes. Alt+click inserts a node, Shift+click creates a branch, and Ctrl+click projects an object hit to the ground."), contents);
    help->setWordWrap(true);
    fields->addRow(help);

    _width = roadNumber(contents, .25, 160, 6);
    _left = roadNumber(contents, 0, 80, 1.5);
    _right = roadNumber(contents, 0, 80, 1.5);
    _opacity = roadNumber(contents, 1, 100, 100);
    _opacity->setSingleStep(5);
    _nodeWidth = roadNumber(contents, 0, 160, 0);
    _nodeWidth->setSpecialValueText(QObject::tr("Default"));
    _tolerance = roadNumber(contents, .1, 20, .6);
    fields->addRow(QObject::tr("Width (yards)"), _width);
    fields->addRow(QObject::tr("Left shoulder"), _left);
    fields->addRow(QObject::tr("Right shoulder"), _right);
    fields->addRow(QObject::tr("Opacity (%)"), _opacity);
    fields->addRow(QObject::tr("Selected node width"), _nodeWidth);
    fields->addRow(QObject::tr("Freehand tolerance"), _tolerance);

    auto addButton = [&](QString const& name, auto action) {
      auto* button = new QPushButton(name, contents);
      fields->addRow(button);
      QObject::connect(button, &QPushButton::clicked, contents, action);
    };
    auto* surfaceName = new QLabel(QObject::tr("Current texture"), contents);
    auto* shoulderName = new QLabel(QObject::tr("Blend into existing terrain"), contents);
    surfaceName->setWordWrap(true);
    shoulderName->setWordWrap(true);
    addButton(QObject::tr("Use selected texture as surface"), [this, surfaceName] { grabMaterial(_surface, *surfaceName); });
    fields->addRow(surfaceName);
    addButton(QObject::tr("Use selected texture as shoulder"), [this, shoulderName] { grabMaterial(_shoulder, *shoulderName); });
    fields->addRow(shoulderName);
    addButton(QObject::tr("Clear shoulder material"), [this, shoulderName] {
      _shoulder = {};
      shoulderName->setText(QObject::tr("Blend into existing terrain"));
    });

    auto* editing = new QHBoxLayout;
    for (auto const& [label, action] : std::initializer_list<std::pair<QString, void (RoadEditor::*)()>>{
         {QObject::tr("Straighten"), &RoadEditor::simplifySelected}, {QObject::tr("Smooth"), &RoadEditor::smoothSelected},
         {QObject::tr("Delete node"), &RoadEditor::removeSelected}})
    {
      auto* button = new QPushButton(label, contents);
      editing->addWidget(button);
      QObject::connect(button, &QPushButton::clicked, contents, [this, action] { (this->*action)(); });
    }
    fields->addRow(editing);

    _grade = new QCheckBox(QObject::tr("Height profile"), contents);
    _from = roadNumber(contents, -10000, 10000, 0);
    _to = roadNumber(contents, -10000, 10000, 0);
    auto* profile = new QWidget(contents);
    auto* profileFields = new QFormLayout(profile);
    profileFields->setContentsMargins(0, 0, 0, 0);
    profileFields->addRow(QObject::tr("Start height"), _from);
    profileFields->addRow(QObject::tr("End height"), _to);
    fields->addRow(_grade);
    fields->addRow(profile);
    profile->hide();
    QObject::connect(_grade, &QCheckBox::toggled, contents, [this, profile](bool grading) {
      profile->setVisible(grading);
      updateSelection();
    });

    auto* buttons = new QHBoxLayout;
    auto* preview = new QPushButton(QObject::tr("Preview"), contents);
    auto* apply = new QPushButton(QObject::tr("Apply"), contents);
    auto* clearButton = new QPushButton(QObject::tr("Clear"), contents);
    buttons->addWidget(preview);
    buttons->addWidget(apply);
    buttons->addWidget(clearButton);
    fields->addRow(buttons);
    _pickObjects = new QCheckBox(QObject::tr("Pick source objects"), contents);
    _pickedCount = new QLabel(QObject::tr("0 source objects"), contents);
    fields->addRow(_pickObjects);
    fields->addRow(_pickedCount);
    addButton(QObject::tr("Objects along active line…"), [this] { objects(); });
    _status = new QLabel(contents);
    _status->setWordWrap(true);
    fields->addRow(_status);
    _applyKey = new QShortcut(QKeySequence(Qt::Key_Return), &view);
    _cancelKey = new QShortcut(QKeySequence(Qt::Key_Escape), &view);
    for (auto* key : {_applyKey, _cancelKey})
    {
      key->setContext(Qt::WidgetShortcut);
      key->setEnabled(false);
    }
    QObject::connect(_applyKey, &QShortcut::activated, contents, [this] { this->apply(false); });
    QObject::connect(_cancelKey, &QShortcut::activated, contents, [this] { clear(); });
    QObject::connect(preview, &QPushButton::clicked, contents, [this] { this->apply(true); });
    QObject::connect(apply, &QPushButton::clicked, contents, [this] { this->apply(false); });
    QObject::connect(clearButton, &QPushButton::clicked, contents, [this] { clear(); });
    QObject::connect(toggle, &QCheckBox::toggled, contents, [this, contents](bool checked) {
      contents->setVisible(checked);
      _applyKey->setEnabled(enabled());
      _cancelKey->setEnabled(enabled());
      _view.update();
    });
    for (auto* spin : {_width, _left, _right})
      QObject::connect(spin, qOverload<double>(&QDoubleSpinBox::valueChanged), contents, [this] { _previewDirty = true; });
    QObject::connect(_nodeWidth, qOverload<double>(&QDoubleSpinBox::valueChanged), contents,
                     [this](double width) { setSelectedWidth(static_cast<float>(width)); });
    toggle->setVisible(Road::available());
    updateSelection();
  }

  bool RoadEditor::enabled() const { return _active && _enable->isChecked(); }

  void RoadEditor::setActive(bool active)
  {
    _active = active;
    _applyKey->setEnabled(enabled());
    _cancelKey->setEnabled(enabled());
    _dragging = _freehand = false;
  }

  void RoadEditor::clear()
  {
    _stroke.branches.clear();
    _selected.reset();
    _dragging = _freehand = false;
    _previewDirty = true;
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
    double best = 11.;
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
    float best = 14.f;
    float fraction = 0.f;
    for (std::size_t i = 0; i < _stroke.branches.size(); ++i)
    {
      auto const& points = _stroke.branches[i].vertices;
      for (std::size_t j = 1; j < points.size(); ++j)
      {
        auto a = project(points[j - 1].position), b = project(points[j].position);
        if (!a || !b)
          continue;
        auto const d = *b - *a;
        double const squaredLength = QPointF::dotProduct(d, d);
        if (squaredLength < 1.)
          continue;
        auto const t = std::clamp(QPointF::dotProduct(QPointF(screen) - *a, d) / squaredLength, 0., 1.);
        auto const distance = QLineF(*a + t * d, screen).length();
        if (distance < best)
        {
          best = static_cast<float>(distance);
          result = Node{i, j};
          fraction = static_cast<float>(t);
        }
      }
    }
    if (result)
    {
      auto& points = _stroke.branches[result->branch].vertices;
      auto const before = points[result->point - 1], after = points[result->point];
      Road::Vertex inserted{glm::mix(before.position, after.position, fraction)};
      inserted.position.y = _view.getWorld()->get_ground_height(inserted.position).y;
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
    if (params.mod_shift_down || params.mod_alt_down)
    {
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
    }
    else if (auto node = nearestNode(params.mouse_position))
    {
      _selected = node;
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
    }
    _previewDirty = true;
    updateSelection();
  }

  void RoadEditor::move(MouseMoveParameters const& params)
  {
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
    _previewDirty = true;
  }

  void RoadEditor::release(MouseReleaseParameters const& params)
  {
    if (params.button != Qt::LeftButton)
      return;
    if (_freehand && _selected)
    {
      auto& points = _stroke.branches[_selected->branch].vertices;
      Road::Branch freehand;
      freehand.vertices.assign(points.begin() + _freehandStart, points.end());
      Road::simplify(freehand, static_cast<float>(_tolerance->value()));
      points.erase(points.begin() + _freehandStart, points.end());
      points.insert(points.end(), freehand.vertices.begin(), freehand.vertices.end());
      _selected->point = points.size() - 1;
    }
    _dragging = _freehand = false;
    _previewDirty = true;
    updateSelection();
  }

  void RoadEditor::updateSelection()
  {
    QSignalBlocker const block(_nodeWidth);
    _nodeWidth->setEnabled(_selected.has_value());
    if (_selected)
    {
      auto const& vertices = _stroke.branches[_selected->branch].vertices;
      _nodeWidth->setValue(vertices[_selected->point].width);
      _from->setValue(vertices.front().position.y);
      _to->setValue(vertices.back().position.y);
    }
  }

  void RoadEditor::setSelectedWidth(float width)
  {
    if (!_selected)
      return;
    _stroke.branches[_selected->branch].vertices[_selected->point].width = width <= 0.f ? 0.f : std::max(.25f, width);
    _previewDirty = true;
  }

  void RoadEditor::simplifySelected()
  {
    if (!_selected)
      return;
    auto& vertices = _stroke.branches[_selected->branch].vertices;
    auto const index = _selected->point;
    if (index == 0 || index + 1 >= vertices.size())
      return;
    removeSelected();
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
    if (uses == 1)
      Road::smoothCorner(branch, _selected->point, static_cast<float>(_width->value()), static_cast<float>(_width->value()));
    _previewDirty = true;
    updateSelection();
  }

  void RoadEditor::removeSelected()
  {
    if (!_selected)
      return;
    auto& points = _stroke.branches[_selected->branch].vertices;
    auto const position = points[_selected->point].position;
    for (std::size_t i = 0; i < _stroke.branches.size(); ++i)
      if (i != _selected->branch)
        for (auto const& point : _stroke.branches[i].vertices)
          if (roadDistance(point.position, position) < .01f)
          {
            _status->setText(QObject::tr("This node joins two branches."));
            return;
          }
    points.erase(points.begin() + _selected->point);
    if (points.empty())
    {
      _stroke.branches.erase(_stroke.branches.begin() + _selected->branch);
      _selected.reset();
    }
    else
      _selected->point = std::min(_selected->point, points.size() - 1);
    _previewDirty = true;
    updateSelection();
  }

  void RoadEditor::grabMaterial(Material& material, QLabel& label)
  {
    material.texture = Ui::selected_texture::get();
    material.settings.reset();
    if (!material.texture)
      return;
    material.settings = Ui::selected_texture::sampleHeightMapping(*material.texture);
    auto const& key = (*material.texture)->file_key();
    auto name = QString::fromStdString(key.hasFilepath() ? key.filepath() : key.stringRepr());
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
    label.setText(name.section('/', -1));
  }

  void RoadEditor::apply(bool preview)
  {
    auto stroke = _stroke;
    stroke.width = static_cast<float>(_width->value());
    stroke.leftShoulder = static_cast<float>(_left->value());
    stroke.rightShoulder = static_cast<float>(_right->value());
    stroke.opacity = static_cast<float>(_opacity->value() / 100.);
    stroke.grade = _grade->isChecked();
    float gradeLength = 0.f;
    if (stroke.grade && _selected)
    {
      auto activeBranch = stroke.branches[_selected->branch];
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
                             _shoulder.texture ? &*_shoulder.texture : nullptr, !preview);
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
    _status->setText(summary);
  }

  void RoadEditor::objects()
  {
    if (!_selected || _stroke.branches[_selected->branch].vertices.size() < 2)
    {
      _status->setText(QObject::tr("Draw a line with at least two points."));
      return;
    }
    QDialog dialog(&_view);
    dialog.setWindowTitle(QObject::tr("Objects along Line"));
    QFormLayout fields(&dialog);
    QComboBox mode(&dialog);
    mode.addItems({QObject::tr("Move selected objects"), QObject::tr("Copy selected object")});
    fields.addRow(QObject::tr("Operation"), &mode);
    auto* step = roadNumber(&dialog, .25, 500, 8);
    auto* side = roadNumber(&dialog, -100, 100, 0);
    auto* height = roadNumber(&dialog, -100, 100, 0);
    auto* yaw = roadNumber(&dialog, -360, 360, 0);
    QCheckBox orient(&dialog), snap(&dialog);
    orient.setChecked(true);
    snap.setChecked(true);
    fields.addRow(QObject::tr("Spacing"), step);
    fields.addRow(QObject::tr("Side offset"), side);
    fields.addRow(QObject::tr("Height offset"), height);
    fields.addRow(QObject::tr("Yaw offset"), yaw);
    fields.addRow(QObject::tr("Follow line direction"), &orient);
    fields.addRow(QObject::tr("Snap to ground"), &snap);
    QLabel feedback(&dialog);
    feedback.setWordWrap(true);
    fields.addRow(&feedback);
    QDialogButtonBox buttons(QDialogButtonBox::Apply | QDialogButtonBox::Cancel, &dialog);
    auto* preview = buttons.addButton(QObject::tr("Preview"), QDialogButtonBox::ActionRole);
    fields.addRow(&buttons);
    auto operation = [&, this](bool dryRun) {
      QJsonArray positions;
      for (auto const& node : _stroke.branches[_selected->branch].vertices)
        positions.append(QJsonArray{node.position.x, node.position.y, node.position.z});
      QJsonObject arguments{{"positions", positions}, {"mode", mode.currentIndex() == 0 ? "move" : "copy"},
                            {"step", step->value()}, {"side_offset", side->value()}, {"height_offset", height->value()},
                            {"yaw_offset", yaw->value()}, {"orient", orient.isChecked()}, {"snap", snap.isChecked()}, {"preview", dryRun}};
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
        feedback.setText(QObject::tr("%1 objects, spacing %2 yards").arg(result.value("count").toInt())
                         .arg(result.value("step").toDouble(), 0, 'f', 2));
        _objectPreview.clear();
        if (dryRun)
          for (auto const* key : {"first", "last"})
          {
            auto const p = result.value(key).toArray();
            if (p.size() == 3)
              _objectPreview.emplace_back(p[0].toDouble(), p[1].toDouble(), p[2].toDouble());
          }
        _view.update();
        if (!dryRun)
          dialog.accept();
      }
      catch (std::exception const& error)
      {
        feedback.setText(QString::fromUtf8(error.what()));
      }
    };
    QObject::connect(preview, &QPushButton::clicked, &dialog, [&] { operation(true); });
    QObject::connect(buttons.button(QDialogButtonBox::Apply), &QPushButton::clicked, &dialog, [&] { operation(false); });
    QObject::connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.exec();
    _objectPreview.clear();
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
    for (auto const& branch : _stroke.branches)
    {
      std::array<std::vector<glm::vec3>, 5> outlines;
      auto const& vertices = branch.vertices;
      for (std::size_t i = 1; i < vertices.size(); ++i)
      {
        auto const& a = vertices[i - 1];
        auto const& b = vertices[i];
        auto const d = b.position - a.position;
        float const length = glm::length(glm::vec2(d.x, d.z));
        if (length < .01f)
          continue;
        glm::vec3 const left(d.z / length, 0.f, -d.x / length);
        int const steps = std::clamp(static_cast<int>(std::ceil(length / 2.f)), 1, 8);
        for (int j = 0; j <= steps; ++j)
        {
          float t = static_cast<float>(j) / steps;
          auto const p = glm::mix(a.position, b.position, t);
          float const radius = .5f * std::lerp(width(a), width(b), t);
          outlines[0].push_back(ground(p));
          outlines[1].push_back(ground(p + left * radius));
          outlines[2].push_back(ground(p - left * radius));
          outlines[3].push_back(ground(p + left * (radius + static_cast<float>(_left->value()))));
          outlines[4].push_back(ground(p - left * (radius + static_cast<float>(_right->value()))));
        }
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
    if (_previewDirty)
      rebuildPreview();
    auto const mvp = _view.viewProjection();
    for (auto const& [line, color] : _previewLines)
      _line.draw(mvp, line, color, false);
    for (auto const& point : _objectPreview)
      _line.draw(mvp, {point, point + glm::vec3(0.f, 4.f, 0.f)}, {0.38f, 0.88f, 1.f, 1.f}, false);
    for (std::size_t i = 0; i < _stroke.branches.size(); ++i)
      for (std::size_t j = 0; j < _stroke.branches[i].vertices.size(); ++j)
      {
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
    _line.unload();
  }
}
