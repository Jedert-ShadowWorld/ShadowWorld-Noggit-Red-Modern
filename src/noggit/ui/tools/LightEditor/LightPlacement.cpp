// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include "LightEditor.hpp"

#include <noggit/AsyncObject.h>
#include <noggit/MapHeaders.h>
#include <noggit/SceneObject.hpp>
#include <noggit/World.h>
#include <noggit/Tool.hpp>
#include <glm/gtc/matrix_inverse.hpp>

#include <QComboBox>
#include <QCursor>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFileInfo>
#include <QGroupBox>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QTimer>
#include <QApplication>
#include <QAbstractSpinBox>
#include <QSlider>
#include <QScrollArea>
#include <QWheelEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QTextEdit>

#include <array>
#include <cmath>
#include <limits>
#include <utility>

using Noggit::Ui::Tools::LightEditor;

QWidget* LightEditor::createLightPlacementControls(QWidget* parent)
{
  qApp->installEventFilter(this);
  auto* panel = new QGroupBox(tr("Object placement"), parent);
  panel->setObjectName("lightObjectPlacement");
  auto* layout = new QVBoxLayout(panel);
  layout->setAlignment(Qt::AlignTop);
  auto* mode = new QComboBox(panel);
  mode->setObjectName("lightObjectPlacementMode");
  mode->addItems({tr("Model surface under cursor"), tr("Model pivot under cursor")});
  mode->setToolTip(tr("Ctrl+V places a point light on the surface under the mouse, or at the model pivot when selected here."));
  layout->addWidget(mode);
  auto* useSelected = new QPushButton(tr("Use Selected Object Pivot"), panel);
  useSelected->setObjectName("useSelectedLightObject");
  useSelected->setToolTip(tr("Use the single object selected in Object Editor as the placement reference."));
  layout->addWidget(useSelected);
  auto* reference = new QLabel(panel);
  reference->setObjectName("lightObjectReference");
  reference->setWordWrap(true);
  reference->setTextFormat(Qt::PlainText);
  layout->addWidget(reference);
  auto* offsetPanel = new QWidget(panel);
  offsetPanel->setObjectName("lightObjectOffsets");
  auto* form = new QFormLayout(offsetPanel);
  form->setContentsMargins(0, 0, 0, 0);
  form->setRowWrapPolicy(QFormLayout::WrapLongRows);
  std::array<QString, 3> const labels{tr("Local X"), tr("Local height (Y)"), tr("Local Z")};
  for (int axis = 0; axis < 3; ++axis)
  {
    auto* field = new QDoubleSpinBox(offsetPanel);
    field->setObjectName(QStringLiteral("lightObjectOffset%1").arg(axis));
    field->setRange(-100000, 100000);
    field->setDecimals(4);
    field->setSingleStep(0.05);
    field->setKeyboardTracking(false);
    field->setToolTip(tr("Offset from the object pivot in its rotated and scaled local axes. Adjust the height to move the source inside the lamp."));
    form->addRow(labels[axis], field);
    connect(field, qOverload<double>(&QDoubleSpinBox::valueChanged), panel, [this, offsetPanel](double)
    {
      std::uint64_t key;
      if (!movableLightPosition(&key) || !_light_object_reference || _light_object_reference->lightKey != key)
        return;
      glm::vec3 offset;
      for (int component = 0; component < 3; ++component)
        offset[component] = offsetPanel->findChild<QDoubleSpinBox*>(QStringLiteral("lightObjectOffset%1").arg(component))->value();
      moveSelectedLight(glm::vec3(_light_object_reference->transform * glm::vec4(offset, 1.f)));
    });
  }
  layout->addWidget(offsetPanel);
  auto* gamePosition = new QLabel(panel);
  gamePosition->setObjectName("lightGamePosition");
  gamePosition->setTextFormat(Qt::PlainText);
  gamePosition->setWordWrap(true);
  gamePosition->setTextInteractionFlags(Qt::TextSelectableByMouse);
  layout->addWidget(gamePosition);
  connect(mode, qOverload<int>(&QComboBox::currentIndexChanged), panel, [this](int index)
  {
    _object_placement_mode = index;
    refreshLightPlacement();
  });
  connect(useSelected, &QPushButton::clicked, panel, [this]
  {
    auto const objects = _world->get_selected_objects();
    if (objects.size() == 1 && objects.front() && movableLightPosition())
      useLightObjectReference(*objects.front(), objects.front()->pos);
  });
  _placement_controls.push_back(panel);
  refreshLightPlacement();
  return panel;
}

std::optional<glm::vec3> LightEditor::lightPositionAtCursor(SceneObject** reference) const
{
  if (reference) *reference = nullptr;
  auto const mouse = _map_view->mapFromGlobal(QCursor::pos());
  if (!_map_view->rect().contains(mouse)) return std::nullopt;
  // A fresh nearest hit avoids stale terrain coordinates and objects hidden
  // behind the ground. Do not arm a second click when the cursor misses.
  auto const hits = _map_view->intersect_result(false, mouse, true);
  if (hits.empty() || !std::isfinite(hits.front().first) || hits.front().first < 0.f)
    return std::nullopt;
  auto* object = hits.front().second.index() == eEntry_Object
    ? std::get<selected_object_type>(hits.front().second) : nullptr;
  auto const target = object && _object_placement_mode == 1 ? object->pos
    : _map_view->intersect_ray(mouse).position(hits.front().first);
  if (!std::isfinite(target.x) || !std::isfinite(target.y) || !std::isfinite(target.z)
      || target.x < 0 || target.x >= 64 * TILESIZE || target.z < 0 || target.z >= 64 * TILESIZE
      || target.y < -100000 || target.y > 100000)
    return std::nullopt;
  if (reference) *reference = object;
  return target;
}

bool LightEditor::useLightObjectReference(SceneObject& object, glm::vec3 const& position)
{
  std::uint64_t key;
  if (!movableLightPosition(&key) || !std::isfinite(position.x)
      || !std::isfinite(position.y) || !std::isfinite(position.z)) return false;
  auto const transform = object.transformMatrix();
  auto const determinant = glm::determinant(transform);
  if (!std::isfinite(determinant) || std::abs(determinant) < std::numeric_limits<float>::min()) return false;
  auto const* model = object.instance_model();
  _light_object_reference = LightObjectReference{key, object.uid, transform,
    model ? QString::fromStdString(model->file_key().stringRepr()) : tr("Object")};
  moveSelectedLight(position);
  refreshLightPlacement();
  return true;
}

void LightEditor::refreshLightPlacement()
{
  std::uint64_t key;
  auto const position = movableLightPosition(&key);
  if (!position || (_light_object_reference && _light_object_reference->lightKey != key))
    _light_object_reference.reset();
  auto const objects = _world->get_selected_objects();
  for (auto* panel : _placement_controls)
  {
    panel->setVisible(position.has_value());
    panel->findChild<QPushButton*>("useSelectedLightObject")->setEnabled(objects.size() == 1);
    auto* mode = panel->findChild<QComboBox*>("lightObjectPlacementMode");
    QSignalBlocker const block(mode);
    mode->setCurrentIndex(_object_placement_mode);
    auto* reference = panel->findChild<QLabel*>("lightObjectReference");
    auto* offsetPanel = panel->findChild<QWidget*>("lightObjectOffsets");
    offsetPanel->setVisible(_light_object_reference.has_value());
    auto* gamePosition = panel->findChild<QLabel*>("lightGamePosition");
    if (!position) continue;
    gamePosition->setText(tr("Game XYZ  %1, %2, %3")
      .arg(ZEROPOINT - position->z, 0, 'f', 3).arg(ZEROPOINT - position->x, 0, 'f', 3).arg(position->y, 0, 'f', 3));
    if (_light_object_reference)
    {
      auto const& object = *_light_object_reference;
      auto const pivot = glm::vec3(object.transform[3]);
      reference->setText(tr("%1\nUID %2\nObject X / height / Z\n%3, %4, %5")
        .arg(QFileInfo(object.name).fileName()).arg(object.uid).arg(pivot.x, 0, 'f', 3).arg(pivot.y, 0, 'f', 3).arg(pivot.z, 0, 'f', 3));
      reference->setToolTip(object.name + tr("\nPlacement reference captured from the object. Local offsets use its orientation and scale at the time of picking. Save the light with the lighting controls."));
      auto const local = glm::vec3(glm::inverse(object.transform) * glm::vec4(*position, 1.f));
      for (int axis = 0; axis < 3; ++axis)
      {
        auto* field = panel->findChild<QDoubleSpinBox*>(QStringLiteral("lightObjectOffset%1").arg(axis));
        QSignalBlocker const blockField(field);
        field->setValue(local[axis]);
      }
    }
    else
      reference->setText(isMapPointEditing()
        ? tr("Ctrl+C: copy · Ctrl+X: cut · Ctrl+V: paste at mouse · Ctrl+Z: undo · Del: delete")
        : tr("Use the selected object pivot, then fine-tune the local offsets."));
  }
  _map_view->update();
}


bool LightEditor::eventFilter(QObject* watched, QEvent* event)
{
  auto* widget = qobject_cast<QWidget*>(watched);
  bool const inTool = isVisible();
  bool const inEditor = widget && (widget == _map_view || isAncestorOf(widget));
  bool const textInput = widget && (qobject_cast<QLineEdit*>(widget) || qobject_cast<QAbstractSpinBox*>(widget)
    || qobject_cast<QPlainTextEdit*>(widget) || qobject_cast<QTextEdit*>(widget));
  if (inTool && inEditor && !textInput
      && (event->type() == QEvent::KeyPress || event->type() == QEvent::ShortcutOverride))
  {
    auto* key = static_cast<QKeyEvent*>(event);
    std::function<void()> action;
    bool const deleteKey = key->modifiers() == Qt::NoModifier && key->key() == Qt::Key_Delete;
    if (isMapPointEditing())
    {
      if (key->modifiers() == Qt::ControlModifier)
      {
        if (key->key() == Qt::Key_C) action = _copy_light;
        if (key->key() == Qt::Key_X) action = _cut_light;
        if (key->key() == Qt::Key_V) action = _paste_light;
        if (key->key() == Qt::Key_Z) action = _undo_light;
      }
      if (deleteKey) action = _delete_light;
    }
    else if (isAtmosphereEditing())
    {
      if (deleteKey && lightning_tabs->currentIndex() == 1
          && _delete_retail_light && _delete_retail_light->isEnabled())
        action = [this] { _delete_retail_light->click(); };
      if (key->modifiers() == Qt::ControlModifier && key->key() == Qt::Key_Z && canUndoZoneLightVertex())
        action = [this] { undoZoneLightVertex(); };
    }
    if (action)
    {
      event->accept();
      if (event->type() == QEvent::KeyPress && !key->isAutoRepeat()) action();
      return true;
    }
  }
  if (event->type() == QEvent::Wheel && widget && isAncestorOf(widget)
      && (qobject_cast<QAbstractSpinBox*>(widget) || qobject_cast<QComboBox*>(widget)
          || qobject_cast<QSlider*>(widget)))
  {
    for (auto* parent = widget->parentWidget(); parent; parent = parent->parentWidget())
      if (auto* scroll = qobject_cast<QScrollArea*>(parent))
      {
        QApplication::sendEvent(scroll->viewport(), event);
        break;
      }
    return true;
  }
  return QWidget::eventFilter(watched, event);
}


void LightEditor::queueSelectedLightMove(glm::vec3 const& position)
{
  std::uint64_t key;
  if (!movableLightPosition(&key)) return;
  _queued_light_move = std::make_pair(key, position);
  if (_light_move_scheduled) return;
  _light_move_scheduled = true;
  // The gizmo runs inside paintGL. Updating Qt controls there can invalidate
  // the widget layout/backing store while Qt is composing the OpenGL frame.
  QTimer::singleShot(0, this, [this]
  {
    _light_move_scheduled = false;
    auto const pending = std::exchange(_queued_light_move, std::nullopt);
    std::uint64_t currentKey;
    if (pending && movableLightPosition(&currentKey) && pending->first == currentKey)
      moveSelectedLight(pending->second);
  });
}
