// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "RetailResourceSave.hpp"
#include <noggit/formats/RetailWorldTables.hpp>
#include <noggit/application/NoggitApplication.hpp>
#include <ClientData.hpp>
#include <ClientFile.hpp>
#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileInfo>
#include <QHeaderView>
#include <QMessageBox>
#include <QJsonArray>
#include <QLockFile>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTableWidget>
#include <QThread>
#include <QUuid>
#include <QVBoxLayout>
#include <map>
#include <set>

namespace Noggit::Formats::ADT::RetailResourceSave
{
  namespace Tables = RetailWorldTables;
  using Role = Tables::TileFile;
  thread_local MappingRequest* mappingRequest = nullptr;

  namespace
  {
    [[noreturn]] void refuse(QString const& reason) { throw std::runtime_error(reason.toStdString()); }

    QString normalized(QString path) { return path.replace('\\', '/').toLower(); }

    struct Address
    {
      QString wdt;
      unsigned x, z;
      std::array<QString, 8> paths;
    };

    Address address(QString const& input)
    {
      static QRegularExpression const pattern("^world/maps/([^/]+)/([^/]+)_([0-9]{1,2})_([0-9]{1,2})\\.adt$");
      auto const root = normalized(input);
      auto const match = pattern.match(root);
      auto const map = match.captured(1);
      auto const x = match.captured(3).toUInt(), z = match.captured(4).toUInt();
      if (!match.hasMatch() || match.captured(2) != map || x >= 64 || z >= 64)
        refuse("Invalid Retail tile path: " + root);
      auto const directory = "world/maps/" + map + '/';
      auto const base = root.left(root.size() - 4);
      auto const coordinates = match.captured(3) + '_' + match.captured(4);
      auto const far = "world/maptextures/" + map + '/' + map + '_' + coordinates;
      return {directory + map + ".wdt", x, z, {root, base + "_obj0.adt", base + "_obj1.adt",
              base + "_tex0.adt", base + "_lod.adt", far + ".blp", far + "_n.blp",
              "world/minimaps/" + map + "/map" + coordinates + ".blp"}};
    }

    std::optional<QByteArray> projectFile(QString const& project, QString const& relative)
    {
      QFile file(QDir(project).filePath(relative));
      if (!file.exists()) return std::nullopt;
      if (!file.open(QIODevice::ReadOnly)) refuse("Cannot read " + file.fileName());
      auto bytes = file.readAll();
      if (file.error() != QFileDevice::NoError || bytes.size() != file.size()) refuse("Cannot read " + file.fileName());
      return bytes;
    }

    Tables::Bytes worldTable(QString const& logicalPath)
    {
      BlizzardArchive::ClientFile source(logicalPath.toStdString(),
        Noggit::Application::NoggitApplication::instance()->clientData());
      return {source.getBuffer(), source.getBuffer() + source.getSize()};
    }

    using Ids = std::map<QString, std::uint32_t>;
    thread_local Ids* materialCache = nullptr;
    std::set<QString> validateMappings(QIODevice& source, Ids const& registrations,
                                       std::map<std::uint32_t, QString> const& assigned, QString const& name)
    {
      std::set<QString> present;
      static auto const utf8Bom = QByteArray::fromHex("efbbbf");
      while (!source.atEnd())
      {
        auto row = source.readLine().trimmed();
        if (row.startsWith(utf8Bom)) row.remove(0, 3);
        auto const separator = row.indexOf(';');
        if (separator < 1) continue;
        bool valid = false;
        auto const id = row.left(separator).toUInt(&valid);
        if (!valid || !id) continue;
        auto const path = normalized(QString::fromUtf8(row.mid(separator + 1)));
        auto const byId = assigned.find(id);
        auto const byPath = registrations.find(path);
        if ((byId != assigned.end() && byId->second != path) || (byPath != registrations.end() && byPath->second != id))
          refuse(QString("FileDataID conflict in %1: %2;%3").arg(name).arg(id).arg(path));
        if (byPath != registrations.end()) present.insert(path);
      }
      return present;
    }

    Ids askForIds(QStringList const& paths)
    {
      Ids result;
      if (mappingRequest)
      {
        for (auto const& path : paths)
        {
          auto const value = mappingRequest->fileDataIds.value(path);
          if (value.isUndefined()) mappingRequest->missing.append(path);
          else
          {
            auto const n = value.toDouble();
            if (!value.isDouble() || n < 1 || n > UINT32_MAX || n != std::floor(n))
              refuse("Expected an integer FileDataID in 1..4294967295 for " + path);
            result.emplace(path, static_cast<std::uint32_t>(n));
          }
        }
        if (!mappingRequest->missing.isEmpty())
          refuse("User-assigned FileDataIDs required: " + mappingRequest->missing.join(", "));
        return result;
      }
      if (!qApp || QThread::currentThread() != qApp->thread())
        refuse("Save on the editor thread to assign new FileDataIDs: " + paths.join(", "));
      QDialog dialog(QApplication::activeWindow());
      dialog.setWindowTitle(QObject::tr("Assign Retail FileDataIDs"));
      QVBoxLayout layout(&dialog);
      QTableWidget table(paths.size(), 2);
      table.setHorizontalHeaderLabels({QObject::tr("New game resource"), QObject::tr("FileDataID (1–4294967295)")});
      table.horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
      table.horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
      for (int i = 0; i < paths.size(); ++i)
      {
        auto* label = new QTableWidgetItem(paths[i]);
        label->setFlags(label->flags() & ~Qt::ItemIsEditable);
        table.setItem(i, 0, label);
        table.setItem(i, 1, new QTableWidgetItem());
      }
      layout.addWidget(&table);
      QDialogButtonBox buttons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
      layout.addWidget(&buttons);
      QObject::connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
      QObject::connect(&buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        Ids entries;
        std::set<std::uint32_t> values;
        for (int i = 0; i < paths.size(); ++i)
        {
          bool valid;
          auto const id = table.item(i, 1)->text().trimmed().toUInt(&valid);
          if (!valid || !id || !values.insert(id).second)
          {
            table.setCurrentCell(i, 1);
            QMessageBox::warning(&dialog, dialog.windowTitle(),
              QObject::tr("Enter a distinct FileDataID from 1 to 4294967295 for %1.").arg(paths[i]));
            return;
          }
          entries.emplace(paths[i], id);
        }
        result = std::move(entries);
        dialog.accept();
      });
      dialog.resize(700, std::min(460, 155 + paths.size() * 32));
      table.setCurrentCell(0, 1);
      if (dialog.exec() != QDialog::Accepted) refuse("FileDataID assignment cancelled.");
      return result;
    }
  }

  MaterialSession::MaterialSession() : previous(materialCache) { materialCache = &ids; }
  MaterialSession::~MaterialSession() { materialCache = previous; }

  MaterialIds materialFileIds(QString const& project, QStringList const& paths)
  {
    static QRegularExpression const pathPattern("^[^./:;\\r\\n][^:;\\r\\n]*\\.blp$");
    auto const root = QFileInfo(project).canonicalFilePath();
    QStringList missing;
    MaterialIds result;
    for (auto const& input : paths)
    {
      auto const path = normalized(input);
      QFileInfo file(QDir(project).filePath(path));
      if (root.isEmpty() || !pathPattern.match(path).hasMatch() || QDir::cleanPath(path) != path || path.split('/').contains("..")
          || !file.isFile() || !file.canonicalFilePath().startsWith(root + '/', Qt::CaseInsensitive))
        refuse("A new tileset FileDataID needs a loose project BLP: " + path);
      if (materialCache && materialCache->count(path)) result.emplace(path, materialCache->at(path));
      else if (!missing.contains(path)) missing.append(path);
    }
    if (!missing.isEmpty())
    {
      auto const ids = askForIds(missing);
      result.insert(ids.begin(), ids.end());
      if (materialCache) materialCache->insert(ids.begin(), ids.end());
    }
    return result;
  }

  TileFileIds tileFileIds(QString const& root)
  {
    auto const tile = address(root);
    auto const wdt = worldTable(tile.wdt);
    auto const maid = Tables::tileFileTable(wdt);
    if (!maid) return std::nullopt;
    Ids ids;
    for (unsigned i = 0; i < tile.paths.size(); ++i)
      ids.emplace(tile.paths[i], Tables::read(wdt, Tables::tileFileOffset(*maid, tile.x, tile.z, static_cast<Role>(i))));
    return ids;
  }

  std::optional<BlizzardArchive::Listfile::FileKey> sourceKey(TileFileIds const& ids, std::string const& path)
  {
    using Key = BlizzardArchive::Listfile::FileKey;
    if (!ids) return Key(path);
    auto const name = normalized(QString::fromStdString(path));
    auto const id = ids->at(name);
    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    if (id)
    {
      if (client->listfile()->getPath(id).empty() && !client->listfile()->getFileDataID(path)
          && client->existsOnDisk(Key(path))) return Key(path, id);
      return Key(id);
    }
    if (client->existsOnDisk(Key(path))) return Key(path);
    return std::nullopt;
  }

  QJsonObject stageClientPackage(QString const& project, QStringList const& roots)
  {
    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    if (client->version() != BlizzardArchive::ClientVersion::RETAIL || roots.isEmpty() || roots.size() > 64)
      refuse("Select between 1 and 64 saved Retail tiles.");
    auto const wdtPath = address(roots.front()).wdt;
    auto const map = QFileInfo(wdtPath).completeBaseName();
    auto const base = QFileInfo(project).canonicalFilePath();
    auto safePath = [&](QString const& relative) {
      if (base.isEmpty() || relative.isEmpty() || QDir::isAbsolutePath(relative) || relative.contains(':')
          || relative.split('/').contains("..") || QDir::cleanPath(relative) != relative)
        refuse("Invalid project path: " + relative);
      auto const path = QDir(base).filePath(relative);
      for (auto current = QFileInfo(path); current.absoluteFilePath() != base; current.setFile(current.absolutePath()))
      {
        if (current.isSymLink() || (current.exists() && !current.canonicalFilePath().startsWith(base + '/', Qt::CaseInsensitive)))
          refuse("Package path leaves the project: " + relative);
      }
      return path;
    };
    auto const lockDir = safePath(".noggit/adt-save");
    if (!QDir().mkpath(lockDir)) refuse("Cannot access the project save directory.");
    QLockFile lock(QDir(lockDir).filePath("registration.txn.lock"));
    if (!lock.tryLock() || !QDir(lockDir).entryList({"*.txn"}, QDir::Files).isEmpty())
      refuse("A project save is in progress or needs recovery. Reopen the project before staging.");
    auto const packageDir = safePath(".noggit/client-packages");
    if (!QDir().mkpath(packageDir)) refuse("Cannot create the project package directory.");
    QTemporaryDir output(QDir(packageDir).filePath(".stage-XXXXXX"));
    if (!output.isValid()) refuse("Cannot create the package staging directory.");
    QDir temp(output.path());
    std::set<QString> files;
    Ids ids;
    auto copyLoose = [&](QString const& relative) {
      auto const input = safePath(relative);
      if (!QFileInfo(input).isFile()) return false;
      if (!files.insert(relative).second) return true;
      auto const target = temp.filePath("files/" + relative);
      if (!QDir().mkpath(QFileInfo(target).absolutePath()) || !QFile::copy(input, target)) refuse("Cannot stage " + relative);
      if (auto id = client->listfile()->getFileDataID(relative.toStdString())) ids.emplace(relative, id);
      return true;
    };
    copyLoose(wdtPath);
    auto const mapBase = wdtPath.left(wdtPath.size()-4);
    copyLoose(mapBase + ".wdl");
    copyLoose(mapBase + "_occ.wdt");
    auto const wdt = worldTable(wdtPath);
    auto const maid = Tables::tileFileTable(wdt);
    std::set<std::uint32_t> dependencies;
    for (auto const& root : roots)
    {
      auto const tile = address(root);
      if (tile.wdt != wdtPath) refuse("All packaged tiles must belong to the same map.");
      bool saved = false;
      for (unsigned i = 0; i < tile.paths.size(); ++i)
      {
        auto const& path = tile.paths[i];
        if (!copyLoose(path)) continue;
        saved = true;
        if (maid)
        {
          auto const id = Tables::read(wdt, Tables::tileFileOffset(*maid, tile.x, tile.z, static_cast<Role>(i)));
          if (!id || !ids.count(path) || ids.at(path) != id) refuse("Unresolved MAID registration for " + path);
        }
        if (i < static_cast<unsigned>(Role::Obj0) || i > static_cast<unsigned>(Role::Tex0)) continue;
        auto const bytes = projectFile(temp.filePath("files"), path).value();
        Tables::Bytes data(bytes.begin(), bytes.end());
        for (auto const& chunk : Tables::chunks(data))
        {
          bool const palette = chunk.tag == "MDID" || chunk.tag == "MHID";
          bool const model = chunk.tag == "MDDF" || chunk.tag == "MLDD";
          bool const wmo = chunk.tag == "MODF" || chunk.tag == "MLMD";
          if (!palette && !model && !wmo) continue;
          auto const stride = palette ? 4u : model ? 36u : chunk.tag == "MLMD" ? 40u : 64u;
          if (chunk.size % stride) refuse("Invalid placement or texture palette in " + path);
          for (auto at = chunk.payload; at < chunk.payload + chunk.size; at += stride)
          {
            if (model && !(Tables::read(data, at + 32) & 0x00400000u)) continue;
            if (wmo && !(Tables::read(data, at + stride - 8) & 8u)) continue;
            auto const id = Tables::read(data, at);
            if (id) dependencies.insert(id);
          }
        }
      }
      if (!saved) refuse("No saved loose tile resources for " + root);
    }
    for (auto id : dependencies)
    {
      auto const path = normalized(QString::fromStdString(client->listfile()->getPath(id)));
      if (path.endsWith(".blp") || path.endsWith(".m2") || path.endsWith(".wmo")) copyLoose(path);
    }
    std::map<std::uint32_t, QString> owners;
    for (auto const& [path, id] : ids)
      if (!owners.emplace(id, path).second) refuse("Ambiguous FileDataID in selected package: " + path);
    QByteArray csv;
    if (auto custom = projectFile(project, "custom-listfile.csv"))
    {
      QBuffer buffer(&*custom);
      buffer.open(QIODevice::ReadOnly);
      auto const mapped = validateMappings(buffer, ids, owners, "custom-listfile.csv");
      for (auto const& path : mapped) csv += QByteArray::number(ids.at(path)) + ';' + path.toUtf8() + '\n';
    }
    if (!temp.mkdir("mappings")) refuse("Cannot create the package mappings directory.");
    QFile mapping(temp.filePath("mappings/" + map + ".txt"));
    if (!mapping.open(QIODevice::WriteOnly) || mapping.write(csv) != csv.size() || !mapping.flush())
      refuse("Cannot stage the client mappings.");
    mapping.close();
    auto const destination = QDir(packageDir).filePath(map + '-' + QUuid::createUuid().toString(QUuid::WithoutBraces));
    if (!QDir().rename(output.path(), destination)) refuse("Cannot finalize the client package.");
    output.setAutoRemove(false);
    QJsonArray paths;
    for (auto const& path : files) paths.append(path);
    return {{"package", destination}, {"files", paths}, {"mapping_rows", csv.count('\n')}};
  }

  std::vector<QString> saveGroup(QString const& project, std::vector<SplitAdtSave::TileParts> const& tiles,
                                 SplitAdtSave::LogCallback const& log,
                                 std::optional<SplitAdtSave::SharedPart> const& wdtUpdate,
                                 std::function<void()> const& beforeCommit)
  {
    auto publish = [&](std::vector<SplitAdtSave::SharedPart> const& shared) {
      if (beforeCommit) beforeCommit();
      return SplitAdtSave::saveGroup(project, tiles, log, shared);
    };
    if (tiles.empty() && wdtUpdate)
    {
      auto const path = normalized(wdtUpdate->next.path);
      auto const root = path.left(path.size() - 4) + "_0_0.adt";
      if (address(root).wdt != path) refuse("Invalid staged WDT path: " + path);
      // The journal is map-scoped even when the only changed file is its WDT.
      return saveGroup(project, {{root, {}}}, log, wdtUpdate, beforeCommit);
    }
    if (!wdtUpdate && std::none_of(tiles.begin(), tiles.end(), [](auto const& tile) { return !tile.parts.empty() || !tile.materialIds.empty(); }))
      return publish({});
    auto const wdtPath = address(tiles.front().root).wdt;
    if (wdtUpdate && normalized(wdtUpdate->next.path) != wdtPath) refuse("Staged WDT and tiles reference different maps");
    auto const original = wdtUpdate ? wdtUpdate->previous : projectFile(project, wdtPath);
    auto wdt = wdtUpdate ? Tables::Bytes(wdtUpdate->next.bytes.begin(), wdtUpdate->next.bytes.end()) :
               original ? Tables::Bytes(original->begin(), original->end()) : worldTable(wdtPath);
    auto commitUnlinked = [&] {
      if (wdtUpdate) return publish({*wdtUpdate});
      return publish({});
    };
    auto const maid = Tables::tileFileTable(wdt);
    auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
    auto const* listfile = client->listfile();
    struct Slot { unsigned x, z; Role role; };
    std::map<QString, Slot> emptySlots;
    Ids requested;
    QStringList missing;
    for (auto const& tile : tiles)
    {
      auto const info = address(tile.root);
      if (info.wdt != wdtPath) refuse("A Retail save group must reference one WDT");
      for (auto const& [path, id] : tile.materialIds)
      {
        auto const [it, inserted] = requested.emplace(path, id);
        if (!id || (!inserted && it->second != id)) refuse("Conflicting tileset FileDataIDs for " + path);
      }
      if (!maid) continue;
      for (auto const& part : tile.parts)
      {
        auto const path = normalized(part.path);
        auto const found = std::find(info.paths.begin(), info.paths.end(), path);
        if (found == info.paths.end()) continue; // Internal retained LOD references are not game resources.
        auto const role = static_cast<Role>(found - info.paths.begin());
        auto const existing = Tables::read(wdt, Tables::tileFileOffset(*maid, info.x, info.z, role));
        auto const known = listfile->getFileDataID(path.toStdString());
        if (existing)
        {
          if (known != existing)
            refuse(QString("Cannot publish %1: MAID references %2, project listfile resolves %3.").arg(path).arg(existing).arg(known));
          continue;
        }
        if (!emptySlots.emplace(path, Slot{info.x, info.z, role}).second) refuse("Duplicate Retail tile part: " + path);
        if (!known) missing.append(path);
      }
    }
    if (emptySlots.empty() && requested.empty()) return commitUnlinked();
    if (!missing.isEmpty())
    {
      auto const ids = askForIds(missing);
      requested.insert(ids.begin(), ids.end());
    }
    std::map<std::uint32_t, QString> assigned;
    std::set<std::uint32_t> usedIds;
    if (maid)
      for (auto i = maid->payload; i < maid->payload + maid->size; i += 4)
        usedIds.insert(Tables::read(wdt, i));
    for (auto const& [path, id] : requested)
    {
      if (emptySlots.count(path)) continue;
      if (!assigned.emplace(id, path).second || usedIds.count(id) || !listfile->getPath(id).empty()
          || listfile->getFileDataID(path.toStdString()) || client->exists(BlizzardArchive::Listfile::FileKey(id)))
        refuse(QString("FileDataID %1 is already in use; cannot assign it to %2.").arg(id).arg(path));
    }
    for (auto const& [path, slot] : emptySlots)
    {
      auto const fresh = requested.find(path);
      auto const id = fresh != requested.end() ? fresh->second : listfile->getFileDataID(path.toStdString());
      auto const owner = normalized(QString::fromStdString(listfile->getPath(id)));
      if ((!owner.isEmpty() && owner != path) || !assigned.emplace(id, path).second || usedIds.count(id)
          || (fresh != requested.end() && client->exists(BlizzardArchive::Listfile::FileKey(id))))
        refuse(QString("FileDataID %1 is already in use; cannot assign it to %2.").arg(id).arg(path));
      Tables::addTileFile(wdt, *maid, slot.x, slot.z, slot.role, id);
    }
    std::vector<SplitAdtSave::SharedPart> shared;
    if (!requested.empty())
    {
      auto const custom = projectFile(project, "custom-listfile.csv");
      auto csv = custom.value_or(QByteArray());
      QBuffer input(&csv);
      input.open(QIODevice::ReadOnly);
      auto const existing = validateMappings(input, requested, assigned, "custom-listfile.csv");
      input.close();
      QDir clientRoot(QString::fromStdString(client->path()));
      if (clientRoot.dirName().compare("_retail_", Qt::CaseInsensitive) == 0) clientRoot.cdUp();
      QDir mappings(clientRoot.filePath("mappings"));
      for (auto const& name : mappings.entryList({"*.txt", "*.csv"}, QDir::Files))
      {
        QFile file(mappings.filePath(name));
        if (!file.open(QIODevice::ReadOnly)) refuse("Cannot check FileDataID mappings in " + file.fileName());
        validateMappings(file, requested, assigned, name);
        if (file.error() != QFileDevice::NoError) refuse("Cannot read FileDataID mappings in " + file.fileName());
      }
      if (!csv.isEmpty() && !csv.endsWith('\n')) csv += '\n';
      for (auto const& [path, id] : requested)
        if (!existing.count(path)) csv += QByteArray::number(id) + ';' + path.toUtf8() + '\n';
      shared.push_back({{"custom-listfile.csv", csv}, custom});
    }
    if (!emptySlots.empty() || wdtUpdate)
      shared.push_back({{wdtPath, QByteArray(wdt.data(), static_cast<int>(wdt.size()))}, original});
    auto written = publish(shared);
    for (auto const& [path, id] : requested) client->registerProjectFile(id, path.toStdString());
    return written;
  }
}
