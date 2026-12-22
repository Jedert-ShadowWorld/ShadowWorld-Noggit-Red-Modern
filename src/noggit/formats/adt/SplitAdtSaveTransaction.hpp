// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <QByteArray>
#include <QString>
#include <functional>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace Noggit::Formats::ADT::SplitAdtSave
{
  struct Part
  {
    QString path; // Project-relative split ADT or its retained LOD reference.
    QByteArray bytes;
  };
  struct TileParts
  {
    QString root;
    std::vector<Part> parts;
    std::map<QString, std::uint32_t> materialIds{};
  };
  struct SharedPart
  {
    Part next;
    std::optional<QByteArray> previous; // nullopt means no loose project file existed.
  };
  using LogCallback = std::function<void(QString const&)>;

  // A committed journal is the rollback boundary. Until it is removed, reopening
  // restores the previous complete tile. This protects against process termination,
  // not external deletion of the journal or power-loss durability of the filesystem.
  void save(QString const& project, QString const& root, std::vector<Part> const& parts, LogCallback const& log);
  std::vector<QString> saveGroup(QString const& project, std::vector<TileParts> const& tiles, LogCallback const& log,
                                 std::vector<SharedPart> const& registration = {});
  bool recover(QString const& project, QString const& root, LogCallback const& log);
  void recoverAll(QString const& project, LogCallback const& log);
}
