#include <ClientData.hpp>
#include <noggit/client_data/RetailMapLightFile.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QTemporaryDir>

#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace MapLights = Noggit::Formats::RetailMapLights;
using Noggit::ClientData::RetailMapLightFile;
using MapLights::Bytes;

namespace
{
  void require(bool condition, char const* message)
  {
    if (!condition)
      throw std::runtime_error(message);
  }

  template<class F>
  void requireFailure(F action, char const* message)
  {
    try { action(); }
    catch (std::runtime_error const&) { return; }
    throw std::runtime_error(message);
  }

  void appendChunk(Bytes& file, std::string_view tag, Bytes const& payload)
  {
    auto const start = file.size();
    file.insert(file.end(), tag.rbegin(), tag.rend());
    file.resize(start + 8);
    auto const size = static_cast<std::uint32_t>(payload.size());
    std::memcpy(file.data() + start + 4, &size, sizeof(size));
    file.insert(file.end(), payload.begin(), payload.end());
  }

  Bytes fixture()
  {
    Bytes record(56);
    constexpr float fields[] = {256.f, 512.f, 42.f, 10.f, 20.f, 3.f};
    std::memcpy(record.data() + 8, fields, sizeof(fields));
    record[4] = record[5] = record[6] = 127;
    Bytes bytes;
    appendChunk(bytes, "MVER", {20, 0, 0, 0});
    appendChunk(bytes, "MPL3", record);
    return bytes;
  }

  void writeFile(QString const& path, Bytes const& bytes)
  {
    require(QDir().mkpath(QFileInfo(path).absolutePath()), "Could not create temporary project directory.");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write(bytes.data(), bytes.size()) == qint64(bytes.size()),
            "Could not write temporary fixture.");
  }
}

int main(int argc, char** argv)
try
{
  QCoreApplication app(argc, argv);
  QTemporaryDir temporary;
  require(temporary.isValid(), "No temporary test directory.");
  BlizzardArchive::ClientData client{temporary.path().toStdWString(), fixture()};

  auto file = RetailMapLightFile::load(client, "testmap", 42);
  require(file.lights && file.error.empty() && !file.fromProject() && file.fileDataId() == 42,
          "Map lights must expose the successful native archive source.");
  require(file.virtualPath() == "world/maps/testmap/testmap_lgt.wdt"
          && QDir::fromNativeSeparators(file.projectPath()) == temporary.filePath("world/maps/testmap/testmap_lgt.wdt"),
          "The native reference and concrete project destination must be available.");
  require(client.archiveReads == 1 && file.lights->front().id == 0 && !file.hasUnsavedChanges(),
          "Loading must use the exact FileDataID and retain original light zero.");
  file.save(*file.lights);
  require(!QFileInfo::exists(file.projectPath()), "A no-op save must not create a project override.");

  auto& draft = *file.lights;
  auto const* vectorAddress = &draft;
  draft.front().intensity = 4.f;
  auto added = draft.front();
  added.id = file.allocatePointId();
  draft.push_back(added);
  auto pending = file.pendingChanges();
  require(pending.added == 1 && pending.updated == 1 && pending.removed == 0,
          "Dirty source information must describe the actual draft.");
  file.discardChanges();
  require(&*file.lights == vectorAddress && draft.size() == 1 && draft.front().intensity == 3.f
          && !file.hasUnsavedChanges(), "Discard must retain UI vector references and restore saved values.");

  draft.front().intensity = 5.f;
  client.archiveAvailable = false;
  requireFailure([&] { file.reload(client); }, "A failed source reload must report an error.");
  require(&*file.lights == vectorAddress && draft.front().intensity == 5.f && file.hasUnsavedChanges(),
          "A failed reload must retain the current draft.");
  client.archiveAvailable = true;
  file.reload(client);
  require(&*file.lights == vectorAddress && draft.front().intensity == 3.f && !file.hasUnsavedChanges(),
          "Reload must refresh values while keeping the UI's vector reference.");

  require(QDir().mkpath(QFileInfo(file.projectPath()).absolutePath()), "Could not create temporary lock directory.");
  QLockFile lock(file.projectPath() + ".lock");
  require(lock.tryLock(0), "Could not take test lock.");
  draft.front().intensity = 6.f;
  requireFailure([&] { file.save(draft); }, "A held project lock must prevent saving.");
  require(file.hasUnsavedChanges() && !QFileInfo::exists(file.projectPath()),
          "Lock failure must leave the draft and project file consistent.");
  lock.unlock();
  file.save(draft);
  require(file.fromProject() && QFileInfo::exists(file.projectPath()) && !file.hasUnsavedChanges(),
          "An atomic save must publish the project override and clear the draft state.");

  auto const reads = client.archiveReads;
  auto second = RetailMapLightFile::load(client, "testmap", 42);
  require(second.fromProject() && second.lights->front().intensity == 6.f && client.archiveReads == reads,
          "Reopening must prefer the saved project file over CASC.");
  draft.front().intensity = 7.f;
  file.save(draft);
  second.lights->front().intensity = 8.f;
  requireFailure([&] { second.save(*second.lights); }, "A stale editor must not replace another session's save.");
  require(second.hasUnsavedChanges(), "A save conflict must retain the stale session's unsaved draft.");
  second.reload(client);
  require(second.lights->front().intensity == 7.f && !second.hasUnsavedChanges(),
          "Reload must resolve the external change from the project source.");

  auto bad = RetailMapLightFile::load(client, "missing", 99);
  require(!bad.lights && !bad.error.empty() && bad.fileDataId() == 99,
          "An unreadable FileDataID must provide source-specific error information.");
  bad = RetailMapLightFile::load(client, "unreferenced", 0);
  require(!bad.lights && bad.error.empty(), "An absent unreferenced satellite is distinct from a load error.");

  BlizzardArchive::ClientData idClient{temporary.filePath("id-only").toStdWString(), fixture()};
  auto const idPath = QString::fromStdString(idClient.getDiskPath(BlizzardArchive::Listfile::FileKey(42)));
  writeFile(idPath, fixture());
  auto byId = RetailMapLightFile::load(idClient, "testmap", 42);
  require(byId.lights && byId.fromProject() && byId.projectPath() == idPath && !idClient.archiveReads,
          "An ID-addressed project override must report its actual path and take precedence.");
  return 0;
}
catch (std::exception const& error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
