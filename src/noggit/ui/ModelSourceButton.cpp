// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "ModelSourceButton.hpp"
#include <noggit/MapView.h>
#include <noggit/SceneObject.hpp>
#include <noggit/World.h>
#include <noggit/project/ApplicationProject.h>
#include <noggit/ui/ObjectEditor.h>
#include <noggit/ui/tools/AssetBrowser/Ui/AssetBrowser.hpp>
#include <ClientData.hpp>
#include <QApplication>
#include <QClipboard>
#include <QMenu>
#include <QToolTip>
#include <set>

namespace Noggit::Ui
{
  ModelSourceButton::ModelSourceButton(MapView& view, object_editor& editor, QWidget* parent,
                                       bool m2Only, Assign assign, std::function<void()> pick)
    : QPushButton(tr("From"), parent), _view(view), _editor(editor), _m2Only(m2Only),
      _assign(std::move(assign)), _pick(std::move(pick))
  {
    setToolTip(tr("Choose from selection, Noggit clipboard, map or browser."));
    setMenu(new QMenu(this));
    connect(menu(), &QMenu::aboutToShow, this, &ModelSourceButton::populate);
  }

  std::optional<ModelSourceButton::Source> ModelSourceButton::read(SceneObject* model) const
  {
    if (!model || (_m2Only && model->which() != eMODEL)) return {};
    auto key = model->instance_model()->file_key();
    if (!key.hasFilepath() && _view.project()->ClientData)
      key.deduceOtherComponent(_view.project()->ClientData->listfile());
    if (!key.hasFilepath()) return {};
    return Source{QString::fromStdString(key.filepath()),model->scale};
  }

  std::vector<ModelSourceButton::Source> ModelSourceButton::sources(bool clipboard) const
  {
    // Capture values at menu opening. Never keep scene pointers across a selection change.
    std::vector<Source> result;
    std::set<std::pair<QString,float>> seen;
    auto collect = [&](SceneObject* object) {
      auto src = read(object);
      if (src && seen.emplace(src->file.toLower(),_m2Only ? 1.f : src->scale).second)
        result.push_back(*src);
    };
    if (clipboard)
    {
      for (auto const& entry : _editor.getClipboard())
        if (auto* object = std::get_if<selected_object_type>(&entry)) collect(*object);
    }
    else
      for (auto* object : _view.getWorld()->get_selected_objects()) collect(object);
    return result;
  }

  bool ModelSourceButton::sample(QPoint point)
  {
    if (!_view.rect().contains(point)) return false;
    // Transparent effects often surround the camera. Offer all distinct
    // models under the cursor up to the ground, once per file and size.
    std::set<SceneObject*> tested;
    std::set<std::pair<QString,float>> seen;
    std::vector<std::pair<Source,float>> choices;
    for (auto const& hit : _view.intersect_result(false,point,true))
    {
      auto* object = std::get_if<selected_object_type>(&hit.second);
      if (!object) break;
      if (!tested.insert(*object).second) continue;
      auto value = read(*object);
      if (value && seen.emplace(value->file.toLower(),_m2Only ? 1.f : value->scale).second)
        choices.emplace_back(*value,hit.first);
    }
    if (choices.empty()) return false;
    if (choices.size() == 1)
    {
      _assign(choices.front().first);
      return true;
    }

    auto* list = new QMenu(this);
    list->setObjectName("modelsUnderCursor");
    list->setToolTipsVisible(true);
    list->addSection(tr("Models under cursor"));
    for (auto const& choice : choices)
    {
      auto const& value = choice.first;
      auto name = value.file.section('/',-1).replace('&',"&&");
      if (!_m2Only) name += QString("  ×%1").arg(value.scale,0,'g',5);
      name += tr("   %1 yd").arg(choice.second,0,'f',1);
      auto* action = list->addAction(name,this,[this,value] { _assign(value); });
      action->setToolTip(value.file);
    }
    connect(list,&QMenu::aboutToHide,list,&QObject::deleteLater);
    list->popup(_view.mapToGlobal(point));
    return true;
  }

  bool ModelSourceButton::useSelection()
  {
    auto values = sources(false);
    if (values.empty() || (!_m2Only && values.size() != 1)) return false;
    for (auto const& value : values) _assign(value);
    return true;
  }

  void ModelSourceButton::paste()
  {
    auto models = sources(true);
    if (models.size() == 1) _assign(models.front());
    else if (!models.empty() && _m2Only)
      for (auto const& m : models) _assign(m);
    else if (!models.empty()) showMenu();
    else QToolTip::showText(mapToGlobal(rect().bottomLeft()),tr("Copy a model in Objects with Ctrl+C first."),this);
  }

  void ModelSourceButton::populate()
  {
    menu()->clear();
    menu()->addAction(tr("Pick on map"),this,[this] { _pick(); });
    for (bool clipboard : {false,true})
    {
      auto values = sources(clipboard);
      QString title = clipboard ? tr("Noggit clipboard") : tr("Selection");
      if (values.empty())
      {
        menu()->addAction(title + tr(" (empty)"))->setEnabled(false);
        continue;
      }
      auto* target = values.size() == 1 ? menu() : menu()->addMenu(title + QString(" (%1)").arg(values.size()));
      if (_m2Only && values.size() > 1)
        target->addAction(tr("Add all to palette"),this,[this,values] { for (auto const& v : values) _assign(v); });
      for (auto const& value : values)
      {
        QString name = value.file.section('/',-1).replace('&',"&&");
        if (!_m2Only) name += QString("  ×%1").arg(value.scale,0,'g',5);
        if (values.size() == 1) name = title + "   " + name;
        auto* action = target->addAction(name,this,[this,value] { _assign(value); });
        action->setToolTip(value.file);
        action->setObjectName(clipboard ? "modelFromClipboard" : "modelFromSelection");
      }
      target->setToolTipsVisible(true);
    }
    menu()->addSeparator();
    auto file = QString::fromStdString(_view.getAssetBrowserWidget()->getFilename()).replace('\\','/');
    auto valid = [this](QString const& name) {
      return name.endsWith(".m2",Qt::CaseInsensitive) || (!_m2Only && name.endsWith(".wmo",Qt::CaseInsensitive));
    };
    menu()->addAction(tr("Current browser model"),this,[this,file] { _assign({file,1.f}); })->setEnabled(valid(file));
    menu()->addAction(tr("Paste file path from Windows"),this,[this,valid] {
      auto path = QApplication::clipboard()->text().trimmed().replace('\\','/');
      if (valid(path) && !path.contains('\n') && path.size() <= 512) _assign({path,1.f});
      else QToolTip::showText(mapToGlobal(rect().bottomLeft()),tr("Copy a client-relative model path first."),this);
    });
  }
}
