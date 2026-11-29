// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <string>
#include <Exception.hpp>
#include <ClientFile.hpp>
#include <Listfile.hpp>
#include <noggit/AsyncLoader.h>
#include <noggit/AsyncObject.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/errorHandling.h>
#include <noggit/Log.h>
#include <noggit/MapTile.h>
#include <noggit/formats/adt/ShadowlandsADTCodec.hpp>
#include <noggit/project/CurrentProject.hpp>
#include <util/exception_to_string.hpp>

#include <QtCore/QSettings>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <exception>
#include <list>
#include <sstream>

namespace
{
  bool uses_retail_load_reports()
  {
    auto* application = Noggit::Application::NoggitApplication::instance();
    return application->hasClientData()
      && application->clientData()->version() == BlizzardArchive::ClientVersion::RETAIL;
  }

  std::string async_object_name(AsyncObject const* object)
  {
    if (!object)
      return "<null>";

    auto const& file_key = object->file_key();
    return file_key.hasFilepath() ? file_key.filepath() : std::to_string(file_key.fileDataID());
  }

  bool string_ends_with(std::string const& value, std::string const& suffix)
  {
    return value.size() >= suffix.size()
      && value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
  }

  bool is_root_adt_path(std::string const& path)
  {
    if (!string_ends_with(path, ".adt"))
      return false;

    return !string_ends_with(path, "_tex0.adt")
      && !string_ends_with(path, "_obj0.adt")
      && !string_ends_with(path, "_obj1.adt")
      && !string_ends_with(path, "_lod.adt");
  }

  bool is_shadowlands_root_adt(std::string const& path)
  {
    auto* project = Noggit::Project::CurrentProject::get();
    return project
      && (project->projectVersion == Noggit::Project::ProjectVersion::SL
          || project->projectVersion == Noggit::Project::ProjectVersion::RETAIL
          || project->projectVersion == Noggit::Project::ProjectVersion::FOREVER)
      && is_root_adt_path(path);
  }

  std::string fourcc_name(std::uint32_t value)
  {
    // WoW stores chunk FourCC bytes reversed on disk (e.g. MCNK appears as KNCM).
    // Present them in canonical documentation order in diagnostics.
    std::string result(4, '.');
    for (std::size_t i = 0; i < 4; ++i)
    {
      auto const c = static_cast<unsigned char>((value >> ((3 - i) * 8)) & 0xFFu);
      result[i] = c >= 32 && c <= 126 ? static_cast<char>(c) : '.';
    }
    return result;
  }

  struct ModernAdtScanResult
  {
    bool opened = false;
    bool structurally_valid = false;
    std::size_t mcnk_count = 0;
  };

  void scan_mcnk_payload(char const* payload,
                         std::size_t payload_size,
                         bool has_header,
                         std::size_t chunk_index,
                         std::string const& label,
                         bool verbose)
  {
    constexpr std::size_t mcnk_header_size = 128;
    std::size_t pos = has_header ? mcnk_header_size : 0;

    if (pos > payload_size)
    {
      LogError << "[ModernADT] " << label << " MCNK[" << chunk_index
               << "] is smaller than its 128-byte header (size=" << payload_size << ")."
               << std::endl;
      return;
    }

    std::ostringstream subchunks;
    std::size_t subchunk_count = 0;

    while (pos + 8 <= payload_size)
    {
      std::uint32_t magic = 0;
      std::uint32_t declared_size = 0;
      std::memcpy(&magic, payload + pos, sizeof(magic));
      std::memcpy(&declared_size, payload + pos + 4, sizeof(declared_size));

      auto const data_pos = pos + 8;
      auto const remaining = payload_size - data_pos;
      if (declared_size > remaining)
      {
        LogError << "[ModernADT] " << label << " MCNK[" << chunk_index << "] subchunk "
                 << fourcc_name(magic) << " declares " << declared_size
                 << " bytes with only " << remaining << " remaining (offset=" << pos << ")."
                 << std::endl;
        return;
      }

      if (verbose)
      {
        if (subchunk_count != 0)
          subchunks << ' ';
        subchunks << fourcc_name(magic) << '(' << declared_size << ')';
      }
      ++subchunk_count;

      pos = data_pos + declared_size;
    }

    if (pos != payload_size)
    {
      LogError << "[ModernADT] " << label << " MCNK[" << chunk_index << "] leaves "
               << (payload_size - pos) << " trailing byte(s) after subchunk scan."
               << std::endl;
    }

    if (verbose)
      LogDebug << "[ModernADT] " << label << " MCNK[" << chunk_index << "] size="
               << payload_size << " subchunks=" << subchunk_count << " :: "
               << subchunks.str() << '\n';
  }

  ModernAdtScanResult scan_modern_adt_file(std::string const& path,
                                           std::string const& label,
                                           bool mcnk_has_header,
                                           bool verbose, std::vector<std::uint8_t> const& bytes)
  {
    ModernAdtScanResult result;

    try
    {
      result.opened = true;
      auto const* data = reinterpret_cast<char const*>(bytes.data());
      auto const file_size = bytes.size();
      std::size_t pos = 0;
      bool valid = true;

      if (verbose)
        LogDebug << "[ModernADT] Scanning " << label << " file '" << path
                 << "' size=" << file_size << '\n';

      while (pos + 8 <= file_size)
      {
        std::uint32_t magic = 0;
        std::uint32_t declared_size = 0;
        std::memcpy(&magic, data + pos, sizeof(magic));
        std::memcpy(&declared_size, data + pos + 4, sizeof(declared_size));

        auto const payload_pos = pos + 8;
        auto const remaining = file_size - payload_pos;
        if (declared_size > remaining)
        {
          LogError << "[ModernADT] " << label << " top-level chunk " << fourcc_name(magic)
                   << " at offset " << pos << " declares " << declared_size
                   << " bytes with only " << remaining << " remaining."
                   << std::endl;
          valid = false;
          break;
        }

        if (magic == 0x4D434E4Bu) // on-disk bytes KNCM == canonical MCNK
        {
          scan_mcnk_payload(data + payload_pos,
                            declared_size,
                            mcnk_has_header,
                            result.mcnk_count,
                            label, verbose);
          ++result.mcnk_count;
        }
        else if (verbose)
        {
          LogDebug << "[ModernADT] " << label << " chunk " << fourcc_name(magic)
                   << " offset=" << pos << " size=" << declared_size << '\n';
        }

        pos = payload_pos + declared_size;
      }

      if (pos != file_size)
      {
        LogError << "[ModernADT] " << label << " scan stopped at " << pos
                 << " of " << file_size << " bytes."
                 << std::endl;
        valid = false;
      }

      result.structurally_valid = valid;
      if (verbose || !result.structurally_valid)
        LogDebug << "[ModernADT] " << label << " summary: MCNK=" << result.mcnk_count
                 << " structurally_valid=" << (result.structurally_valid ? "yes" : "no")
                 << '\n';
    }
    catch (std::exception const& e)
    {
      LogError << "[ModernADT] Unable to open/scan " << label << " file '" << path
               << "': " << e.what() << std::endl;
    }
    catch (...)
    {
      LogError << "[ModernADT] Unable to open/scan " << label << " file '" << path
               << "': unknown error." << std::endl;
    }

    return result;
  }

  bool run_shadowlands_split_adt_diagnostics(Noggit::Formats::ADT::ShadowlandsADTBackingStore const& backing, bool verbose)
  {
    using Part = Noggit::Formats::ADT::ShadowlandsADTPart;
    auto const& root_path = backing.source.root_path;
    if (verbose)
      LogDebug << "[ModernADT] Shadowlands split-ADT diagnostic path engaged for '"
               << root_path << "'." << '\n';

    auto scan = [&](Part part, char const* label) {
      return scan_modern_adt_file(backing.source.paths[static_cast<unsigned>(part)], label, part == Part::Root,
                                  verbose, backing.part(part).bytes);
    };
    auto const root = scan(Part::Root, "ROOT");
    auto const tex0 = scan(Part::Tex0, "TEX0");
    auto const obj0 = scan(Part::Obj0, "OBJ0");

    bool const complete = root.opened && tex0.opened && obj0.opened
      && root.structurally_valid && tex0.structurally_valid && obj0.structurally_valid
      && root.mcnk_count == 256 && tex0.mcnk_count == 256 && obj0.mcnk_count == 256;

    LogDebug << "[ModernADT] Tile '" << root_path << "' summary ROOT=" << root.mcnk_count
             << " TEX0=" << tex0.mcnk_count
             << " OBJ0=" << obj0.mcnk_count
             << " verified_256x3=" << (complete ? "yes" : "no")
             << '\n';

    if (!complete)
    {
      LogError << "[ModernADT] Split ADT diagnostic scan is incomplete. "
               << "Use the per-file/per-chunk diagnostics above to locate the first layout mismatch."
               << std::endl;
    }

    return complete;
  }
}

AsyncLoader* AsyncLoader::instance;

void AsyncLoader::setup(int threads)
{
  // make sure there's always at least one thread otherwise nothing can load
  instance = new AsyncLoader(std::max(1, threads));
}

bool AsyncLoader::is_loading(bool include_queued)
{
  std::lock_guard<std::mutex> const lock (_guard);
  return !_currently_loading.empty() || (include_queued && std::any_of(_to_load.begin(), _to_load.end(),
    [](auto const& queue) { return !queue.empty(); }));
}

void AsyncLoader::process()
{
  AsyncObject* object = nullptr;
  std::string object_name;

  QSettings settings;
  bool additional_log = settings.value("additional_file_loading_log", true).toBool();
  bool const detailed_adt_log = settings.value("diagnostics/adt_chunk_details", false).toBool();

  while (!_stop)
  {
    {
      std::unique_lock<std::mutex> lock (_guard);

      _state_changed.wait
      ( lock
      , [&]
        {
          return !!_stop || std::any_of ( _to_load.begin(), _to_load.end()
                                        , [](auto const& to_load) { return !to_load.empty(); }
                                        );
        }
      );

      if (_stop)
      {
        return;
      }

      for (auto& to_load : _to_load)
      {
        if (to_load.empty())
        {
          continue;
        }

        object = to_load.front();
        _currently_loading.emplace_back (object);
        to_load.pop_front();
        object_name = async_object_name(object);

        break;
      }
    }

    bool const retail = uses_retail_load_reports();
    try
    {
      if (additional_log)
      {
        LogDebug << "Loading file '" << object_name << "'" << '\n';
      }

      if (is_shadowlands_root_adt(object_name))
      {
        auto const backing = Noggit::Formats::ADT::ShadowlandsADTCodec::loadBackingStore(object_name);
        bool const split_verified = run_shadowlands_split_adt_diagnostics(backing, detailed_adt_log);
        if (!split_verified)
        {
          std::lock_guard<std::mutex> const lock(_guard);
          LogError << "[ModernADT] Refusing to pass an unverified Shadowlands ADT to the legacy loader: '"
                   << object_name << "'." << std::endl;

          record_failure(object, "Split ADT validation failed; see terrain diagnostics in log.txt.", retail);

          _currently_loading.remove(object);
          object->error_on_loading();
          _state_changed.notify_all();
          continue;
        }

        if (auto* tile = dynamic_cast<MapTile*>(object))
        {
          tile->finishLoadingShadowlandsTerrainOnly(backing);

          if (additional_log)
          {
            LogDebug << "[ModernADT] Loaded terrain-only Shadowlands tile '"
                     << object_name << "'." << '\n';
          }

          {
            std::lock_guard<std::mutex> const lock(_guard);
            _currently_loading.remove(object);
            _state_changed.notify_all();
          }
          continue;
        }

        {
          std::lock_guard<std::mutex> const lock(_guard);
          LogError << "[ModernADT] Verified Shadowlands root ADT was not a MapTile object: '"
                   << object_name << "'." << std::endl;
          if (retail) record_failure(object, "Validated root ADT is not a MapTile object.", true);
          _currently_loading.remove(object);
          object->error_on_loading();
          _state_changed.notify_all();
        }
        continue;
      }

      object->finishLoading();
      if (retail && object->loading_failed())
      {
        std::lock_guard<std::mutex> const lock(_guard);
        record_failure(object, "Loader marked this object as failed without an exception.", true);
      }

      if (additional_log && (!retail || !object->loading_failed()))
      {
        LogDebug << "Loaded  file '" << object_name << "'" << '\n';
      }

      {
        std::lock_guard<std::mutex> const lock (_guard);
        _currently_loading.remove (object);
        _state_changed.notify_all();
      }
    }
    catch (BlizzardArchive::Exceptions::FileReadFailedError const& e)
    {
      std::lock_guard<std::mutex> const lock(_guard);

      LogError << "Caught file read error while loading '" << object_name << "': " << e.what() << std::endl;

      record_failure(object, e.what(), retail);

      _currently_loading.remove(object);
      object->error_on_loading();
      _state_changed.notify_all();
    }
    catch (...)
    {
      std::lock_guard<std::mutex> const lock(_guard);

      std::string const reason{ util::exception_to_string(std::current_exception()) };
      LogError << "Caught unknown error while loading '" << object_name << "': " << reason <<  std::endl;

      record_failure(object, reason, retail);

      _currently_loading.remove(object);
      object->error_on_loading();
      _state_changed.notify_all();
    }
  }
}

void AsyncLoader::queue_for_load (AsyncObject* object)
{
  std::lock_guard<std::mutex> const lock (_guard);
  _to_load[(size_t)object->loading_priority()].push_back (object);
  _state_changed.notify_one();
}

void AsyncLoader::ensure_deletable (AsyncObject* object)
{
  std::unique_lock<std::mutex> lock (_guard);
  _state_changed.wait
  ( lock
  , [&]
    {
      auto& to_load = _to_load[(size_t)object->loading_priority()];
      auto const& it = std::find (to_load.begin(), to_load.end(), object);
      if (it != to_load.end())
      {
        to_load.erase(it);
        return true;
      }
      else
      {
        return std::find (_currently_loading.begin(), _currently_loading.end(), object) == _currently_loading.end();
      }
    }
  );
}

AsyncLoader::AsyncLoader(int numThreads)
  : _stop (false)
{
  for (int i = 0; i < numThreads; ++i)
  {
    _threads.emplace_back (&AsyncLoader::process, this);
  }
}

AsyncLoader::~AsyncLoader()
{
  {
    std::unique_lock<std::mutex> lock(_guard);
    _stop = true;
  }
  _state_changed.notify_all();

  for (auto& thread : _threads)
  {
    thread.join();
  }
  if (instance == this) instance = nullptr;
}

bool AsyncLoader::important_object_failed_loading() const
{
  return uses_retail_load_reports() ? !_failures.required().empty() : _important_object_failed_loading.load();
}

void AsyncLoader::reset_object_fail()
{
  _important_object_failed_loading = false;
}

std::vector<LoadFailure> AsyncLoader::loading_failures() const
{
  return _failures.required();
}

void AsyncLoader::forget_failure(AsyncObject const* object)
{
  _failures.forget(object);
}

std::string AsyncLoader::failure_report_path() const
{
  static auto const path = QDir::current().absoluteFilePath(
    "logs/load-errors-" + QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmss-")
    + QString::number(QCoreApplication::applicationPid()) + ".jsonl").toStdString();
  return path;
}

void AsyncLoader::record_failure(AsyncObject const* object, std::string const& reason, bool retail)
{
  if (!retail)
  {
    if (object->is_required_when_saving()) _important_object_failed_loading = true;
    return;
  }
  auto const name = async_object_name(object);
  bool const required = object->is_required_when_saving();
  _failures.record(object, {name, reason, required});
  auto const path = QString::fromStdString(failure_report_path());
  QJsonObject entry{
    {"timeUtc", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
    {"asset", QString::fromStdString(name)},
    {"reason", QString::fromStdString(reason)},
    {"requiredForSaving", required}
  };
  QFile file(path);
  auto const bytes = QJsonDocument(entry).toJson(QJsonDocument::Compact) + '\n';
  if (!QDir().mkpath(QFileInfo(path).absolutePath()) || !file.open(QIODevice::WriteOnly | QIODevice::Append)
      || file.write(bytes) != bytes.size() || !file.flush())
    LogError << "Cannot persist load error report: " << path.toStdString() << std::endl;
}
