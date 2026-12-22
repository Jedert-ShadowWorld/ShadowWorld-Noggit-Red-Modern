// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "SplitAdtSaveTransaction.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QtEndian>

#include <algorithm>
#include <memory>
#include <map>
#include <set>
#include <stdexcept>

namespace Noggit::Formats::ADT::SplitAdtSave
{
  namespace
  {
    constexpr qint64 maxJournalSize = 512LL * 1024 * 1024;
    constexpr int maxHeaderSize = 64 * 1024;
    constexpr int maxParts = 16;
    constexpr int maxTiles = 64;
    QByteArray const magic("NGADT001", 8);

    [[noreturn]] void fail(QString const& stage, QString const& path, QString const& reason)
    {
      throw std::runtime_error(("Split ADT " + stage + " [" + path + "]: " + reason).toStdString());
    }

    QString fileError(QFileDevice const& file)
    {
      return QString("Qt file error %1: %2").arg(static_cast<int>(file.error())).arg(file.errorString());
    }

    QString relativePath(QString path)
    {
      path.replace('\\', '/');
      if (path.isEmpty() || QDir::isAbsolutePath(path) || path.contains(':')
          || path.split('/').contains("..") || path.split('/').contains(".")
          || path.contains(QChar::Null))
        fail("validate path", path, "expected a project-relative path without traversal");
      return QDir::cleanPath(path).toLower();
    }

    QString rootPath(QString const& path)
    {
      auto const root = relativePath(path);
      if (!QRegularExpression("^world/maps/[^/]+/[^/]+\\.adt$").match(root).hasMatch())
        fail("validate root", root, "expected a map ROOT ADT path");
      return root;
    }

    bool allowedPart(QString const& root, QString const& path)
    {
      auto const base = root.left(root.size() - 4);
      for (auto const* suffix : {".adt", "_tex0.adt", "_obj0.adt", "_obj1.adt", "_lod.adt"})
        if (path == base + suffix) return true;
      auto const map = QFileInfo(QFileInfo(root).path()).fileName();
      auto const stem = QFileInfo(root).completeBaseName();
      auto const far = "world/maptextures/" + map + "/" + stem;
      if (path == far + ".blp" || path == far + "_n.blp") return true;
      if (stem.startsWith(map + "_")
          && path == "world/minimaps/" + map + "/map" + stem.mid(map.size() + 1) + ".blp") return true;
      auto const reference = ".noggit/lod-reference/" + root;
      return path == reference + ".root" || path == reference + ".lod" || path == reference + ".json";
    }

    bool sharedPath(QString const& root, QString const& path)
    {
      auto const directory = QFileInfo(root).path();
      return path == "custom-listfile.csv" || path == directory + '/' + QFileInfo(directory).fileName() + ".wdt";
    }

    QString digest(QByteArray const& bytes)
    {
      return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    }

    QString directory(QString const& project)
    {
      return QDir(project).absoluteFilePath(".noggit/adt-save");
    }

    QString journalPath(QString const& project, QString const& root)
    {
      return QDir(directory(project)).filePath(digest(root.toUtf8()) + ".txn");
    }

    QString groupJournalPath(QString const& project, QString const& root)
    {
      return QDir(directory(project)).filePath(digest(QFileInfo(root).path().toUtf8()) + ".group.txn");
    }

    // A journal must not redirect recovery through a symlink/junction outside
    // the selected project. Check the closest existing parent before creating it.
    QString destination(QString const& project, QString const& relative)
    {
      auto const projectRoot = QFileInfo(project).canonicalFilePath();
      auto const path = QDir(project).absoluteFilePath(relative);
      QFileInfo parent(path);
      while (!parent.exists())
      {
        auto const next = QFileInfo(parent.absolutePath());
        if (next.absoluteFilePath() == parent.absoluteFilePath()) break;
        parent = next;
      }
      auto const resolved = parent.canonicalFilePath();
      auto const sensitivity =
#ifdef Q_OS_WIN
        Qt::CaseInsensitive;
#else
        Qt::CaseSensitive;
#endif
      if (projectRoot.isEmpty() || resolved.isEmpty()
          || (resolved.compare(projectRoot, sensitivity) != 0
              && !resolved.startsWith(projectRoot + '/', sensitivity)))
        fail("validate destination", path, "path resolves outside the selected project");
      return path;
    }

    QByteArray read(QString const& path)
    {
      QFile file(path);
      if (!file.open(QIODevice::ReadOnly)) fail("read", path, fileError(file));
      if (file.size() > maxJournalSize) fail("read", path, "file exceeds the split-ADT transaction limit");
      auto const bytes = file.readAll();
      if (file.error() != QFileDevice::NoError || bytes.size() != file.size())
        fail("read", path, fileError(file));
      return bytes;
    }

    void stage(QSaveFile& file, QByteArray const& bytes)
    {
      file.setDirectWriteFallback(false);
      if (!file.open(QIODevice::WriteOnly)) fail("stage/open", file.fileName(), fileError(file));
      auto const written = file.write(bytes);
      if (written != bytes.size())
        fail("stage/write", file.fileName(), QString("%1/%2 bytes; %3").arg(written).arg(bytes.size()).arg(fileError(file)));
    }

    void commit(QSaveFile& file, LogCallback const& log, QString const& phase)
    {
      log("[ADT transaction] " + phase + ": " + file.fileName());
      if (!file.commit()) fail(phase, file.fileName(), fileError(file));
    }

    struct Entry
    {
      QString path;
      bool existed = false;
      QByteArray original;
      QString previousHash;
      QString nextHash;
      std::unique_ptr<QSaveFile> staged;
    };

    void writeJournal(QString const& path, std::set<QString> const& roots, std::vector<Entry> const& entries)
    {
      QJsonArray parts;
      qint64 payloadSize = 0;
      for (auto const& entry : entries)
      {
        parts.append(QJsonObject{{"path", entry.path}, {"existed", entry.existed},
          {"size", entry.original.size()}, {"previous", entry.previousHash}, {"next", entry.nextHash}});
        payloadSize += entry.original.size();
      }
      QJsonObject metadata{{"version", 1}, {"root", *roots.begin()}, {"parts", parts}};
      if (roots.size() > 1)
      {
        QJsonArray group;
        for (auto const& root : roots) group.append(root);
        metadata.insert("tiles", group);
      }
      auto const header = QJsonDocument(metadata).toJson(QJsonDocument::Compact);
      if (header.size() > maxHeaderSize || payloadSize + header.size() + 12 > maxJournalSize)
        fail("journal", path, "tile exceeds the recovery journal limit");
      QSaveFile file(path);
      auto const size = qToLittleEndian<quint32>(header.size());
      QByteArray prefix = magic;
      prefix.append(reinterpret_cast<char const*>(&size), sizeof(size));
      prefix.append(header);
      stage(file, prefix);
      for (auto const& entry : entries)
        if (file.write(entry.original) != entry.original.size()) fail("journal/write", path, fileError(file));
      if (!file.commit()) fail("journal/commit", path, fileError(file));
    }

    std::vector<Entry> readJournal(QString const& path, QString const& root)
    {
      auto const bytes = read(path);
      if (bytes.size() < 12 || bytes.left(8) != magic) fail("recover", path, "invalid journal signature; file preserved");
      auto const headerSize = qFromLittleEndian<quint32>(reinterpret_cast<uchar const*>(bytes.constData() + 8));
      if (headerSize > maxHeaderSize || headerSize > bytes.size() - 12) fail("recover", path, "invalid journal header size; file preserved");
      QJsonParseError error;
      auto const document = QJsonDocument::fromJson(bytes.mid(12, headerSize), &error);
      auto const header = document.object();
      auto const parts = header.value("parts").toArray();
      std::set<QString> roots{root};
      if (header.contains("tiles"))
      {
        auto const group = header.value("tiles").toArray();
        if (group.size() < 2 || group.size() > maxTiles)
          fail("recover", path, "invalid tile group; file preserved");
        roots.clear();
        for (auto const& item : group)
        {
          auto const tileRoot = rootPath(item.toString());
          if (QFileInfo(root).path() != QFileInfo(tileRoot).path() || !roots.insert(tileRoot).second)
            fail("recover", path, "invalid tile group member; file preserved");
        }
        if (*roots.begin() != root)
          fail("recover", path, "invalid tile group root; file preserved");
      }
      if (error.error != QJsonParseError::NoError || !document.isObject()
          || header.value("version").toInt() != 1 || header.value("root").toString() != root
          || !header.value("parts").isArray() || parts.isEmpty()
          || static_cast<std::size_t>(parts.size()) > roots.size() * maxParts + 2)
        fail("recover", path, "invalid journal metadata; file preserved");
      std::vector<Entry> entries;
      std::set<QString> names;
      qint64 offset = 12 + headerSize;
      QRegularExpression const hashPattern("^[a-f0-9]{64}$");
      for (auto const& value : parts)
      {
        auto const object = value.toObject();
        auto const size = object.value("size").toDouble(-1);
        Entry entry;
        entry.path = relativePath(object.value("path").toString());
        entry.existed = object.value("existed").toBool();
        entry.previousHash = object.value("previous").toString();
        entry.nextHash = object.value("next").toString();
        auto const owned = std::any_of(roots.begin(), roots.end(),
          [&](auto const& tileRoot) { return allowedPart(tileRoot, entry.path); });
        bool const shared = QFileInfo(path).fileName() == "registration.txn" && sharedPath(root, entry.path);
        if ((!owned && !shared) || !names.insert(entry.path).second
            || !object.value("existed").isBool() || size < 0 || size > bytes.size() - offset
            || size != static_cast<qint64>(size) || (!entry.existed && size != 0)
            || !hashPattern.match(entry.previousHash).hasMatch() || !hashPattern.match(entry.nextHash).hasMatch())
          fail("recover", path, "invalid journal part; file preserved");
        entry.original = bytes.mid(static_cast<int>(offset), static_cast<int>(size));
        offset += static_cast<qint64>(size);
        if (digest(entry.original) != entry.previousHash)
          fail("recover", path, "backup checksum mismatch for " + entry.path + "; file preserved");
        entries.push_back(std::move(entry));
      }
      if (offset != bytes.size()) fail("recover", path, "unexpected trailing journal data; file preserved");
      return entries;
    }

    QString journalRoot(QString const& path)
    {
      QFile file(path);
      if (!file.open(QIODevice::ReadOnly)) fail("read", path, fileError(file));
      auto const prefix = file.read(12);
      if (prefix.size() != 12 || prefix.left(8) != magic)
        fail("recover", path, "invalid journal signature; file preserved");
      auto const size = qFromLittleEndian<quint32>(reinterpret_cast<uchar const*>(prefix.constData() + 8));
      if (size > maxHeaderSize || size > file.size() - 12)
        fail("recover", path, "invalid journal header size; file preserved");
      return rootPath(QJsonDocument::fromJson(file.read(size)).object().value("root").toString());
    }

    bool recoverLocked(QString const& project, QString const& root, QString const& journal, LogCallback const& log)
    {
      if (!QFileInfo::exists(journal)) return false;
      auto const entries = readJournal(journal, root);
      // Validate every target before restoring any. A user/tool may have edited
      // files since the interruption; never silently replace those new edits.
      for (auto const& entry : entries)
      {
        auto const path = destination(project, entry.path);
        if (!QFileInfo::exists(path)) continue;
        auto const hash = digest(read(path));
        if (hash != entry.nextHash && (!entry.existed || hash != entry.previousHash))
          fail("recover/conflict", path, "file differs from both transaction versions; recovery journal preserved: " + journal);
      }
      log("[ADT transaction] Recovery begin: " + root);
      for (auto const& entry : entries)
      {
        auto const path = destination(project, entry.path);
        if (!entry.existed)
        {
          if (QFileInfo::exists(path))
          {
            QFile file(path);
            if (!file.remove()) fail("recover/remove", path, fileError(file));
          }
        }
        else if (!QFileInfo::exists(path) || digest(read(path)) != entry.previousHash)
        {
          if (!QDir().mkpath(QFileInfo(path).absolutePath())) fail("recover/mkdir", path, "cannot create destination directory");
          QSaveFile file(path);
          stage(file, entry.original);
          commit(file, log, "recover/commit");
        }
      }
      QFile file(journal);
      if (!file.remove()) fail("recover/cleanup", journal, fileError(file));
      log("[ADT transaction] Recovery complete: " + root);
      return true;
    }

    void acquire(QLockFile& lock, QString const& journal)
    {
      lock.setStaleLockTime(0); // Dead-process locks can be removed; age alone is not sufficient.
      if (!lock.tryLock(0)) fail("lock", journal, "another writer owns this tile, or the transaction lock is unavailable");
    }
  }

  bool recover(QString const& project, QString const& inputRoot, LogCallback const& log)
  {
    auto const root = rootPath(inputRoot);
    auto const journal = journalPath(project, root);
    auto const group = groupJournalPath(project, root);
    auto const registry = QDir(directory(project)).filePath("registration.txn");
    if (!QFileInfo::exists(journal) && !QFileInfo::exists(group) && !QFileInfo::exists(registry)) return false;
    destination(project, ".noggit/adt-save");
    QLockFile projectLock(registry + ".lock");
    acquire(projectLock, registry);
    QLockFile mapLock(group + ".lock");
    acquire(mapLock, group);
    bool recovered = QFileInfo::exists(registry) && recoverLocked(project, journalRoot(registry), registry, log);
    if (QFileInfo::exists(group))
    {
      auto const primary = journalRoot(group);
      if (groupJournalPath(project, primary) != group)
        fail("recover", group, "journal name/map mismatch; file preserved");
      recovered = recoverLocked(project, primary, group, log) || recovered;
    }
    QLockFile lock(journal + ".lock");
    acquire(lock, journal);
    return recoverLocked(project, root, journal, log) || recovered;
  }

  void recoverAll(QString const& project, LogCallback const& log)
  {
    QDir dir(directory(project));
    if (!dir.exists()) return;
    destination(project, ".noggit/adt-save");
    auto const registry = dir.filePath("registration.txn");
    QLockFile projectLock(registry + ".lock");
    acquire(projectLock, registry);
    if (QFileInfo::exists(registry)) recoverLocked(project, journalRoot(registry), registry, log);
    for (auto const& name : dir.entryList({"*.txn"}, QDir::Files, QDir::Name))
    {
      auto const path = dir.filePath(name);
      QLockFile lock(path + ".lock");
      acquire(lock, path);
      if (!QFileInfo::exists(path)) continue;
      auto const root = journalRoot(path);
      auto const expected = name.endsWith(".group.txn") ? groupJournalPath(project, root) : journalPath(project, root);
      if (QFileInfo(expected).fileName() != name) fail("recover", path, "journal name/root mismatch; file preserved");
      recoverLocked(project, root, path, log);
    }
  }

  std::vector<QString> saveGroup(QString const& project, std::vector<TileParts> const& tiles, LogCallback const& log,
                                 std::vector<SharedPart> const& registration)
  {
    if (tiles.empty()) return {};
    std::map<QString, std::vector<Part> const*> byRoot;
    for (auto const& tile : tiles)
    {
      auto const root = rootPath(tile.root);
      if (tile.parts.size() > maxParts || !byRoot.emplace(root, &tile.parts).second)
        fail("validate", root, "duplicate tile or too many split ADT parts");
    }
    auto const& root = byRoot.begin()->first;
    if (byRoot.size() > maxTiles || QFileInfo(root).path() != QFileInfo(byRoot.rbegin()->first).path())
      fail("validate", root, "expected up to 64 tiles from the same map");
    auto const group = groupJournalPath(project, root);
    auto const registry = QDir(directory(project)).filePath("registration.txn");
    if (registration.empty() && !QFileInfo::exists(registry) && tiles.size() == 1 && tiles.front().parts.empty()
        && !QFileInfo::exists(journalPath(project, root)) && !QFileInfo::exists(group)) return {};
    destination(project, ".noggit/adt-save");
    if (!QDir().mkpath(directory(project))) fail("journal/mkdir", directory(project), "cannot create recovery directory");
    QLockFile projectLock(registry + ".lock");
    acquire(projectLock, registry);
    if (QFileInfo::exists(registry))
    {
      recoverLocked(project, journalRoot(registry), registry, log);
      fail("save", root, "an interrupted FileDataID registration was recovered; reopen the project before retrying");
    }
    QLockFile mapLock(group + ".lock");
    acquire(mapLock, group);
    if (QFileInfo::exists(group))
    {
      auto const primary = journalRoot(group);
      if (groupJournalPath(project, primary) != group)
        fail("recover", group, "journal name/map mismatch; file preserved");
      recoverLocked(project, primary, group, log);
      fail("save", root, "an interrupted tile group was recovered; reload the tiles before retrying");
    }
    auto const journal = !registration.empty() ? registry : tiles.size() == 1 ? journalPath(project, root) : group;
    std::vector<std::unique_ptr<QLockFile>> locks;
    std::set<QString> roots;
    for (auto const& [tileRoot, parts] : byRoot)
    {
      auto const tileJournal = journalPath(project, tileRoot);
      auto lock = std::make_unique<QLockFile>(tileJournal + ".lock");
      acquire(*lock, tileJournal);
      locks.push_back(std::move(lock));
      roots.insert(tileRoot);
    }
    for (auto const& tileRoot : roots)
      if (recoverLocked(project, tileRoot, journalPath(project, tileRoot), log))
        fail("save", tileRoot, "an interrupted transaction was recovered; reload the tiles before retrying");
    std::vector<Entry> entries;
    std::set<QString> names;
    auto stagePart = [&](QString const& tileRoot, Part const& part, SharedPart const* shared)
    {
      Entry entry;
      entry.path = relativePath(part.path);
      bool const owned = shared ? sharedPath(tileRoot, entry.path) : allowedPart(tileRoot, entry.path);
      if (!owned || !names.insert(entry.path).second)
        fail("validate", entry.path, "not a unique part of this tile");
      auto const path = destination(project, entry.path);
      entry.existed = QFileInfo::exists(path);
      if (entry.existed) entry.original = read(path);
      if (shared && (entry.existed != shared->previous.has_value()
                     || (entry.existed && entry.original != *shared->previous)))
        fail("register", entry.path, "changed while assigning FileDataIDs; reload and retry");
      if (entry.existed && entry.original == part.bytes) return;
      if (!QDir().mkpath(QFileInfo(path).absolutePath())) fail("stage/mkdir", path, "cannot create destination directory");
      entry.previousHash = digest(entry.original);
      entry.nextHash = digest(part.bytes);
      entry.staged = std::make_unique<QSaveFile>(path);
      stage(*entry.staged, part.bytes);
      entries.push_back(std::move(entry));
    };
    for (auto const& [tileRoot, parts] : byRoot)
      for (auto const& part : *parts) stagePart(tileRoot, part, nullptr);
    for (auto const& shared : registration) stagePart(root, shared.next, &shared);
    if (entries.empty()) return {};
    writeJournal(journal, roots, entries);
    log(QString("[ADT transaction] Prepared %1 part(s): %2").arg(entries.size()).arg(root));
    try
    {
      for (auto& entry : entries) commit(*entry.staged, log, "commit");
      log("[ADT transaction] Commit complete; finishing: " + root);
      QFile file(journal);
      if (!file.remove()) fail("cleanup", journal, fileError(file));
    }
    catch (std::exception const& error)
    {
      auto message = QString::fromUtf8(error.what());
      for (auto& entry : entries) entry.staged.reset();
      try { recoverLocked(project, root, journal, log); }
      catch (std::exception const& recovery) { message += "; recovery pending: " + QString::fromUtf8(recovery.what()); }
      throw std::runtime_error(message.toStdString());
    }
    log("[ADT transaction] Committed: " + root);
    std::vector<QString> written;
    written.reserve(entries.size());
    for (auto const& entry : entries) written.push_back(entry.path);
    return written;
  }

  void save(QString const& project, QString const& root, std::vector<Part> const& parts, LogCallback const& log)
  {
    saveGroup(project, {{root, parts}}, log);
  }
}
