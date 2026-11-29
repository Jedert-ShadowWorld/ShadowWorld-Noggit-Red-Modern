// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/DerivedMapState.hpp>

#include <QDateTime>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QProcess>
#include <QTemporaryDir>

#include <iostream>
#include <cstdlib>
#include <stdexcept>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace
{
  void require(bool value, char const* message)
  {
    if (!value) throw std::runtime_error(message);
  }
  template<typename Function> std::string rejects(Function function)
  {
    try { function(); }
    catch (std::exception const& error) { return error.what(); }
    throw std::runtime_error("Invalid or unwritable state was accepted.");
  }
  void write(QString const& path, QByteArray const& bytes)
  {
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate)
      && file.write(bytes) == bytes.size(), "Cannot write texture fixture.");
  }
  QByteArray read(QString const& path)
  {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "Cannot read texture fixture.");
    return file.readAll();
  }
  QDateTime tagFile(QString const& path)
  {
    QFile file(path);
    require(file.open(QIODevice::ReadWrite), "Cannot open timestamp fixture.");
    require(file.setFileTime(QDateTime::fromSecsSinceEpoch(1640995200, Qt::UTC), QFileDevice::FileModificationTime),
      "Cannot set fixture timestamp.");
    file.close();
    return QFileInfo(path).lastModified();
  }
#ifdef _WIN32
  // Windows allows reading/staging beside this file, but rejects replacement.
  // This exercises failure of the second commit after the first file changed.
  struct ReplacementLock
  {
    HANDLE handle = INVALID_HANDLE_VALUE;
    void lock(QString const& path)
    {
      handle = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      require(handle != INVALID_HANDLE_VALUE, "Cannot lock texture fixture.");
    }
    ~ReplacementLock() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
  };
#endif
}

int main(int argc, char** argv)
{
  using State = Noggit::DerivedMapState;
  QCoreApplication app(argc, argv);
  try
  {
    auto const args = app.arguments();
    if (args.size() == 3 && args.at(1) == "--interrupt-export")
    {
      TileIndex const tile(5, 6);
      State::Flags planned{};
      planned[tile.index()] = State::All;
      State::Export queue(args.at(2).toStdString(), "crash", planned);
      queue.writeTexturePair(tile, [] { return QByteArray("diffuse"); }, [] { return QByteArray("normal"); });
      queue.complete(tile, State::Diffuse | State::Normal);
      std::_Exit(EXIT_SUCCESS); // Skip destruction, including QLockFile cleanup and the final checkpoint.
    }
    QTemporaryDir project;
    require(project.isValid(), "Cannot create test project.");
    auto const path = project.path().toStdString();
    auto const stateFile = project.path() + "/.noggit/derived-maps/azeroth.json";
    TileIndex const first(27, 29), second(28, 29);
    // Project scope is based on primary ADT overrides, not pending markers or
    // old derived outputs. Deduplicate split files and isolate map names.
    auto const mapDir = project.path() + "/world/maps/azeroth";
    require(QDir().mkpath(mapDir), "Cannot create project map fixture.");
    for (auto const* name : {"azeroth_27_29.adt", "azeroth_27_29_tex0.adt",
      "azeroth_28_29_obj0.adt", "azeroth_29_29_obj1.adt", "azeroth_30_29_tex0.adt",
      "azeroth_31_29_lod.adt", "azeroth_32_29.blp", "azeroth_64_29.adt",
      "other_33_29.adt"})
    {
      QFile file(mapDir + "/" + name);
      require(file.open(QIODevice::WriteOnly), "Cannot create scope fixture.");
    }
    auto const scope = State::projectTiles(path, "azeroth");
    require(scope == std::vector<TileIndex>({first, second, TileIndex(29,29), TileIndex(30,29)}),
      "Project scope included derived/unrelated files or lost a primary override.");
    require(State::projectTiles(path, "kalimdor").empty(), "Project scope crossed map boundaries.");
    // OBJ-only neighbours written by a UID repair stay outside the project;
    // a terrain file or a cleared marker makes the tile an edited tile again.
    State::mark(path, "azeroth", std::vector<TileIndex>{second, TileIndex(29,29), first},
      State::ObjectDependency);
    require(State::projectTiles(path, "azeroth") == std::vector<TileIndex>({first, TileIndex(30,29)}),
      "Neighbour OBJ dependency expanded the project scope or hid a terrain override.");
    require(State::pending(path, "azeroth").empty(), "Provenance was reported as pending work.");
    require(State::pendingFlags(path, "azeroth")[first.index()] == 0,
      "The export snapshot included provenance flags.");
    State::clear(path, "azeroth", second, State::ObjectDependency);
    require(State::projectTiles(path, "azeroth") == std::vector<TileIndex>({first, second, TileIndex(30,29)}),
      "Saving a dependency tile did not make it an edited tile.");
    State::clear(path, "azeroth", std::vector<TileIndex>{first, TileIndex(29,29)}, State::ObjectDependency);
    require(!QFile::exists(stateFile) || State::pending(path, "azeroth", State::Known).empty(),
      "Provenance cleanup left state behind.");
    State::mark(path, "wdl", first);
    State::clear(path, "wdl", first, State::Lod);
    require(State::pendingFlags(path, "wdl")[first.index()] == (State::All & ~State::Lod),
      "A fresh export snapshot would repeat a completed stage.");
    require(State::pending(path, "wdl", State::Wdl) == std::vector<TileIndex>{first},
      "Completing terrain LOD cleared the pending WDL update.");
    State::clear(path, "wdl", first, State::Wdl);
    require(State::pending(path, "wdl", State::Wdl).empty()
      && State::pending(path, "wdl", State::Diffuse) == std::vector<TileIndex>{first},
      "WDL completion lost unrelated pending work.");
    State::mark(path, "batch", std::vector<TileIndex>{first, second, first}, State::Lod);
    require(State::pending(path, "batch", State::Lod).size() == 2, "Batch mark lost or duplicated tiles.");
    rejects([&] { State::mark(path, "batch", std::vector<TileIndex>{TileIndex(1,1), TileIndex(64,0)}); });
    require(State::pending(path, "batch").size() == 2, "Invalid batch partially modified state.");
    State::mark(path, "batch", first, State::Diffuse);
    State::clear(path, "batch", std::vector<TileIndex>{first, second}, State::Lod);
    require(State::pending(path, "batch", State::Lod).empty()
      && State::pending(path, "batch", State::Diffuse) == std::vector<TileIndex>{first},
      "Batch completion lost unrelated pending work.");
    State::Flags planned{};
    for (unsigned x = 0; x < 20; ++x) planned[TileIndex(x, 0).index()] = State::All;
    {
      State::Writer save(path, "guarded");
      save.mark({first});
      auto const blocked = rejects([&] { State::Export premature(path, "guarded", planned); });
      require(blocked.find("finish it and retry") != std::string::npos
        && State::pending(path, "guarded") == std::vector<TileIndex>{first},
        "Export entered between marking and publishing source terrain.");
      // A writer on another map remains independent.
      State::Writer other(path, "different");
      other.mark({second}, State::Lod);
    }
    {
      auto const remaining = State::pendingFlags(path, "guarded");
      State::Export queue(path, "guarded", remaining);
      queue.complete(first, State::Lod);
      rejects([&] { State::Writer overlappingSave(path, "guarded"); });
      require(State::pendingFlags(path, "guarded")[first.index()] == State::All,
        "A blocked source writer discarded pending work.");
      queue.checkpoint(true);
    }
    {
      State::Writer retry(path, "guarded");
      retry.mark({first});
      require(State::pendingFlags(path, "guarded")[first.index()] == State::All,
        "Save after export did not restore all derivations for the updated source.");
    }
    {
      State::Export batch(path, "checkpoint", planned);
      require(State::pending(path, "checkpoint", State::Lod).size() == 20,
        "Export started without persisting all planned stages.");
      rejects([&] { State::Export concurrent(path, "checkpoint", planned); });
      State::mark(path, "checkpoint", second, State::ObjectDependency);
      for (unsigned x = 0; x < 16; ++x)
      {
        batch.complete(TileIndex(x, 0), State::Lod);
        batch.checkpoint(false);
        require(State::pending(path, "checkpoint", State::Lod).size() == (x == 15 ? 4 : 20),
          "Completion was not persisted at the batch boundary.");
      }
      batch.complete(TileIndex(16, 0), State::Lod);
      rejects([&] { batch.complete(second, State::Lod); });
      // Simulate interruption by dropping this queue without a final checkpoint.
    }
    require(State::pending(path, "checkpoint", State::Lod).size() == 4
      && State::pending(path, "checkpoint", State::Normal).size() == 20
      && State::pending(path, "checkpoint", State::ObjectDependency) == std::vector<TileIndex>{second},
      "Recovery lost unchecked stages, other outputs, or separately written provenance.");
    {
      auto const remaining = State::pendingFlags(path, "checkpoint");
      State::Export retry(path, "checkpoint", remaining);
      retry.complete(TileIndex(16, 0), State::Lod);
      { QLockFile lock(project.path() + "/.noggit/derived-maps/checkpoint.json.lock");
        require(lock.tryLock(0), "Cannot lock checkpoint fixture.");
        rejects([&] { retry.checkpoint(true); }); }
      retry.checkpoint(true);
      require(State::pending(path, "checkpoint", State::Lod).size() == 3, "Retry did not flush after releasing the writer lock.");
      auto const tile = TileIndex(17, 0);
      retry.complete(tile, State::Lod);
      State::mark(path, "checkpoint", tile); // Bits already set; a newer source save still invalidates this result.
      rejects([&] { retry.checkpoint(true); });
      require(State::pendingFlags(path, "checkpoint")[tile.index()] == State::All,
        "A delayed completion erased a newer source save.");
    }
    {
      require(QProcess::execute(app.applicationFilePath(), {"--interrupt-export", project.path()}) == EXIT_SUCCESS,
        "Abrupt-exit worker failed.");
      auto const lock = project.path() + "/.noggit/derived-maps/crash.json.export.lock";
      require(QFile::exists(lock), "The interruption fixture did not leave an export lock.");
      TileIndex const tile(5, 6);
      auto const remaining = State::pendingFlags(path, "crash");
      require(remaining[tile.index()] == State::All, "Abrupt exit lost an unchecked completion.");
      auto const base = project.path() + "/world/maptextures/crash/crash_5_6";
      require(read(base + ".blp") == "diffuse" && read(base + "_n.blp") == "normal",
        "Abrupt exit lost the committed outputs.");
      State::Export retry(path, "crash", remaining);
      retry.writeTexturePair(tile, [] { return QByteArray("diffuse"); }, [] { return QByteArray("normal"); });
      retry.complete(tile, State::Diffuse | State::Normal);
      retry.checkpoint(true);
      require(State::pendingFlags(path, "crash")[tile.index()] == (State::Lod | State::Wdl),
        "Restart could not recover the dead writer and checkpoint the repeated pair.");
    }
    {
      State::Flags all{};
      std::vector<TileIndex> tiles;
      for (unsigned i = 0; i < 198; ++i)
      {
        tiles.emplace_back(i % 64, i / 64);
        all[tiles.back().index()] = State::All;
      }
      State::Export queue(path, "bulk", all);
      auto const snapshot = project.path() + "/.noggit/derived-maps/bulk.json";
      auto const tagged = tagFile(snapshot);
      unsigned publications = 1; // Durable initial intent for all 198 tiles.
      auto checkpoint = [&](bool force) {
        queue.checkpoint(force);
        if (QFileInfo(snapshot).lastModified() != tagged)
        {
          ++publications;
          require(tagFile(snapshot) == tagged, "Could not reset checkpoint timestamp probe.");
        }
      };
      for (auto const& tile : tiles)
      {
        queue.complete(tile, State::Lod);
        checkpoint(false);
        queue.complete(tile, State::Diffuse | State::Normal);
        checkpoint(false);
      }
      for (auto const& tile : tiles) queue.complete(tile, State::Wdl);
      checkpoint(true);
      require(publications == 26 && State::pending(path, "bulk").empty(),
        "A 198-tile export did not use one initial snapshot and 25 completion checkpoints.");
      std::cout << "198-tile fixture: " << publications << " metadata publications including durable intent.\n";
    }
    require(State::pending(path, "azeroth").empty(), "New project is not empty.");
    State::mark(path, "azeroth", first);
    State::mark(path, "azeroth", second, State::Normal);
    require(State::pending(path, "azeroth").size() == 2, "Marks did not survive a fresh read.");
    State::clear(path, "azeroth", first, State::Diffuse);
    require(State::pending(path, "azeroth", State::Diffuse).empty(), "Diffuse was not cleared.");
    require(State::pending(path, "azeroth", State::Normal).size() == 2, "Clear lost unrelated work.");
    require(State::pending(path, "azeroth", State::Lod).size() == 1, "Clear lost LOD work.");
    State::clear(path, "azeroth", second, State::All);
    auto const pending = State::pending(path, "azeroth");
    require(pending.size() == 1 && pending[0] == first, "Clear lost another tile.");
    State::mark(path, "kalimdor", second);
    require(State::pending(path, "azeroth").size() == 1, "Map states interfered.");
    require(State::pending(path, "kalimdor")[0] == second, "Second map was not persisted.");

    auto const textures = project.path() + "/world/maptextures/pairs";
    require(QDir().mkpath(textures), "Cannot create texture fixture directory.");
    auto const diffuse = textures + "/pairs_27_29.blp";
    auto const normal = textures + "/pairs_27_29_n.blp";
    write(diffuse, "old diffuse");
    write(normal, "old normal");
    int diffuseEncodes = 0, normalEncodes = 0;
    auto encodeDiffuse = [&] {
      ++diffuseEncodes;
      return QByteArray("new diffuse");
    };
    auto encodeNormal = [&] {
      ++normalEncodes;
      return QByteArray("new normal");
    };
    rejects([&] {
      State::writeTexturePair(path, "pairs", first,
        [&]() -> QByteArray { ++diffuseEncodes; throw std::runtime_error("diffuse encode failed"); },
        encodeNormal);
    });
    require(diffuseEncodes == 1 && normalEncodes == 0, "A failed diffuse encode did not stop the pair.");
    require(read(diffuse) == "old diffuse" && read(normal) == "old normal", "Failed render replaced existing files.");
    require(State::pending(path, "pairs", State::Diffuse).size() == 1
         && State::pending(path, "pairs", State::Normal).size() == 1,
            "First encode failure lost pending texture work.");
    rejects([&] {
      State::writeTexturePair(path, "pairs", first,
        encodeDiffuse, [&]() -> QByteArray {
          ++normalEncodes;
          throw std::runtime_error("cancelled during pair preparation");
        });
    });
    require(diffuseEncodes == 2 && normalEncodes == 1, "Pair encoders ran in an unexpected order.");
    require(read(diffuse) == "old diffuse" && read(normal) == "old normal", "Cancelled pair published partial results.");
    auto const emptyNormal = rejects([&] {
      State::writeTexturePair(path, "pairs", first, encodeDiffuse, [] { return QByteArray{}; });
    });
    require(emptyNormal.find("no normal BLP") != std::string::npos, "Missing normal encoder output was accepted.");
    require(read(diffuse) == "old diffuse" && read(normal) == "old normal", "An empty encoder output published a partial pair.");
    require(State::pending(path, "pairs", State::Diffuse).size() == 1
         && State::pending(path, "pairs", State::Normal).size() == 1,
            "Second encode failure cleared pending texture work.");
    State::mark(path, "pairs", first, State::Lod);
    State::mark(path, "pairs", second, State::Diffuse | State::Normal);
    require(!QFileInfo::exists(project.path() + "/.noggit/derived-staging"), "Failed export created a staging directory.");
    auto const oldStaging = project.path() + "/.noggit/derived-staging";
    write(oldStaging, "staging path unavailable");
    State::writeTexturePair(path, "pairs", first, encodeDiffuse, encodeNormal);
    require(read(oldStaging) == "staging path unavailable", "In-memory export depended on the old staging path.");
    require(read(diffuse) == "new diffuse" && read(normal) == "new normal", "Retry did not publish both files.");
    auto const pendingPairs = State::pending(path, "pairs", State::Diffuse | State::Normal);
    require(pendingPairs.size() == 1 && pendingPairs[0] == second,
            "Retry did not accept the complete pair or lost another tile.");
    require(State::pending(path, "pairs", State::Lod).size() == 1,
            "Texture completion cleared pending LOD work.");
    auto const diffuseTime = tagFile(diffuse);
    auto const normalTime = tagFile(normal);
    State::writeTexturePair(path, "pairs", first, encodeDiffuse, encodeNormal);
    require(QFileInfo(diffuse).lastModified() == diffuseTime && QFileInfo(normal).lastModified() == normalTime,
      "Identical textures were replaced.");
    require(State::pending(path, "pairs", State::Diffuse | State::Normal) == std::vector<TileIndex>{second},
      "An identical pair did not clear its own pending flags.");

    auto encodeChanged = [] { return QByteArray("changed texture"); };
    State::writeTexturePair(path, "pairs", first, encodeDiffuse, encodeChanged);
    require(QFileInfo(diffuse).lastModified() == diffuseTime && read(normal) == "changed texture",
      "Export of a changed normal texture replaced the unchanged diffuse texture.");
    auto const changedNormalTime = tagFile(normal);
    State::writeTexturePair(path, "pairs", first, encodeChanged, encodeChanged);
    require(read(diffuse) == "changed texture" && QFileInfo(normal).lastModified() == changedNormalTime,
      "Export of a changed diffuse texture replaced the unchanged normal texture.");
    {
      QLockFile completionLock(project.path() + "/.noggit/derived-maps/pairs.json.lock");
      rejects([&] {
        State::writeTexturePair(path, "pairs", second, encodeDiffuse,
          [&] {
            require(completionLock.tryLock(0), "Cannot lock pair completion.");
            return encodeNormal();
          });
      });
    }
    require(State::pending(path, "pairs", State::Diffuse).size() == 1
         && State::pending(path, "pairs", State::Normal).size() == 1,
            "Failed state publication lost unfinished texture work.");

#ifdef _WIN32
    {
      ReplacementLock diffuseGuard;
      diffuseGuard.lock(diffuse);
      State::writeTexturePair(path, "pairs", first, encodeChanged, encodeChanged);
      ReplacementLock normalGuard;
      normalGuard.lock(normal);
      auto const error = rejects([&] {
        State::writeTexturePair(path, "pairs", first, encodeChanged, encodeNormal);
      });
      require(error.find("Cannot commit map texture " + normal.toStdString()) != std::string::npos
        && error.find("rollback failed") == std::string::npos,
        "A skipped destination was included in rollback after the changed destination failed.");
    }
    for (bool existingDiffuse : {true, false})
    {
      if (existingDiffuse) write(diffuse, "rollback diffuse");
      else require(QFile::remove(diffuse), "Cannot prepare absent diffuse fixture.");
      write(normal, "rollback normal");
      ReplacementLock lock;
      auto const error = rejects([&] {
        State::writeTexturePair(path, "pairs", first, encodeDiffuse,
          [&] { lock.lock(normal); return encodeNormal(); });
      });
      require(error.find("Cannot commit map texture " + normal.toStdString()) != std::string::npos,
        "Fixture did not reach the second commit failure.");
      require(error.find("rollback failed") == std::string::npos, "Texture rollback failed.");
      require(existingDiffuse ? read(diffuse) == "rollback diffuse" : !QFile::exists(diffuse),
        "Second commit failure did not restore the original diffuse state.");
      require(read(normal) == "rollback normal", "Second commit failure changed the normal texture.");
      require(State::pending(path, "pairs", State::Diffuse).size() == 2
        && State::pending(path, "pairs", State::Normal).size() == 2,
        "Commit failure lost pending pair work.");
    }
#endif

    // Independent readers still see unfinished work after a failure.
    require(State::pending(path, "azeroth", State::Normal).size() == 1, "Pending generation vanished.");
    {
      QLockFile competingWriter(stateFile + ".lock");
      require(competingWriter.tryLock(0), "Cannot create test writer lock.");
      rejects([&] { State::clear(path, "azeroth", first, State::All); });
    }
    require(State::pending(path, "azeroth").size() == 1, "Locked update damaged state.");

    QFile corrupt(stateFile);
    require(corrupt.open(QIODevice::WriteOnly | QIODevice::Truncate), "Cannot write corrupt fixture.");
    corrupt.write("{\"version\":1,\"tiles\":[{\"x\":64,\"z\":0,\"flags\":7}]}");
    corrupt.close();
    rejects([&] { State::pending(path, "azeroth"); });
    rejects([&] { State::mark(path, "azeroth", first); });
    require(corrupt.open(QIODevice::ReadOnly), "Cannot read corrupt fixture.");
    require(corrupt.readAll().contains("\"x\":64"), "Corrupt evidence was overwritten.");
    corrupt.close();
    rejects([&] { State::mark(path, "../azeroth", first); });
    rejects([&] { State::mark(path, "azeroth", TileIndex(64, 0)); });
    rejects([&] { State::pending(path, "kalimdor", 32); });

    QTemporaryDir unwritable;
    QFile obstruction(unwritable.path() + "/.noggit");
    require(obstruction.open(QIODevice::WriteOnly), "Cannot create path obstruction.");
    obstruction.close();
    rejects([&] { State::mark(unwritable.path().toStdString(), "azeroth", first); });
    diffuseEncodes = normalEncodes = 0;
    rejects([&] {
      State::writeTexturePair(unwritable.path().toStdString(), "azeroth", first,
        encodeDiffuse, encodeNormal);
    });
    require(diffuseEncodes == 0 && normalEncodes == 0, "Texture encoding started without persistent pending state.");
    std::cout << "PASS: derived map state, in-memory texture encoding, retry/rollback, locks, corruption and write failure.\n";
    return 0;
  }
  catch (std::exception const& error)
  {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
