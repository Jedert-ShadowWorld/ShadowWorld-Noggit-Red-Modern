// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <noggit/AsyncObject.h>
#include <noggit/AsyncLoader.h>
#include <noggit/Log.h>
#include <noggit/MapHeaders.h>
#include <noggit/MapTile.h>
#include <noggit/ModelInstance.h>
#include <noggit/WMOInstance.h>
#include <noggit/World.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/formats/adt/RetailResourceSave.hpp>

#include <ClientFile.hpp>
#include <Listfile.hpp>

#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace
{
  constexpr std::uint32_t on_disk_fourcc(char a, char b, char c, char d)
  {
    return (static_cast<std::uint32_t>(a) << 24)
         | (static_cast<std::uint32_t>(b) << 16)
         | (static_cast<std::uint32_t>(c) << 8)
         | static_cast<std::uint32_t>(d);
  }

  std::uint16_t read_u16(char const* data, std::size_t offset)
  {
    std::uint16_t value = 0;
    std::memcpy(&value, data + offset, sizeof(value));
    return value;
  }

  std::uint32_t read_u32(char const* data, std::size_t offset)
  {
    std::uint32_t value = 0;
    std::memcpy(&value, data + offset, sizeof(value));
    return value;
  }

  std::string split_adt_path(std::string const& root_path, std::string const& suffix)
  {
    auto const extension = root_path.rfind(".adt");
    if (extension == std::string::npos)
      return root_path + suffix;
    return root_path.substr(0, extension) + suffix + ".adt";
  }

  // Modern OBJ0 placement IDs are resolved to their listfile paths before they
  // enter Noggit's legacy model pipeline. This mirrors what downport tools do:
  // translate the modern FileDataID reference to the canonical asset name, then
  // let the active client/listfile resolve that name back to the FileDataID that
  // actually exists in the currently opened CASC. It also gives the M2 loader a
  // real pathname for .skin/.anim sidecars and modern MD21 adaptation.
  void load_modern_objects_before_exposing_tile(AsyncObject const* object)
  {
    auto* tile = dynamic_cast<MapTile*>(const_cast<AsyncObject*>(object));
    if (!tile || !object->file_key().hasFilepath())
      return;

    auto const& root_path = object->file_key().filepath();
    if (root_path.size() < 4 || root_path.compare(root_path.size() - 4, 4, ".adt") != 0)
      return;

    if (!object->begin_modern_attachment(false))
      return;

    auto finish_state = [&]
    {
      object->finish_modern_attachment(false);
    };

    try
    {
      auto* app = Noggit::Application::NoggitApplication::instance();
      auto* client_data = app->clientData();
      auto* world = tile->getWorld();
      if (!client_data || !client_data->listfile() || !world)
      {
        finish_state();
        return;
      }

      auto const obj0_path = split_adt_path(root_path, "_obj0");
      namespace Resources = Noggit::Formats::ADT::RetailResourceSave;
      auto const ids = client_data->version() == BlizzardArchive::ClientVersion::RETAIL
        ? Resources::tileFileIds(QString::fromStdString(root_path)) : std::nullopt;
      auto const obj0_key = Resources::sourceKey(ids, obj0_path);
      if (!obj0_key) { finish_state(); return; }
      BlizzardArchive::ClientFile obj0_file(*obj0_key, client_data);
      if (obj0_file.isEof() || obj0_file.getSize() < 12)
      {
        finish_state();
        return;
      }

      auto const* data = obj0_file.getBuffer();
      auto const file_size = obj0_file.getSize();
      std::vector<ENTRY_MDDF> m2_placements;
      std::vector<ENTRY_MODF> wmo_placements;
      Noggit::Formats::ADT::RetailObjectTransfer::WmoSources retail_wmos;
      Noggit::Formats::ADT::RetailObjectTransfer::ModelSources retail_models;
      if (client_data->version() == BlizzardArchive::ClientVersion::RETAIL)
      {
        using namespace Noggit::Formats::ADT::RetailObjectTransfer;
        auto const* first = reinterpret_cast<std::uint8_t const*>(data);
        Bytes primary(first, first + file_size);
        std::optional<Bytes> lod;
        bool lod_known = true;
        try
        {
          auto const lod_key = Resources::sourceKey(ids, split_adt_path(root_path, "_obj1"));
          if (lod_key && (ids || client_data->exists(*lod_key)))
          {
            BlizzardArchive::ClientFile file(*lod_key, client_data);
            if (file.isEof()) throw std::runtime_error("Present OBJ1 is unreadable");
            auto const* begin = reinterpret_cast<std::uint8_t const*>(file.getBuffer());
            lod.emplace(begin, begin + file.getSize());
          }
        }
        catch (std::exception const& error)
        {
          lod_known = false;
          LogError << "[ModernADT][Objects] Cannot retain WMO LOD provenance for " << root_path
                   << ": " << error.what() << std::endl;
        }
        try
        {
          retail_wmos = readWmoSources(primary, lod, lod_known, &retail_models);
        }
        catch (std::exception const& error)
        {
          // Placements stay loaded; saving validates the source tables separately.
          LogError << "[ModernADT][Objects] Cannot retain WMO source metadata for " << root_path
                   << ": " << error.what() << std::endl;
          retail_models.clear();
          try { retail_wmos = readWmoSources(primary, {}, false, &retail_models); }
          catch (std::exception const&) {}
        }
      }

      std::size_t pos = 0;
      while (pos + 8 <= file_size)
      {
        std::uint32_t magic = 0;
        std::uint32_t size = 0;
        std::memcpy(&magic, data + pos, sizeof(magic));
        std::memcpy(&size, data + pos + 4, sizeof(size));
        auto const payload = pos + 8;
        if (size > file_size - payload)
          throw std::runtime_error("Shadowlands OBJ0 contains a truncated top-level chunk.");

        if (magic == on_disk_fourcc('M', 'D', 'D', 'F'))
        {
          if (size % sizeof(ENTRY_MDDF) != 0)
            throw std::runtime_error("Shadowlands OBJ0 MDDF size is not aligned to ENTRY_MDDF.");
          auto const count = size / sizeof(ENTRY_MDDF);
          m2_placements.resize(count);
          if (size)
            std::memcpy(m2_placements.data(), data + payload, size);
        }
        else if (magic == on_disk_fourcc('M', 'O', 'D', 'F'))
        {
          if (size % sizeof(ENTRY_MODF) != 0)
            throw std::runtime_error("Shadowlands OBJ0 MODF size is not aligned to ENTRY_MODF.");
          auto const count = size / sizeof(ENTRY_MODF);
          wmo_placements.resize(count);
          if (size)
            std::memcpy(wmo_placements.data(), data + payload, size);
        }

        pos = payload + size;
      }

      std::size_t loaded_m2 = 0;
      std::size_t loaded_wmo = 0;
      std::size_t unresolved_m2 = 0;
      std::size_t unresolved_wmo = 0;
      std::size_t unnamed_m2 = 0;
      std::size_t unnamed_wmo = 0;
      auto const context = world->getRenderContext();

      for (auto const& placement : m2_placements)
      {
        if (!placement.nameID)
        {
          ++unresolved_m2;
          continue;
        }

        auto const path = client_data->listfile()->getPath(placement.nameID);
        if (path.empty())
        {
          ++unnamed_m2;
          continue;
        }

        BlizzardArchive::Listfile::FileKey key(path, placement.nameID);
        ModelInstance instance(key, &placement, context);
        if (auto it = retail_models.find(placement.uniqueID); it != retail_models.end())
          instance.retailSource = std::make_shared<Noggit::Formats::ADT::RetailObjectTransfer::PlacementSource>(std::move(it->second));
        tile->add_model(world->add_model_instance(std::move(instance), tile->tile_is_being_reloaded(), false));
        ++loaded_m2;
      }

      for (auto placement : wmo_placements)
      {
        if (!placement.nameID)
        {
          ++unresolved_wmo;
          continue;
        }

        auto const path = client_data->listfile()->getPath(placement.nameID);
        if (path.empty())
        {
          ++unnamed_wmo;
          continue;
        }

        if (placement.scale == 0)
          placement.scale = 1024;

        BlizzardArchive::Listfile::FileKey key(path, placement.nameID);
        WMOInstance instance(key, &placement, context);
        if (auto it = retail_wmos.find(placement.uniqueID); it != retail_wmos.end())
          instance.set_retail_source(std::move(it->second));
        tile->add_model(world->add_wmo_instance(
          std::move(instance), tile->tile_is_being_reloaded(), false));
        ++loaded_wmo;
      }

      if (loaded_m2 || loaded_wmo)
        world->need_model_updates = true;

      LogDebug << "[ModernADT][Objects] tile=" << tile->index.x << ',' << tile->index.z
               << " OBJ0 MDDF=" << m2_placements.size()
               << " MODF=" << wmo_placements.size()
               << " loadedM2=" << loaded_m2
               << " loadedWMO=" << loaded_wmo
               << " unresolvedM2FileDataID=" << unresolved_m2
               << " unresolvedWMOFileDataID=" << unresolved_wmo
               << " unnamedM2FileDataID=" << unnamed_m2
               << " unnamedWMOFileDataID=" << unnamed_wmo
               << std::endl;
    }
    catch (std::exception const& e)
    {
      LogError << "[ModernADT][Objects] Failed loading OBJ0 for '" << root_path
               << "': " << e.what() << ". Terrain remains usable." << std::endl;
    }
    catch (...)
    {
      LogError << "[ModernADT][Objects] Failed loading OBJ0 for '" << root_path
               << "' with an unknown exception. Terrain remains usable." << std::endl;
    }

    finish_state();
  }

  // Water is currently attached after MapTile's terrain loader sets finished=true.
  // finishedLoading() can be queried from several threads, so the old one-shot set
  // allowed a second caller to observe/use the tile while the first caller was still
  // mutating TileWater. Keep a per-object loading/completed state and make every caller
  // wait until the MH2O attachment has fully completed before reporting the tile ready.
  void load_modern_mh2o_before_exposing_tile(AsyncObject const* object)
  {
    auto* tile = dynamic_cast<MapTile*>(const_cast<AsyncObject*>(object));
    if (!tile || !object->file_key().hasFilepath())
      return;

    auto const& path = object->file_key().filepath();
    if (path.size() < 4 || path.compare(path.size() - 4, 4, ".adt") != 0)
      return;

    if (!object->begin_modern_attachment(true))
      return;

    auto finish_state = [&]
    {
      object->finish_modern_attachment(true);
    };

    try
    {
      namespace Resources = Noggit::Formats::ADT::RetailResourceSave;
      auto* client_data = Noggit::Application::NoggitApplication::instance()->clientData();
      auto const ids = client_data->version() == BlizzardArchive::ClientVersion::RETAIL
        ? Resources::tileFileIds(QString::fromStdString(path)) : std::nullopt;
      auto const key = Resources::sourceKey(ids, path);
      if (!key) { finish_state(); return; }
      BlizzardArchive::ClientFile file(*key, client_data);

      auto const* data = file.getBuffer();
      auto const file_size = file.getSize();

      bool has_legacy_mcin = false;
      std::size_t mcnk_count = 0;
      std::size_t mh2o_payload = 0;
      std::uint32_t mh2o_size = 0;

      std::size_t pos = 0;
      while (pos + 8 <= file_size)
      {
        std::uint32_t magic = 0;
        std::uint32_t size = 0;
        std::memcpy(&magic, data + pos, sizeof(magic));
        std::memcpy(&size, data + pos + 4, sizeof(size));

        auto const payload = pos + 8;
        if (size > file_size - payload)
        {
          finish_state();
          return;
        }

        if (magic == on_disk_fourcc('M', 'C', 'I', 'N'))
          has_legacy_mcin = true;
        else if (magic == on_disk_fourcc('M', 'C', 'N', 'K'))
          ++mcnk_count;
        else if (magic == on_disk_fourcc('M', 'H', '2', 'O'))
        {
          mh2o_payload = payload;
          mh2o_size = size;
        }

        pos = payload + size;
      }

      if (has_legacy_mcin || mcnk_count != 256 || !mh2o_payload || !mh2o_size)
      {
        finish_state();
        return;
      }

      constexpr std::size_t header_size = 12;
      constexpr std::size_t header_table_size = 256 * header_size;
      constexpr std::size_t info_size = 24;

      if (mh2o_size < header_table_size)
      {
        LogError << "[ModernADT][WaterAdapter] MH2O too small on tile "
                 << tile->index.x << ',' << tile->index.z << ": " << mh2o_size
                 << " bytes." << std::endl;
        finish_state();
        return;
      }

      auto const* mh2o = data + mh2o_payload;
      std::size_t wet_chunks = 0;
      std::size_t plausible_headers = 0;
      std::size_t layer_records = 0;
      std::set<std::uint16_t> metadata_values;

      for (std::size_t i = 0; i < 256; ++i)
      {
        auto const base = i * header_size;
        auto const ofs_information = read_u32(mh2o, base);
        auto const layer_count = read_u32(mh2o, base + 4);
        auto const ofs_attributes = read_u32(mh2o, base + 8);

        if (!ofs_information && !layer_count && !ofs_attributes)
          continue;

        ++wet_chunks;
        bool const information_in_range = ofs_information < mh2o_size;
        bool const attributes_in_range = !ofs_attributes || ofs_attributes < mh2o_size;
        bool const count_sane = layer_count > 0 && layer_count <= 64;
        bool const information_table_fits = information_in_range && count_sane &&
          static_cast<std::size_t>(ofs_information) +
            static_cast<std::size_t>(layer_count) * info_size <= mh2o_size;

        if (!(information_in_range && attributes_in_range && count_sane && information_table_fits))
          continue;

        ++plausible_headers;
        layer_records += layer_count;
        for (std::size_t layer = 0; layer < layer_count; ++layer)
        {
          auto const info_offset = static_cast<std::size_t>(ofs_information) + layer * info_size;
          metadata_values.insert(read_u16(mh2o + info_offset, 2));
        }
      }

      if (!wet_chunks || plausible_headers != wet_chunks)
      {
        if (wet_chunks)
          LogError << "[ModernADT][WaterAdapter] Refusing MH2O on tile "
                   << tile->index.x << ',' << tile->index.z << ": only "
                   << plausible_headers << '/' << wet_chunks << " headers validated."
                   << std::endl;
        finish_state();
        return;
      }

      std::ostringstream fields;
      bool first = true;
      for (auto const value : metadata_values)
      {
        if (!first)
          fields << ',';
        fields << "0x" << std::hex << value << std::dec;
        first = false;
      }

      LogDebug << "[ModernADT][WaterAdapter] Attaching synchronized water tile="
               << tile->index.x << ',' << tile->index.z
               << " wetChunks=" << wet_chunks
               << " layerRecords=" << layer_records
               << " metadataValues={" << fields.str() << "}." << std::endl;

      file.seek(mh2o_payload);
      tile->Water.readFromFile(file, mh2o_payload);

      LogDebug << "[ModernADT][WaterAdapter] Synchronized MH2O attachment complete for tile "
               << tile->index.x << ',' << tile->index.z << '.' << std::endl;
    }
    catch (std::exception const& e)
    {
      LogError << "[ModernADT][WaterAdapter] Failed to attach MH2O for '"
               << path << "': " << e.what() << ". Terrain remains usable." << std::endl;
    }
    catch (...)
    {
      LogError << "[ModernADT][WaterAdapter] Failed to attach MH2O for '"
               << path << "' with an unknown exception. Terrain remains usable."
               << std::endl;
    }

    finish_state();
  }
}

AsyncObject::AsyncObject(BlizzardArchive::Listfile::FileKey file_key) : _file_key(std::move(file_key)) {}

bool AsyncObject::begin_modern_attachment(bool water) const
{
  std::unique_lock<std::mutex> lock(_modern_attachment_mutex);
  auto& state = water ? _modern_water_state : _modern_objects_state;
  if (state == 2)
    return false;
  if (state == 1)
  {
    _modern_attachment_changed.wait(lock, [&] { return state == 2; });
    return false;
  }
  state = 1;
  return true;
}

void AsyncObject::finish_modern_attachment(bool water) const
{
  {
    std::lock_guard<std::mutex> lock(_modern_attachment_mutex);
    (water ? _modern_water_state : _modern_objects_state) = 2;
  }
  _modern_attachment_changed.notify_all();
}

[[nodiscard]]
BlizzardArchive::Listfile::FileKey const& AsyncObject::file_key() const
{
  return _file_key;
}

[[nodiscard]]
bool AsyncObject::finishedLoading() const
{
  bool const done = finished.load();
  if (done)
  {
    load_modern_mh2o_before_exposing_tile(this);
    load_modern_objects_before_exposing_tile(this);
  }
  return done;
}

[[nodiscard]]
bool AsyncObject::loading_failed() const
{
  return _loading_failed.load();
}

void AsyncObject::complete_loading(bool failed)
{
  {
    std::lock_guard<std::mutex> lock(_mutex);
    _loading_failed = failed;
    finished = true;
  }
  _state_changed.notify_all();
}

void AsyncObject::reset_loading()
{
  std::lock_guard<std::mutex> lock(_mutex);
  finished = false;
  _loading_failed = false;
}

void AsyncObject::wait_until_loaded()
{
  if (finished.load())
    return;

  if (_file_key.hasFilepath())
  {
    auto const& path = _file_key.filepath();
    if (path.size() >= 4 && path.compare(path.size() - 4, 4, ".blp") == 0)
      return;
  }

  std::unique_lock<std::mutex> lock(_mutex);
  _state_changed.wait(lock, [&] { return finished.load(); });
}

AsyncObject::~AsyncObject()
{
  if (AsyncLoader::instance) AsyncLoader::instance->forget_failure(this);
}

void AsyncObject::error_on_loading()
{
  LogError << "File " << (_file_key.hasFilepath() ? _file_key.filepath() : std::to_string(_file_key.fileDataID()))
           << " could not be loaded" << std::endl;
  complete_loading(true);
}

[[nodiscard]]
bool AsyncObject::is_required_when_saving() const
{
  return false;
}

[[nodiscard]]
async_priority AsyncObject::loading_priority() const
{
  return async_priority::medium;
}
