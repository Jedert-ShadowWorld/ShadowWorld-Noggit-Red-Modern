// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "ModuleSnap.hpp"
#include <noggit/ActionManager.hpp>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/Misc.h>
#include <noggit/Model.h>
#include <noggit/WMOInstance.h>
#include <noggit/World.h>
#include <noggit/map_enums.hpp>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace Noggit::Ui
{
  namespace
  {
    using namespace Joints;

    std::array<SceneObject*, 2> selectedPair(World& world)
    {
      std::array<SceneObject*, 2> pair{};
      int count = 0;
      for (auto const& entry : world.current_selection())
        if (auto slot = std::get_if<selected_object_type>(&entry); slot && *slot)
        {
          if (count == 2) return {};
          pair[count++] = *slot;
        }
      return pair;
    }

    Module describe(SceneObject& obj)
    {
      if (!obj.finishedLoading() || obj.instance_model()->loading_failed())
        throw std::runtime_error("Wait for both models to load.");
      auto bounds = obj.which() == eWMO ? static_cast<WMOInstance&>(obj).getLocalExtents()
                                       : static_cast<ModelInstance&>(obj).getLocalExtents();
      auto a = misc::transform_model_box_coords(bounds[0]);
      auto b = misc::transform_model_box_coords(bounds[1]);
      Module module{obj.uid, obj.pos, obj.dir, obj.scale, glm::min(a,b), glm::max(a,b)};
      // WMO group boxes are already in editor axes. Include them just as
      // WMOInstance::recalcExtents does, without touching live WDL rows.
      if (obj.which() == eWMO)
        for (auto const& group : static_cast<WMOInstance&>(obj).wmo->groups)
        {
          module.low = glm::min(module.low, group.BoundingBoxMin);
          module.high = glm::max(module.high, group.BoundingBoxMax);
        }
      else if (glm::any(glm::lessThan(bounds[1], bounds[0])) || glm::length(b - a) < .01f)
        throw std::runtime_error("This model has no usable bounding box.");
      return module;
    }

    void validate(World& world, Module const& module)
    {
      auto low = module.origin, high = low;
      auto check = [](glm::vec3 p)
      {
        if (!(p.x >= 0 && p.x < TILESIZE * 64 && p.z >= 0 && p.z < TILESIZE * 64 && std::isfinite(p.y)))
          throw std::runtime_error("The module would extend outside the map.");
      };
      check(module.origin);
      for (auto p : corners(module))
      {
        check(p);
        low = glm::min(low, p);
        high = glm::max(high, p);
      }
      TileIndex first(low), last(high);
      if (!last.is_valid()) throw std::runtime_error("Move away from the map edge.");
      for (auto z = first.z; z <= last.z; ++z)
        for (auto x = first.x; x <= last.x; ++x)
        {
          auto* tile = world.mapIndex.getTile({x,z});
          if (!tile || !tile->finishedLoading() || tile->loading_failed())
            throw std::runtime_error(QString("Load ADT %1, %2 to snap here.").arg(x).arg(z).toStdString());
        }
    }
  }

  ModuleSnap::ModuleSnap(MapView& view, QWidget* parent) : QWidget(parent), _view(view)
  {
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0,0,0,0);
    auto section = [this, layout](QString const& title)
    {
      auto* frame = new QGroupBox(title, this);
      layout->addWidget(frame);
      auto* form = new QFormLayout(frame);
      form->setContentsMargins(7,5,7,6);
      form->setVerticalSpacing(5);
      form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
      return form;
    };
    auto* pair = section(tr("1. Choose two objects"));
    auto* intro = new QLabel(tr("Click the object to keep in place. Shift+click the one to move."), this);
    intro->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    intro->setWordWrap(true);
    pair->addRow(intro);
    _selection = new QLabel(this);
    _selection->setObjectName("snapSelection");
    _selection->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _selection->setWordWrap(true);
    _selection->setMinimumHeight(fontMetrics().lineSpacing() * 2);
    pair->addRow(_selection);

    auto* form = section(tr("2. Match the sides"));
    auto changed = [this] { if (_preview) refresh(false); };
    auto face = [&](QString label, QString id, int index)
    {
      auto* field = new QComboBox(this);
      field->setObjectName(id);
      field->addItems({tr("X end (+X)"), tr("X start (−X)"), tr("Z end (+Z)"), tr("Z start (−Z)")});
      field->setToolTip(tr("Sides follow the object's local axes. The two face centers meet at zero gap and lift."));
      field->setCurrentIndex(index);
      form->addRow(label, field);
      connect(field, qOverload<int>(&QComboBox::currentIndexChanged), this, changed);
      return field;
    };
    _fixedFace = face(tr("Fixed side"), "snapFixedFace", 0);
    _movingFace = face(tr("Moving side"), "snapMovingFace", 1);
    auto field = [&](QString label, QString id, double limit, double step)
    {
      auto* value = new QDoubleSpinBox(this);
      value->setObjectName(id);
      value->setRange(-limit, limit);
      value->setSingleStep(step);
      value->setKeyboardTracking(false);
      form->addRow(label, value);
      connect(value, qOverload<double>(&QDoubleSpinBox::valueChanged), this, changed);
      return value;
    };
    _gap = field(tr("Gap (yd)"), "snapGap", 256, .1);
    _gap->setToolTip(tr("Horizontal separation along the fixed face. Negative values allow overlap."));
    _yaw = field(tr("Extra turn (°)"), "snapYaw", 180, 15);
    _yaw->setToolTip(tr("Turn around the contact point after aligning the faces. Pitch and roll stay unchanged."));
    _lift = field(tr("Lift (yd)"), "snapLift", 256, .1);
    _lift->setToolTip(tr("Raise or lower the moving object relative to the fixed side."));
    auto* review = section(tr("3. Preview and join"));
    auto* buttons = new QHBoxLayout;
    auto* preview = new QPushButton(tr("Preview"), this);
    preview->setObjectName("snapPreview");
    preview->setToolTip(tr("Show the gold fixed outline and the cyan destination without moving anything."));
    _cancel = new QPushButton(tr("Clear preview"), this);
    _cancel->setObjectName("snapCancel");
    _apply = new QPushButton(tr("Join objects"), this);
    _apply->setObjectName("snapApply");
    _apply->setToolTip(tr("Move only the second object. The two objects remain separate. Undo with Ctrl+Z."));
    buttons->addWidget(preview);
    buttons->addWidget(_cancel);
    review->addRow(buttons);
    _status = new QLabel(this);
    _status->setObjectName("snapStatus");
    _status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _status->setWordWrap(true);
    _status->setMinimumHeight(fontMetrics().lineSpacing() * 3);
    review->addRow(_status);
    review->addRow(_apply);
    connect(&_view, &MapView::selectionUpdated, this, [this]
    {
      if (!isVisible()) return;
      if (_preview && !stillSelected()) clearPreview();
      updateSelection();
    });
    connect(preview, &QPushButton::clicked, this, [this] { refresh(false); });
    connect(_cancel, &QPushButton::clicked, this, [this] { clearPreview(); _view.update(); });
    connect(_apply, &QPushButton::clicked, this, [this] { refresh(true); });
    clearPreview();
  }

  void ModuleSnap::showEvent(QShowEvent* event)
  {
    QWidget::showEvent(event);
    updateSelection();
  }

  void ModuleSnap::updateSelection()
  {
    auto& world = *_view.getWorld();
    auto [a,b] = selectedPair(world);
    if (!a)
    {
      int count = world.get_selected_model_count();
      _selection->setText(count ? tr("%1 selected. Keep only two objects.").arg(count)
                                : tr("No objects selected"));
      return;
    }
    _selection->setText(tr("Fixed (gold)  #%1").arg(a->uid) + "\n" +
                        (b ? tr("Moving (cyan)  #%1").arg(b->uid) : tr("Shift+click the second object.")));
  }

  void ModuleSnap::clearPreview()
  {
    _preview.reset();
    _cancel->setEnabled(false);
    _apply->setEnabled(false);
    _status->setText(tr("Preview the outlines on the map. Adjust the sides until the contact points line up."));
  }

  bool ModuleSnap::stillSelected() const
  {
    auto [a,b] = selectedPair(*_view.getWorld());
    auto matches = [](SceneObject* current, Module const& m)
    {
      return current && current->uid == m.uid && current->pos == m.origin
          && current->dir == m.angles && current->scale == m.scale;
    };
    return _preview && matches(a,_preview->fixed) && matches(b,_preview->moving);
  }

  void ModuleSnap::refresh(bool apply)
  {
    auto& world = *_view.getWorld();
    try
    {
      if (NOGGIT_CUR_ACTION) throw std::runtime_error("Finish the current edit first.");
      auto [a,b] = selectedPair(world);
      if (!a || !b) throw std::runtime_error("Select exactly two objects, fixed first.");
      if (world.getObjectInstance(a->uid) != a || world.getObjectInstance(b->uid) != b)
        throw std::runtime_error("Reselect both objects on loaded terrain.");
      auto plan = join(describe(*a), _fixedFace->currentIndex(), describe(*b), _movingFace->currentIndex(),
                       float(_gap->value()), float(_yaw->value()), float(_lift->value()));
      validate(world, plan.moving);
      validate(world, plan.result);
      if (!apply)
      {
        _preview = plan;
        _cancel->setEnabled(true);
        updateSelection();
        auto distance = glm::distance(b->pos, plan.result.origin);
        _apply->setEnabled(distance > .0001f || std::abs(std::remainder(plan.result.angles.y - b->dir.y, 360.f)) > .0001f);
        _status->setText(_apply->isEnabled()
            ? tr("Move #%1 by %2 yd to the cyan outline. Final yaw %3°.")
                .arg(b->uid).arg(distance,0,'f',2).arg(plan.result.angles.y,0,'f',1)
            : tr("Already aligned. Change a side or an offset to adjust the join."));
      }
      else
      {
        if (!stillSelected() || plan.fixed != _preview->fixed || plan.moving != _preview->moving
            || plan.result != _preview->result)
          throw std::runtime_error("The selection changed. Preview again.");
        _view.makeCurrent();
        OpenGL::context::scoped_setter const scope(::gl, _view.context());
        auto* action = NOGGIT_ACTION_MGR->beginAction(&_view, ActionFlags::eOBJECTS_TRANSFORMED);
        try
        {
          action->registerObjectTransformed(b);
          world.updateTilesEntry(b, model_update::remove);
          b->pos = plan.result.origin;
          b->dir = plan.result.angles;
          b->recalcExtents();
          world.updateTilesEntry(b, model_update::add);
          world.wait_for_all_tile_updates();
        }
        catch (...)
        {
          NOGGIT_ACTION_MGR->endAction();
          NOGGIT_ACTION_MGR->undo();
          throw;
        }
        NOGGIT_ACTION_MGR->endAction();
        world.update_selected_model_groups();
        world.update_selection_pivot();
        emit _view.rotationChanged();
        clearPreview();
        _status->setText(tr("Joined #%1 to #%2. Ctrl+Z to undo.").arg(plan.moving.uid).arg(plan.fixed.uid));
      }
    }
    catch (std::exception const& error)
    {
      clearPreview();
      _status->setText(QString::fromUtf8(error.what()));
    }
    _view.update();
  }

  void ModuleSnap::render()
  {
    if (!_preview || !isVisible()) return;
    if (!stillSelected())
    {
      clearPreview();
      return;
    }
    auto matrix = _view.viewProjection();
    auto draw = [&](Module const& m, glm::vec3 point, glm::vec4 color)
    {
      auto c = corners(m);
      // Bits in each corner index select the high X, Y, Z bound respectively.
      _line.draw(matrix, {c[0],c[1],c[5],c[4],c[0],c[2],c[3],c[7],c[6],c[2],
                          c[3],c[1],c[5],c[7],c[6],c[4]}, color, false);
      _line.draw(matrix, {m.origin, point, point + glm::vec3(0,.5f,0)}, color, false);
    };
    draw(_preview->fixed, _preview->start, {1,.78f,.15f,1});
    draw(_preview->result, _preview->end, {.1f,.95f,1,1});
  }

  void ModuleSnap::hideEvent(QHideEvent* event)
  {
    clearPreview();
    QWidget::hideEvent(event);
  }

  void ModuleSnap::unload()
  {
    _line.unload();
  }
}
