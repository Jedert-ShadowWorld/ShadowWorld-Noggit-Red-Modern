// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "ObjectPath.hpp"
#include <noggit/ActionManager.hpp>
#include <noggit/ui/ModelSourceButton.hpp>
#include <noggit/MapView.h>
#include <noggit/SceneObject.hpp>
#include <noggit/World.h>
#include <noggit/mapping/PathAssets.hpp>
#include <noggit/rendering/ScatterPreview.hpp>
#include <noggit/ui/tools/AssetBrowser/Ui/AssetBrowser.hpp>
#include <opengl/scoped.hpp>

#include <QApplication>
#include <QCheckBox>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QJsonObject>
#include <QLabel>
#include <QMimeData>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <functional>

namespace Noggit
{
  using namespace Mapping::PathLayout;
  namespace
  {
    bool supported(QString const& file)
    {
      return file.endsWith(".m2", Qt::CaseInsensitive) || file.endsWith(".wmo", Qt::CaseInsensitive);
    }

    class AssetSlot final : public QPushButton
    {
    public:
      explicit AssetSlot(QWidget* parent) : QPushButton(parent) { setAcceptDrops(true); }
      std::function<void(QString)> assign;
      void dragEnterEvent(QDragEnterEvent* event) override
      {
        if (!event->mimeData()->hasUrls() && supported(event->mimeData()->text().trimmed()))
          event->acceptProposedAction();
      }
      void dropEvent(QDropEvent* event) override
      {
        assign(event->mimeData()->text().trimmed());
        event->acceptProposedAction();
      }
    };
  }

  ObjectPath::ObjectPath(MapView& view, Ui::object_editor& editor, QWidget* parent)
    : QWidget(parent), _view(view), _assets(std::make_unique<Mapping::PathAssets>(view))
  {
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    _refresh = new QTimer(this);
    _refresh->setSingleShot(true);
    connect(_refresh, &QTimer::timeout, this, &ObjectPath::updatePlan);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4,2,4,4);
    auto section = [&](QString title) {
      auto* group = new QGroupBox(title, this);
      layout->addWidget(group);
      return group;
    };
    auto note = [&](QString text) {
      auto* label = new QLabel(text, this);
      label->setWordWrap(true);
      label->setTextFormat(Qt::PlainText);
      label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
      return label;
    };
    auto decimal = [&](QString id, double low, double high, double value) {
      auto* field = new QDoubleSpinBox(this);
      field->setObjectName(id);
      field->setRange(low, high);
      field->setValue(value);
      field->setSingleStep(.05);
      field->setKeyboardTracking(false);
      connect(field, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this] { changed(); });
      return field;
    };

    auto* display = new QHBoxLayout;
    layout->addLayout(display);
    _preview = new QCheckBox(tr("Live preview"), this);
    _preview->setObjectName("pathPreview");
    _preview->setToolTip(tr("Show model copies before placing. Turning this off keeps the plan."));
    _guides = new QCheckBox(tr("Guides"), this);
    _guides->setObjectName("pathGuides");
    _guides->setToolTip(tr("Show the path, editable nodes and footprints. Click terrain to resume editing when hidden."));
    for (auto* toggle : {_preview, _guides})
    {
      toggle->setChecked(true);
      display->addWidget(toggle);
      connect(toggle, &QCheckBox::toggled, this, [this] {
        _dirty = true;
        _view.update();
      });
    }
    auto* grid = new QGridLayout(section(tr("1. Choose models")));
    grid->setContentsMargins(6,5,6,6);
    grid->setSpacing(4);
    grid->addWidget(note(tr("Click a file to browse. Open the menu on the left for selection, clipboard or map.")),0,0,1,5);
    grid->setColumnStretch(1,1);
    auto* settings = new QCheckBox(tr("Scale, rotation and joints"),this);
    grid->addWidget(settings,7,0,1,5);
    auto* details = new QWidget(this);
    auto* transforms = new QGridLayout(details);
    transforms->setSpacing(3);
    transforms->setContentsMargins(0,0,0,0);
    layout->addWidget(details);
    transforms->addWidget(new QLabel(tr("Scale"),this),0,1);
    transforms->addWidget(new QLabel(tr("Turn"),this),0,2);
    transforms->addWidget(new QLabel(tr("Inset (yd)"),this),0,3);
    _base = new QCheckBox(tr("Fit to WMO foundations"),this);
    _base->setChecked(true);
    _base->setToolTip(tr("Fit adjoining walls to the base of a tower instead of projecting roofs or debris."));
    _base->setObjectName("pathFoundation");
    transforms->addWidget(_base,Roles+1,0,1,4);
    connect(_base,&QCheckBox::toggled,this,[this] { changed(); });
    _builtIn = new QCheckBox(tr("Reuse matching fence posts"),this);
    _builtIn->setObjectName("pathBuiltIn");
    _builtIn->setChecked(true);
    _builtIn->setToolTip(tr("When Repeat includes the Between mesh, join at its center and skip the duplicate."));
    transforms->addWidget(_builtIn,Roles+2,0,1,4);
    connect(_builtIn,&QCheckBox::toggled,this,[this] { changed(); });
    details->hide();
    connect(settings,&QCheckBox::toggled,details,&QWidget::setVisible);
    QStringList names{tr("Repeat"),tr("Start"),tr("Between"),tr("End")};
    for (int i = 0; i < Roles; ++i)
    {
      auto& slot = _parts[i];
      int row = i+1;
      auto* button = new AssetSlot(this);
      slot.button = button;
      button->setObjectName(QString("pathSlot%1").arg(i));
      button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
      button->setMinimumWidth(68);
      button->setText(i == Section ? tr("Choose section…") : tr("+ Add"));
      button->assign = [this,i](QString path) { setSource(i, path); };
      grid->addWidget(button,row,1,1,3);
      slot.source = new Ui::ModelSourceButton(view,editor,this,false,[this,i](auto const& value) {
        setSource(i,value.file,value.scale);
      },[this,i] {
        pick(-1);
        _sampling = i;
        _parts[i].button->setText(tr("Click on map…"));
        _status->setText(tr("Click the model to sample its file and scale."));
      });
      slot.source->setObjectName(QString("pathFrom%1").arg(i));
      slot.source->setText(names[i]);
      slot.source->setFixedWidth(72);
      grid->addWidget(slot.source,row,0);
      connect(button, &QPushButton::clicked, this, [this,i] { pick(i); });
      slot.size = decimal(QString("pathScale%1").arg(i),.01,63.99,1.);
      slot.size->setDecimals(3);
      slot.size->setRange(.001,63.999);
      connect(slot.size,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this,i](double value) {
        _parts[i].scale = float(value);
      });
      slot.size->setEnabled(false);
      slot.size->setMinimumWidth(69);
      slot.size->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
      if (i != Section)
      {
        slot.embed = decimal(QString("pathInset%1").arg(i),-100.,100.,0.);
        slot.embed->setMinimumWidth(69);
        slot.embed->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
        slot.embed->setEnabled(false);
        slot.embed->setToolTip(tr("Positive values extend the wall into this model. Negative values leave more space."));
        transforms->addWidget(slot.embed,i+1,3);
      }
      transforms->addWidget(new QLabel(names[i], this),i+1,0);
      transforms->addWidget(slot.size,i+1,1);
      slot.rotate = new QPushButton(tr("0°"),this);
      slot.rotate->setFixedWidth(44);
      slot.rotate->setToolTip(tr("The longer side follows the path. Click to rotate by 90°."));
      slot.rotate->setEnabled(false);
      transforms->addWidget(slot.rotate,i+1,2);
      connect(slot.rotate,&QPushButton::clicked,this,[this,i] {
        auto& item = _parts[i];
        item.turns = (item.turns + 1) % 4;
        item.rotate->setText(tr("%1°").arg(item.turns * 90));
        changed();
      });
      slot.clear = new QPushButton(tr("×"),this);
      slot.clear->setFixedWidth(23);
      slot.clear->setEnabled(false);
      slot.clear->setToolTip(tr("Clear this slot"));
      connect(slot.clear,&QPushButton::clicked,this,[this,i] { setSource(i, {}); });
      grid->addWidget(slot.clear,row,4);
    }
    auto* use = new QPushButton(tr("Paste (Ctrl+V)"),this);
    use->setObjectName("pathPaste");
    use->setToolTip(tr("Paste a copied model into the active slot or Repeat. Open the slot menu for other sources."));
    auto* actions = new QHBoxLayout;
    grid->addLayout(actions,6,0,1,5);
    actions->addWidget(use);
    connect(use,&QPushButton::clicked,this,&ObjectPath::pasteSource);
    auto* match = new QPushButton(tr("Start → End"),this);
    match->setObjectName("pathMatch");
    match->setToolTip(tr("Use the same model, rotation and size at both ends."));
    actions->addWidget(match);
    connect(match,&QPushButton::clicked,this,[this] {
      auto const& part = _parts[Start];
      if (part.file.isEmpty()) { pick(Start); return; }
      setSource(End,part.file,part.scale);
      _parts[End].embed->setValue(part.embed->value());
      _parts[End].turns = part.turns;
      _parts[End].rotate->setText(part.rotate->text());
      changed();
    });

    auto* nodes = new QVBoxLayout(section(tr("2. Draw on terrain")));
    nodes->setContentsMargins(6,5,6,6);
    nodes->setSpacing(4);
    nodes->addWidget(note(tr("Drag to draw or move a node. Click to extend. Alt+click the line to insert. Ctrl+Z undoes a step.")));
    _nodeInfo = note({});
    _nodeInfo->setObjectName("pathNodes");
    nodes->addWidget(_nodeInfo);
    auto* buttons = new QHBoxLayout;
    nodes->addLayout(buttons);
    _remove = new QPushButton(tr("Delete node"),this);
    _remove->setObjectName("pathRemove");
    _reverse = new QPushButton(tr("Reverse"),this);
    _clear = new QPushButton(tr("Clear"),this);
    _clear->setObjectName("pathClear");
    for (auto* b : {_remove,_reverse,_clear}) buttons->addWidget(b);
    connect(_remove,&QPushButton::clicked,this,&ObjectPath::removeNode);
    _remove->setToolTip(tr("Delete the selected node (Del)."));
    connect(_reverse,&QPushButton::clicked,this,[this] {
      checkpoint({_nodes, _selected});
      std::reverse(_nodes.begin(),_nodes.end());
      _selected = int(_nodes.size())-1-_selected;
      changed();
    });
    connect(_clear,&QPushButton::clicked,this,&ObjectPath::clearDraft);
    _joint = new QCheckBox(tr("Place Between model at this node"),this);
    _joint->setObjectName("pathJoint");
    nodes->addWidget(_joint);
    connect(_joint,&QCheckBox::toggled,this,[this](bool on) {
      if (_selected < 1 || _selected+1 >= int(_nodes.size())) return;
      checkpoint({_nodes, _selected});
      _nodes[_selected].joint = on;
      changed();
    });
    auto* periodic = new QHBoxLayout;
    periodic->addWidget(new QLabel(tr("Repeat after"),this));
    _interval = new QSpinBox(this);
    _interval->setObjectName("pathEvery");
    _interval->setRange(0,199);
    _interval->setSpecialValueText(tr("Off"));
    _interval->setSuffix(tr(" sections"));
    _interval->setToolTip(tr("Insert the Between model after N sections. Counting restarts at each node."));
    periodic->addWidget(_interval,1);
    nodes->addLayout(periodic);
    connect(_interval,qOverload<int>(&QSpinBox::valueChanged),this,[this] { changed(); });

    auto* form = new QFormLayout(section(tr("3. Fit sections")));
    form->setContentsMargins(6,5,6,6);
    form->setVerticalSpacing(4);
    _lock = new QCheckBox(tr("Lock section size"),this);
    _lock->setObjectName("pathLock");
    _lock->setChecked(true);
    _lock->setToolTip(tr("Keep the chosen scale and snap to whole sections. Uncheck to resize sections to reach exact nodes."));
    form->addRow(_lock);
    _gap = decimal("pathGap",-100.,100.,0.);
    _gap->setToolTip(tr("Distance between edges. Use a small negative value to overlap trim."));
    form->addRow(tr("Edge gap (yd)"),_gap);
    _snap = new QCheckBox(tr("Follow terrain"),this);
    _snap->setObjectName("pathSnap");
    _snap->setChecked(true);
    _snap->setToolTip(tr("Turn off to interpolate heights between nodes."));
    form->addRow(_snap);
    _height = decimal("pathHeight",-1000.,1000.,0.);
    form->addRow(tr("Height offset"),_height);
    for (auto* field : {_lock,_snap})
      connect(field,&QCheckBox::toggled,this,[this] { changed(); });
    _status = note({});
    _status->setMinimumHeight(fontMetrics().lineSpacing()*3);
    _status->setObjectName("pathStatus");
    layout->addWidget(_status);
    _retry = new QPushButton(tr("Retry preview"), this);
    _retry->setObjectName("pathRetry");
    _retry->setToolTip(tr("Recheck models, terrain and spacing without placing any objects."));
    layout->addWidget(_retry);
    connect(_retry, &QPushButton::clicked, this, &ObjectPath::retry);
    _place = new QPushButton(tr("Place path"),this);
    _place->setToolTip(tr("Place all previewed objects as one edit (Enter)."));
    _place->setObjectName("pathPlace");
    layout->addWidget(_place);
    connect(_place,&QPushButton::clicked,this,&ObjectPath::apply);
    for (auto* field : {_preview, _guides, _lock, _snap, _base, _builtIn})
    {
      auto key = QStringLiteral("map_view/path/") + field->objectName();
      field->setChecked(_view.settings()->value(key, field->isChecked()).toBool());
      connect(field, &QCheckBox::toggled, this, [this, key](bool on) { _view.settings()->setValue(key, on); });
    }
    for (auto* field : {_height, _gap})
    {
      auto key = QStringLiteral("map_view/path/") + field->objectName();
      field->setValue(_view.settings()->value(key, field->value()).toDouble());
      connect(field, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
              [this, key](double value) { _view.settings()->setValue(key, value); });
    }
    changed();
  }

  ObjectPath::~ObjectPath() = default;

  bool ObjectPath::useSelection(Role role)
  {
    return _parts.at(role).source->useSelection();
  }

  void ObjectPath::pasteSource()
  {
    _parts[_sampling >= 0 ? _sampling : _picking >= 0 ? _picking : Section].source->paste();
  }

  void ObjectPath::pick(int role)
  {
    if (_picking >= 0 || _sampling >= 0)
      refreshSlot(_sampling >= 0 ? _sampling : _picking);
    _sampling = -1;
    _picking = _picking == role ? -1 : role;
    if (_picking < 0) return;
    _parts[role].button->setText(tr("Picking…"));
    _view.getAssetBrowserWidget()->set_browse_mode(Ui::Tools::AssetBrowser::asset_browse_mode::world);
    _view.getAssetBrowser()->show();
    _view.getAssetBrowser()->raise();
  }

  void ObjectPath::selectSource(std::string const& file)
  {
    if (_picking >= 0 && supported(QString::fromStdString(file)))
      setSource(_picking,QString::fromStdString(file));
  }

  void ObjectPath::refreshSlot(int role)
  {
    auto& part = _parts[role];
    QString name = part.file.section('/',-1);
    auto width = std::max(62,part.button->width()-14);
    if (fontMetrics().horizontalAdvance(name) > width)
      name = name.section('.',0,-2);
    part.button->setText(part.file.isEmpty() ? (role == Section ? tr("Choose section…") : tr("+ Add"))
      : fontMetrics().elidedText(name,Qt::ElideLeft,width));
  }

  void ObjectPath::setSource(int role, QString file, float scale)
  {
    if (!file.isEmpty() && !supported(file)) return;
    if (_picking >= 0 || _sampling >= 0) pick(-1);
    auto& part = _parts[role];
    part.file = file.replace('\\','/');
    part.button->setToolTip(part.file);
    refreshSlot(role);
    QSignalBlocker blocker(part.size);
    // ADT scales (1/1024 steps) must survive a round trip through the UI.
    part.scale = std::clamp(scale,SceneObject::min_scale(),SceneObject::max_scale());
    part.size->setValue(part.scale);
    part.turns = 0;
    part.rotate->setText(tr("0°"));
    if (part.embed)
    {
      QSignalBlocker depth(part.embed);
      part.embed->setValue(0);
      part.embed->setEnabled(!file.isEmpty());
    }
    part.size->setEnabled(!file.isEmpty());
    part.rotate->setEnabled(!file.isEmpty());
    part.clear->setEnabled(!file.isEmpty());
    _assets->clear();
    changed();
  }

  std::optional<glm::vec3> ObjectPath::terrain(QPoint point)
  {
    if (!_view.rect().contains(point)) return {};
    for (auto const& hit : _view.intersect_result(true,point))
      if (auto* chunk = std::get_if<selected_chunk_type>(&hit.second)) return chunk->position;
    return {};
  }

  void ObjectPath::press(QPoint point, bool sample, bool insertOnly)
  {
    if (sample || _sampling >= 0)
    {
      // Opening the pick menu on press would steal the viewport's release.
      _sampleOnRelease = _sampling >= 0 ? _sampling : _picking >= 0 ? _picking : Section;
      return;
    }
    if (_picking >= 0 || _sampling >= 0) pick(-1);
    if (!_guides->isChecked())
    {
      _guides->setChecked(true);
      return;
    }
    auto project = [&](glm::vec3 p) -> std::optional<QPointF> {
      auto clip = _view.viewProjection() * glm::vec4(p,1.f);
      if (clip.w <= 0) return {};
      return QPointF((clip.x / clip.w + 1.) * .5 * _view.width(), (1. - clip.y / clip.w) * .5 * _view.height());
    };
    _moved = false;
    _press = point;
    _stretch = false;
    int nearest = -1;
    double best = 12.;
    for (int i = 0; i < int(_nodes.size()); ++i)
      if (auto p = project(handle(i)))
      {
        double d = QLineF(*p,point).length();
        if (d < best) { best = d; nearest = i; }
      }
    if (nearest >= 0)
    {
      _gesture = Draft{_nodes, _selected};
      _selected = nearest;
      _dragging = true;
      changed();
      return;
    }
    auto hit = terrain(point);
    if (!hit || _nodes.size() >= 201) return;
    int insert = int(_nodes.size());
    for (int i = 1; i < int(_nodes.size()); ++i)
    {
      auto a = project(handle(i-1)), b = project(handle(i));
      if (!a || !b) continue;
      auto v = *b - *a;
      auto len2 = QPointF::dotProduct(v,v);
      if (len2 < 1.) continue;
      auto t = QPointF::dotProduct(point - *a,v) / len2;
      if (t <= 0 || t >= 1) continue;
      auto d = QLineF(*a + t*v,point).length();
      if (d < best) { best = d; insert = i; }
    }
    if (insertOnly && insert == int(_nodes.size()))
    {
      _status->setText(tr("Alt+click directly on a path segment to insert a node."));
      return;
    }
    if (insert < int(_nodes.size()))
    {
      auto a = handle(insert-1);
      auto delta = handle(insert) - a;
      auto dir = horizontal(delta);
      float t = glm::dot(horizontal(*hit-a),dir) / std::max(.00001f, glm::dot(dir,dir));
      *hit = a + delta * std::clamp(t,.001f,.999f);
    }
    _gesture = Draft{_nodes, _selected};
    _stretch = _nodes.empty();
    _nodes.insert(_nodes.begin()+insert,Node{*hit});
    _selected = insert;
    _dragging = true;
    changed();
  }

  void ObjectPath::moveNode(QPoint point)
  {
    if (!_dragging || _selected < 0) return;
    if (!_moved && (_press-point).manhattanLength() < QApplication::startDragDistance()) return;
    _moved = true;
    auto hit = terrain(point);
    if (!hit) return;
    if (_stretch)
    {
      _nodes.push_back({*hit});
      _selected = 1;
      _stretch = false;
    }
    _nodes[_selected].point = *hit;
    changed();
  }

  void ObjectPath::release(QPoint point)
  {
    if (_sampleOnRelease >= 0)
    {
      auto* source = _parts[_sampleOnRelease].source;
      _sampleOnRelease = -1;
      pick(-1);
      changed();
      if (!source->sample(point))
        _status->setText(tr("Choose a visible M2 or WMO with a model path."));
      return;
    }
    if (!_dragging) return;
    moveNode(point);
    stopDrag();
  }

  void ObjectPath::stopDrag()
  {
    _sampleOnRelease = -1;
    if (!_dragging) return;
    _dragging = _stretch = false;
    if (_gesture && (_gesture->nodes.size() != _nodes.size()
        || _gesture->nodes[_selected].point != _nodes[_selected].point))
      checkpoint(std::move(*_gesture));
    _gesture.reset();
    changed();
  }

  void ObjectPath::removeNode()
  {
    if (_selected < 0 || _dragging) return;
    checkpoint({_nodes, _selected});
    _nodes.erase(_nodes.begin()+_selected);
    _selected = std::min(_selected, int(_nodes.size())-1);
    changed();
  }

  void ObjectPath::checkpoint(Draft draft)
  {
    if (_undo.size() >= 100) _undo.erase(_undo.begin());
    _undo.push_back(std::move(draft));
    _redo.clear();
  }

  void ObjectPath::restore(Draft draft)
  {
    _gesture.reset();
    _dragging = _stretch = false;
    _nodes = std::move(draft.nodes);
    _selected = draft.selected;
    _fitted.clear();
    _copies.clear();
    _plan = {};
    _dirty = true;
    changed();
  }

  void ObjectPath::clearDraft()
  {
    if (_nodes.empty()) return;
    checkpoint({_nodes, _selected});
    restore({{}, -1});
  }

  bool ObjectPath::draftKey(int key, Qt::KeyboardModifiers mods)
  {
    mods &= ~Qt::KeypadModifier;
    bool const undo = key == Qt::Key_Z && mods == Qt::ControlModifier;
    bool const redo = key == Qt::Key_Z && mods == (Qt::ControlModifier | Qt::ShiftModifier);
    if (undo || redo || (key == Qt::Key_Escape && !mods))
    {
      if (_sampling >= 0 || _picking >= 0 || _sampleOnRelease >= 0)
      {
        _sampleOnRelease = -1;
        pick(-1);
        changed();
        return true;
      }
      if (_gesture)
      {
        restore(std::move(*_gesture));
        return true;
      }
      if (key == Qt::Key_Escape)
      {
        if (_nodes.empty()) return false;
        clearDraft();
        return true;
      }
      auto& from = redo ? _redo : _undo;
      auto& to = redo ? _undo : _redo;
      if (from.empty()) return !_nodes.empty();
      to.push_back({_nodes, _selected});
      Draft saved = std::move(from.back());
      from.pop_back();
      restore(std::move(saved));
      return true;
    }
    if (mods) return false;
    if (key == Qt::Key_Delete)
    {
      removeNode();
      return true;
    }
    if (key == Qt::Key_Enter || key == Qt::Key_Return)
    {
      if (!_retry->isHidden()) retry();
      else if (_place->isEnabled()) apply();
      return true;
    }
    return false;
  }

  void ObjectPath::reset()
  {
    _undo.clear();
    _redo.clear();
    _gesture.reset();
    _fitted.clear();
    _nodes.clear();
    _selected = -1;
    _dragging = _stretch = false;
    changed();
  }

  glm::vec3 ObjectPath::handle(size_t index) const
  {
    return _fitted.size() == _nodes.size() ? _fitted[index] : _nodes[index].point;
  }

  void ObjectPath::updateNodeInfo(bool integrated)
  {
    bool interior = _selected > 0 && _selected+1 < int(_nodes.size());
    bool middle = !_parts[Between].file.isEmpty() && !integrated;
    _joint->setEnabled(interior && middle);
    QSignalBlocker blocker(_joint);
    _joint->setChecked(interior && middle && _nodes[_selected].joint);
    _joint->setText(integrated ? tr("Post already built into Repeat") : tr("Place Between model at this node"));
    _interval->setEnabled(middle);
    float distance = 0;
    for (size_t i = 1; i < _nodes.size(); ++i)
      distance += glm::length(horizontal(handle(i) - handle(i-1)));
    _nodeInfo->setText(_nodes.empty() ? tr("No nodes yet") :
      tr("Node %1 of %2  ·  %3 yd").arg(_selected+1).arg(_nodes.size()).arg(distance,0,'f',2));
  }

  void ObjectPath::changed()
  {
    _retry->hide();
    _place->setEnabled(false);
    _place->setText(tr("Place path"));
    _remove->setEnabled(_selected >= 0 && !_dragging);
    _reverse->setEnabled(_nodes.size() >= 2);
    _clear->setEnabled(!_nodes.empty());
    if (_nodes.size() < 2 || _parts[Section].file.isEmpty())
    {
      _refresh->stop();
      _fitted.clear();
      updateNodeInfo(false);
      _copies.clear();
      _plan = {};
      _dirty = true;
      _status->setText(_parts[Section].file.isEmpty() ? tr("Choose a wall or fence in Repeat. Add towers in Start, Between or End.")
                                                      : tr("Drag on the ground or click two points to preview."));
    }
    else if (isVisible() && (!_dragging || !_refresh->isActive()))
      _refresh->start(_dragging ? 30 : 0);
    _view.update();
  }

  void ObjectPath::updatePlan()
  {
    _refresh->stop();
    _place->setEnabled(false);
    _fitted.clear();
    _copies.clear();
    _plan = {};
    _dirty = true;
    if (_nodes.size() < 2 || _parts[Section].file.isEmpty() || !isVisible()) return;
    try
    {
      _view.makeCurrent();
      OpenGL::context::scoped_setter const scope(::gl, _view.context());
      Options options;
      options.every = _interval->value();
      options.gap = float(_gap->value());
      options.fit = !_lock->isChecked();
      for (int i = 0; i < Roles; ++i)
      {
        auto const& slot = _parts[i];
        if (slot.file.isEmpty()) continue;
        auto file = slot.file.toStdString();
        auto box = _assets->bounds(file, i != Section && _base->isChecked());
        options.parts[i] = {box[0],box[1],slot.scale,slot.turns,true,
                            slot.embed ? float(slot.embed->value()) : 0.f};
        // Changing the contact footprint must not rotate a tower by 90 degrees.
        auto full = _assets->bounds(file,false);
        bool originalX = full[1].x - full[0].x >= full[1].z - full[0].z;
        if (options.parts[i].alongX() != originalX)
          options.parts[i].turns += originalX ? -1 : 1;
      }
      auto& post = options.parts[Between];
      auto& wall = options.parts[Section];
      bool integrated = false;
      if (_builtIn->isChecked() && post.enabled && !post.turns && !post.embed &&
          std::abs(post.scale - wall.scale) < .0001f)
      {
        auto match = [&](Role role) {
          return _assets->sharedPost(_parts[role].file.toStdString(),_parts[Between].file.toStdString());
        };
        integrated = joinBuiltInPost(wall,post,match(Section));
        if (integrated)
        {
          post.enabled = false;
          for (auto role : {Start,End})
          {
            auto& cap = options.parts[role];
            if (!cap.enabled || cap.turns % 2) continue;
            int side = match(role);
            if (side && side * (cap.turns ? -1 : 1) == (role == Start ? 1 : -1))
              cap.embed += .5f * post.length() * cap.scale;
          }
        }
      }
      std::vector<glm::vec3> fitted;
      auto copies = Mapping::PathLayout::layout(_nodes,options,&fitted);
      QJsonArray rows;
      int repeat = 0, middle = 0;
      float minScale = 100.f, maxScale = 0.f;
      for (auto const& copy : copies)
      {
        auto file = _parts[copy.role].file;
        if (copy.role == Section)
        {
          ++repeat;
          minScale = std::min(minScale,copy.scale);
          maxScale = std::max(maxScale,copy.scale);
        }
        if (copy.role == Between) ++middle;
        double height = _height->value() + (_snap->isChecked() ? 0. : copy.origin.y);
        rows.append(QJsonObject{{"position", QJsonArray{copy.origin.x,height,copy.origin.z}},
          {"rotation",QJsonArray{0.,copy.yaw,0.}}, {"scale",copy.scale}, {"height_offset",_height->value()},
          {"file",file},{"asset",file},{"palette_index",int(copy.role)}});
      }
      _assets->ground(rows,_snap->isChecked());
      _fitted = std::move(fitted);
      updateNodeInfo(integrated);
      _plan = rows;
      _copies = std::move(copies);
      QString info = tr("Sections %1 · Between %2 · Ends %3").arg(repeat).arg(middle).arg(rows.size()-repeat-middle);
      if (options.fit)
      {
        info += tr("\nSection scale %1").arg(minScale,0,'f',2);
        if (maxScale - minScale > .005f) info += tr(" – %1").arg(maxScale,0,'f',2);
      }
      else info += tr("\nSize locked at ×%1").arg(wall.scale,0,'g',5);
      if (integrated)
        info += tr("\nUsing posts built into Repeat.");
      _status->setText(info);
      _place->setText(tr("Place %1 objects").arg(rows.size()));
      _place->setEnabled(!_dragging);
    }
    catch (std::exception const& error)
    {
      updateNodeInfo(false);
      auto text = QString::fromUtf8(error.what());
      _status->setText(text);
      if (text.startsWith("Loading models")) _refresh->start(100);
      else _retry->setVisible(!_dragging);
    }
    _view.update();
  }

  void ObjectPath::retry()
  {
    if (_dragging) return;
    _retry->hide();
    _assets->clear();
    updatePlan();
  }

  void ObjectPath::apply()
  {
    if (_dragging || _refresh->isActive() || _plan.isEmpty()) return;
    try
    {
      int count = _plan.size();
      _assets->apply(_plan, _snap->isChecked());
      reset();
      _status->setText(tr("Placed %1 objects. Ctrl+Z undoes the entire path.").arg(count));
    }
    catch (std::exception const& error)
    {
      _place->setEnabled(false);
      _status->setText(QString::fromUtf8(error.what()));
      _retry->show();
    }
  }

  void ObjectPath::showEvent(QShowEvent*) { changed(); }

  void ObjectPath::hideEvent(QHideEvent*)
  {
    if (_picking >= 0 || _sampling >= 0) pick(-1);
    stopDrag();
    _refresh->stop();
    _assets->clear();
  }

  void ObjectPath::unload()
  {
    _refresh->stop();
    _models.reset();
    _assets->clear();
    _line.unload();
    _dirty = true;
  }

  QString ObjectPath::hint() const
  {
    if (_sampling >= 0) return tr("Click a model to copy its file and scale");
    if (_picking >= 0) return tr("Choose a model in Browse or Ctrl+click a model on the map");
    if (_parts[Section].file.isEmpty()) return tr("Choose Repeat or Ctrl+click a model on the map");
    if (!_guides->isChecked()) return tr("Click to show guides and resume editing");
    if (!_retry->isHidden()) return tr("Enter to retry preview without placing");
    if (_nodes.empty()) return tr("Drag to draw a wall or click to start a path");
    if (_nodes.size() == 1) return tr("Click to add the next node");
    return tr("Alt+click to insert  ·  Drag to move  ·  Ctrl+Z to undo  ·  Enter to place");
  }

  void ObjectPath::drawLine(std::vector<glm::vec3> const& points, glm::vec4 color)
  {
    if (points.size() >= 2) _line.draw(_view.viewProjection(),points,color,false);
  }

  void ObjectPath::render()
  {
    unsigned drawn = 0;
    if (_preview->isChecked() && !_plan.isEmpty())
    {
      try
      {
        if (!_models) _models = std::make_unique<Rendering::ScatterPreview>();
        if (_dirty) _models->updateInstances(_plan,_view.getRenderContext());
        drawn = _models->draw(_plan,_view.getRenderContext(),_view.viewProjection());
      }
      catch (std::exception const&) { _models.reset(); }
    }
    else if (_dirty) _models.reset();
    _dirty = false;
    if (!_guides->isChecked()) return;
    std::vector<glm::vec3> path;
    for (size_t i = 0; i < _nodes.size(); ++i)
      path.push_back(handle(i) + glm::vec3(0,.18f,0));
    if (_dragging && _selected >= 0 && _lock->isChecked() && _fitted.size() == path.size())
      drawLine({path[_selected],_nodes[_selected].point + glm::vec3(0,.18f,0)}, {1.f,.55f,.15f,.8f});
    drawLine(path,{1.f,.8f,.25f,1.f});
    for (int i = 0; i < int(path.size()); ++i)
    {
      auto p = path[i];
      auto r = glm::clamp((_view.viewProjection()*glm::vec4(p,1.f)).w * .009f,.15f,3.f);
      glm::vec3 x(r,0,0), z(0,0,r);
      drawLine({p-x,p+z,p+x,p-z,p-x,p,p+glm::vec3(0,3*r,0)},
        i == _selected ? glm::vec4(1,1,1,1) : glm::vec4(1,.7f,.1f,1));
    }
    for (int i = 0; i < int(_copies.size()); ++i)
    {
      auto const& part = _copies[i];
      float y = float(_plan[i].toObject()["position"].toArray()[1].toDouble())+.18f;
      glm::vec3 center(part.center.x,y,part.center.y);
      auto f = part.direction;
      auto a = glm::vec3(f.x,0,f.y)*part.half.x;
      auto b = glm::vec3(-f.y,0,f.x)*part.half.y;
      auto color = part.role == Section ? glm::vec4(.2f,.95f,1,1) :
                   part.role == Between ? glm::vec4(1,.45f,.9f,1) : glm::vec4(1,.76f,.16f,1);
      drawLine({center-a-b,center-a+b,center+a+b,center+a-b,center-a-b},color);
      if (!(drawn & (1u << part.role))) drawLine({center-a,center+a,center+b,center-b},color);
    }
  }
}

