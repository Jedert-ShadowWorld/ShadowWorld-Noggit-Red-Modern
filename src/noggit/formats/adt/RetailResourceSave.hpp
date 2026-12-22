// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include "SplitAdtSaveTransaction.hpp"
#include <Listfile.hpp>
#include <QJsonObject>
#include <QStringList>
#include <cstdint>
#include <map>

namespace Noggit::Formats::ADT::RetailResourceSave
{
  // A null pointer means a normal desktop save. A mapping command can only use
  // the explicit assignments attached to that command's preview.
  struct MappingRequest
  {
    QJsonObject fileDataIds;
    QStringList missing;
  };
  extern thread_local MappingRequest* mappingRequest;
  using MaterialIds = std::map<QString, std::uint32_t>;
  class MaterialSession
  {
    MaterialIds ids;
    MaterialIds* previous;
  public:
    MaterialSession();
    ~MaterialSession();
    MaterialSession(MaterialSession const&) = delete;
    MaterialSession& operator=(MaterialSession const&) = delete;
  };
  MaterialIds materialFileIds(QString const& project, QStringList const& paths);

  // Returns no row for path-addressed maps. Keys are canonical lowercase paths.
  // A zero value means this tile has no client reference to that role.
  using TileFileIds = std::optional<std::map<QString, std::uint32_t>>;
  TileFileIds tileFileIds(QString const& root);
  std::optional<BlizzardArchive::Listfile::FileKey> sourceKey(TileFileIds const& ids, std::string const& path);
  // Export the saved loose tile overrides and their direct project dependencies.
  QJsonObject stageClientPackage(QString const& project, QStringList const& roots);
  std::vector<QString> saveGroup(QString const& project, std::vector<SplitAdtSave::TileParts> const& tiles,
                                 SplitAdtSave::LogCallback const& log,
                                 std::optional<SplitAdtSave::SharedPart> const& wdtUpdate = std::nullopt,
                                 std::function<void()> const& beforeCommit = {});
}
