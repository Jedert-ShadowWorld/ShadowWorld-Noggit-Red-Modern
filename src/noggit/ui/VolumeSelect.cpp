// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "VolumeSelect.hpp"
#include "VolumeRegion.hpp"

#include <noggit/ActionManager.hpp>
#include <noggit/MapView.h>
#include <noggit/SceneObject.hpp>
#include <noggit/TileIndex.hpp>
#include <noggit/World.h>

#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QVBoxLayout>
#include <numbers>

namespace Noggit::Ui
{
  VolumeSelect::VolumeSelect(MapView& view, QWidget* parent)
    : QWidget(parent), _view(view)
  {
    _delay.setSingleShot(true);
    _delay.setInterval(90);
    connect(&_delay, &QTimer::timeout, this, [this] { recount(); });
    connect(NOGGIT_ACTION_MGR, &ActionManager::currentActionChanged, this, [this](unsigned) {
      _origins.reset();
      if (isVisible() && _center && !_pick->isChecked()) preview();
    });
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    auto section = [this, layout](QString const& title)
    {
      auto* group = new QGroupBox(title, this);
      layout->addWidget(group);
      auto* form = new QFormLayout(group);
      form->setContentsMargins(7, 5, 7, 6);
      form->setVerticalSpacing(5);
      form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
      return form;
    };
    auto button = [this](char const* id, QString const& title)
    {
      auto* b = new QPushButton(title, this);
      b->setObjectName(id);
      return b;
    };
    auto* start = section(tr("1. Set the floor level"));
    auto* intro = new QLabel(tr("Pick a point on the floor or use the last selected object's position."), this);
    intro->setWordWrap(true);
    intro->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    start->addRow(intro);
    auto* fromSelection = button("volumeFromSelection", tr("Use selected"));
    fromSelection->setToolTip(tr("Center on the last selected object's origin."));
    _pick = button("volumePick", tr("Pick on map"));
    _pick->setToolTip(tr("Click the visible floor, terrain or object surface. Press Esc to cancel."));
    _pick->setCheckable(true);
    auto* anchor = new QHBoxLayout;
    anchor->addWidget(_pick);
    anchor->addWidget(fromSelection);
    start->addRow(anchor);
    _selection = new QLabel(this);
    _selection->setObjectName("volumeSelection");
    _selection->setWordWrap(true);
    _selection->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    start->addRow(_selection);

    auto* form = section(tr("2. Limit the search area"));
    auto field = [this, form](char const* id, QString const& title, double value, double minimum)
    {
      auto* box = new QDoubleSpinBox(this);
      box->setObjectName(id);
      box->setRange(minimum, VolumeOrigins::maxRadius);
      box->setSingleStep(.5);
      box->setValue(value);
      box->setKeyboardTracking(false);
      form->addRow(title, box);
      connect(box, qOverload<double>(&QDoubleSpinBox::valueChanged), this, &VolumeSelect::preview);
      return box;
    };
    _radius = field("volumeRadius", tr("Radius (yd)"), 12., .1);
    _radius->setToolTip(tr("Horizontal distance from the center to the cyan outline."));
    _below = field("volumeBelow", tr("Below floor (yd)"), .5, 0.);
    _below->setToolTip(tr("Include objects whose origins sit slightly below the floor."));
    _above = field("volumeAbove", tr("Above floor (yd)"), 3., 0.);
    _above->setToolTip(tr("Keep the top of the cyan outline below the next floor."));

    _m2 = new QCheckBox(tr("Props (M2)"), this);
    _m2->setObjectName("volumeM2");
    _m2->setChecked(true);
    _wmo = new QCheckBox(tr("Buildings (WMO)"), this);
    _wmo->setObjectName("volumeWmo");
    auto* filters = new QHBoxLayout;
    filters->addWidget(_m2);
    filters->addWidget(_wmo);
    form->addRow(filters);
    auto* results = section(tr("3. Select matching objects"));
    _status = new QLabel(this);
    _status->setObjectName("volumeStatus");
    _status->setWordWrap(true);
    _status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _status->setMinimumHeight(fontMetrics().lineSpacing() * 2);
    _status->setToolTip(tr("Counts loaded object origins inside the cylinder. Group members outside the area are excluded."));
    results->addRow(_status);
    _replace = button("volumeReplace", tr("Select only"));
    _replace->setToolTip(tr("Replace the current selection with the matching objects."));
    _add = button("volumeAdd", tr("Add to selection"));
    _add->setToolTip(tr("Add matching objects to the current selection."));
    auto* actions = new QHBoxLayout;
    actions->addWidget(_replace);
    actions->addWidget(_add);
    results->addRow(actions);
    _clear = button("volumeClear", tr("Clear search area"));
    _clear->setToolTip(tr("Hide the outline and keep the current selection."));
    results->addRow(_clear);

    connect(_m2, &QCheckBox::toggled, this, &VolumeSelect::preview);
    connect(_wmo, &QCheckBox::toggled, this, &VolumeSelect::preview);
    connect(_clear, &QPushButton::clicked, this, &VolumeSelect::reset);
    connect(&_view, &MapView::selectionUpdated, this, [this]
    {
      if (isVisible()) updateSelection();
    });
    connect(_replace, &QPushButton::clicked, this, [this] { apply(false); });
    connect(_add, &QPushButton::clicked, this, [this] { apply(true); });
    connect(fromSelection, &QPushButton::clicked, this, [this]
    {
      reset();
      auto const objects = _view.getWorld()->get_selected_objects();
      if (objects.empty())
      {
        _status->setText(tr("Select an object first or pick a surface."));
        return;
      }
      _center = objects.back()->pos;
      preview();
    });
    connect(_pick, &QPushButton::toggled, this, [this](bool on)
    {
      _pressed = false;
      _pick->setText(on ? tr("Cancel pick") : tr("Pick on map"));
      if (on) _view.installEventFilter(this);
      else _view.removeEventFilter(this);
      preview();
    });
    preview();
  }

  void VolumeSelect::updateSelection()
  {
    auto& world = *_view.getWorld();
    auto last = world.get_last_selected_model();
    _selection->setText(last ? tr("Selected %1 · Last #%2").arg(world.get_selected_model_count())
                                .arg(std::get<selected_object_type>(*last)->uid)
                             : tr("No objects selected"));
  }

  void VolumeSelect::showEvent(QShowEvent* event)
  {
    QWidget::showEvent(event);
    updateSelection();
    preview();
  }

  void VolumeSelect::cancelPick()
  {
    _pick->setChecked(false);
  }

  bool VolumeSelect::eventFilter(QObject* object, QEvent* event)
  {
    if (object != &_view || !_pick->isChecked() || !isVisible()) return false;
    if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape)
    {
      cancelPick();
      return true;
    }
    if (event->type() != QEvent::MouseButtonPress && event->type() != QEvent::MouseButtonRelease)
      return false;
    auto* mouse = static_cast<QMouseEvent*>(event);
    if (mouse->button() != Qt::LeftButton) return false;
    if (event->type() == QEvent::MouseButtonPress)
    {
      _pressed = true;
      return true;
    }
    if (!_pressed) return false;
    _pressed = false;
    auto const hits = _view.intersect_result(false, mouse->pos(), true);
    if (!hits.empty() && std::isfinite(hits.front().first) && hits.front().first >= 0.f)
    {
      // Take the point on the visible floor, even if it is inside a WMO.
      _origins.reset();
      _center = _view.intersect_ray(mouse->pos()).position(hits.front().first);
      _pick->setChecked(false);
    }
    else
      _status->setText(tr("No surface here. Try again or press Esc."));
    return true;
  }

  void VolumeSelect::reset()
  {
    _origins.reset();
    _center.reset();
    if (_pick->isChecked()) _pick->setChecked(false);
    else preview();
  }

  void VolumeSelect::hideEvent(QHideEvent* event)
  {
    cancelPick();
    _delay.stop();
    _origins.reset();
    QWidget::hideEvent(event);
  }

  void VolumeSelect::preview()
  {
    _delay.stop();
    _matches.clear();
    _outline.clear();
    _replace->setEnabled(false);
    _add->setEnabled(false);
    _clear->setEnabled(_center.has_value() || _pick->isChecked());
    _view.update();
    if (_pick->isChecked() || !_center)
    {
      _status->setText(_pick->isChecked() ? tr("Click a floor or terrain. Esc cancels.")
                                         : tr("Set the center to preview the search area."));
      return;
    }
    buildOutline();
    if (!_m2->isChecked() && !_wmo->isChecked())
    {
      _status->setText(tr("Enable M2 or WMO to find objects."));
      return;
    }
    // Draw the new outline immediately. A click before the timer fires
    // performs a fresh search synchronously, never using the old results.
    _status->setText(tr("Counting objects…"));
    _replace->setEnabled(true);
    _add->setEnabled(true);
    _delay.start();
  }

  void VolumeSelect::recount(bool force)
  {
    _delay.stop();
    if (!_center || _pick->isChecked()) return;
    VolumeRegion const region{*_center, float(_radius->value()), float(_below->value()),
                               float(_above->value()), _m2->isChecked(), _wmo->isChecked()};
    auto& world = *_view.getWorld();
    if (force || !_origins || _age.hasExpired(1000))
    {
      _origins.emplace(*_center);
      auto& storage = world.getModelInstanceStorage();
      auto collect = [this](SceneObject const& object) {
        _origins->add(object.pos, object.uid, object.which() == eWMO);
      };
      storage.for_each_m2_instance(collect);
      storage.for_each_wmo_instance(collect);
      _age.start();
    }
    _matches = _origins->matches(region, [&](int x, int z) {
      return world.mapIndex.tileLoaded(TileIndex(x, z));
    });
    auto count = _matches.size() == 1 ? tr("1 object found") : tr("%1 objects found").arg(_matches.size());
    _status->setText(count + tr("\nHeight %1 to %2 yd")
        .arg(region.center.y - region.below, 0, 'f', 2).arg(region.center.y + region.above, 0, 'f', 2));
    _replace->setEnabled(!_matches.empty());
    _add->setEnabled(!_matches.empty());
  }

  void VolumeSelect::apply(bool append)
  {
    if (NOGGIT_CUR_ACTION || !_center || _pick->isChecked()) return;
    bool const pending = _delay.isActive();
    auto const expected = _matches;
    recount(true);
    if (!pending && _matches != expected)
    {
      _status->setText(tr("Area changed. %1 matches. Review and retry.").arg(_matches.size()));
      return;
    }
    if (_matches.empty()) return;
    auto& world = *_view.getWorld();
    std::vector<selection_type> selection;
    for (auto uid : _matches)
    {
      auto entry = world.get_model(uid);
      if (!entry)
      {
        _origins.reset();
        preview();
        return;
      }
      selection.push_back(*entry);
    }
    if (!append || !world.get_selected_model_count()) world.reset_selection();
    // Keep existing groups intact without implicitly selecting other floors.
    for (auto const& entry : selection) world.add_to_selection(entry, true, false);
    world.update_selection_pivot();
    updateSelection();
    _status->setText(tr("%1 matched · %2 selected").arg(_matches.size()).arg(world.get_selected_model_count()));
    _view.update();
  }

  void VolumeSelect::buildOutline()
  {
    constexpr int steps = 64;
    glm::vec3 const low = *_center - glm::vec3(0.f, _below->value(), 0.f);
    glm::vec3 const high = *_center + glm::vec3(0.f, _above->value(), 0.f);
    _outline.resize(2);
    for (int i = 0; i <= steps; ++i)
    {
      float const angle = 2.f * std::numbers::pi_v<float> * i / steps;
      auto const offset = float(_radius->value()) * glm::vec3(std::cos(angle), 0.f, std::sin(angle));
      _outline[0].push_back(low + offset);
      _outline[1].push_back(high + offset);
      if (i < steps && i % (steps / 4) == 0)
        _outline.push_back({low + offset, high + offset});
    }
    _outline.push_back({low, high});
  }

  void VolumeSelect::render()
  {
    if (_outline.empty() || !isVisible()) return;
    auto const matrix = _view.viewProjection();
    for (auto const& path : _outline)
      _line.draw(matrix, path, {.2f, .9f, 1.f, 1.f}, false);
  }

  void VolumeSelect::unload()
  {
    reset();
    _line.unload();
  }
}
