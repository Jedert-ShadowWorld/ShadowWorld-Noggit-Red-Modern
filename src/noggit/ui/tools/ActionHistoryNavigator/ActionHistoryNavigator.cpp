// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include "ActionHistoryNavigator.hpp"
#include <noggit/ActionManager.hpp>
#include <noggit/Action.hpp>

#include <QLabel>
#include <QListWidget>
#include <QVBoxLayout>
#include <QDateTime>

using namespace Noggit::Ui::Tools;
using namespace Noggit::Ui;

ActionHistoryNavigator::ActionHistoryNavigator(QWidget* parent)
: QWidget(parent)
{
  auto action_mgr = NOGGIT_ACTION_MGR;

  auto layout = new QVBoxLayout(this);

  _stack_size_label = new QLabel(this);

  layout->addWidget(_stack_size_label);

  _action_stack = new QListWidget(this);
  layout->addWidget(_action_stack);
  _action_stack->setSelectionMode(QAbstractItemView::SingleSelection);
  _action_stack->setSelectionBehavior(QAbstractItemView::SelectRows);
  _action_stack->setSelectionRectVisible(true);
  _action_stack->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  _action_stack->setResizeMode(QListView::Adjust);


  connect(action_mgr, &Noggit::ActionManager::popBack, this, &ActionHistoryNavigator::popBack);
  connect(action_mgr, &Noggit::ActionManager::popFront, this, &ActionHistoryNavigator::popFront);
  connect(action_mgr, &Noggit::ActionManager::addedAction, this, &ActionHistoryNavigator::pushAction);
  connect(action_mgr, &Noggit::ActionManager::purged, this, &ActionHistoryNavigator::purge);
  connect(action_mgr, &Noggit::ActionManager::currentActionChanged, this, &ActionHistoryNavigator::changeCurrentAction);

  // The manager outlives the toolbar. A newly created navigator may already
  // have undo and redo entries, even if its popup has never been displayed.
  connect(_action_stack, &QListWidget::itemClicked, this, [this, action_mgr](QListWidgetItem* item) {
    int const row = _action_stack->row(item);
    if (row < 0 || action_mgr->getCurrentAction()) return;
    if (std::size_t(_action_stack->count()) != action_mgr->getActionStack()->size())
    {
      rebuild();
      return;
    }
    unsigned const index = unsigned(_action_stack->count() - 1 - row);
    action_mgr->setCurrentAction(index);
    emit currentActionChanged(index);
  });
  rebuild();
}

void ActionHistoryNavigator::rebuild()
{
  _action_stack->clear();
  auto* mgr = NOGGIT_ACTION_MGR;
  for (auto* action : *mgr->getActionStack())
    if (action != mgr->getCurrentAction()) pushAction(action);
  changeCurrentAction(unsigned(mgr->redoDepth()));
}

void ActionHistoryNavigator::pushAction(Noggit::Action* action)
{
  QString label = QDateTime::currentDateTime().toString("hh:mm:ss ap");
  if (action->getFlags() & ActionFlags::eCHUNKS_TERRAIN)
  {
    label += tr(" | Terrain");
  }
  if (action->getFlags() & ActionFlags::eCHUNKS_AREAID)
  {
      label += tr(" | Area ID");
  }
  if (action->getFlags() & ActionFlags::eCHUNKS_HOLES)
  {
      label += tr(" | Holes");
  }
  if (action->getFlags() & ActionFlags::eCHUNKS_VERTEX_COLOR)
  {
      label += tr(" | Vertex Color");
  }
  if (action->getFlags() & ActionFlags::eCHUNKS_WATER)
  {
      label += tr(" | Liquid");
  }
  if (action->getFlags() & ActionFlags::eCHUNKS_TEXTURE)
  {
      label += tr(" | Textures");
  }
  if (action->getFlags() & ActionFlags::eOBJECTS_REMOVED)
  {
      label += tr(" | Objects Removed");
  }
  if (action->getFlags() & ActionFlags::eOBJECTS_ADDED)
  {
      label += tr(" | Objects Added");
  }
  if (action->getFlags() & ActionFlags::eOBJECTS_TRANSFORMED)
  {
      label += tr(" | Objects Transformed");
  }
  if (action->getFlags() & ActionFlags::eCHUNKS_FLAGS)
  {
      label += tr(" | Chunk Flags");
  }
  if (action->getFlags() & ActionFlags::eVERTEX_SELECTION)
  {
      label += tr(" | Vertex Selection");
  }
  if (action->getFlags() & ActionFlags::eCHUNK_SHADOWS)
  {
      label += tr(" | Shadows");
  }
  if (action->getFlags() & ActionFlags::eCHUNK_DOODADS_EXCLUSION)
  {
      label += tr(" | Ground Effects Exclusion");
  }
  if (action->getFlags() & ActionFlags::eCHUNK_GROUND_EFFECT)
  {
      label += tr(" | Grass brush");
  }
  if (action->getFlags() & ActionFlags::eCHUNKS_LAYERINFO)
  {
      label += tr(" | Texture Layer Info"); // todo : separate anim & ground effect?
  }

  _action_stack->addItem(label);
  updateStackSizeLabel();
}

void ActionHistoryNavigator::popFront()
{
  delete _action_stack->takeItem(0);
  updateStackSizeLabel();
}

void ActionHistoryNavigator::popBack()
{
  // takeItem returns nullptr for a missing row. Never dereference a removed
  // row's widget when branching history after Undo.
  delete _action_stack->takeItem(_action_stack->count() - 1);
  updateStackSizeLabel();
}

void ActionHistoryNavigator::purge()
{
  _action_stack->clear();
  updateStackSizeLabel();
}

void ActionHistoryNavigator::changeCurrentAction(unsigned index)
{
  auto* mgr = NOGGIT_ACTION_MGR;
  if (!mgr->getCurrentAction() && std::size_t(_action_stack->count()) != mgr->getActionStack()->size())
  {
    rebuild();
    return;
  }
  int count = _action_stack->count();
  _action_stack->setCurrentRow(index < unsigned(count) ? count - 1 - int(index) : -1);
  updateStackSizeLabel();
}

void ActionHistoryNavigator::updateStackSizeLabel()
{
  _stack_size_label->setText(tr("Actions %1 / %2").arg(_action_stack->count()).arg(NOGGIT_ACTION_MGR->limit()));
}
