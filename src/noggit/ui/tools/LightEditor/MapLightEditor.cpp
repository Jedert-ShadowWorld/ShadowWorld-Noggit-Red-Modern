// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include "LightEditor.hpp"

#include <noggit/client_data/RetailMapLightFile.hpp>
#include <noggit/MapHeaders.h>
#include <noggit/MapView.h>
#include <noggit/project/CurrentProject.hpp>
#include <noggit/rendering/WorldRender.hpp>
#include <noggit/World.h>
#include <glm/geometric.hpp>

#include <QColorDialog>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <limits>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <memory>
#include <vector>

using Noggit::Ui::Tools::LightEditor;

void LightEditor::setupMapLightsTab(QWidget* page)
{
  auto* layout = new QVBoxLayout(page);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setAlignment(Qt::AlignTop);
  auto* renderer = _world->renderer();
  auto* file = renderer->mapLights();
  if (!file || !file->lights)
  {
    auto* label = new QLabel(file && !file->error.empty()
      ? tr("Could not load map lights. %1").arg(QString::fromStdString(file->error))
      : tr("This map has no referenced _lgt.wdt lighting file."), page);
    label->setWordWrap(true);
    layout->addWidget(label);
    layout->addStretch();
    return;
  }

  auto* allRadii = new QCheckBox(tr("Show all radii"), page);
  allRadii->setObjectName("showAllMapLightRadii");
  allRadii->setChecked(renderer->showAllMapLightRadii);
  layout->addWidget(allRadii);
  connect(allRadii, &QCheckBox::toggled, page, [this, renderer](bool checked)
  {
    renderer->showAllMapLightRadii = checked;
    _map_view->update();
  });

  auto& lights = *file->lights;
  using PointLight = ClientData::RetailMapLightFile::PointLight;
  if (!file->fileDataId())
  {
    auto* reference = new QLabel(tr("The main WDT has no light-satellite FileDataID. To activate this project file in the game, the patch author must assign it a FileDataID and set the light-file reference in MPHD."), page);
    reference->setWordWrap(true);
    layout->addWidget(reference);
  }
  // Hide the other workflow entirely. The containing tool dock may be taller
  // than either page, so keep its controls together at the top.
  auto* browser = new QWidget(page);
  browser->setObjectName("mapLightingBrowser");
  auto* browse = new QVBoxLayout(browser);
  browse->setContentsMargins(0, 0, 0, 0);
  browse->setAlignment(Qt::AlignTop);
  layout->addWidget(browser);
  auto* scope = new QComboBox(browser);
  scope->setObjectName("mapLightingScope");
  scope->addItems({tr("Nearby points (64 closest)"), tr("All points on this map")});
  browse->addWidget(scope);
  auto* filter = new QLineEdit(browser);
  filter->setObjectName("mapLightingFilter");
  filter->setClearButtonEnabled(true);
  filter->setPlaceholderText(tr("Filter by point ID"));
  browse->addWidget(filter);
  auto* nearby = new QLabel(browser);
  nearby->setObjectName("mapLightingNearby");
  nearby->setWordWrap(true);
  browse->addWidget(nearby);
  auto* list = new QListWidget(browser);
  list->setObjectName("mapLightingPoints");
  list->setUniformItemSizes(true);
  list->setMinimumHeight(120);
  list->setMaximumHeight(230);
  list->setToolTip(tr("Click a point to edit it. You can also click its marker or the lit terrain in the viewport."));
  browse->addWidget(list);
  auto* add = new QPushButton(tr("Add Point at Camera"), browser);
  browse->addWidget(add);

  auto* details = new QWidget(page);
  details->setObjectName("mapLightingDetails");
  auto* edit = new QVBoxLayout(details);
  edit->setContentsMargins(0, 0, 0, 0);
  edit->setAlignment(Qt::AlignTop);
  layout->addWidget(details);
  auto* back = new QPushButton(tr("Back to Point List"), details);
  back->setObjectName("mapLightingBack");
  edit->addWidget(back);
  auto* selection = new QLabel(details);
  selection->setObjectName("mapLightingSelection");
  selection->setWordWrap(true);
  selection->setTextFormat(Qt::PlainText);
  auto headingFont = selection->font();
  headingFont.setBold(true);
  selection->setFont(headingFont);
  edit->addWidget(selection);
  edit->addWidget(createLightPlacementControls(details));
  auto* properties = new QWidget(details);
  properties->setObjectName("mapLightingProperties");
  auto* form = new QFormLayout(properties);
  form->setContentsMargins(0, 0, 0, 0);
  auto addNumber = [&](QString const& name, double min, double max)
  {
    auto* field = new QDoubleSpinBox(properties);
    field->setDecimals(4);
    field->setRange(min, max);
    field->setKeyboardTracking(false);
    form->addRow(name, field);
    return field;
  };
  float const lastCoordinate = std::nextafter(64.0f * TILESIZE, 0.0f);
  std::array<QDoubleSpinBox*, 3> const position{
    addNumber(tr("Position X"), 0, lastCoordinate),
    addNumber(tr("Height"), -100000, 100000),
    addNumber(tr("Position Z"), 0, lastCoordinate),
  };
  auto* inner = addNumber(tr("Inner radius"), 0, 100000);
  auto* outer = addNumber(tr("Outer radius"), 0, 100000);
  auto* intensity = addNumber(tr("Intensity"), 0, 100000);
  auto* color = new QPushButton(properties);
  form->addRow(tr("Color"), color);
  edit->addWidget(properties);
  auto* isolate = new QCheckBox(tr("Preview this point only"), details);
  isolate->setObjectName("isolateMapLight");
  edit->addWidget(isolate);
  connect(isolate, &QCheckBox::toggled, page, [=, this](bool checked)
  {
    renderer->previewSelectedMapLightOnly = checked;
    _map_view->update();
  });
  auto* remove = new QPushButton(tr("Delete Point"), details);
  remove->setObjectName("deleteMapLight");
  edit->addWidget(remove);
  auto* summary = new QLabel(page);
  summary->setObjectName("mapLightingChanges");
  summary->setWordWrap(true);
  layout->addWidget(summary);
  auto* save = new QPushButton(tr("Save Map Lights"), page);
  save->setObjectName("saveMapLights");
  layout->addWidget(save);
  auto* discard = new QPushButton(tr("Discard Changes"), page);
  discard->setObjectName("discardMapLights");
  auto* reload = new QPushButton(tr("Reload File"), page);
  auto* actions = new QHBoxLayout;
  actions->addWidget(discard);
  actions->addWidget(reload);
  layout->addLayout(actions);
  layout->addStretch();

  auto selected = [this, &lights]() -> PointLight*
  {
    if (!_inspected_map_point) return nullptr;
    if (_inspected_map_point_index < lights.size() && lights[_inspected_map_point_index].id == *_inspected_map_point)
      return &lights[_inspected_map_point_index];
    auto point = std::ranges::find(lights, *_inspected_map_point, &PointLight::id);
    if (point == lights.end()) return nullptr;
    _inspected_map_point_index = point - lights.begin();
    return &*point;
  };
  using History = std::vector<std::pair<std::vector<PointLight>, std::optional<std::uint32_t>>>;
  auto history = std::make_shared<History>();
  auto checkpoint = [this, history, &lights]
  {
    if (history->size() == 32) history->erase(history->begin());
    history->emplace_back(lights, _inspected_map_point);
  };
  auto clipboard = std::make_shared<std::optional<PointLight>>();
  _copy_light = [selected, clipboard] { if (auto* point = selected()) *clipboard = *point; };
  _cut_light = [this, selected, clipboard]
  {
    if (auto* point = selected())
    {
      *clipboard = *point;
      _delete_light();
    }
  };
  auto refreshChanges = [=]
  {
    auto const changes = file->pendingChanges();
    summary->setVisible(!changes.empty());
    summary->setText(tr("Unsaved · %1 added, %2 edited, %3 deleted")
      .arg(changes.added).arg(changes.updated).arg(changes.removed));
    save->setEnabled(!changes.empty());
    discard->setEnabled(!changes.empty());
  };
  auto showColor = [color](PointLight const& light)
  {
    auto const rgb = QColor(light.color[0], light.color[1], light.color[2]).name();
    color->setText(rgb.toUpper());
    color->setStyleSheet(QStringLiteral("QPushButton { border-left: 12px solid %1; }").arg(rgb));
  };
  auto setNumber = [](QDoubleSpinBox* field, float value)
  {
    QSignalBlocker const block(field);
    field->setValue(value);
  };
  _map_point_position = [selected]() -> std::optional<glm::vec3>
  {
    if (auto const* point = selected()) return point->position;
    return std::nullopt;
  };
  auto* dragSummary = new QTimer(page);
  dragSummary->setSingleShot(true);
  connect(dragSummary, &QTimer::timeout, page, refreshChanges);
  _move_map_point = [=, this](glm::vec3 const& target)
  {
    auto* point = selected();
    if (!point) return;
    auto bounded = target;
    for (int axis = 0; axis < 3; ++axis)
      bounded[axis] = std::clamp(double(target[axis]), position[axis]->minimum(), position[axis]->maximum());
    if (point->position == bounded) return;
    if (!dragSummary->isActive()) checkpoint();
    point->position = bounded;
    for (int axis = 0; axis < 3; ++axis)
      setNumber(position[axis], bounded[axis]);
    if (!save->isEnabled()) refreshChanges();
    dragSummary->start(120);
    refreshLightPlacement();
    _map_view->update();
  };
  _select_map_point = [=, this, &lights](std::uint32_t id)
  {
    auto point = std::ranges::find(lights, id, &PointLight::id);
    if (point == lights.end()) return;
    _inspected_map_point = id;
    _inspected_map_point_index = point - lights.begin();
    renderer->selectMapLight(id);
    browser->hide();
    details->show();
    selection->setText(tr("Editing point #%1\n%2_lgt.wdt").arg(id).arg(QString::fromStdString(_world->basename)));
    back->setText(scope->currentIndex() == 0 ? tr("Back to Nearby Points") : tr("Back to All Map Points"));
    for (auto* parent = details->parentWidget(); parent; parent = parent->parentWidget())
    {
      if (auto* scroll = qobject_cast<QScrollArea*>(parent))
      {
        scroll->ensureWidgetVisible(back, 0, 4);
        break;
      }
    }
    _map_view->update();

    for (int axis = 0; axis < 3; ++axis)
      setNumber(position[axis], point->position[axis]);
    setNumber(inner, point->attenuationStart);
    setNumber(outer, point->attenuationEnd);
    setNumber(intensity, point->intensity);
    showColor(*point);
    refreshLightPlacement();
  };

  auto populate = [=, this, &lights]
  {
    bool const nearCamera = scope->currentIndex() == 0;
    auto const camera = _map_view->getCamera()->position;
    auto distance = [&](PointLight const& point)
    {
      auto const offset = point.position - camera;
      auto const squared = glm::dot(offset, offset);
      return std::isfinite(squared) ? squared : std::numeric_limits<float>::max();
    };

    std::vector<size_t> indices(lights.size());
    std::iota(indices.begin(), indices.end(), size_t{0});
    if (nearCamera)
    {
      auto const count = std::min<size_t>(64, indices.size());
      std::partial_sort(indices.begin(), indices.begin() + count, indices.end(), [&](auto left, auto right)
      {
        auto a = distance(lights[left]), b = distance(lights[right]);
        return a == b ? lights[left].id < lights[right].id : a < b;
      });
      indices.resize(count);
    }
    else
      std::sort(indices.begin(), indices.end(), [&](auto a, auto b) { return lights[a].id < lights[b].id; });

    QSignalBlocker const block(list);
    auto const current = list->currentItem() ? list->currentItem()->data(Qt::UserRole) : QVariant();
    list->clear();
    auto const query = filter->text().trimmed();
    for (auto index : indices)
    {
      auto const& point = lights[index];
      auto const name = QString::number(point.id);
      if (!query.isEmpty() && !name.contains(query)) continue;
      auto* item = new QListWidgetItem(nearCamera
        ? tr("#%1 · %2 m").arg(name).arg(std::sqrt(distance(point)), 0, 'f', 1)
        : tr("Point #%1").arg(name), list);
      item->setData(Qt::UserRole, point.id);
      item->setData(Qt::DecorationRole, QColor(point.color[0], point.color[1], point.color[2]));
      if (current.isValid() && current.toUInt() == point.id)
        list->setCurrentItem(item);
    }
    nearby->setText(tr("%1 of %2 points · %3 spot lights").arg(list->count()).arg(lights.size()).arg(file->spotCount));
    nearby->setToolTip(tr("Spot lights and projected textures are retained in the map file."));
  };
  auto showBrowser = [=, this]
  {
    _inspected_map_point.reset();
    renderer->selectMapLight(std::nullopt);
    isolate->setChecked(false);
    details->hide();
    browser->show();
    list->setCurrentItem(nullptr);
    populate();
    refreshLightPlacement();
    _map_view->update();
  };
  _apply_map_point = [=, this, &lights](PointLight point, bool addPoint) -> std::optional<std::uint32_t>
  {
    _queued_light_move.reset();
    dragSummary->stop();
    if (addPoint)
    {
      point.id = file->allocatePointId();
      if (!point.id) return std::nullopt;
      checkpoint();
      lights.push_back(point);
    }
    else
    {
      auto current = std::ranges::find(lights, point.id, &PointLight::id);
      if (current == lights.end()) return std::nullopt;
      if (current->position != point.position || current->color != point.color ||
          current->attenuationStart != point.attenuationStart || current->attenuationEnd != point.attenuationEnd ||
          current->intensity != point.intensity)
      {
        checkpoint();
        *current = point;
      }
    }
    _select_map_point(point.id);
    refreshChanges();
    return point.id;
  };
  _paste_light = [=, this]
  {
    if (!*clipboard) return;
    SceneObject* object = nullptr;
    auto const target = lightPositionAtCursor(&object);
    if (!target) return;
    auto duplicate = **clipboard;
    duplicate.position = *target;
    if (!_apply_map_point(duplicate, true)) return;
    if (object) useLightObjectReference(*object, *target);
    refreshLightPlacement();
    _map_view->update();
  };
  _undo_light = [=, this, &lights]
  {
    _queued_light_move.reset();
    dragSummary->stop();
    if (history->empty()) return;
    auto id = history->back().second;
    lights = std::move(history->back().first);
    history->pop_back();
    showBrowser();
    if (id && std::ranges::find(lights, *id, &PointLight::id) != lights.end()) _select_map_point(*id);
    refreshChanges();
  };
  _clear_map_point = showBrowser;
  connect(back, &QPushButton::clicked, page, showBrowser);
  auto openItem = [this](QListWidgetItem* item)
  {
    if (item) _select_map_point(item->data(Qt::UserRole).toUInt());
  };
  connect(list, &QListWidget::itemClicked, page, openItem);
  connect(list, &QListWidget::itemActivated, page, openItem);
  connect(scope, qOverload<int>(&QComboBox::currentIndexChanged), page, populate);
  connect(filter, &QLineEdit::textChanged, page, populate);
  auto* timer = new QTimer(page);
  connect(timer, &QTimer::timeout, page, [=, this, lastCamera = _map_view->getCamera()->position]() mutable
  {
    if (!browser->isVisible() || scope->currentIndex() != 0) return;
    auto const camera = _map_view->getCamera()->position;
    if (glm::distance(camera, lastCamera) >= 1.f)
    {
      populate();
      lastCamera = camera;
    }
  });
  timer->start(500);
  auto changed = [this, refreshChanges]
  {
    refreshChanges();
    _map_view->update();
  };

  for (int axis = 0; axis < 3; ++axis)
  {
    connect(position[axis], qOverload<double>(&QDoubleSpinBox::valueChanged), page, [=](double value)
    {
      auto* light = selected();
      if (!light) return;
      checkpoint();
      light->position[axis] = static_cast<float>(value);
      refreshLightPlacement();
      changed();
    });
  }
  connect(inner, qOverload<double>(&QDoubleSpinBox::valueChanged), page, [=](double value)
  {
    auto* target = selected();
    if (!target) return;
    auto& light = *target;
    checkpoint();
    light.attenuationStart = static_cast<float>(value);
    if (light.attenuationEnd < light.attenuationStart)
    {
      light.attenuationEnd = light.attenuationStart;
      QSignalBlocker const block(outer);
      outer->setValue(value);
    }
    changed();
  });
  connect(outer, qOverload<double>(&QDoubleSpinBox::valueChanged), page, [=](double value)
  {
    auto* target = selected();
    if (!target) return;
    auto& light = *target;
    checkpoint();
    light.attenuationEnd = static_cast<float>(value);
    if (light.attenuationStart > light.attenuationEnd)
    {
      light.attenuationStart = light.attenuationEnd;
      QSignalBlocker const block(inner);
      inner->setValue(value);
    }
    changed();
  });
  connect(intensity, qOverload<double>(&QDoubleSpinBox::valueChanged), page, [=](double value)
  {
    auto* light = selected();
    if (!light) return;
    checkpoint();
    light->intensity = static_cast<float>(value);
    changed();
  });
  connect(color, &QPushButton::clicked, page, [=]
  {
    auto* light = selected();
    if (!light) return;
    auto const rgb = QColorDialog::getColor(QColor(light->color[0], light->color[1], light->color[2]),
                                            page, tr("Point Light Color"));
    if (!rgb.isValid())
      return;
    checkpoint();
    light->color[0] = static_cast<std::uint8_t>(rgb.red());
    light->color[1] = static_cast<std::uint8_t>(rgb.green());
    light->color[2] = static_cast<std::uint8_t>(rgb.blue());
    showColor(*light);
    changed();
  });
  connect(add, &QPushButton::clicked, page, [=, this]
  {
    auto const camera = _map_view->getCamera()->position;
    if (!(camera.x >= 0 && camera.x < 64 * TILESIZE && camera.z >= 0 && camera.z < 64 * TILESIZE)
        || !std::isfinite(camera.y))
    {
      QMessageBox::information(page, tr("Could not add point light"), tr("Move the camera inside the map first."));
      return;
    }
    PointLight light;
    light.position = camera;
    light.attenuationStart = 2.0f;
    light.attenuationEnd = 12.0f;
    if (!_apply_map_point(light, true))
      QMessageBox::warning(page, tr("Could not add point light"), tr("No point light ID is available."));
  });
  _delete_light = [=, this, &lights]
  {
    auto const* light = selected();
    if (!light) return;
    auto const id = light->id;
    _queued_light_move.reset();
    dragSummary->stop();
    checkpoint();
    std::erase_if(lights, [id](PointLight const& light) { return light.id == id; });
    showBrowser();
    changed();
  };
  connect(remove, &QPushButton::clicked, page, [this] { _delete_light(); });
  _save_map_points = [=, this, &lights]
  {
    file->save(lights);
    if (auto const* point = selected()) _select_map_point(point->id);
    refreshChanges();
    refreshRetailLightingSource();
  };
  connect(save, &QPushButton::clicked, page, [page, this]
  {
    try
    {
      _save_map_points();
    }
    catch (std::exception const& error)
    {
      QMessageBox::warning(page, tr("Could not save map lights"), QString::fromUtf8(error.what()));
    }
  });
  connect(discard, &QPushButton::clicked, page, [=, this]
  {
    if (QMessageBox::question(page, tr("Discard map light edits"), tr("Restore map lights to the last loaded or saved version?")) != QMessageBox::Yes)
      return;
    history->clear();
    file->discardChanges();
    showBrowser();
    refreshChanges();
    refreshRetailLightingSource();
    _map_view->update();
  });
  connect(reload, &QPushButton::clicked, page, [=, this]
  {
    if (file->hasUnsavedChanges()
        && QMessageBox::question(page, tr("Reload map lights"), tr("Discard unsaved map light edits and reload the current project or client file?")) != QMessageBox::Yes)
      return;
    try
    {
      history->clear();
      file->reload(*Project::CurrentProject::get()->ClientData);
      showBrowser();
      refreshChanges();
      refreshRetailLightingSource();
      _map_view->update();
    }
    catch (std::exception const& error)
    {
      QMessageBox::warning(page, tr("Could not reload map lights"), QString::fromUtf8(error.what()));
    }
  });

  showBrowser();
  refreshChanges();
}

void LightEditor::selectMapPointLight(std::uint32_t id)
{
  if (!_retail_source) return;
  _retail_source->setCurrentIndex(1); // Map point lights, creates the page on first use.
  if (_select_map_point) _select_map_point(id);
}

std::optional<std::uint32_t> LightEditor::applyMapPoint(Noggit::Formats::RetailMapLights::PointLight const& light,
                                                        bool add)
{
  if (!_retail_source) return std::nullopt;
  _retail_source->setCurrentIndex(1);
  return _apply_map_point ? _apply_map_point(light, add) : std::nullopt;
}

void LightEditor::saveMapPoints()
{
  if (_retail_source) _retail_source->setCurrentIndex(1);
  if (!_save_map_points) throw std::runtime_error("Map point lights are unavailable");
  _save_map_points();
}
