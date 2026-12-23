// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "ObjectHints.hpp"
#include <noggit/tools/ObjectPath.hpp>
#include <noggit/ActionManager.hpp>
#include <noggit/MapView.h>
#include <noggit/SceneObject.hpp>
#include <noggit/World.h>
#include <noggit/ui/tools/ViewportGizmo/GroupTransform.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QListWidget>
#include <QPushButton>
#include <QTabBar>
#include <algorithm>
#include <cmath>

namespace Noggit::Ui
{
  ObjectHints::ObjectHints(MapView& view, QTabBar& pages, QWidget& scatter, ObjectPath& path, QComboBox& operation, QCheckBox& enabled)
    : QLabel(&view), _view(view), _pages(pages), _path(path), _operation(operation), _enabled(enabled)
    , _palette(scatter.findChild<QListWidget*>("scatterPalette"))
    , _apply(scatter.findChild<QPushButton*>("scatterApply"))
  {
    setObjectName("objectHints");
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setTextFormat(Qt::PlainText);
    setAlignment(Qt::AlignCenter);
    setStyleSheet("QLabel#objectHints { color: #eef5fc; background: rgba(24,30,39,220);"
                  "border: 1px solid rgba(152,185,217,96); border-radius: 5px; padding: 6px 12px; }");
    hide();
    connect(&_enabled, &QCheckBox::toggled, this, [this](bool on) { if (!on) hide(); });
    connect(NOGGIT_ACTION_MGR, &ActionManager::onActionBegin, this, [this](Action* action) {
      _start.reset();
      if (_view.get_editing_mode() != editing_mode::object || !_enabled.isChecked()
          || !(action->getFlags() & ActionFlags::eOBJECTS_TRANSFORMED)) return;
      if (auto* object = firstSelected())
        _start = Start{object->uid, object->pos, object->dir, object->scale};
    });
  }

  SceneObject const* ObjectHints::firstSelected() const
  {
    for (auto const& entry : _view.getWorld()->current_selection())
      if (auto object = std::get_if<selected_object_type>(&entry))
        return *object;
    return nullptr;
  }

  QString ObjectHints::transformText(SceneObject const& model) const
  {
    // Read the actual world transform. Euler components wrap at +/-180 and a
    // change of local axes can affect multiple components in a single turn.
    using Tools::ViewportGizmo::objectOrientation;
    auto delta = glm::mat3(objectOrientation(model.dir))
               * glm::transpose(glm::mat3(objectOrientation(_start->angles)));
    float const cosine = (delta[0][0] + delta[1][1] + delta[2][2] - 1.f) * .5f;
    float const angle = glm::degrees(std::acos(std::clamp(cosine, -1.f, 1.f)));
    return tr("First object   %1 yd   ·   %2°   ·   %3×")
      .arg(glm::distance(_start->position, model.pos), 0, 'f', 2)
      .arg(angle, 0, 'f', 1)
      .arg(_start->scale > 0 ? model.scale / _start->scale : 1.f, 0, 'f', 2);
  }

  QString ObjectHints::message(bool rotateAroundPivot)
  {
    if (_pages.currentIndex() == 1)
    {
      if (!_palette->count()) return tr("Scatter   ·   Ctrl+click an M2 or paste with Ctrl+V");
      if (_apply->isEnabled()) return tr("Scatter   ·   Drag to move   ·   Enter to %1   ·   Esc to cancel").arg(_apply->text());
      return tr("Scatter   ·   Click or drag on terrain to preview");
    }
    if (_pages.currentIndex() == 2) return _path.hint();
    int const count = _view.getWorld()->get_selected_model_count();
    if (_start && NOGGIT_CUR_ACTION)
      if (auto* object = firstSelected(); object && _start->uid == object->uid)
        return transformText(*object);

    if (_pages.currentIndex() == 3)
    {
      if (_operation.currentIndex() == 0)
        return tr("%1 selected   ·   Pick a floor on the map or use a selected object").arg(count);
      if (count == 2) return tr("Snap   ·   First stays fixed   ·   Second moves");
      if (count == 1) return tr("Shift-click a second object to join it to the first");
      return tr("%1 selected   ·   Click a fixed object, then Shift-click the object to move").arg(count);
    }
    if (!count) return tr("Click to select   ·   Drag a box for multiple objects");
    // MapView creates the gizmo bar after constructing all tools.
    if (!_move)
    {
      _move = _view.findChild<QComboBox*>("objectMoveStep");
      _turn = _view.findChild<QComboBox*>("objectTurnStep");
      _pivot = _view.findChild<QComboBox*>("groupPivot");
    }
    QStringList fields{tr("%1 selected").arg(count)};
    if (count == 1) fields << tr("Shift-click to add");
    else if (_pivot) fields << (rotateAroundPivot ? _pivot->currentText() : tr("Individual pivots"));
    if (_move && _move->currentIndex() > 0) fields << tr("Move %1").arg(_move->currentText());
    if (_turn && _turn->currentIndex() > 0) fields << tr("Turn %1").arg(_turn->currentText());
    return fields.join("   ·   ");
  }

  void ObjectHints::refresh(bool rotateAroundPivot)
  {
    if (!_enabled.isChecked() || _view.isUiHidden() || _view.width() < 240)
    {
      if (!isHidden()) hide();
      return;
    }
    if (!isHidden() && _lastUpdate.isValid() && _lastUpdate.elapsed() < 60) return;
    _lastUpdate.start();
    if (!NOGGIT_CUR_ACTION) _start.reset();
    auto const line = fontMetrics().elidedText(message(rotateAroundPivot), Qt::ElideRight, _view.width() - 112);
    if (line != text())
    {
      setText(line);
      adjustSize();
    }
    move((_view.width() - width()) / 2, _view.height() - height() - 16);
    if (isHidden()) { show(); raise(); }
  }
}
