// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/project/MapCopies.hpp>

#include <noggit/client_data/ModernMapDB2Writer.hpp>
#include <noggit/DerivedMapState.hpp>
#include <noggit/formats/RetailWorldTables.hpp>
#include <noggit/project/CurrentProject.hpp>
#include <blizzard-archive-library/include/ClientData.hpp>
#include <blizzard-archive-library/include/ClientFile.hpp>

#include <QCryptographicHash>
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLockFile>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSpinBox>
#include <QTemporaryDir>

#include <array>
#include <cstring>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace
{
  using namespace Noggit::Formats::RetailWorldTables;
  using Info = Noggit::ClientData::MapCopyInfo;
  using Client = BlizzardArchive::ClientData;
  using Key = BlizzardArchive::Listfile::FileKey;

  [[noreturn]] void fail(QString const& message)
  {
    throw std::runtime_error(message.toStdString());
  }

  QString q(std::string const& path) { return QString::fromStdString(path); }
  Client& client() { return *Noggit::Project::CurrentProject::get()->ClientData; }
  QDir projectDir() { return QDir(q(client().projectPath())); }
  QString statePath() { return projectDir().filePath(".noggit/map-copies"); }
  QString projectListfile() { return projectDir().filePath("custom-listfile.csv"); }

  struct Asset
  {
    std::string path;
    std::uint32_t id = 0;
    std::size_t offset = 0;
    Key key() const { return id ? Key(path, id) : Key(path); }
  };

  struct Layout
  {
    Bytes wdt;
    std::map<std::string, Asset> assets;
  };

  std::string stem(Info const& map)
  {
    static QRegularExpression const directory("^[A-Za-z0-9_][A-Za-z0-9_-]{0,62}$");
    if (!directory.match(q(map.directory)).hasMatch()) fail("Invalid map directory.");
    return Client::normalizeFilenameInternal("world/maps/" + map.directory + "/" + map.directory);
  }

  std::string assetPath(Info const& map, std::string const& suffix)
  {
    auto base = stem(map);
    if (!suffix.ends_with(".blp")) return base + suffix;
    auto directory = q(map.directory).toLower();
    if (suffix.ends_with("_minimap.blp"))
    {
      static QRegularExpression const coords("^_(\\d+)_(\\d+)_minimap\\.blp$");
      auto match = coords.match(q(suffix));
      if (!match.hasMatch()) fail("Invalid minimap coordinates.");
      return QString("world/minimaps/%1/map%2_%3.blp").arg(directory)
        .arg(match.captured(1).toUInt(), 2, 10, QLatin1Char('0'))
        .arg(match.captured(2).toUInt(), 2, 10, QLatin1Char('0')).toStdString();
    }
    return QString("world/maptextures/%1/%1%2").arg(directory, q(suffix)).toStdString();
  }

  QByteArray diskBytes(QString const& file)
  {
    QFile input(file);
    if (!input.open(QIODevice::ReadOnly)) fail("Could not read " + file);
    auto bytes = input.readAll();
    if (input.error() != QFileDevice::NoError) fail("Could not finish reading " + file);
    return bytes;
  }

  QByteArray assetBytes(Asset const& ref)
  {
    BlizzardArchive::ClientFile file(ref.key(), &client());
    if (!file.getSize()) fail("Empty map asset: " + q(ref.path));
    return QByteArray(file.getBuffer(), static_cast<qsizetype>(file.getSize()));
  }

  QString diskPath(Asset const& ref) { return q(client().getDiskPath(ref.key())); }

  QString digest(QByteArray const& bytes)
  {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
  }

  // Archive assets are stable for a client build. Hash overrides, including files
  // changed by a different editor, rather than relying on timestamp resolution.
  QString fingerprint(Asset const& ref)
  {
    auto path = diskPath(ref);
    if (QFileInfo::exists(path)) return digest(diskBytes(path));
    auto id = ref.id ? ref.id : client().listfile()->getFileDataID(ref.path);
    return QString("archive:%1:%2:%3")
      .arg(Noggit::Project::CurrentProject::get()->buildId()).arg(id).arg(q(ref.path));
  }

  Layout layout(Info const& map)
  {
    auto const base = stem(map);
    auto const bytes = assetBytes({base + ".wdt", map.wdtId});
    Layout result{{bytes.constData(), bytes.constData() + bytes.size()}, {}};
    auto const list = chunks(result.wdt);
    auto version = required(list, "MVER", 4);
    auto mphd = required(list, "MPHD", 32);
    auto main = required(list, "MAIN", 32768);
    auto maid = required(list, "MAID", 32 * 4096);
    if (read(result.wdt, version.payload) != 18 || (read(result.wdt, mphd.payload) & 1))
      fail("This panel requires a terrain map with a modern WDT file.");
    auto add = [&](std::string const& suffix, std::size_t ref, bool necessary = false) {
      auto id = read(result.wdt, ref);
      Asset asset{assetPath(map, suffix), id, ref};
      if (necessary || id || client().existsOnDisk(asset.key()))
        result.assets.emplace(suffix, std::move(asset));
    };
    constexpr std::array satellites{"_lgt.wdt", "_occ.wdt", "_fogs.wdt", "_mpv.wdt", "_tex.wdt", ".wdl", ".pd4"};
    for (std::size_t i = 0; i < satellites.size(); ++i)
      add(satellites[i], mphd.payload + 4 * (i + 1));
    constexpr std::array suffixes{".adt", "_obj0.adt", "_obj1.adt", "_tex0.adt", "_lod.adt",
                                  ".blp", "_n.blp", "_minimap.blp"};
    for (unsigned tile = 0; tile < 4096; ++tile)
    {
      if (!(read(result.wdt, main.payload + tile * 8) & 1))
        continue;
      auto coordinates = "_" + std::to_string(tile % 64) + "_" + std::to_string(tile / 64);
      for (std::size_t part = 0; part < suffixes.size(); ++part)
        add(coordinates + suffixes[part], maid.payload + tile * 32 + part * 4, part == 0);
    }
    return result;
  }

  struct UndoWrites
  {
    QTemporaryDir scratch;
    std::vector<std::pair<QString, QString>> saved;
    bool complete = false;

    ~UndoWrites()
    {
      if (complete) return;
      for (auto it = saved.rbegin(); it != saved.rend(); ++it)
      {
        if (it->second.isEmpty()) QFile::remove(it->first);
        else if (!QFile::remove(it->first) && QFileInfo::exists(it->first))
          scratch.setAutoRemove(false);
        else if (!QFile::copy(it->second, it->first))
          scratch.setAutoRemove(false);
      }
    }

    void write(QString const& path, QByteArray const& bytes)
    {
      if (!scratch.isValid()) fail("Could not prepare map copy recovery storage.");
      if (!QDir().mkpath(QFileInfo(path).absolutePath())) fail("Could not create " + path);
      QString backup;
      if (QFileInfo::exists(path))
      {
        backup = scratch.filePath(QString::number(saved.size()));
        if (!QFile::copy(path, backup)) fail("Could not back up " + path);
      }
      QSaveFile out(path);
      out.setDirectWriteFallback(false);
      if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit())
        fail("Could not write " + path);
      saved.emplace_back(path, backup);
    }
  };

  struct FileIds
  {
    QByteArray additions;
    std::uint32_t next = 930000000;

    std::uint32_t forPath(std::string const& path)
    {
      auto list = client().listfile();
      if (auto id = list->getFileDataID(path)) return id;
      while (next < 940000000 && !list->getPath(next).empty()) ++next;
      if (next >= 940000000) fail("The project's map FileDataID range is full.");
      auto id = next++;
      additions += QByteArray::number(id) + ';' + QByteArray::fromStdString(path) + '\n';
      return id;
    }

    void save(UndoWrites& files) const
    {
      if (additions.isEmpty()) return;
      auto path = projectListfile();
      auto before = QFileInfo::exists(path) ? diskBytes(path) : QByteArray{};
      if (!before.isEmpty() && !before.endsWith('\n')) before += '\n';
      files.write(path, before + additions);
    }
  };

  QString linkPath(std::uint32_t target)
  {
    return QDir(statePath()).filePath(QString::number(target) + ".json");
  }

  QJsonObject readLink(QString const& file)
  {
    QJsonParseError error;
    auto decoded = QJsonDocument::fromJson(diskBytes(file), &error);
    if (error.error != QJsonParseError::NoError || !decoded.isObject()
        || decoded.object().value("version").toInt() != 1)
      fail("Invalid map copy settings: " + file);
    return decoded.object();
  }

  QJsonObject stamps(QString const& source, QString const& target)
  {
    return {{"source", source}, {"target", target}};
  }

  class LinkLock
  {
    QLockFile lock;
  public:
    LinkLock() : lock(QDir(statePath()).filePath("write.lock"))
    {
      if (!QDir().mkpath(statePath()) || !lock.tryLock(0))
        fail("The project map-copy settings are already being updated.");
    }
  };

  void verifyRelationship(std::uint32_t source, std::uint32_t target)
  {
    if (source == target) fail("Choose two different Map IDs.");
    if (QFileInfo::exists(linkPath(target))) fail("The target already has a source map.");
    if (QFileInfo::exists(linkPath(source))) fail("Use the original source map, not a linked copy.");
    QDir directory(statePath());
    for (auto const& name : directory.entryList({"*.json"}, QDir::Files))
      if (readLink(directory.filePath(name)).value("sourceId").toInt(-1) == static_cast<int>(target))
        fail("This target already sends saves to another map.");
  }

  void setId(Bytes& bytes, std::size_t offset, std::uint32_t id)
  {
    std::memcpy(bytes.data() + offset, &id, sizeof(id));
  }

  QByteArray wdtBytes(Layout const& map)
  {
    return QByteArray(map.wdt.data(), static_cast<qsizetype>(map.wdt.size()));
  }

  QByteArray independentWdt(Layout& map)
  {
    auto const list = chunks(map.wdt);
    auto main = required(list, "MAIN", 32768);
    auto maid = required(list, "MAID", 32 * 4096);
    for (unsigned tile = 0; tile < 4096; ++tile)
      if (!(read(map.wdt, main.payload + tile * 8) & 1))
        std::fill_n(map.wdt.data() + maid.payload + tile * 32, 32, char{});
    return wdtBytes(map);
  }

  QJsonObject link(std::uint32_t source, std::uint32_t target, bool automatic, QJsonObject snapshots)
  {
    return {{"version", 1}, {"sourceId", static_cast<int>(source)}, {"targetId", static_cast<int>(target)},
            {"automatic", automatic}, {"files", std::move(snapshots)}};
  }

  void saveLink(UndoWrites& output, std::uint32_t target, QJsonObject const& data)
  {
    output.write(linkPath(target), QJsonDocument(data).toJson(QJsonDocument::Compact));
  }

  void duplicate(std::uint32_t from, std::uint32_t to, QString const& directory, QString const& title,
                 bool automatic)
  {
    LinkLock guard;
    verifyRelationship(from, to);
    auto source = Noggit::ClientData::mapCopyInfo(from);
    Info target{directory.toStdString(), 0};
    auto base = stem(target);
    auto outputDirectory = QFileInfo(diskPath({base + ".wdt"})).absolutePath();
    if (!QDir(outputDirectory).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).isEmpty()
        || client().listfile()->getFileDataID(base + ".wdt"))
      fail("The target map directory already exists.");
    Noggit::ClientData::checkMapCopyDestination(to, target.directory);
    auto map = layout(source);
    auto sourceWdt = digest(wdtBytes(map));
    FileIds ids;
    target.wdtId = ids.forPath(base + ".wdt");
    UndoWrites output;
    QJsonObject snapshots;
    for (auto const& [suffix, ref] : map.assets)
    {
      auto path = assetPath(target, suffix);
      Asset dest{path, ids.forPath(path)};
      if (QFileInfo::exists(diskPath(dest))) fail("A target file already exists: " + q(path));
      auto bytes = assetBytes(ref);
      output.write(diskPath(dest), bytes);
      auto sourceStamp = QFileInfo::exists(diskPath(ref)) ? digest(bytes) : fingerprint(ref);
      snapshots.insert(q(suffix), stamps(sourceStamp, digest(bytes)));
      setId(map.wdt, ref.offset, dest.id);
    }
    auto bytes = independentWdt(map);
    output.write(diskPath({base + ".wdt", target.wdtId}), bytes);
    snapshots.insert(".wdt", stamps(sourceWdt, digest(bytes)));
    ids.save(output);
    saveLink(output, to, link(from, to, automatic, snapshots));
    Noggit::ClientData::duplicateModernMapDB2(from, to, target.directory, title.toStdString(), target.wdtId);
    output.complete = true;
    client().loadProjectListfile(projectListfile().toStdString());
  }

  void connectExisting(std::uint32_t from, std::uint32_t to, bool automatic)
  {
    LinkLock guard;
    verifyRelationship(from, to);
    auto sourceInfo = Noggit::ClientData::mapCopyInfo(from);
    auto targetInfo = Noggit::ClientData::mapCopyInfo(to);
    if (stem(sourceInfo) == stem(targetInfo)
        || (sourceInfo.wdtId && sourceInfo.wdtId == targetInfo.wdtId))
      fail("These Map IDs share the same WDT. Duplicate the source to create a separate target.");
    auto a = layout(sourceInfo);
    auto b = layout(targetInfo);
    std::set<std::uint32_t> sourceIds;
    for (auto const& [key, ref] : a.assets)
      if (ref.id) sourceIds.insert(ref.id);
    QJsonObject snapshots;
    for (auto const& [key, ref] : a.assets)
    {
      auto found = b.assets.find(key);
      if (found == b.assets.end())
        fail("Linking existing maps requires matching tile and asset slots. Duplicate the source to create a matching target.");
      if (found->second.id && sourceIds.contains(found->second.id))
        fail("The target shares source map FileDataIDs. Duplicate the source to create independent files.");
      auto source = fingerprint(ref);
      auto target = fingerprint(found->second);
      snapshots.insert(q(key), stamps(source, target));
    }
    if (a.assets.size() != b.assets.size())
      fail("Linking existing maps requires matching tile and asset slots.");
    snapshots.insert(".wdt", stamps(digest(wdtBytes(a)), digest(wdtBytes(b))));
    UndoWrites files;
    saveLink(files, to, link(from, to, automatic, snapshots));
    files.complete = true;
  }

  bool sync(QJsonObject data)
  {
    auto from = static_cast<std::uint32_t>(data.value("sourceId").toInt());
    auto to = static_cast<std::uint32_t>(data.value("targetId").toInt());
    auto sourceInfo = Noggit::ClientData::mapCopyInfo(from);
    auto targetInfo = Noggit::ClientData::mapCopyInfo(to);
    auto source = layout(sourceInfo);
    auto target = layout(targetInfo);
    auto base = stem(targetInfo);
    auto previous = data.value("files").toObject();
    auto next = previous;
    auto beforeWdt = previous.value(".wdt").toObject();
    auto sourceWdt = digest(wdtBytes(source));
    bool slotsChanged = source.assets.size() != target.assets.size()
      || std::any_of(source.assets.begin(), source.assets.end(), [&](auto const& asset) {
           return !target.assets.contains(asset.first);
         });
    bool updateWdt = slotsChanged || sourceWdt != beforeWdt.value("source").toString();
    if (updateWdt && digest(wdtBytes(target)) != beforeWdt.value("target").toString())
      fail("Map " + QString::number(to) + ": the target WDT was edited independently.");

    FileIds ids;
    struct Change { std::string suffix; Asset from, to; QString stamp; };
    std::vector<Change> changes;
    for (auto const& [suffix, ref] : source.assets)
    {
      auto stamp = fingerprint(ref);
      auto entry = previous.value(q(suffix)).toObject();
      auto found = target.assets.find(suffix);
      bool exists = found != target.assets.end();
      auto path = assetPath(targetInfo, suffix);
      Asset dest = exists ? found->second : Asset{path, ids.forPath(path)};
      if (updateWdt)
        setId(source.wdt, ref.offset, dest.id);
      if (entry.value("source").toString() == stamp && exists)
        continue;
      if ((exists && (entry.isEmpty() || fingerprint(dest) != entry.value("target").toString()))
          || (!exists && QFileInfo::exists(diskPath(dest))
              && (entry.isEmpty() || fingerprint(dest) != entry.value("target").toString())))
        fail("Map " + QString::number(to) + ": independently edited target file " + q(suffix));
      if (!exists && !updateWdt) fail("A target asset disappeared: " + q(suffix));
      changes.push_back({suffix, ref, dest, stamp});
    }

    for (auto const& [suffix, ref] : target.assets)
    {
      if (source.assets.contains(suffix)) continue;
      auto entry = previous.value(q(suffix)).toObject();
      if (updateWdt && (entry.isEmpty() || fingerprint(ref) != entry.value("target").toString()))
        fail("Map " + QString::number(to) + ": a removed source asset conflicts with the target " + q(suffix));
    }
    if (changes.empty() && !updateWdt) return false;
    UndoWrites output;
    for (auto const& edit : changes)
    {
      auto bytes = assetBytes(edit.from);
      output.write(diskPath(edit.to), bytes);
      next.insert(q(edit.suffix), stamps(edit.stamp, digest(bytes)));
    }
    if (updateWdt)
    {
      auto bytes = independentWdt(source);
      output.write(diskPath({base + ".wdt", targetInfo.wdtId}), bytes);
      next.insert(".wdt", stamps(sourceWdt, digest(bytes)));
    }
    ids.save(output);
    if (Noggit::Project::CurrentProject::get()->projectVersion == Noggit::Project::ProjectVersion::RETAIL)
    {
      static QRegularExpression const tileFile("^_(\\d+)_(\\d+)(?:_obj[01]|_tex0)?\\.adt$");
      std::set<TileIndex> modifiedTiles;
      for (auto const& edit : changes)
      {
        auto matched = tileFile.match(q(edit.suffix));
        if (matched.hasMatch())
          modifiedTiles.emplace(matched.captured(1).toUInt(), matched.captured(2).toUInt());
      }
      if (!modifiedTiles.empty())
        Noggit::DerivedMapState::mark(client().projectPath(), targetInfo.directory,
                                     std::vector<TileIndex>(modifiedTiles.begin(), modifiedTiles.end()));
    }
    data.insert("files", next);
    saveLink(output, to, data);
    output.complete = true;
    if (!ids.additions.isEmpty()) client().loadProjectListfile(projectListfile().toStdString());
    return true;
  }
}

void Noggit::Project::MapCopies::createTerrainIndex(std::string const& directory,
    std::uint32_t flags, std::vector<std::uint32_t> const& tiles)
{
  auto base = stem(Info{directory, 0});
  auto path = diskPath({base + ".wdt"});
  if (QFileInfo::exists(path) || client().listfile()->getFileDataID(base + ".wdt")
      || !QDir(QFileInfo(path).absolutePath()).isEmpty())
    fail("Map directory or WDT already exists. Choose a different directory.");

  FileIds ids;
  auto wdtId = ids.forPath(base + ".wdt");
  auto data = Noggit::Formats::RetailWorldTables::createTerrainWdt(flags, tiles,
    [&](std::string const& suffix) { return ids.forPath(base + suffix); });
  UndoWrites output;
  output.write(path, QByteArray(data.data(), int(data.size())));
  ids.save(output);
  client().loadProjectListfile(projectListfile().toStdString());
  if (client().listfile()->getFileDataID(base + ".wdt") != wdtId)
    fail("The new WDT could not be resolved in the project listfile.");
  output.complete = true;
}

bool Noggit::Project::MapCopies::supported()
{
  auto version = Noggit::Project::CurrentProject::get()->projectVersion;
  return version == ProjectVersion::RETAIL || version == ProjectVersion::FOREVER;
}

int Noggit::Project::MapCopies::onSave(std::uint32_t sourceId)
{
  if (!supported() || !QDir(statePath()).exists()) return 0;
  LinkLock guard;
  QDir directory(statePath());
  QStringList errors;
  int written = 0;
  for (auto const& file : directory.entryList({"*.json"}, QDir::Files))
  {
    auto data = readLink(directory.filePath(file));
    if (data.value("sourceId").toInt(-1) != static_cast<int>(sourceId) || !data.value("automatic").toBool())
      continue;
    try { if (sync(data)) ++written; }
    catch (std::exception const& error) { errors.append(QString::fromUtf8(error.what())); }
  }
  if (!errors.isEmpty()) fail(errors.join('\n'));
  return written;
}

void Noggit::Project::MapCopies::open(QWidget* parent, int sourceId,
                                      void (*created)(void*, int), void* context)
{
  QDialog panel(parent);
  panel.setWindowTitle(QObject::tr("Map duplication and sync"));
  QFormLayout form(&panel);
  QSpinBox source, target;
  for (auto* field : {&source, &target}) field->setRange(0, 32767);
  source.setValue(std::max(0, sourceId));
  target.setValue(ClientData::suggestMapCopyId());
  QLineEdit directory, title;
  directory.setPlaceholderText("Thendal_Valley");
  title.setPlaceholderText(QObject::tr("Thendal Valley"));
  QCheckBox automatic(QObject::tr("Sync after saving tiles"));
  automatic.setChecked(true);
  form.addRow(QObject::tr("Source Map ID"), &source);
  form.addRow(QObject::tr("Target Map ID"), &target);
  form.addRow(QObject::tr("New internal directory"), &directory);
  form.addRow(QObject::tr("New display name"), &title);
  form.addRow(&automatic);
  QLabel explanation(QObject::tr("Duplicate creates a new map. Link existing stores the current files as a baseline. "
                     "Later source saves sync changed files and stop at conflicting target edits."));
  explanation.setWordWrap(true);
  form.addRow(&explanation);
  QPushButton copy(QObject::tr("Duplicate map")), connect("Link existing maps"), now("Sync now"), unlink("Unlink");
  for (auto* button : {&copy, &connect, &now, &unlink}) form.addRow(button);
  auto perform = [&](auto action) {
    struct BusyCursor
    {
      BusyCursor() { QApplication::setOverrideCursor(Qt::WaitCursor); }
      ~BusyCursor() { QApplication::restoreOverrideCursor(); }
    };
    try { BusyCursor cursor; action(); }
    catch (std::exception const& error)
    {
      QMessageBox::warning(&panel, QObject::tr("Map copy failed"), QString::fromUtf8(error.what()));
    }
  };
  QObject::connect(&copy, &QPushButton::clicked, &panel, [&] {
    perform([&] {
      if (title.text().trimmed().isEmpty()) fail("Enter a display name for the new map.");
      duplicate(source.value(), target.value(), directory.text().trimmed(), title.text().trimmed(), automatic.isChecked());
      panel.accept();
      if (created) created(context, target.value());
    });
  });
  QObject::connect(&connect, &QPushButton::clicked, &panel, [&] {
    perform([&] {
      connectExisting(source.value(), target.value(), automatic.isChecked());
      QMessageBox::information(&panel, QObject::tr("Map link saved"), QObject::tr("The current files are now the sync baseline."));
    });
  });
  QObject::connect(&now, &QPushButton::clicked, &panel, [&] {
    perform([&] {
      LinkLock guard;
      auto data = readLink(linkPath(target.value()));
      if (data.value("sourceId").toInt(-1) != source.value()) fail("This target is linked to a different source.");
      auto changed = sync(data);
      QMessageBox::information(&panel, QObject::tr("Map sync"), changed ? "The target map was updated." : "No new source changes.");
    });
  });
  QObject::connect(&unlink, &QPushButton::clicked, &panel, [&] {
    perform([&] {
      LinkLock guard;
      auto path = linkPath(target.value());
      if (readLink(path).value("sourceId").toInt(-1) != source.value()) fail("This target is linked to a different source.");
      if (!QFile::remove(path)) fail("Could not remove the map link.");
      QMessageBox::information(&panel, QObject::tr("Map unlinked"), QObject::tr("The target retains its current map files."));
    });
  });
  panel.exec();
}
