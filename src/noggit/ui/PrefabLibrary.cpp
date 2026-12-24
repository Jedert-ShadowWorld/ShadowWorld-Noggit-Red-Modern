// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "PrefabLibrary.hpp"
#include "PrefabData.hpp"

#include <noggit/ActionManager.hpp>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/Model.h>
#include <noggit/ModelInstance.h>
#include <noggit/WMOInstance.h>
#include <noggit/World.h>
#include <noggit/project/ApplicationProject.h>
#include <noggit/tool_enums.hpp>
#include <ClientData.hpp>

#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSaveFile>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>
#include <set>

namespace Noggit::Ui
{
  namespace
  {
    using namespace Prefabs;
    using FileKey = BlizzardArchive::Listfile::FileKey;

    Prefab capture(World& world, QString const& name)
    {
      Prefab prefab{name, {}};
      std::set<std::uint32_t> seen;
      for (auto const& selected : world.current_selection())
      {
        auto slot = std::get_if<selected_object_type>(&selected);
        if (!slot || !*slot || !seen.insert((*slot)->uid).second) continue;
        if (prefab.parts.size() >= maxParts)
          throw std::runtime_error("Select at most 256 objects for a prefab.");
        auto& object = **slot;
        auto& part = prefab.parts.emplace_back();
        auto const& key = object.instance_model()->file_key();
        if (key.hasFilepath()) part.path = QString::fromStdString(key.filepath());
        part.id = key.fileDataID();
        part.wmo = object.which() == eWMO;
        part.offset = object.pos;
        part.angles = object.dir;
        part.scale = object.scale;
        if (part.wmo)
        {
          auto& wmo = static_cast<WMOInstance&>(object);
          part.state = {wmo.mFlags, wmo.mNameset, wmo.doodadset(), wmo.retail_source()};
        }
        else if (auto const& source = static_cast<ModelInstance&>(object).retailSource)
          part.state.source = *source;
      }
      if (prefab.parts.empty()) throw std::runtime_error("Select one or more objects on the map first.");
      world.update_selection_pivot();
      auto pivot = world.multi_select_pivot().value_or(prefab.parts.front().offset);
      for (auto& part : prefab.parts) part.offset -= pivot;
      return prefab;
    }

    FileKey resolve(BlizzardArchive::ClientData& client, Part const& part)
    {
      auto key = part.path.isEmpty() ? FileKey(part.id) : FileKey(part.path.toStdString());
      key.deduceOtherComponent(client.listfile());
      if (part.id && key.hasFileDataID() && key.fileDataID() != part.id)
        throw std::runtime_error("A model's FileDataID changed in this project. Capture the prefab again.");
      if (part.id && !key.hasFileDataID()) key.setFileDataID(part.id);
      if (client.version() == BlizzardArchive::ClientVersion::RETAIL && !key.hasFileDataID())
        throw std::runtime_error("A prefab model has no Retail FileDataID.");
      if (!client.exists(key))
        throw std::runtime_error("Cannot find model " + key.stringRepr());
      return key;
    }

    void validateBounds(World& world, SceneObject& object)
    {
      auto const& bounds = object.getExtents();
      for (auto v : {object.pos, bounds[0], bounds[1]})
        if (!(v.x >= 0 && v.x < TILESIZE * 64 && v.z >= 0 && v.z < TILESIZE * 64 && std::isfinite(v.y)))
          throw std::runtime_error("Part of this prefab would be outside the map.");
      auto requireTile = [&](TileIndex index)
      {
        auto* tile = world.mapIndex.getTile(index);
        if (!tile || !tile->finishedLoading() || tile->loading_failed())
          throw std::runtime_error(QString("Load ADT %1, %2 before placing this prefab.")
                                     .arg(index.x).arg(index.z).toStdString());
      };
      requireTile(TileIndex(object.pos));
      TileIndex first(bounds[0]), last(bounds[1]);
      for (auto x = first.x; x <= last.x; ++x)
        for (auto z = first.z; z <= last.z; ++z)
          if (world.mapIndex.hasTile({x, z})) requireTile({x, z});
    }

    void place(MapView& view, Prefab const& prefab, glm::vec3 origin, float yaw, float factor)
    {
      if (NOGGIT_CUR_ACTION) throw std::runtime_error("Finish the current edit first.");
      auto& world = *view.getWorld();
      view.makeCurrent();
      OpenGL::context::scoped_setter const context(::gl, view.context());
      // All references, transforms and loaded tile bounds must be valid before
      // consuming UIDs or opening an undo action.
      std::vector<std::shared_ptr<SceneObject>> plan;
      for (auto const& part : prefab.parts)
      {
        auto key = resolve(*view.project()->ClientData, part);
        std::shared_ptr<SceneObject> object;
        if (part.wmo)
        {
          auto wmo = std::make_shared<WMOInstance>(key, view.getRenderContext());
          wmo->apply_retail_state(part.state);
          object = std::move(wmo);
        }
        else
        {
          auto model = std::make_shared<ModelInstance>(key, view.getRenderContext());
          if (part.state.source)
            model->retailSource = std::make_shared<Transfer::PlacementSource>(*part.state.source);
          object = std::move(model);
        }
        object->instance_model()->wait_until_loaded();
        if (object->instance_model()->loading_failed())
          throw std::runtime_error("Cannot load model " + key.stringRepr());
        object->scale = part.scale * factor;
        if (object->scale < SceneObject::min_scale() || object->scale > SceneObject::max_scale())
          throw std::runtime_error("A scaled model would exceed the ADT scale range.");
        object->pos = origin + rotateOffset(part.offset, yaw) * factor;
        object->dir = part.angles;
        object->dir.y += yaw;
        object->recalcExtents();
        validateBounds(world, *object);
        plan.push_back(std::move(object));
      }
      for (auto& object : plan)
      {
        object->uid = world.mapIndex.newGUID();
        if (!object->uid || world.getObjectInstance(object->uid))
          throw std::runtime_error("Duplicate placement ID. Check map UIDs before placing.");
      }
      std::vector<std::uint32_t> placed;
      placed.reserve(plan.size());
      NOGGIT_ACTION_MGR->beginAction(&view, ActionFlags::eOBJECTS_ADDED);
      try
      {
        for (auto& object : plan)
          placed.push_back(object->which() == eWMO
              ? world.add_wmo_instance(std::move(static_cast<WMOInstance&>(*object)), true, true)
              : world.add_model_instance(std::move(static_cast<ModelInstance&>(*object)), true, true));
        world.wait_for_all_tile_updates();
      }
      catch (...)
      {
        NOGGIT_ACTION_MGR->endAction();
        NOGGIT_ACTION_MGR->undo();
        throw;
      }
      NOGGIT_ACTION_MGR->endAction();
      world.reset_selection();
      for (auto uid : placed)
        if (auto entry = world.get_model(uid)) world.add_to_selection(*entry, true, false);
      world.update_selection_pivot();
      view.update();
    }

    class PrefabWindow final : public QDialog
    {
      MapView& view;
      QDir directory;
      QLineEdit* name = new QLineEdit(this);
      QListWidget* library = new QListWidget(this);
      QLabel* preview = new QLabel(this);
      QLabel* status = new QLabel(this);
      QLabel* target = new QLabel(this);
      QPushButton* pick = new QPushButton(tr("Pick on map"), this);
      QPushButton* apply = new QPushButton(tr("Place copies"), this);
      QDoubleSpinBox* yaw = new QDoubleSpinBox(this);
      QDoubleSpinBox* scale = new QDoubleSpinBox(this);
      QDoubleSpinBox* height = new QDoubleSpinBox(this);
      std::optional<glm::vec3> anchor;
      Prefab current;
      bool pressed = false;

      template<class Fn>
      void checked(Fn fn)
      {
        try { fn(); }
        catch (std::exception const& error) { status->setText(QString::fromUtf8(error.what())); }
      }

      void updatePreview()
      {
        apply->setEnabled(!pick->isChecked() && anchor.has_value() && !current.parts.empty());
        pick->setEnabled(!current.parts.empty());
        if (current.parts.empty())
        {
          preview->setToolTip({});
          preview->setText(tr("Save an object selection to start."));
          return;
        }
        float extent = .05f;
        QStringList models;
        for (auto const& part : current.parts)
        {
          auto p = rotateOffset(part.offset, float(yaw->value()));
          extent = std::max({extent, std::abs(p.x), std::abs(p.z)});
          models.push_back(part.path.isEmpty() ? tr("FileDataID %1").arg(part.id) : part.path);
        }
        models.removeDuplicates();
        preview->setToolTip(models.join("\n"));
        QPixmap image(300, 146);
        image.fill(palette().base().color());
        QPainter paint(&image);
        paint.setRenderHint(QPainter::Antialiasing);
        paint.translate(150, 73);
        paint.setPen(palette().mid().color());
        paint.drawLine(-140, 0, 140, 0);
        paint.drawLine(0, -68, 0, 68);
        for (auto const& part : current.parts)
        {
          auto p = rotateOffset(part.offset, float(yaw->value())) * (62.f / extent);
          paint.setBrush(part.wmo ? QColor(243, 181, 84) : palette().highlight().color());
          paint.setPen(palette().text().color());
          paint.drawEllipse(QPointF(p.x, p.z), 3., 3.);
        }
        paint.setBrush(Qt::NoBrush);
        paint.drawEllipse(QPointF(0, 0), 6., 6.);
        paint.end();
        preview->setPixmap(image);
      }

      void selectPrefab()
      {
        current = {};
        anchor.reset();
        target->setText(tr("Pick the pivot on terrain."));
        pick->setChecked(false);
        checked([&]
        {
          if (auto* item = library->currentItem())
          {
            QFile file(directory.filePath(item->data(Qt::UserRole).toString()));
            if (!file.open(QIODevice::ReadOnly)) throw std::runtime_error(file.errorString().toStdString());
            current = decode(file.read(maxBytes + 1));
            status->setText(tr("%1 objects. Hover over the plan for model names.").arg(current.parts.size()));
          }
        });
        updatePreview();
      }

      void reload(QString const& selected = {})
      {
        directory.refresh();
        library->clear();
        int index = 0;
        int skipped = 0;
        for (auto const& file : directory.entryList({"*.json"}, QDir::Files | QDir::NoSymLinks, QDir::Name))
        {
          QFile input(directory.filePath(file));
          try
          {
            if (!input.open(QIODevice::ReadOnly)) throw std::runtime_error("Cannot open prefab.");
            auto prefab = decode(input.read(maxBytes + 1));
            if (file == selected) index = library->count();
            auto* item = new QListWidgetItem(prefab.name, library);
            item->setData(Qt::UserRole, file);
            item->setToolTip(tr("%1 objects").arg(prefab.parts.size()));
          }
          catch (std::exception const&) { ++skipped; }
        }
        if (library->count()) library->setCurrentRow(index);
        else selectPrefab();
        if (skipped) status->setText(tr("Skipped %1 invalid prefab files.").arg(skipped));
      }

      void saveSelection()
      {
        auto title = name->text().trimmed();
        if (title.isEmpty()) throw std::runtime_error("Enter a prefab name.");
        if (!library->findItems(title, Qt::MatchFixedString).isEmpty())
          throw std::runtime_error("This name already exists. Choose a new name.");
        auto bytes = encode(capture(*view.getWorld(), title));
        decode(bytes);
        if (!QDir().mkpath(directory.absolutePath()))
          throw std::runtime_error("Cannot create the project prefab folder.");
        auto filename = QUuid::createUuid().toString(QUuid::WithoutBraces) + ".json";
        QSaveFile file(directory.filePath(filename));
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
          throw std::runtime_error(file.errorString().toStdString());
        name->clear();
        reload(filename);
      }
      bool eventFilter(QObject* object, QEvent* event) override
      {
        if (object != &view || !isVisible() || !pick->isChecked()) return false;
        if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape)
        {
          pick->setChecked(false);
          return true;
        }
        if (event->type() != QEvent::MouseButtonPress && event->type() != QEvent::MouseButtonRelease)
          return false;
        auto* mouse = static_cast<QMouseEvent*>(event);
        if (mouse->button() != Qt::LeftButton) return false;
        if (event->type() == QEvent::MouseButtonPress)
        {
          pressed = true;
          return true;
        }
        if (!pressed) return false;
        pressed = false;
        auto hits = view.intersect_result(true, mouse->pos());
        if (hits.empty() || !std::holds_alternative<selected_chunk_type>(hits.front().second))
        {
          status->setText(tr("No terrain here. Click a loaded tile."));
          return true;
        }
        anchor = std::get<selected_chunk_type>(hits.front().second).position;
        pick->setChecked(false);
        target->setText(tr("X %1   Y %2   Z %3").arg(anchor->x, 0, 'f', 1)
                         .arg(anchor->y, 0, 'f', 1).arg(anchor->z, 0, 'f', 1));
        updatePreview();
        status->setText(tr("Pivot set. Adjust the transform and place copies."));
        return true;
      }

      void hideEvent(QHideEvent* event) override
      {
        pick->setChecked(false);
        QDialog::hideEvent(event);
      }

    public:
      explicit PrefabWindow(MapView& map)
        : QDialog(&map, Qt::Tool), view(map)
        , directory(QDir(QString::fromStdString(map.project()->ProjectPath)).filePath(".noggit/prefabs"))
      {
        setObjectName("prefabLibrary");
        setWindowTitle(tr("Project prefabs"));
        auto* layout = new QVBoxLayout(this);
        auto* row = new QHBoxLayout;
        name->setObjectName("prefabName");
        name->setPlaceholderText(tr("Name this selection"));
        name->setMaxLength(80);
        auto* save = new QPushButton(tr("Save selection"), this);
        save->setObjectName("prefabSave");
        save->setToolTip(tr("Saves object offsets from the selection pivot to %1").arg(directory.absolutePath()));
        row->addWidget(name);
        row->addWidget(save);
        layout->addLayout(row);
        library->setObjectName("prefabList");
        library->setMinimumHeight(72);
        library->setMaximumHeight(135);
        layout->addWidget(library);
        auto* manage = new QHBoxLayout;
        auto* refresh = new QPushButton(tr("Refresh"), this);
        auto* remove = new QPushButton(tr("Delete prefab..."), this);
        manage->addWidget(refresh);
        manage->addWidget(remove);
        layout->addLayout(manage);
        preview->setAlignment(Qt::AlignCenter);
        layout->addWidget(preview);

        auto* transform = new QFormLayout;
        yaw->setObjectName("prefabYaw");
        yaw->setRange(-360, 360);
        yaw->setSingleStep(15);
        scale->setObjectName("prefabScale");
        scale->setRange(.01, 64.);
        scale->setSingleStep(.1);
        scale->setValue(1.);
        height->setObjectName("prefabHeight");
        height->setRange(-10000, 10000);
        transform->addRow(tr("Rotation (degrees)"), yaw);
        transform->addRow(tr("Group scale"), scale);
        transform->addRow(tr("Height offset (yd)"), height);
        layout->addLayout(transform);
        layout->addWidget(target);
        auto* buttons = new QHBoxLayout;
        pick->setObjectName("prefabPick");
        pick->setCheckable(true);
        apply->setObjectName("prefabPlace");
        buttons->addWidget(pick);
        buttons->addWidget(apply);
        layout->addLayout(buttons);
        status->setObjectName("prefabStatus");
        status->setWordWrap(true);
        status->setTextFormat(Qt::PlainText);
        status->setMinimumHeight(fontMetrics().lineSpacing() * 3);
        layout->addWidget(status);

        for (auto* button : findChildren<QPushButton*>()) button->setAutoDefault(false);
        connect(save, &QPushButton::clicked, this, [this] { checked([&] { saveSelection(); }); });
        connect(refresh, &QPushButton::clicked, this, [this] { reload(); });
        connect(remove, &QPushButton::clicked, this, [this]
        {
          auto* item = library->currentItem();
          if (!item) return;
          auto filename = directory.filePath(item->data(Qt::UserRole).toString());
          if (QMessageBox::question(this, tr("Delete prefab"), tr("Delete '%1' from this library? Placed objects stay on the map.")
                .arg(item->text().toHtmlEscaped()), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
          if (!QFile::remove(filename)) status->setText(tr("Cannot remove the prefab file."));
          else { reload(); status->setText(tr("Prefab removed.")); }
        });
        connect(library, &QListWidget::currentRowChanged, this, [this] { selectPrefab(); });
        connect(yaw, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this] { updatePreview(); });
        connect(pick, &QPushButton::toggled, this, [this](bool on)
        {
          pressed = false;
          if (on)
          {
            view.installEventFilter(this);
            status->setText(tr("Click the terrain to set the pivot. Esc cancels."));
          }
          else
          {
            view.removeEventFilter(this);
            status->clear();
          }
          apply->setEnabled(!on && anchor.has_value() && !current.parts.empty());
        });
        connect(apply, &QPushButton::clicked, this, [this]
        {
          if (pick->isChecked() || !anchor || current.parts.empty()) return;
          checked([&]
          {
            auto pos = *anchor;
            pos.y += float(height->value());
            place(view, current, pos, float(yaw->value()), float(scale->value()));
            anchor.reset();
            target->setText(tr("Pick a new pivot to place again."));
            apply->setEnabled(false);
            status->setText(tr("Placed %1 objects. Ctrl+Z undoes the entire group.").arg(current.parts.size()));
          });
        });
        reload();
      }
    };
  }

  void showPrefabLibrary(MapView& view)
  {
    auto* window = view.findChild<QDialog*>("prefabLibrary", Qt::FindDirectChildrenOnly);
    if (!window) window = new PrefabWindow(view);
    window->show();
    window->raise();
    window->activateWindow();
  }
}
