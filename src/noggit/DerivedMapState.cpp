// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/DerivedMapState.hpp>
#include <noggit/Log.h>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>

#include <array>
#include <memory>
#include <stdexcept>

namespace
{
  using State = std::array<unsigned, 64 * 64>;

  [[noreturn]] void fail(QString const& path, QString const& reason)
  {
    throw std::runtime_error(("Derived map state " + path + ": " + reason).toStdString());
  }

  QString statePath(std::string const& project, std::string const& map)
  {
    auto const name = QString::fromStdString(map).toLower();
    if (project.empty() || !QRegularExpression("^[a-z0-9_]+$").match(name).hasMatch())
      throw std::invalid_argument("Derived map state requires a project path and a valid map name.");
    return QDir(QString::fromStdString(project)).filePath(".noggit/derived-maps/" + name + ".json");
  }

  void validateFlags(unsigned flags)
  {
    if (!flags || (flags & ~Noggit::DerivedMapState::Known))
      throw std::invalid_argument("Invalid derived map state flags.");
  }

  State read(QString const& path, QString* generation = nullptr)
  {
    State state{};
    QFile file(path);
    if (!file.exists())
      return state;
    if (!file.open(QIODevice::ReadOnly))
      fail(path, file.errorString());
    if (file.size() > 1024 * 1024)
      fail(path, "file exceeds the 1 MiB limit");
    auto const bytes = file.readAll();
    if (file.error() != QFileDevice::NoError)
      fail(path, file.errorString());
    QJsonParseError error;
    auto const document = QJsonDocument::fromJson(bytes, &error);
    auto const root = document.object();
    if (error.error != QJsonParseError::NoError || !document.isObject()
        || root.value("version").toInt(-1) != 1 || !root.value("tiles").isArray())
      fail(path, "invalid or unsupported state document (preserved without overwriting)");
    auto const tiles = root.value("tiles").toArray();
    if (generation) *generation = root.value("generation").toString();
    if (tiles.size() > 4096)
      fail(path, "too many tile entries");
    for (auto const& entry : tiles)
    {
      auto const object = entry.toObject();
      auto const x = object.value("x").toInt(-1);
      auto const z = object.value("z").toInt(-1);
      auto const flags = object.value("flags").toInt(-1);
      if (!entry.isObject() || x < 0 || x >= 64 || z < 0 || z >= 64
          || flags <= 0 || (static_cast<unsigned>(flags) & ~Noggit::DerivedMapState::Known)
          || state[z * 64 + x] != 0)
        fail(path, "invalid or duplicate tile entry (preserved without overwriting)");
      state[z * 64 + x] = static_cast<unsigned>(flags);
    }
    return state;
  }

  template<typename Apply>
  void updateLocked(QString const& path, Apply apply)
  {
    auto const parent = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(parent))
      fail(path, "cannot create metadata directory");
    QLockFile lock(path + ".lock");
    if (!lock.tryLock(0))
      fail(path, "state is locked by another writer; retry after it finishes");
    QString generation;
    auto state = read(path, &generation);
    if (!apply(state, generation)) return;
    QJsonArray tiles;
    for (unsigned z = 0; z < 64; ++z)
      for (unsigned x = 0; x < 64; ++x)
        if (state[z * 64 + x])
          tiles.append(QJsonObject{{"x", static_cast<int>(x)}, {"z", static_cast<int>(z)},
                                   {"flags", static_cast<int>(state[z * 64 + x])}});
    QJsonObject root{{"version", 1}, {"tiles", tiles}};
    if (!generation.isEmpty()) root.insert("generation", generation);
    auto const bytes = QJsonDocument(root).toJson();
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
      fail(path, file.errorString());
  }

  void update(QString const& path, std::vector<TileIndex> const& targets,
              unsigned flags, bool mark, bool holdsWriter = false)
  {
    validateFlags(flags);
    for (auto const& tile : targets)
      if (!tile.is_valid())
        throw std::invalid_argument("Invalid tile for derived map state.");
    if (targets.empty()) return;
    updateLocked(path, [&](State& state, QString& generation) {
      bool changed = false;
      for (auto const& tile : targets)
      {
        auto& current = state[tile.index()];
        auto const next = mark ? current | flags : current & ~flags;
        changed |= current != next;
        current = next;
      }
      // A fresh source save can invalidate a completed, uncheckpointed stage
      // even when its pending bit is already set on disk.
      if (mark && !holdsWriter && (flags & Noggit::DerivedMapState::All) && QFile::exists(path + ".export.lock"))
      {
        generation = QUuid::createUuid().toString(QUuid::WithoutBraces);
        changed = true;
      }
      return changed;
    });
  }
}

std::array<unsigned, 64 * 64> Noggit::DerivedMapState::pendingFlags(
    std::string const& projectPath, std::string const& mapName)
{
  auto state = read(statePath(projectPath, mapName));
  for (auto& flags : state) flags &= All;
  return state;
}

std::vector<TileIndex> Noggit::DerivedMapState::pending(
    std::string const& projectPath, std::string const& mapName, unsigned flags)
{
  validateFlags(flags);
  auto const state = read(statePath(projectPath, mapName));
  std::vector<TileIndex> result;
  for (unsigned z = 0; z < 64; ++z)
    for (unsigned x = 0; x < 64; ++x)
      if (state[z * 64 + x] & flags)
        result.emplace_back(x, z);
  return result;
}

void Noggit::DerivedMapState::mark(std::string const& projectPath, std::string const& mapName,
                                 TileIndex const& tile, unsigned flags)
{
  mark(projectPath, mapName, std::vector<TileIndex>{tile}, flags);
}

void Noggit::DerivedMapState::mark(std::string const& projectPath, std::string const& mapName,
                                 std::vector<TileIndex> const& tiles, unsigned flags)
{
  update(statePath(projectPath, mapName), tiles, flags, true);
}

void Noggit::DerivedMapState::clear(std::string const& projectPath, std::string const& mapName,
                                  TileIndex const& tile, unsigned flags)
{
  clear(projectPath, mapName, std::vector<TileIndex>{tile}, flags);
}

void Noggit::DerivedMapState::clear(std::string const& projectPath, std::string const& mapName,
                                  std::vector<TileIndex> const& tiles, unsigned flags)
{
  update(statePath(projectPath, mapName), tiles, flags, false);
}

std::vector<TileIndex> Noggit::DerivedMapState::projectTiles(
    std::string const& projectPath, std::string const& mapName)
{
  auto const state = read(statePath(projectPath, mapName));
  auto const map = QString::fromStdString(mapName).toLower();
  QDir directory(QDir(QString::fromStdString(projectPath)).filePath("world/maps/" + map));
  QRegularExpression pattern("^" + QRegularExpression::escape(map)
    + "_([0-9]+)_([0-9]+)(_tex0|_obj0|_obj1)?\\.adt$",
    QRegularExpression::CaseInsensitiveOption);
  enum : unsigned { Terrain = 1, Objects = 2 };
  State present{};
  for (auto const& name : directory.entryList(QDir::Files))
  {
    auto match = pattern.match(name);
    if (!match.hasMatch()) continue;
    bool xOk = false, zOk = false;
    auto x = match.captured(1).toUInt(&xOk), z = match.captured(2).toUInt(&zOk);
    if (xOk && zOk && x < 64 && z < 64)
      present[z * 64 + x] |= match.captured(3).startsWith("_obj", Qt::CaseInsensitive) ? Objects : Terrain;
  }
  std::vector<TileIndex> result;
  for (unsigned z = 0; z < 64; ++z)
    for (unsigned x = 0; x < 64; ++x)
    {
      auto const i = z * 64 + x;
      if ((present[i] & Terrain) || (present[i] && !(state[i] & ObjectDependency)))
        result.emplace_back(x, z);
    }
  return result;
}

Noggit::DerivedMapState::Writer::Writer(std::string const& projectPath, std::string const& mapName)
  : _path(statePath(projectPath, mapName)), _lock(_path + ".export.lock")
{
  if (!QDir().mkpath(QFileInfo(_path).absolutePath()))
    fail(_path, "cannot create metadata directory");
  _lock.setStaleLockTime(0);
  if (!_lock.tryLock(0))
    fail(_path, _lock.error() == QLockFile::LockFailedError
      ? "a terrain save or export is using this map; finish it and retry"
      : "cannot create the map writer lock; check write access to the project directory");
}

void Noggit::DerivedMapState::Writer::mark(std::vector<TileIndex> const& tiles, unsigned flags)
{
  update(_path, tiles, flags, true, true);
}

Noggit::DerivedMapState::Export::Export(
    std::string const& projectPath, std::string const& mapName, Flags const& planned)
  : _project(projectPath), _map(mapName), _path(statePath(projectPath, mapName)),
    _writer(projectPath, mapName), _planned(planned)
{
  updateLocked(_path, [&](State& state, QString& generation) {
    bool changed = generation.isEmpty();
    if (changed) generation = QUuid::createUuid().toString(QUuid::WithoutBraces);
    for (std::size_t i = 0; i < state.size(); ++i)
    {
      if (_planned[i] & ~All) throw std::invalid_argument("Invalid planned terrain output.");
      changed |= (_planned[i] & ~state[i]) != 0;
      state[i] |= _planned[i];
    }
    _generation = generation;
    return changed;
  });
}

void Noggit::DerivedMapState::Export::complete(TileIndex const& tile, unsigned flags)
{
  if (!tile.is_valid() || !flags || (flags & ~_planned[tile.index()]))
    throw std::invalid_argument("Cannot complete an unplanned terrain output.");
  if (flags & ~_completed[tile.index()]) ++_count;
  _completed[tile.index()] |= flags;
}

void Noggit::DerivedMapState::Export::checkpoint(bool force)
{
  constexpr unsigned stagesPerCheckpoint = 16;
  if (!_count || (!force && _count < stagesPerCheckpoint)) return;
  updateLocked(_path, [&](State& state, QString const& generation) {
    if (generation != _generation)
      fail(_path, "the map was marked for export again; resume pending results from the latest saved tiles");
    bool changed = false;
    for (std::size_t i = 0; i < state.size(); ++i)
    {
      changed |= (state[i] & _completed[i]) != 0;
      state[i] &= ~_completed[i];
    }
    return changed;
  });
  _completed.fill(0);
  _count = 0;
}

void Noggit::DerivedMapState::writeTexturePair(
    std::string const& projectPath, std::string const& mapName, TileIndex const& tile,
    std::function<QByteArray()> const& encodeDiffuse,
    std::function<QByteArray()> const& encodeNormal)
{
  if (!tile.is_valid()) throw std::invalid_argument("Invalid tile for map textures.");
  Flags planned{};
  planned[tile.index()] = Diffuse | Normal;
  Export batch(projectPath, mapName, planned);
  batch.writeTexturePair(tile, encodeDiffuse, encodeNormal);
  batch.complete(tile, Diffuse | Normal);
  batch.checkpoint(true);
}

void Noggit::DerivedMapState::Export::writeTexturePair(
    TileIndex const& tile,
    std::function<QByteArray()> const& encodeDiffuse,
    std::function<QByteArray()> const& encodeNormal)
{
  auto const& projectPath = _project;
  auto const& mapName = _map;
  constexpr unsigned flags = Diffuse | Normal;
  constexpr std::array kinds{"diffuse", "normal"};
  QElapsedTimer elapsed;
  elapsed.start();
  auto trace = [&](char const* kind, char const* phase, char const* result)
  {
    Log << "Map texture pair: map=" << mapName << " tile=" << tile.x << '_' << tile.z
        << " kind=" << kind << " phase=" << phase << " result=" << result
        << " elapsed_ms=" << elapsed.elapsed() << std::endl;
  };
  if (!tile.is_valid() || (_planned[tile.index()] & flags) != flags)
    throw std::invalid_argument("Both map texture outputs must be pending before encoding.");
  auto encode = [](std::function<QByteArray()> const& encoder, char const* kind)
  {
    auto bytes = encoder();
    if (bytes.isEmpty())
      throw std::runtime_error(std::string("Map texture encoder produced no ") + kind + " BLP data.");
    return bytes;
  };
  std::array<QByteArray, 2> const encoded{encode(encodeDiffuse, kinds[0]), encode(encodeNormal, kinds[1])};

  auto const map = QString::fromStdString(mapName).toLower();
  QDir directory(QDir(QString::fromStdString(projectPath)).filePath("world/maptextures/" + map));
  if (!directory.exists() && !directory.mkpath("."))
    fail(directory.path(), "cannot create map texture directory");

  struct Output
  {
    QString path;
    bool existed = false;
    QByteArray previous;
    std::unique_ptr<QSaveFile> file;
  };
  auto const basename = QString("%1_%2_%3").arg(map).arg(tile.x).arg(tile.z);
  std::array<Output, 2> outputs;
  for (std::size_t i = 0; i < outputs.size(); ++i)
  {
    auto& output = outputs[i];
    output.path = directory.filePath(basename + (i == 0 ? ".blp" : "_n.blp"));
    trace(kinds[i], "compare-output", "begin");
    QFile previous(output.path);
    output.existed = previous.exists();
    if (output.existed)
    {
      if (!previous.open(QIODevice::ReadOnly)) fail(output.path, previous.errorString());
      output.previous = previous.readAll();
      if (previous.error() != QFileDevice::NoError) fail(output.path, previous.errorString());
    }
    auto const& bytes = encoded[i];
    if (output.existed && output.previous == bytes)
    {
      trace(kinds[i], "compare-output", "unchanged");
      continue;
    }
    trace(kinds[i], "stage-output", "begin");
    output.file = std::make_unique<QSaveFile>(output.path);
    output.file->setDirectWriteFallback(false);
    if (!output.file->open(QIODevice::WriteOnly) || output.file->write(bytes) != bytes.size())
      fail(output.path, output.file->errorString());
  }
  for (std::size_t committed = 0; committed < outputs.size(); ++committed)
  {
    auto const& file = outputs[committed].file;
    if (!file) continue;
    trace(kinds[committed], "commit-output", "begin");
    if (file->commit())
    {
      trace(kinds[committed], "commit-output", "ok");
      continue;
    }
    trace(kinds[committed], "commit-output", "failed");
    auto message = "Cannot commit map texture " + outputs[committed].path + ": "
      + file->errorString();
    for (std::size_t i = 0; i < committed; ++i)
    {
      auto const& output = outputs[i];
      if (!output.file) continue;
      trace(kinds[i], "rollback-output", "begin");
      bool restored;
      if (output.existed)
      {
        QSaveFile restore(output.path);
        restore.setDirectWriteFallback(false);
        restored = restore.open(QIODevice::WriteOnly)
          && restore.write(output.previous) == output.previous.size() && restore.commit();
      }
      else restored = QFile::remove(output.path);
      trace(kinds[i], "rollback-output", restored ? "ok" : "failed");
      if (!restored) message += "; rollback failed for " + output.path;
    }
    throw std::runtime_error(message.toStdString());
  }
  trace("pair", "outputs-ready", "ok");
}
