// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <noggit/application/Utils.hpp>
#include <noggit/project/ApplicationProject.h>
#include <noggit/ui/FontAwesome.hpp>
#include <noggit/ui/windows/noggitWindow/components/BuildMapListComponent.hpp>
#include <noggit/ui/windows/noggitWindow/NoggitWindow.hpp>
#include <noggit/ui/windows/noggitWindow/widgets/MapListItem.hpp>
#include <noggit/World.h>
#include <noggit/Log.h>
#include <noggit/database/ClientDatabase.h>

#include <blizzard-database-library/include/BlizzardDatabase.h>

#include <QAction>
#include <QListWidgetItem>
#include <QMenu>
#include <QMessageBox>
#include <QObject>

#include <exception>
#include <initializer_list>
#include <string>
using namespace Noggit::Ui::Component;

namespace
{
  std::string shadowWorldFirstTextValue(BlizzardDatabaseLib::Structures::BlizzardDatabaseRow const& record,
                                        std::initializer_list<char const*> names)
  {
    for (char const* name : names)
    {
      auto it = record.Columns.find(name);
      if (it == record.Columns.end())
        continue;

      if (!it->second.Value.empty())
        return it->second.Value;

      for (auto const& value : it->second.Values)
        if (!value.empty())
          return value;
    }

    return {};
  }

  int shadowWorldIntValueOr(BlizzardDatabaseLib::Structures::BlizzardDatabaseRow const& record,
                            char const* name, int fallback)
  {
    auto it = record.Columns.find(name);
    if (it == record.Columns.end() || it->second.Value.empty())
      return fallback;

    try
    {
      return std::stoi(it->second.Value);
    }
    catch (...)
    {
      return fallback;
    }
  }
}
void BuildMapListComponent::buildMapList(Noggit::Ui::Windows::NoggitWindow* parent)
{
  {
    QSignalBlocker const blocker(parent->_continents_table);
    parent->_continents_table->clear(); // // calls itemSelectionChanged
  }

  const auto& table = std::string("Map");
  try
  {
  auto map_table = ClientDatabase::getTable(table);

  auto iterator = map_table.Records();
  auto pinned_maps = std::vector<Widget::MapListData>();
  auto maps = std::vector<Widget::MapListData>();
  while (iterator.HasRecords())
  {
    BlizzardDatabaseLib::Structures::BlizzardDatabaseRow record;
    try
    {
      record = iterator.Next();
    }
    catch (std::exception const& e)
    {
      LogError << "Skipping unreadable Map.db2 record while building map list: " << e.what() << std::endl;
      continue;
    }

    if (record.RecordId < 0)
      continue;

    try
    {      Widget::MapListData map_list_data{};

      auto map_name = shadowWorldFirstTextValue(record, {"MapName_lang", "MapName_lang_enUS", "MapName_lang_enGB", "MapName", "Directory", "InternalName"});
      if (map_name.empty())
        map_name = std::to_string(record.RecordId);

      map_list_data.map_name = QString::fromUtf8(map_name.c_str());
      map_list_data.map_id = record.RecordId;
      map_list_data.map_type_id = shadowWorldIntValueOr(record, "InstanceType", 0);
      map_list_data.expansion_id = shadowWorldIntValueOr(record, "ExpansionID", 0);

      if (map_list_data.map_type_id < 0 || map_list_data.map_type_id > 5 || !World::IsEditableWorld(record))
        continue;

      map_list_data.wmo_map = (World::IsWMOWorld(record));

      auto project_pinned_maps = parent->_project->PinnedMaps;

      auto pinned_map_found = std::find_if(std::begin(project_pinned_maps), std::end(project_pinned_maps),
                                           [&](Project::NoggitProjectPinnedMap pinned_map)
                                         {
                                           return pinned_map.MapId == map_list_data.map_id;
                                         });

      if (pinned_map_found != std::end(project_pinned_maps))
      {
        map_list_data.pinned = true;
        pinned_maps.push_back(map_list_data);
      }
      else
      {
        maps.push_back(map_list_data);
      }
    }
    catch (std::exception const& e)
    {
      LogError << "Skipping invalid Map.db2 record " << record.RecordId << " while building map list: " << e.what() << std::endl;
      continue;
    }
  }

  pinned_maps.insert(pinned_maps.end(), maps.begin(), maps.end());

  for (auto const& map: pinned_maps)
  {
    auto map_list_item = new Widget::MapListItem(map, parent->_continents_table);
    auto item = new QListWidgetItem(parent->_continents_table);

    if (map.pinned)
    {
      QObject::connect(map_list_item, &QListWidget::customContextMenuRequested,
                       [=](const QPoint& pos)
                       {
                         QMenu context_menu(map_list_item->tr("Context menu"), map_list_item);

                         QAction action_1(QObject::tr("Unpin Map"), map_list_item);
                         auto icon = QIcon();
                         icon.addPixmap(FontAwesomeIcon(FontAwesome::star).pixmap(QSize(16, 16)));
                         action_1.setIcon(icon);

                         QObject::connect(&action_1, &QAction::triggered, [=]()
                         {
                           parent->handleEventMapListContextMenuUnpinMap(map.map_id);
                         });

                         context_menu.addAction(&action_1);
                         context_menu.exec(map_list_item->mapToGlobal(pos));
                       });
    }
    else
    {
      QObject::connect(map_list_item, &QListWidget::customContextMenuRequested,
                       [=](const QPoint& pos)
                       {
                         QMenu context_menu(map_list_item->tr("Context menu"), map_list_item);
                         QAction action_1(QObject::tr("Pin Map"), map_list_item);
                         auto icon = QIcon();
                         icon.addPixmap(FontAwesomeIcon(FontAwesome::star).pixmap(QSize(16, 16)));
                         action_1.setIcon(icon);

                         QObject::connect(&action_1, &QAction::triggered, [=]()
                         {
                           parent->handleEventMapListContextMenuPinMap(map.map_id, map.map_name.toStdString());
                         });

                         context_menu.addAction(&action_1);
                         context_menu.exec(map_list_item->mapToGlobal(pos));
                       });
    }

    item->setSizeHint(map_list_item->minimumSizeHint());
    item->setData(Qt::UserRole, QVariant(map.map_id));
    parent->_continents_table->setItemWidget(item, map_list_item);
  }
  }
  catch (std::exception const& e)
  {
    LogError << "Could not build map list: " << e.what() << std::endl;
    QMessageBox::warning(parent, QObject::tr("Map list unavailable"),
                         QObject::tr("The client Map database could not be loaded:\n%1")
                           .arg(QString::fromUtf8(e.what())));
  }
}
