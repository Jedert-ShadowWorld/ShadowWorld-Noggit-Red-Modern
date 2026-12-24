// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "ScatterBrush.hpp"
#include <noggit/rendering/ScatterPreview.hpp>

#include <noggit/ActionManager.hpp>
#include <noggit/ui/ModelSourceButton.hpp>
#include <noggit/MapHeaders.h>
#include <noggit/MapView.h>
#include <noggit/Selection.h>
#include <noggit/TileIndex.hpp>
#include <noggit/World.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/trigonometric.hpp>
#include <noggit/mapping/MappingObjectOps.hpp>
#include <noggit/ui/tools/AssetBrowser/Ui/AssetBrowser.hpp>

#include <QCheckBox>
#include <QColor>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFormLayout>
#include <QIcon>
#include <QMimeData>
#include <QPixmap>
#include <QGroupBox>
#include <QJsonArray>
#include <QLabel>
#include <QListWidget>
#include <QOpenGLContext>
#include <QPushButton>
#include <QTimer>
#include <QSettings>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace Noggit
{
  namespace
  {
    QColor slotColor(int slot)
    {
      return QColor::fromHsv((166 + slot * 137) % 360, 165, 255);
    }

    QDoubleSpinBox* decimal(QWidget* parent, char const* id, double low, double high, double value, double step)
    {
      auto* field = new QDoubleSpinBox(parent);
      field->setObjectName(id);
      field->setRange(low, high);
      field->setValue(value);
      field->setSingleStep(step);
      field->setKeyboardTracking(false);
      return field;
    }
  }

  ScatterBrush::ScatterBrush(MapView& view, Ui::object_editor& editor, QWidget* parent)
    : QWidget(parent), _view(view)
  {
    setAcceptDrops(true);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    auto section = [this, layout](QString const& name)
    {
      auto* group = new QGroupBox(name, this);
      group->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
      layout->addWidget(group);
      auto* form = new QFormLayout(group);
      form->setContentsMargins(7, 5, 7, 6);
      form->setVerticalSpacing(4);
      form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
      return form;
    };

    auto* models = section(tr("M2 palette"));
    auto* buttons = new QHBoxLayout;
    auto* browse = new QPushButton(tr("Browse…"), this);
    browse->setObjectName("scatterBrowse");
    buttons->addWidget(browse);
    _from = new Ui::ModelSourceButton(view,editor,this,true,[this](auto const& value) {
      _sampling = false;
      selectSource(value.file.toStdString());
      addSource();
    },[this] {
      _sampling = true;
      _status->setText(tr("Click an M2 on the map to add it. Ctrl+click works too."));
    });
    _from->setObjectName("scatterFrom");
    buttons->addWidget(_from);
    auto* remove = new QPushButton(tr("Remove"), this);
    remove->setObjectName("scatterRemoveModel");
    remove->setEnabled(false);
    buttons->addWidget(remove);
    models->addRow(buttons);
    _add = new QPushButton(this);
    _add->setObjectName("scatterAddModel");
    _add->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    models->addRow(_add);
    _palette = new QListWidget(this);
    _palette->setObjectName("scatterPalette");
    _palette->setFixedHeight(fontMetrics().lineSpacing() * 5 + 6);
    _palette->setTextElideMode(Qt::ElideMiddle);
    _palette->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    models->addRow(_palette);
    selectSource({});
    connect(browse, &QPushButton::clicked, this, [this]
    {
      _view.getAssetBrowserWidget()->set_browse_mode(Ui::Tools::AssetBrowser::asset_browse_mode::world);
      _view.getAssetBrowser()->show();
      _view.getAssetBrowser()->raise();
    });
    connect(_add, &QPushButton::clicked, this, &ScatterBrush::addSource);
    connect(_palette, &QListWidget::currentRowChanged, this, [remove](int row) { remove->setEnabled(row >= 0); });
    connect(remove, &QPushButton::clicked, this, [this]
    {
      delete _palette->takeItem(_palette->currentRow());
      paletteChanged();
    });

    auto* brush = section(tr("Distribution"));
    _radius = decimal(this, "scatterRadius", 1, 256, 12, 1);
    _count = new QSpinBox(this);
    _count->setObjectName("scatterCount");
    _count->setRange(1, 128);
    _count->setValue(12);
    _spacing = decimal(this, "scatterSpacing", 0, 256, 3, .25);
    _spacing->setToolTip(tr("Minimum distance between placement points, including loaded models from this palette."));
    _slope = decimal(this, "scatterSlope", 0, 90, 35, 5);
    _sink = decimal(this, "scatterSink", -1000, 1000, -.1, .05);
    brush->addRow(tr("Radius (yd)"), _radius);
    brush->addRow(tr("Objects"), _count);
    brush->addRow(tr("Min gap (yd)"), _spacing);
    brush->addRow(tr("Max slope (°)"), _slope);
    brush->addRow(tr("Height offset"), _sink);
    auto* variation = section(tr("Variation"));
    _minScale = decimal(this, "scatterScaleMin", .01, 63.99, .85, .05);
    _maxScale = decimal(this, "scatterScaleMax", .01, 63.99, 1.15, .05);
    variation->addRow(tr("Min scale"), _minScale);
    variation->addRow(tr("Max scale"), _maxScale);
    _yaw = new QCheckBox(tr("Random rotation"), this);
    _yaw->setObjectName("scatterYaw");
    _yaw->setChecked(true);
    variation->addRow(_yaw);
    auto* random = new QHBoxLayout;
    _seed = new QSpinBox(this);
    _seed->setObjectName("scatterSeed");
    _seed->setRange(0, 99999999);
    _seed->setValue(1);
    random->addWidget(_seed);
    auto* reroll = new QPushButton(tr("Reshuffle"), this);
    reroll->setObjectName("scatterReroll");
    random->addWidget(reroll);
    variation->addRow(tr("Seed"), random);
    connect(reroll, &QPushButton::clicked, this, [this]
    {
      _seed->setValue(_seed->value() == _seed->maximum() ? 0 : _seed->value() + 1);
    });

    auto* display = new QHBoxLayout;
    _models = new QCheckBox(tr("Preview"), this);
    _models->setObjectName("scatterModels");
    _models->setChecked(true);
    _models->setToolTip(tr("Show translucent M2 geometry in palette colors. Turn off and keep Guides on to show flags instead."));
    _guides = new QCheckBox(tr("Guides"), this);
    _guides->setObjectName("scatterGuides");
    _guides->setChecked(true);
    _guides->setToolTip(tr("Show the brush edge and flags for models without a preview."));
    display->addWidget(_models);
    display->addWidget(_guides);
    layout->addLayout(display);
    connect(_guides, &QCheckBox::toggled, this, [this] {
      _rings.clear();
      if (_guides->isChecked() && _center) buildRing(_dragging ? 40 : 96);
      _view.update();
    });
    connect(_models, &QCheckBox::toggled, this, [this] { _view.update(); });

    auto* actions = new QHBoxLayout;
    _apply = new QPushButton(tr("Apply"), this);
    _apply->setObjectName("scatterApply");
    _cancel = new QPushButton(tr("Cancel"), this);
    _cancel->setObjectName("scatterCancel");
    _apply->setToolTip(tr("Place the checked objects (Enter). Undo the group with Ctrl+Z."));
    _cancel->setToolTip(tr("Discard the zone and its position history. Keep the palette and settings."));
    actions->addWidget(_apply);
    actions->addWidget(_cancel);
    layout->addLayout(actions);
    _status = new QLabel(this);
    _status->setObjectName("scatterStatus");
    _status->setWordWrap(true);
    _status->setTextFormat(Qt::PlainText);
    _status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _status->setMinimumHeight(fontMetrics().lineSpacing() * 4);
    layout->addWidget(_status);
    layout->addStretch();
    connect(_apply, &QPushButton::clicked, this, &ScatterBrush::apply);
    connect(_cancel, &QPushButton::clicked, this, &ScatterBrush::cancel);

    _refresh = new QTimer(this);
    _refresh->setSingleShot(true);
    connect(_refresh, &QTimer::timeout, this, [this] {
      preview();
      rememberPosition();
    });
    // Never persist map positions, cached placements or model paths across projects.
    auto* settings = _view.settings();
    auto key = [](QWidget* field) { return QStringLiteral("map_view/scatter/") + field->objectName(); };
    for (auto* field : {_radius, _spacing, _slope, _sink, _minScale, _maxScale})
    {
      auto name = key(field);
      field->setValue(settings->value(name, field->value()).toDouble());
      connect(field, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
              [settings, name](double value) { settings->setValue(name, value); });
    }
    for (auto* field : {_count, _seed})
    {
      auto name = key(field);
      field->setKeyboardTracking(false);
      field->setValue(settings->value(name, field->value()).toInt());
      connect(field, qOverload<int>(&QSpinBox::valueChanged), this,
              [settings, name](int value) { settings->setValue(name, value); });
    }
    for (auto* field : {_yaw, _models, _guides})
    {
      auto name = key(field);
      field->setChecked(settings->value(name, field->isChecked()).toBool());
      connect(field, &QCheckBox::toggled, this,
              [settings, name](bool value) { settings->setValue(name, value); });
    }
    for (auto* field : {_radius, _spacing, _slope, _sink, _minScale, _maxScale})
      connect(field, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &ScatterBrush::invalidatePreview);
    for (auto* field : {_count, _seed})
      connect(field, qOverload<int>(&QSpinBox::valueChanged), this, &ScatterBrush::invalidatePreview);
    connect(_yaw, &QCheckBox::toggled, this, &ScatterBrush::invalidatePreview);
    cancel();
  }

  ScatterBrush::~ScatterBrush() = default;

  void ScatterBrush::dragEnterEvent(QDragEnterEvent* event)
  {
    auto const* mime = event->mimeData();
    if (!mime->hasUrls() && mime->text().trimmed().endsWith(".m2", Qt::CaseInsensitive))
      event->acceptProposedAction();
  }

  void ScatterBrush::dropEvent(QDropEvent* event)
  {
    selectSource(event->mimeData()->text().trimmed().toStdString());
    addSource();
    event->acceptProposedAction();
  }

  void ScatterBrush::selectSource(std::string const& path)
  {
    _source = QString::fromStdString(path).replace('\\', '/');
    bool const valid = _source.endsWith(".m2", Qt::CaseInsensitive);
    _add->setEnabled(valid);
    _add->setToolTip(_source);
    _add->setText(valid ? tr("Add %1").arg(fontMetrics().elidedText(_source.section('/', -1), Qt::ElideMiddle, 155))
                        : tr("Choose an M2 in the browser"));
  }

  void ScatterBrush::addSource()
  {
    if (!_source.endsWith(".m2", Qt::CaseInsensitive)) return;
    for (int i = 0; i < _palette->count(); ++i)
    {
      if (_palette->item(i)->data(Qt::UserRole).toString().compare(_source, Qt::CaseInsensitive) == 0)
      {
        _palette->setCurrentRow(i);
        return;
      }
    }
    if (_palette->count() >= Mapping::Scatter::maxAssets)
    {
      _status->setText(tr("Palette full. Remove one of the 32 models first."));
      return;
    }
    auto* item = new QListWidgetItem(_source.section('/', -1), _palette);
    item->setData(Qt::UserRole, _source);
    item->setToolTip(_source);
    _palette->setCurrentItem(item);
    paletteChanged();
  }

  void ScatterBrush::paletteChanged()
  {
    for (int i = 0; i < _palette->count(); ++i)
    {
      QPixmap swatch(12, 12);
      swatch.fill(slotColor(i));
      _palette->item(i)->setIcon(QIcon(swatch));
    }
    invalidatePreview();
  }

  void ScatterBrush::invalidatePreview()
  {
    _dragging = false;
    _pendingScreen.reset();
    _refresh->stop();
    if (_ghosts) _ghosts->clear();
    _commit = {};
    _markers.clear();
    _rings.clear();
    _apply->setEnabled(false);
    _apply->setText(tr("Apply"));
    if (!_palette->count())
    {
      _center.reset();
      _accepted.reset();
      _undo.clear();
      _redo.clear();
    }
    _cancel->setEnabled(_center.has_value());
    if (_center)
    {
      _status->setText(tr("Updating preview…"));
      if (_active) _refresh->start(150);
    }
    else
      _status->setText(_palette->count() ? tr("Click or drag on terrain to preview. Release to check placement, then Apply.")
                                         : tr("Add or drag M2 files from the browser. Click terrain to preview."));
    _view.update();
  }

  void ScatterBrush::cancel()
  {
    _sampling = _sampleOnRelease = false;
    _center.reset();
    _accepted.reset();
    _dragStart.reset();
    _undo.clear();
    _redo.clear();
    invalidatePreview();
  }

  void ScatterBrush::setActive(bool active)
  {
    if (_active == active) return;
    _active = active;
    _sampling = false;
    stopDrag();
    // Discard the cached plan, not the zone. Objects or terrain may have
    // changed while another tool was using the map.
    invalidatePreview();
  }

  void ScatterBrush::rememberPosition()
  {
    if (_commit.isEmpty() || !_center || _accepted == _center) return;
    if (_undo.size() >= 128) _undo.erase(_undo.begin());
    _undo.push_back(_accepted);
    _redo.clear();
    _accepted = _center;
  }

  void ScatterBrush::restorePosition(std::optional<glm::vec3> position)
  {
    _center = position;
    invalidatePreview();
  }

  bool ScatterBrush::draftKey(int key, Qt::KeyboardModifiers mods)
  {
    if (!_active) return false;
    mods &= ~Qt::KeypadModifier;
    if (key == Qt::Key_Z && (mods == Qt::ControlModifier || mods == (Qt::ControlModifier | Qt::ShiftModifier)))
    {
      if (_dragging) { stopDrag(); return true; }
      bool const redo = mods.testFlag(Qt::ShiftModifier);
      auto& from = redo ? _redo : _undo;
      auto& to = redo ? _undo : _redo;
      if (_center != _accepted)
      {
        restorePosition(_accepted);
        return true;
      }
      if (from.empty()) return _center.has_value() || !_redo.empty();
      to.push_back(_accepted);
      _accepted = from.back();
      from.pop_back();
      restorePosition(_accepted);
      return true;
    }
    if (mods != Qt::NoModifier) return false;
    if (key == Qt::Key_Escape && (_sampling || _sampleOnRelease || _dragging))
    {
      _sampling = _sampleOnRelease = false;
      if (_dragging) stopDrag();
      else invalidatePreview();
      return true;
    }
    if (key == Qt::Key_Escape || key == Qt::Key_Delete)
    {
      cancel();
      return true;
    }
    if (key == Qt::Key_Return || key == Qt::Key_Enter)
    {
      if (_apply->isEnabled()) apply();
      return true;
    }
    return false;
  }

  float ScatterBrush::cursorRadius() const
  {
    return _center ? 0.f : static_cast<float>(_radius->value());
  }

  std::optional<glm::vec3> ScatterBrush::terrainPoint(QPoint const& screen) const
  {
    if (!_view.rect().contains(screen)) return std::nullopt;
    auto const hits = _view.intersect_result(true, screen);
    if (!hits.empty())
      if (auto const* hit = std::get_if<selected_chunk_type>(&hits.front().second))
        return hit->position;
    return std::nullopt;
  }

  bool ScatterBrush::useSelection() { return _from->useSelection(); }

  void ScatterBrush::pasteSource() { _from->paste(); }

  void ScatterBrush::beginDrag(QPoint const& screen, bool sample)
  {
    if (sample || _sampling)
    {
      _sampling = false;
      _sampleOnRelease = true;
      return;
    }
    if (!_palette->count())
    {
      _view.getAssetBrowser()->show();
      _view.getAssetBrowser()->raise();
      return;
    }
    _refresh->stop();
    _dragStart = _accepted;
    auto const hit = terrainPoint(screen);
    if (hit && _commit.isEmpty())
    {
      // Seed the first drag once. Subsequent drags reuse the existing GPU data.
      _center = *hit;
      preview();
      if (!_center) return;
      if (!_commit.isEmpty() && !_dragStart) _dragStart = _center;
    }
    else if (hit)
      moveOverlay(*hit);
    _dragging = true;
    _pendingScreen.reset();
    _cancel->setEnabled(true);
    _apply->setEnabled(false);
    _status->setText(tr("Moving preview. Release to check terrain, slope and spacing."));
    _view.update();
  }

  void ScatterBrush::dragTo(QPoint const& screen)
  {
    if (!_dragging) return;
    // Mouse events can arrive much faster than frames. Only cast the latest ray.
    _pendingScreen = screen;
    _view.update();
  }

  void ScatterBrush::moveOverlay(glm::vec3 const& position)
  {
    if (_center && *_center == position && (!_rings.empty() || !_guides->isChecked())) return;
    _center = position;
    buildRing(40);
  }

  void ScatterBrush::endDrag(QPoint const& screen)
  {
    if (_sampleOnRelease)
    {
      _sampleOnRelease = false;
      if (!_from->sample(screen)) _status->setText(tr("Pick a visible M2 with a model path."));
      return;
    }
    if (!_dragging) return;
    _dragging = false;
    _pendingScreen.reset();
    // Always use the actual release event, even when the last move hasn't drawn.
    auto const hit = terrainPoint(screen);
    if (!hit)
    {
      restorePosition(_dragStart);
      _status->setText(_center ? tr("Outside terrain. Rechecking the last valid zone…")
                              : tr("Click loaded terrain to preview."));
      return;
    }
    moveOverlay(*hit);
    if (!_commit.isEmpty() && _previewOrigin == *hit)
    {
      _apply->setEnabled(true);
      _status->setText(_readyMessage);
      rememberPosition();
    }
    else
    {
      _status->setText(tr("Checking placement…"));
      // Coalesce rapid drops. Keep drawing the shifted preview until replaced.
      _refresh->start(60);
    }
    _view.update();
  }

  void ScatterBrush::stopDrag()
  {
    _sampleOnRelease = false;
    if (_dragging) restorePosition(_dragStart);
  }

  QJsonObject ScatterBrush::command(QJsonObject const& args)
  {
    if (NOGGIT_CUR_ACTION || !_view.context() || !_view.context()->isValid())
      throw std::runtime_error("Map is busy. Click terrain to preview again.");
    _view.makeCurrent();
    OpenGL::context::scoped_setter const scope(::gl, _view.context());
    return Mapping::objectOpsCommand(_view, "scatter_models", args);
  }

  void ScatterBrush::preview()
  {
    if (!_active || !_center || _dragging) return;
    if (_minScale->value() > _maxScale->value())
    {
      _status->setText(tr("Min scale must not exceed max scale."));
      return;
    }
    QJsonArray assets;
    for (int i = 0; i < _palette->count(); ++i)
      assets.append(_palette->item(i)->data(Qt::UserRole).toString());
    QJsonObject request{
      {"preview", true}, {"assets", assets}, {"center", QJsonArray{_center->x, _center->z}},
      {"count", _count->value()}, {"radius", _radius->value()}, {"seed", _seed->value()},
      {"min_spacing", _spacing->value()}, {"max_slope_degrees", _slope->value()},
      {"sink_offset", _sink->value()}, {"random_yaw", _yaw->isChecked()},
      {"scale_range", QJsonArray{_minScale->value(), _maxScale->value()}}
    };
    try
    {
      auto result = command(request);
      auto placements = result.value("placements").toArray();
      if (_ghosts && _commit.value("expected_placements").toArray() != placements)
        _ghosts->clear();
      _commit = {};
      _apply->setEnabled(false);
      _apply->setText(tr("Apply"));
      _previewOrigin = *_center;
      buildMarkers(placements);
      auto message = tr("%1 of %2 fit. Colors match the palette.").arg(placements.size()).arg(_count->value());
      if (placements.size() < _count->value())
      {
        auto const skipped = result.value("skipped").toObject();
        auto largest = skipped.constBegin();
        for (auto it = skipped.constBegin(); it != skipped.constEnd(); ++it)
          if (it.value().toInt() > largest.value().toInt()) largest = it;
        if (largest != skipped.constEnd())
          message += tr(" Main limit — %1.").arg(largest.key().replace('_', ' '));
      }
      _readyMessage = message;
      _status->setText(_readyMessage);
      if (!placements.isEmpty())
      {
        _commit = request;
        _commit["preview"] = false;
        _commit["expected_placements"] = placements;
        _apply->setText(tr("Apply %1").arg(placements.size()));
        _apply->setEnabled(true);
      }
    }
    catch (std::exception const& error)
    {
      _commit = {};
      _markers.clear();
      _apply->setEnabled(false);
      _apply->setText(tr("Apply"));
      _status->setText(QString::fromUtf8(error.what()) + tr(" Click terrain to retry."));
      _view.update();
    }
    _view.update();
  }

  void ScatterBrush::apply()
  {
    if (_dragging || _refresh->isActive() || _commit.isEmpty()) return;
    try
    {
      auto const result = command(_commit);
      auto& world = *_view.getWorld();
      auto const uids = result.value("placed_uids").toArray();
      if (!uids.isEmpty())
      {
        world.reset_selection();
        for (auto const& uid : uids)
          if (auto entry = world.get_model(static_cast<std::uint32_t>(uid.toDouble())))
            world.add_to_selection(*entry, true, false);
        world.update_selection_pivot();
      }
      cancel();
      _status->setText(tr("Placed %1 objects. Edit them in Objects or undo with Ctrl+Z.").arg(result.value("count").toInt()));
    }
    catch (std::exception const& error)
    {
      _commit = {};
      _markers.clear();
      _apply->setEnabled(false);
      _apply->setText(tr("Apply"));
      _status->setText(QString::fromUtf8(error.what()) + tr(" Click terrain to retry."));
      _view.update();
    }
  }

  void ScatterBrush::buildRing(int steps)
  {
    if (!_guides->isChecked()) return;
    auto const radius = static_cast<float>(_radius->value());
    std::size_t segment = 0;
    for (auto& ring : _rings) ring.clear();
    for (int i = 0; i <= steps; ++i)
    {
      auto const angle = i * 2.f * std::numbers::pi_v<float> / steps;
      auto const p = *_center + radius * glm::vec3(std::cos(angle), 0.f, std::sin(angle));
      if (p.x < 0.f || p.z < 0.f || p.x >= 64 * TILESIZE || p.z >= 64 * TILESIZE
          || !_view.getWorld()->mapIndex.tileLoaded(TileIndex(p)))
      {
        if (segment < _rings.size() && !_rings[segment].empty()) ++segment;
        continue;
      }
      if (segment == _rings.size()) _rings.emplace_back().reserve(steps + 1);
      _rings[segment].push_back(_view.getWorld()->get_ground_height(p) + glm::vec3(0.f, .2f, 0.f));
    }
  }

  void ScatterBrush::buildMarkers(QJsonArray const& placements)
  {
    _markers.clear();
    buildRing(std::clamp(int(_radius->value() * 3.), 48, 256));
    for (auto const& placement : placements)
    {
      auto const entry = placement.toObject();
      auto pos = entry.value("position").toArray();
      auto const point = glm::vec3(pos[0].toDouble(), pos[1].toDouble() - _sink->value() + .12, pos[2].toDouble());
      auto const scale = std::clamp(float(entry.value("scale").toDouble()), .3f, 5.f);
      auto const angle = glm::radians(float(entry.value("rotation").toArray().at(1).toDouble()));
      auto const tip = point + glm::vec3(0.f, 1.5f * scale, 0.f);
      auto const offset = glm::vec3(std::cos(angle), 0.f, std::sin(angle)) * (scale * .55f);
      auto const color = slotColor(entry.value("palette_index").toInt());
      _markers.push_back({{point, tip, tip + offset, tip - glm::vec3(0.f, scale * .4f, 0.f)},
                          glm::vec4(color.redF(), color.greenF(), color.blueF(), 1.f),
                          1u << entry.value("palette_index").toInt()});
    }
  }

  void ScatterBrush::render()
  {
    if (_pendingScreen)
    {
      if (auto hit = terrainPoint(*_pendingScreen))
        moveOverlay(*hit);
      _pendingScreen.reset();
    }
    if (!_center) return;
    auto const viewProjection = _view.viewProjection();
    for (auto const& ring : _rings)
      if (ring.size() > 1)
        _line.draw(viewProjection, ring, {1.f, .84f, .32f, 1.f}, false);
    if (_markers.empty()) return;
    // The disk follows terrain. Ghosts and fallback flags use one rigid offset
    // until the final placement pass resamples each individual footprint.
    auto const matrix = glm::translate(viewProjection, *_center - _previewOrigin);
    unsigned drawn = 0;
    if (_models->isChecked() && !_commit.isEmpty())
    {
      try
      {
        if (!_ghosts) _ghosts = std::make_unique<Rendering::ScatterPreview>();
        drawn = _ghosts->draw(_commit.value("expected_placements").toArray(), _view.getRenderContext(), matrix);
      }
      catch (std::exception const& error)
      {
        _ghosts.reset();
        _models->setChecked(false);
        _status->setText(tr("Showing flags. %1").arg(QString::fromUtf8(error.what())));
      }
    }
    if (!_guides->isChecked()) return;
    for (auto const& marker : _markers)
      if (!(drawn & marker.modelBit))
        _line.draw(matrix, marker.points, marker.color, false);
  }

  void ScatterBrush::unload()
  {
    stopDrag();
    _refresh->stop();
    _ghosts.reset();
    _line.unload();
  }
}
