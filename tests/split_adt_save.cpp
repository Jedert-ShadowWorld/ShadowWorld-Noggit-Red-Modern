// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <noggit/formats/adt/SplitAdtSaveTransaction.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QProcess>
#include <QTemporaryDir>

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#endif

namespace Tx = Noggit::Formats::ADT::SplitAdtSave;
namespace
{
  QString const root = "world/maps/test/test_1_2.adt";
  QString const tex = "world/maps/test/test_1_2_tex0.adt";
  QString const obj = "world/maps/test/test_1_2_obj0.adt";
  QString const reference = ".noggit/lod-reference/" + root + ".root";
  QString const neighbour = "world/maps/test/test_2_2.adt";
  QString const neighbour_obj = "world/maps/test/test_2_2_obj0.adt";
  Tx::LogCallback const quiet = [](QString const&) {};

  void require(bool value, char const* message)
  {
    if (!value) throw std::runtime_error(message);
  }

  template<class Function> std::string rejects(Function function)
  {
    try { function(); }
    catch (std::exception const& error) { return error.what(); }
    throw std::runtime_error("Invalid transaction was accepted");
  }

  QString path(QString const& project, QString const& relative) { return QDir(project).filePath(relative); }

  void write(QString const& name, QByteArray const& bytes)
  {
    require(QDir().mkpath(QFileInfo(name).absolutePath()), "Cannot create fixture directory");
    QFile file(name);
    require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(), "Cannot write fixture");
  }

  QByteArray read(QString const& name)
  {
    QFile file(name);
    require(file.open(QIODevice::ReadOnly), "Cannot read fixture");
    return file.readAll();
  }

  QStringList journals(QString const& project)
  {
    return QDir(path(project, ".noggit/adt-save")).entryList({"*.txn"}, QDir::Files);
  }

  QString journal(QString const& project)
  {
    auto const names = journals(project);
    require(names.size() == 1, "Expected exactly one recovery journal");
    return path(project, ".noggit/adt-save/" + names.front());
  }

  std::vector<Tx::Part> changes()
  {
    return {{root, "new root"}, {tex, "new textures"}, {obj, "new objects"}, {reference, "retained original root"}};
  }

  std::vector<Tx::TileParts> groupChanges()
  {
    return {{root, changes()}, {neighbour, {{neighbour_obj, "new neighbour objects"}}}};
  }

  void original(QString const& project)
  {
    write(path(project, root), "old root");
    write(path(project, tex), "old textures");
  }

  void verifyOriginal(QString const& project)
  {
    require(read(path(project, root)) == "old root", "Recovery did not restore original ROOT");
    require(read(path(project, tex)) == "old textures", "Recovery did not restore original TEX0");
    require(!QFileInfo::exists(path(project, obj)), "Recovery retained a newly created object override");
    require(!QFileInfo::exists(path(project, reference)), "Recovery retained a partial reference set");
    require(journals(project).isEmpty(), "Completed recovery retained its journal");
  }

  void interrupt(QString const& project, QString const& point, QString const& mode = "--interrupt")
  {
    QProcess child;
    child.start(QCoreApplication::applicationFilePath(), {mode, project, point});
    require(child.waitForStarted(5000) && child.waitForFinished(10000), "Interrupted-save subprocess did not finish");
    if (child.exitCode() != 86)
      throw std::runtime_error("Subprocess did not reach the requested interruption: " + child.readAllStandardError().toStdString());
    require(journals(project).size() == 1, "Interrupted save lost its persistent journal");
  }

#ifdef _WIN32
  struct ReplacementLock
  {
    HANDLE handle;
    explicit ReplacementLock(QString const& name)
      : handle(CreateFileW(reinterpret_cast<LPCWSTR>(name.utf16()), GENERIC_READ,
          FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr))
    { require(handle != INVALID_HANDLE_VALUE, "Cannot lock fixture destination"); }
    ~ReplacementLock() { CloseHandle(handle); }
  };
#endif
}

int main(int argc, char** argv)
{
  QCoreApplication app(argc, argv);
  try
  {
    auto const args = app.arguments();
    if (args.size() == 4 && (args[1] == "--interrupt" || args[1] == "--interrupt-group" || args[1] == "--register"))
    {
      unsigned commits = 0;
      auto const onLog = [&](QString const& message)
      {
        bool stop = args[3] == "prepared" && message.contains("Prepared ");
        if (message.startsWith("[ADT transaction] commit:"))
          stop |= args[3] == QString::number(++commits);
        stop |= args[3] == "finishing" && message.contains("Commit complete; finishing:");
        if (stop) std::_Exit(86); // No destructors: simulate termination during replacement.
      };
      if (args[1] == "--register")
        Tx::saveGroup(args[2], {{root, changes()}}, onLog, {
          {{"custom-listfile.csv", "123;textures"}, std::nullopt}, {{"world/maps/test/test.wdt", "references"}, QByteArray("old WDT")}});
      else if (args[1] == "--interrupt-group")
        Tx::saveGroup(args[2], groupChanges(), onLog);
      else
        Tx::save(args[2], root, changes(), onLog);
      throw std::runtime_error("Interruption point was not visited");
    }

    {
      QTemporaryDir project;
      original(project.path());
      write(path(project.path(), neighbour_obj), "old neighbour objects");
      interrupt(project.path(), "finishing", "--interrupt-group");
      require(read(path(project.path(), neighbour_obj)) == "new neighbour objects", "Fixture did not replace the neighbour");
      require(Tx::recover(project.path(), neighbour, quiet), "The second tile failed to find the group journal");
      verifyOriginal(project.path());
      require(read(path(project.path(), neighbour_obj)) == "old neighbour objects", "Group recovery skipped the neighbour");
      auto const written = Tx::saveGroup(project.path(), groupChanges(), quiet);
      require(written.size() == 5 && written.back() == neighbour_obj, "Group did not report the files written");
      require(Tx::saveGroup(project.path(), groupChanges(), quiet).empty(), "An identical group performed writes");
    }

    {
      QTemporaryDir project;
      original(project.path());
      write(path(project.path(), "world/maps/test/test.wdt"), "old WDT");
      interrupt(project.path(), "finishing", "--register");
      require(read(path(project.path(), "custom-listfile.csv")) == "123;textures", "Custom mapping was not installed");
      require(Tx::recover(project.path(), "world/maps/other/other_1_1.adt", quiet), "Other maps must detect pending registrations");
      verifyOriginal(project.path());
      require(!QFileInfo::exists(path(project.path(), "custom-listfile.csv")), "Uncommitted registration survived recovery");
      require(read(path(project.path(), "world/maps/test/test.wdt")) == "old WDT", "MAID recovery failed");
      rejects([&]{ Tx::saveGroup(project.path(), {{root, changes()}}, quiet, {
        {{"world/maps/test/test.wdt", "changed"}, QByteArray("stale snapshot")}}); });
      verifyOriginal(project.path());
    }

    // Terminate before any replacement, between replacements, and after the
    // last replacement but before the durable rollback boundary is removed.
    for (QString const point : {"prepared", "2", "3", "4", "finishing"})
    {
      QTemporaryDir project;
      require(project.isValid(), "Cannot create fixture project");
      original(project.path());
      interrupt(project.path(), point);
      if (point != "prepared") require(read(path(project.path(), root)) == "new root", "Fixture did not replace ROOT before termination");
      Tx::recoverAll(project.path(), quiet);
      verifyOriginal(project.path());
      require(!Tx::recover(project.path(), root, quiet), "Recovery was not idempotent");
      Tx::save(project.path(), root, changes(), quiet);
      require(journals(project.path()).isEmpty(), "Successful retry retained its journal");
      require(read(path(project.path(), root)) == "new root" && read(path(project.path(), obj)) == "new objects", "Retry failed to publish the complete tile");
    }

    {
      QTemporaryDir project;
      original(project.path());
      interrupt(project.path(), "finishing");
      auto const recovery = journal(project.path());
      QLockFile owner(recovery + ".lock");
      owner.setStaleLockTime(0);
      require(owner.tryLock(0), "Cannot acquire the dead subprocess lock");
      require(rejects([&] { Tx::recoverAll(project.path(), quiet); }).find("lock") != std::string::npos,
        "Recovery took over an active transaction");
      require(read(path(project.path(), root)) == "new root", "Active owner's files were changed");
      owner.unlock();
      // Validate all destinations before any restoration, including later parts.
      write(path(project.path(), reference), "external edit");
      require(rejects([&] { Tx::recoverAll(project.path(), quiet); }).find("conflict") != std::string::npos,
        "Recovery overwrote an external change");
      require(read(path(project.path(), root)) == "new root" && read(path(project.path(), reference)) == "external edit"
        && QFileInfo::exists(recovery), "Conflict recovery modified a destination or discarded its journal");
      write(path(project.path(), reference), "retained original root");
      Tx::recoverAll(project.path(), quiet);
      verifyOriginal(project.path());
    }

    {
      QTemporaryDir project;
      original(project.path());
      interrupt(project.path(), "2");
      auto const recovery = journal(project.path());
      auto bytes = read(recovery);
      bytes[bytes.size() - 1] = bytes.back() ^ 1;
      write(recovery, bytes);
      require(rejects([&] { Tx::recoverAll(project.path(), quiet); }).find("checksum") != std::string::npos,
        "Recovery accepted a corrupted backup");
      require(read(path(project.path(), root)) == "new root" && QFileInfo::exists(recovery),
        "Corrupt journal recovery changed a destination or discarded evidence");
    }

    {
      QTemporaryDir project;
      original(project.path());
      unsigned messages = 0;
#ifdef _WIN32
    {
      QTemporaryDir project;
      original(project.path());
      write(path(project.path(), neighbour_obj), "old neighbour objects");
      ReplacementLock locked(path(project.path(), neighbour_obj));
      auto const error = rejects([&] { Tx::saveGroup(project.path(), groupChanges(), quiet); });
      require(error.find("commit") != std::string::npos, "Group replacement error lost its diagnostic");
      verifyOriginal(project.path());
      require(read(path(project.path(), neighbour_obj)) == "old neighbour objects", "Failed group changed the locked neighbour");
    }

      ReplacementLock locked(path(project.path(), root));
#endif
      Tx::save(project.path(), root, {{root, "old root"}, {tex, "old textures"}}, [&](QString const&) { ++messages; });
      require(messages == 0 && journals(project.path()).isEmpty(), "Identical bytes caused replacement work");
      require(rejects([&] { Tx::save(project.path(), root, {{"../outside.adt", "bad"}}, quiet); }).find("path") != std::string::npos,
        "Transaction accepted a destination outside its tile");
    }

#ifdef _WIN32
    {
      QTemporaryDir project;
      original(project.path());
      {
        ReplacementLock locked(path(project.path(), tex));
        auto const error = rejects([&] { Tx::save(project.path(), root, changes(), quiet); });
        require(error.find("commit") != std::string::npos && error.find("Qt file error") != std::string::npos,
          "Commit error lost its stage or file error diagnostic");
        verifyOriginal(project.path());
      }
      Tx::save(project.path(), root, changes(), quiet);
      require(read(path(project.path(), root)) == "new root", "Save did not recover after replacement lock release");
    }
#endif
    std::cout << "PASS: interrupted split-ADT recovery, rollback, retry, active locks, conflicts and checksum validation\n";
    return 0;
  }
  catch (std::exception const& error)
  {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
