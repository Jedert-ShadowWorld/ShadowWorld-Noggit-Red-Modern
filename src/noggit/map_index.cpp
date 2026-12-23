// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <math/coordinates.hpp>
#include <noggit/AsyncLoader.h>
#include <noggit/MapChunk.h>
#include <noggit/MapTile.h>
#include <noggit/Log.h>
#include <noggit/DerivedMapState.hpp>
#include <noggit/Misc.h>
#include <noggit/World.h>
#include <noggit/ActionManager.hpp>
#include <noggit/Action.hpp>
#include <noggit/project/CurrentProject.hpp>
#include <noggit/project/MapCopies.hpp>
#include <noggit/map_index.hpp>
#include <noggit/uid_storage.hpp>
#include <noggit/formats/RetailWorldTables.hpp>
#include <noggit/application/NoggitApplication.hpp>
#include <ClientFile.hpp>
#include <noggit/database/SqlUIDStorage.h>
#include <noggit/formats/adt/UidRepair.hpp>
#include <noggit/formats/adt/UidRepairGeometry.hpp>
#include <noggit/formats/adt/ShadowlandsADTCodec.hpp>
#include <noggit/formats/adt/RetailResourceSave.hpp>
#include <noggit/formats/adt/SplitAdtSaveTransaction.hpp>
#include <noggit/ui/UidRepairReview.hpp>
#include <QApplication>
#include <QOpenGLContext>
#include <QSurface>
#include <QCryptographicHash>
#include <QSaveFile>
#include <QDir>
#include <QDateTime>
#include <QUuid>

#include <QtCore/QSettings>
#include <QByteArray>
#include <QTextStream>
#include <QRegExp>
#include <QFile>
#include <QFileInfo>

#include <forward_list>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <optional>
#include <sstream>

namespace
{
  std::optional<QByteArray> readLooseWdt(QString const& path)
  {
    QFile file(path);
    if (!file.exists()) return std::nullopt;
    if (!file.open(QIODevice::ReadOnly)) throw std::runtime_error("Cannot read the saved Retail WDT");
    auto bytes = file.readAll();
    if (file.error() != QFile::NoError) throw std::runtime_error("Cannot read the saved Retail WDT");
    return bytes;
  }
}

MapIndex::TileRange<false> MapIndex::loaded_tiles()
{
  return tiles<false>
    ([](TileIndex const&, MapTile* tile) { return !!tile && tile->finishedLoading(); });
}

MapIndex::TileRange<true> MapIndex::tiles_in_range(glm::vec3 const& pos, float radius)
{
  return tiles<true>
    ([this, pos, radius](TileIndex const& index, MapTile*)
      {
        return hasTile(index) && misc::getShortestDist
        (pos.x, pos.z, index.x * TILESIZE, index.z * TILESIZE, TILESIZE) <= radius;
      }
    );
}

MapIndex::TileRange<true> MapIndex::tiles_in_rect(glm::vec3 const& pos, float radius)
{
  glm::vec2 l_chunk{ pos.x - radius, pos.z - radius };
  glm::vec2 r_chunk{ pos.x + radius, pos.z + radius };

  return tiles<true>
    ([this, pos, radius, l_chunk, r_chunk](TileIndex const& index, MapTile*)
      {
        if (!hasTile(index) || radius == 0.f)
          return false;

        glm::vec2 l_tile{ index.x * TILESIZE, index.z * TILESIZE };
        glm::vec2 r_tile{ index.x * TILESIZE + TILESIZE, index.z * TILESIZE + TILESIZE };

        return ((l_chunk.x  <  r_tile.x) && (r_chunk.x >= l_tile.x) && (l_chunk.y  <  r_tile.y) && (r_chunk.y >= l_tile.y));
      }
    );
}

MapIndex::MapIndex (const std::string &pBasename, int map_id, World* world,
                    Noggit::NoggitRenderContext context, bool create_empty)
  : basename(pBasename)
  , _map_id (map_id)
  , _last_unload_time((clock() / CLOCKS_PER_SEC)) // to not try to unload right away
  , mBigAlpha(false)
  , mHasAGlobalWMO(false)
  , changed(false)
  , _sort_models_by_size_class(false)
  , highestGUID(0)
  , _world (world)
  , _context(context)
{
  Noggit::Formats::ADT::ShadowlandsADTCodec::recoverPendingSaves();

  QSettings settings;
  _unload_interval = settings.value("unload_interval", 30).toInt();
  _unload_dist = settings.value("unload_dist", 5).toInt();
  _loading_radius = settings.value("loading_radius", 2).toInt();

  if (create_empty)
  {
    _needs_wdt_creation = true;

    mHasAGlobalWMO = false;
    mBigAlpha = true;
    _sort_models_by_size_class = true;
    changed = false;

    for (int j = 0; j < 64; ++j)
    {
      for (int i = 0; i < 64; ++i)
      {
        mTiles[j][i].tile = nullptr;
        mTiles[j][i].onDisc = false;
        mTiles[j][i].flags = 0;
      }
    }

    return;
  }

  std::stringstream filename;
  filename << "World\\Maps\\" << basename << "\\" << basename << ".wdt";

  auto* const client = Noggit::Application::NoggitApplication::instance()->clientData();
  BlizzardArchive::ClientFile theFile(filename.str(), client);

  uint32_t fourcc;
  uint32_t size;

  // - MVER ----------------------------------------------

  uint32_t version;

  theFile.read(&fourcc, 4);
  theFile.read(&size, 4);
  theFile.read(&version, 4);

  //! \todo find the correct version of WDT files.
  assert(fourcc == 'MVER' && version == 18);

  // - MHDR ----------------------------------------------

  theFile.read(&fourcc, 4);
  theFile.read(&size, 4);

  assert(fourcc == 'MPHD');

  auto const headerBytes = theFile.read(&mphd, sizeof(MPHD));
  if (client->version() == BlizzardArchive::ClientVersion::RETAIL
      && fourcc == 'MPHD' && size == sizeof(MPHD) && headerBytes == sizeof(MPHD))
  {
    // The second word of Retail MPHD references the map's _lgt.wdt.
    _retail_map_light_fdid = mphd.something;
    _retail_mphd = true;
  }

  mHasAGlobalWMO = mphd.flags & FLAG_GLOBAL_OBJECT;
  mBigAlpha = mphd.flags & FLAG_BIG_ALPHA;
  _sort_models_by_size_class = mphd.flags & FLAG_DOODADS_SORT;

  if (client->version() != BlizzardArchive::ClientVersion::RETAIL && !(mphd.flags & FLAG_SHADING))
  {
    mphd.flags |= FLAG_SHADING;
    changed = true;
  }

  // - MAIN ----------------------------------------------

  theFile.read(&fourcc, 4);
  theFile.seekRelative(4);

  assert(fourcc == 'MAIN');

  /// this is the theory. Sadly, we are also compiling on 64 bit machines with size_t being 8 byte, not 4. Therefore, we can't do the same thing, Blizzard does in its 32bit executable.
  //theFile.read( &(mTiles[0][0]), sizeof( 8 * 64 * 64 ) );

  // We could skip for WMO only maps
  for (int j = 0; j < 64; ++j)
  {
    for (int i = 0; i < 64; ++i)
    {
      theFile.read(&mTiles[j][i].flags, 4);
      theFile.seekRelative(4);

      mTiles[j][i].tile = nullptr;

      if (!(mTiles[j][i].flags & 1))
        continue;

      std::stringstream adt_filename;
      adt_filename << "World\\Maps\\" << basename << "\\" << basename << "_" << i << "_" << j << ".adt";

      mTiles[j][i].onDisc = Noggit::Application::NoggitApplication::instance()->clientData()->existsOnDisk(adt_filename.str());

			if (mTiles[j][i].onDisc && client->version() != BlizzardArchive::ClientVersion::RETAIL)
			{
				mTiles[j][i].flags |= 1;
				changed = true;
			}
		}
	}

  if (!theFile.isEof() && mHasAGlobalWMO)
  {
    //! \note We actually don't load WMO only worlds, so we just stop reading here, k?
    //! \bug MODF reads wrong. The assertion fails every time. Somehow, it keeps being MWMO. Or are there two blocks?
    //! \nofuckingbug  on eof read returns just without doing sth to the var and some wdts have a MWMO without having a MODF so only checking for eof above is not enough

    // mHasAGlobalWMO = false;

    // - MWMO ----------------------------------------------

    theFile.read(&fourcc, 4);
    theFile.read(&size, 4);

    assert(fourcc == 'MWMO');

    globalWMOName = std::string(theFile.getPointer(), size);
    theFile.seekRelative(size);

    // - MODF ----------------------------------------------

    theFile.read(&fourcc, 4);
    theFile.read(&size, 4);

    assert(fourcc == 'MODF');

    theFile.read(&wmoEntry, sizeof(ENTRY_MODF));
    math::to_client(wmoEntry.pos);
  }

  // -----------------------------------------------------

  theFile.close();

  loadMinimapMD5translate();
}

void MapIndex::ensureModernWdtInProject()
{
  auto* client_data = Noggit::Application::NoggitApplication::instance()->clientData();
  if (client_data->version() == BlizzardArchive::ClientVersion::WOTLK)
  {
    return;
  }

  // New maps have no archive WDT to copy; serialize the current tile index.
  if (_needs_wdt_creation)
  {
    save();
    return;
  }

  std::stringstream wdt_filename;
  wdt_filename << "World\\Maps\\" << basename << "\\" << basename << ".wdt";

  auto const project_wdt_path =
    std::filesystem::path(Noggit::Project::CurrentProject::get()->ProjectPath)
    / BlizzardArchive::ClientData::normalizeFilenameInternal(wdt_filename.str());

  if (std::filesystem::exists(project_wdt_path))
  {
    // Older Forever saves may have replaced a FileDataID-based WDT with a legacy header.
    if (client_data->version() == BlizzardArchive::ClientVersion::FOREVER)
      save();
    return;
  }

  try
  {
    BlizzardArchive::ClientFile source_wdt(wdt_filename.str(), client_data);
    std::vector<char> source_data(source_wdt.getBuffer(),
                                  source_wdt.getBuffer() + source_wdt.getSize());
    BlizzardArchive::ClientFile project_wdt(wdt_filename.str(), client_data,
                                            BlizzardArchive::ClientFile::NEW_FILE);
    project_wdt.setBuffer(source_data);
    project_wdt.save();
    project_wdt.close();

    Log << "[WDT Save] Copied the original modern WDT to the project override: "
        << wdt_filename.str() << std::endl;
  }
  catch (std::exception const& error)
  {
    LogError << "[WDT Save] Failed to copy the original modern WDT to the project override: "
             << error.what() << std::endl;
    throw;
  }
}

bool MapIndex::saveall (World* world, derived_save_policy derived)
{
  world->wait_for_all_tile_updates();

  ensureModernWdtInProject();
  if (changed)
    save();

  saveMaxUID();

  bool success = true;
  auto saveTileParts = [&](MapTile* tile) {
    if (!tile || tile->loading_failed())
    {
      success = false;
      return;
    }
    tile->changed = !tile->saveTile(world, derived);
    if (tile->changed)
      success = false;
    else
      world->horizon.update_horizon_tile(tile);
  };
  if (Noggit::Application::NoggitApplication::instance()->clientData()->version()
      == BlizzardArchive::ClientVersion::FOREVER)
  {
    for (int y = 0; y < 64; ++y)
      for (int x = 0; x < 64; ++x)
      {
        TileIndex index(x, y);
        if (!hasTile(index)) continue;
        bool const temporary = !tileLoaded(index) && !tileAwaitingLoading(index);
        auto* tile = loadTile(index);
        if (tile) tile->wait_until_loaded();
        saveTileParts(tile);
        if (temporary && tile && !tile->changed) unloadTile(index);
      }
    saveMaxUID();
  }
  else
    for (MapTile* tile : loaded_tiles()) saveTileParts(tile);
  return success;
}

std::vector<char> MapIndex::serializeRetailWdt()
{
  if (mHasAGlobalWMO || _needs_wdt_creation)
    throw std::runtime_error("Retail WDT creation/global WMO rewriting is unsupported; existing file was preserved");
  auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
  BlizzardArchive::ClientFile source("world/maps/" + basename + "/" + basename + ".wdt", client);
  std::vector<std::uint32_t> tiles;
  tiles.reserve(4096);
  for (int z = 0; z < 64; ++z)
    for (int x = 0; x < 64; ++x) tiles.push_back(mTiles[z][x].flags);
  auto const flags = (mphd.flags & FLAG_SHADING) | (mBigAlpha ? FLAG_BIG_ALPHA : 0)
    | (_sort_models_by_size_class ? FLAG_DOODADS_SORT : 0);
  return Noggit::Formats::RetailWorldTables::updateWdt(
    {source.getBuffer(), source.getBuffer() + source.getSize()}, flags, tiles);
}

void MapIndex::save()
{
  std::stringstream filename;
  filename << "World\\Maps\\" << basename << "\\" << basename << ".wdt";

  if (auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
      client->version() == BlizzardArchive::ClientVersion::RETAIL
      || (client->version() == BlizzardArchive::ClientVersion::FOREVER && !_needs_wdt_creation && !mHasAGlobalWMO))
  {
    if (_needs_wdt_creation || client->version() == BlizzardArchive::ClientVersion::FOREVER)
    {
      if (mHasAGlobalWMO)
        throw std::runtime_error("Retail global WMO rewriting is unsupported; existing file was preserved");
      std::vector<std::uint32_t> tiles;
      tiles.reserve(4096);
      for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) tiles.push_back(mTiles[y][x].flags);
      auto flags = FLAG_SHADING | (mBigAlpha ? FLAG_BIG_ALPHA : 0)
        | (_sort_models_by_size_class ? FLAG_DOODADS_SORT : 0);
      namespace Tables = Noggit::Formats::RetailWorldTables;
      if (_needs_wdt_creation)
      {
        Noggit::Project::MapCopies::createTerrainIndex(basename, flags, tiles);
        _needs_wdt_creation = false;
        changed = false;
        return;
      }
      BlizzardArchive::ClientFile source(filename.str(), client);
      Tables::Bytes bytes(source.getBuffer(), source.getBuffer() + source.getSize());
      if (client->version() == BlizzardArchive::ClientVersion::FOREVER
          && Tables::legacyMapWithoutTerrainLod(bytes))
      {
        Tables::Bytes archived;
        if (client->readFile(BlizzardArchive::Listfile::FileKey(filename.str()), archived))
        {
          auto const chunks = Tables::chunks(archived);
          if (std::any_of(chunks.begin(), chunks.end(), [](auto const& c) { return c.tag == "MAID"; }))
            bytes = std::move(archived);
        }
      }
      auto updated = Tables::updateWdt(bytes, flags, tiles);
      if (updated.size() == source.getSize()
          && std::equal(updated.begin(), updated.end(), source.getBuffer()))
      {
        changed = false;
        return;
      }
      auto path = QString::fromStdString(client->getDiskPath(filename.str()));
      if (!QDir().mkpath(QFileInfo(path).absolutePath())) throw std::runtime_error("Cannot create WDT directory");
      QSaveFile output(path);
      if (!output.open(QIODevice::WriteOnly) || output.write(updated.data(), updated.size()) != qint64(updated.size()) || !output.commit())
        throw std::runtime_error("Cannot atomically save modern WDT");
    }
    else
    {
      using namespace Noggit::Formats::ADT;
      auto const path = QString::fromStdString("world/maps/" + basename + "/" + basename + ".wdt");
      auto const project = QString::fromStdString(Noggit::Project::CurrentProject::get()->ProjectPath);
      auto const previous = readLooseWdt(QDir(project).filePath(path));
      auto const bytes = serializeRetailWdt();
      SplitAdtSave::SharedPart const wdt{{path, QByteArray(bytes.data(), static_cast<int>(bytes.size()))}, previous};
      RetailResourceSave::saveGroup(project, {},
        [](QString const& line) { Log << line.toStdString() << std::endl; }, wdt);
    }
    changed = false;
    return;
  }

  //Log << "Saving WDT \"" << filename << "\"." << std::endl;

  util::sExtendableArray wdtFile;
  int curPos = 0;

  // MVER
  //  {
  wdtFile.Extend(8 + 0x4);
  SetChunkHeader(wdtFile, curPos, 'MVER', 4);

  // MVER data
  *(wdtFile.GetPointer<int>(8)) = 18;

  curPos += 8 + 0x4;
  //  }

  // MPHD
  //  {
  wdtFile.Extend(8);
  SetChunkHeader(wdtFile, curPos, 'MPHD', sizeof(MPHD));
  curPos += 8;

  mphd.flags = 0;
  mphd.something = 0;
  if (mHasAGlobalWMO)
      mphd.flags |= FLAG_GLOBAL_OBJECT;
  if (mBigAlpha)
      mphd.flags |= FLAG_BIG_ALPHA;
  if (_sort_models_by_size_class)
      mphd.flags |= FLAG_DOODADS_SORT;

  mphd.flags |= FLAG_SHADING;

  wdtFile.Insert(curPos, sizeof(MPHD), (char*)&mphd);
  curPos += sizeof(MPHD);

  // MAIN
  //  {
  wdtFile.Extend(8);
  SetChunkHeader(wdtFile, curPos, 'MAIN', 64 * 64 * 8);
  curPos += 8;

  for (int j = 0; j < 64; ++j)
  {
    for (int i = 0; i < 64; ++i)
    {
      wdtFile.Insert(curPos, 4, (char*)&mTiles[j][i].flags);
      wdtFile.Extend(4);
      curPos += 8;
    }
  }
  //  }

  if (mHasAGlobalWMO)
  {
    // MWMO
    //  {
    // the game requires the path to be zero terminated!
    if(globalWMOName[globalWMOName.size() - 1] != '\0')
    {
        globalWMOName += '\0';
    }
    wdtFile.Extend(8);
    SetChunkHeader(wdtFile, curPos, 'MWMO', static_cast<int>(globalWMOName.size()));
    curPos += 8;

    wdtFile.Insert(curPos, static_cast<unsigned long>(globalWMOName.size()), globalWMOName.data());
    curPos += static_cast<int>(globalWMOName.size());
    //  }

    // MODF
    //  {
    wdtFile.Extend(8);
    SetChunkHeader(wdtFile, curPos, 'MODF', sizeof(ENTRY_MODF));
    curPos += 8;

    auto entry = wmoEntry;
    math::to_server(entry.pos);
    wdtFile.Insert(curPos, sizeof(ENTRY_MODF), (char*)&entry);
    curPos += sizeof(ENTRY_MODF);
    //  }
  }

  BlizzardArchive::ClientFile f(filename.str(), Noggit::Application::NoggitApplication::instance()->clientData(),
                                BlizzardArchive::ClientFile::NEW_FILE);
  f.setBuffer(wdtFile.all_data());
  f.save();
  f.close();

  changed = false;
  _needs_wdt_creation = false;
}

void MapIndex::enterTile(const TileIndex& tile)
{
  if (!hasTile(tile))
  {
    return;
  }

  int cx = static_cast<int>(tile.x);
  int cz = static_cast<int>(tile.z);

  for (int pz = std::max(cz - _loading_radius, 0); pz <= std::min(cz + _loading_radius, 63); ++pz)
  {
      for (int px = std::max(cx - _loading_radius, 0); px <= std::min(cx + _loading_radius, 63); ++px)
    {
      loadTile(TileIndex(px, pz));
    }
  }
}

void MapIndex::update_model_tile(const TileIndex& tile, model_update type, SceneObject* instance)
{
  MapTile* adt = loadTile(tile);

  if (!adt)
    return;

  adt->wait_until_loaded();
  if (adt->loading_failed())
    return;

  bool modified = true;
  if (type == model_update::add || type == model_update::reattach)
    modified = adt->add_model(instance) || type == model_update::add;
  else if (type == model_update::remove)
    modified = adt->remove_model(instance);
  if (modified)
    markObjectTileChanged(*adt, instance->uid);
}

void MapIndex::markObjectTileChanged(MapTile& tile, std::uint32_t uid)
{
  std::lock_guard const lock(_object_changes_mutex);
  auto& associated = _object_changed_tiles[uid];
  std::erase_if(associated, [this](TileIndex const& index) { return !has_unsaved_changes(index); });
  tile.changed = true;
  associated.insert(tile.index);
}

std::vector<TileIndex> MapIndex::relatedDirtyTiles(std::vector<TileIndex> const& requested)
{
  std::set<TileIndex> closure(requested.begin(), requested.end());
  std::lock_guard const lock(_object_changes_mutex);
  bool expanded;
  do
  {
    auto const size = closure.size();
    for (auto const& [uid, associated] : _object_changed_tiles)
    {
      if (std::any_of(associated.begin(), associated.end(),
          [&](TileIndex const& tile) { return closure.contains(tile) && has_unsaved_changes(tile); }))
        for (auto const& tile : associated)
          if (has_unsaved_changes(tile))
            closure.insert(tile);
    }
    expanded = closure.size() != size;
  }
  while (expanded);
  return {closure.begin(), closure.end()};
}

void MapIndex::setChanged(const TileIndex& tile)
{
  MapTile* mTile = loadTile(tile);

  if (!!mTile)
  {
    mTile->changed = true;
  }
}

void MapIndex::setChanged(MapTile* tile)
{
  setChanged(tile->index);
}

void MapIndex::unsetChanged(const TileIndex& tile)
{
  // change the changed flag of the map tile
  if (hasTile(tile))
  {
    mTiles[tile.z][tile.x].tile->changed = false;
  }
}

bool MapIndex::has_unsaved_changes(const TileIndex& tile) const
{
  return (tileLoaded(tile) ? getTile(tile)->changed.load() : false);
}

void MapIndex::setFlag(bool to, glm::vec3 const& pos, uint32_t flag)
{
  TileIndex tile(pos);

  if (tileLoaded(tile))
  {
    setChanged(tile);

    int cx = (pos.x - tile.x * TILESIZE) / CHUNKSIZE;
    int cz = (pos.z - tile.z * TILESIZE) / CHUNKSIZE;

    MapChunk* chunk = getTile(tile)->getChunk(cx, cz);
    NOGGIT_CUR_ACTION->registerChunkFlagChange(chunk);
    chunk->setFlag(to, flag);
  }
}

MapTile* MapIndex::loadTile(const TileIndex& tile, bool reloading, bool load_models, bool load_textures)
{
  if (!hasTile(tile))
  {
    return nullptr;
  }

  if (tileLoaded(tile) || tileAwaitingLoading(tile))
  {
    return mTiles[tile.z][tile.x].tile.get();
  }

  std::stringstream filename;
  filename << "World\\Maps\\" << basename << "\\" << basename << "_" << tile.x << "_" << tile.z << ".adt";

  if (!Noggit::Application::NoggitApplication::instance()->clientData()->exists(filename.str()))
  {
    LogError << "The requested tile \"" << filename.str() << "\" does not exist! Oo" << std::endl;
    return nullptr;
  }

  mTiles[tile.z][tile.x].tile = std::make_unique<MapTile> (static_cast<int>(tile.x), static_cast<int>(tile.z), filename.str(),
     mBigAlpha, load_models, use_mclq_green_lava(), reloading, _world, _context, tile_mode::edit, load_textures);

  MapTile* adt = mTiles[tile.z][tile.x].tile.get();

  AsyncLoader::instance->queue_for_load(adt);
  _n_loaded_tiles++;

  return adt;
}

void MapIndex::reloadTile(const TileIndex& tile)
{
  if (tileLoaded(tile))
  {
    unloadTile(tile);
    loadTile(tile, true);
  }
}

void MapIndex::unloadTiles(const TileIndex& tile)
{
  if (((clock() / CLOCKS_PER_SEC) - _last_unload_time) > _unload_interval)
  {
    // ensure _unload_dist is always bigger than loading dist
    if (_unload_dist <= _loading_radius)
    {
        _unload_dist = _loading_radius + 1;
        QSettings settings;
        settings.setValue("unload_dist", _unload_dist);
        settings.sync();
    }

    for (MapTile* adt : loaded_tiles())
    {
      if (tile.dist(adt->index) > _unload_dist)
      {
        //Only unload adts not marked to save
        if (!adt->changed.load())
        {
          unloadTile(adt->index);
        }
      }
    }

    _last_unload_time = clock() / CLOCKS_PER_SEC;
  }
}

void MapIndex::unloadTile(const TileIndex& tile)
{
  // unloads a tile with given cords
  if (tileLoaded(tile))
  {
    // either log before or don't use a reference for the tile/make a copy
    // otherwise it can be deleted before the log because it comes from the adt itself (see unloadTiles)
    Log << "Unloading Tile " << tile.x << "-" << tile.z << std::endl;

    AsyncLoader::instance->ensure_deletable(mTiles[tile.z][tile.x].tile.get());
    mTiles[tile.z][tile.x].tile.reset();
    _n_loaded_tiles--;
  }
}

void MapIndex::markOnDisc(const TileIndex& tile, bool mto)
{
  if(tile.is_valid())
  {
    mTiles[tile.z][tile.x].onDisc = mto;
  }
}

bool MapIndex::isTileExternal(const TileIndex& tile) const
{
  // is onDisc
  return tile.is_valid() && mTiles[tile.z][tile.x].onDisc;
}

bool MapIndex::saveTile(const TileIndex& tile, World* world, bool save_unloaded, derived_save_policy derived)
{
  world->wait_for_all_tile_updates();
  if (!tile.is_valid() || !mTiles[tile.z][tile.x].tile)
    return false;
  ensureModernWdtInProject();
  if (changed)
    save();

	// save given tile
	if (save_unloaded)
  {
    mTiles[tile.z][tile.x].tile->initEmptyChunks();
    return mTiles[tile.z][tile.x].tile->saveTile(world, derived);
  }

	if (tileLoaded(tile))
	{
    saveMaxUID();
    auto* current = mTiles[tile.z][tile.x].tile.get();
    if (!current->saveTile(world, derived))
    {
      current->changed = true;
      return false;
    }
    world->horizon.update_horizon_tile(current);
    current->changed = false;
    return true;
	}
  return false;
}

void MapIndex::saveTileGroup(std::vector<TileIndex> const& tiles, World* world,
                             std::vector<std::string>& files)
{
  using namespace Noggit::Formats::ADT;
  world->wait_for_all_tile_updates();
  if (tiles.empty())
  {
    if (hasUnsavedMapDefinition()) save();
    return;
  }
  if (relatedDirtyTiles(tiles).size() != tiles.size())
    throw std::runtime_error("The object dependency list changed. Review the affected tiles and retry.");

  for (auto const& index : tiles)
  {
    if (!tileLoaded(index) || getTile(index)->loading_failed())
      throw std::runtime_error("Tile " + std::to_string(index.x) + "_" + std::to_string(index.z)
                               + " is unavailable for saving.");
    getTile(index)->validateRetailObjectReferences(world);
  }

  std::vector<SplitAdtSave::TileParts> staged;
  staged.reserve(tiles.size());
  auto const& project = Noggit::Project::CurrentProject::get()->ProjectPath;
  {
    Noggit::DerivedMapState::Writer writer(project, basename);
    RetailResourceSave::MaterialSession materialSession;
    for (auto const& index : tiles)
    {
      auto* tile = getTile(index);
      if (!tile->saveTile(world, derived_save_policy::defer, &staged.emplace_back()))
        throw std::runtime_error("Cannot serialize tile " + std::to_string(index.x)
                                 + "_" + std::to_string(index.z) + ". See the editor log.");
    }

    auto const wdt = QString::fromStdString("world/maps/" + basename + "/" + basename + ".wdt");
    auto const previous = readLooseWdt(QDir(QString::fromStdString(project)).filePath(wdt));
    std::optional<SplitAdtSave::SharedPart> wdtUpdate;
    if (hasUnsavedMapDefinition() || !previous)
    {
      std::vector<char> bytes;
      if (hasUnsavedMapDefinition()) bytes = serializeRetailWdt();
      else
      {
        BlizzardArchive::ClientFile source(wdt.toStdString(), Noggit::Application::NoggitApplication::instance()->clientData());
        bytes.assign(source.getBuffer(), source.getBuffer() + source.getSize());
      }
      wdtUpdate = SplitAdtSave::SharedPart{{wdt, QByteArray(bytes.data(), static_cast<int>(bytes.size()))}, previous};
    }

    auto const written = RetailResourceSave::saveGroup(QString::fromStdString(project), staged,
      [](QString const& line) { Log << line.toStdString() << std::endl; }, wdtUpdate, [&] {
        // Checkpoint pending work before committing inputs so it survives an interrupted save.
        writer.mark(tiles);
        if (uid_storage::getMaxUID(_map_id) < highestGUID)
        {
          saveMaxUID();
          files.emplace_back("uid.ini");
        }
      });
    for (auto const& path : written)
      files.push_back(path.toStdString());
  }
  changed = false;
  MapTile::commitRetailObjectSources(world, tiles);

  for (auto const& index : tiles)
  {
    auto* tile = getTile(index);
    tile->finishRetailSave(world, false);
    world->horizon.update_horizon_tile(tile);
    tile->changed = false;
  }
  std::lock_guard const lock(_object_changes_mutex);
  std::erase_if(_object_changed_tiles, [this](auto const& entry) {
    return std::none_of(entry.second.begin(), entry.second.end(),
      [this](TileIndex const& index) { return has_unsaved_changes(index); });
  });
}

bool MapIndex::saveChanged (World* world, bool save_unloaded, derived_save_policy derived)
{
  world->wait_for_all_tile_updates();

  ensureModernWdtInProject();

  std::size_t loaded_tile_count = 0;
  std::size_t changed_tile_count = 0;
  for (MapTile* tile : loaded_tiles())
  {
    ++loaded_tile_count;
    if (tile->changed.load())
    {
      ++changed_tile_count;
    }
  }

  Log << "[ADT Save] Save changed requested: " << loaded_tile_count
      << " loaded tile(s), " << changed_tile_count << " changed tile(s)." << std::endl;

  if (changed)
  {
    save();
  }

  bool success = true;
  if (!save_unloaded)
  {
    saveMaxUID();
  }
  else
  {
    for (int i = 0; i < 64; ++i)
    {
      for (int j = 0; j < 64; ++j)
      {
        if (!(mTiles[i][j].tile && mTiles[i][j].tile->changed.load()))
        {
          continue;
        }

        auto filepath = std::filesystem::path (Noggit::Project::CurrentProject::get()->ProjectPath)
                        / BlizzardArchive::ClientData::normalizeFilenameInternal (mTiles[i][j].tile->file_key().filepath());

        if (mTiles[i][j].flags & 0x1)
        {
          mTiles[i][j].tile->initEmptyChunks();
          if (mTiles[i][j].tile->saveTile(world, derived))
          {
            mTiles[i][j].tile->changed = false;
          }
          else
            success = false;
        }
        else
        {
          QFile file(filepath.string().c_str());
          if (file.exists() && !file.remove())
            success = false;
        }
      }
    }
    return success;
  }

  for (MapTile* tile : loaded_tiles())
  {
    if (tile->changed.load())
    {
      if (tile->saveTile(world, derived))
      {
        world->horizon.update_horizon_tile(tile);
        tile->changed = false;
      }
      else
        success = false;
    }
  }
  return success;
}

bool MapIndex::hasAGlobalWMO() const
{
  return mHasAGlobalWMO;
}


bool MapIndex::hasTile(const TileIndex& tile) const
{
  return tile.is_valid() && (mTiles[tile.z][tile.x].flags & 1);
}

bool MapIndex::tileAwaitingLoading(const TileIndex& tile) const
{
  return hasTile(tile) && mTiles[tile.z][tile.x].tile && !mTiles[tile.z][tile.x].tile->finishedLoading();
}

bool MapIndex::tileLoaded(const TileIndex& tile) const
{
  return hasTile(tile) && mTiles[tile.z][tile.x].tile && mTiles[tile.z][tile.x].tile->finishedLoading();
}

MapTile* MapIndex::getTile(const TileIndex& tile) const
{
  return (tile.is_valid() ? mTiles[tile.z][tile.x].tile.get() : nullptr);
}

MapTile* MapIndex::getTileAbove(MapTile* tile) const
{
  TileIndex above(tile->index.x, tile->index.z - 1);
  if (tile->index.z == 0 || (!tileLoaded(above) && !tileAwaitingLoading(above)))
  {
    return nullptr;
  }

  MapTile* tile_above = mTiles[tile->index.z - 1][tile->index.x].tile.get();
  tile_above->wait_until_loaded();

  return tile_above;
}

MapTile* MapIndex::getTileLeft(MapTile* tile) const
{
  TileIndex left(tile->index.x - 1, tile->index.z);
  if (tile->index.x == 0 || (!tileLoaded(left) && !tileAwaitingLoading(left)))
  {
    return nullptr;
  }

  MapTile* tile_left = mTiles[tile->index.z][tile->index.x - 1].tile.get();
  tile_left->wait_until_loaded();

  return tile_left;
}

uint32_t MapIndex::getFlag(const TileIndex& tile) const
{
  return (tile.is_valid() ? mTiles[tile.z][tile.x].flags : 0);
}

void MapIndex::convert_alphamap(bool to_big_alpha)
{
  mBigAlpha = to_big_alpha;
  if (to_big_alpha)
  {
    mphd.flags |= 4;
  }
  else
  {
    mphd.flags &= 0xFFFFFFFB;
  }
}

bool MapIndex::hasBigAlpha() const
{
  return mBigAlpha;
}

void MapIndex::setBigAlpha(bool state)
{
  mBigAlpha = state;
}

unsigned MapIndex::getNLoadedTiles() const
{
  return _n_loaded_tiles;
}

bool MapIndex::sort_models_by_size_class() const
{
  return _sort_models_by_size_class;
}

void MapIndex::set_sort_models_by_size_class(bool state)
{
  _sort_models_by_size_class = state;
}


uint32_t MapIndex::getHighestGUIDFromFile(const std::string& pFilename) const
{
    uint32_t highGUID = 0;
    auto* client_data = Noggit::Application::NoggitApplication::instance()->clientData();

    // Cata and newer clients keep MDDF/MODF in the split _obj0 file. Legacy
    // clients keep the same chunks in the monolithic root ADT.
    const std::filesystem::path root_path(pFilename);
    const auto obj0_path = root_path.parent_path() /
      (root_path.stem().string() + "_obj0" + root_path.extension().string());
    const auto scan_path = client_data->exists(obj0_path.string()) ? obj0_path.string() : pFilename;

    BlizzardArchive::ClientFile file(scan_path, client_data);
    if (file.isEof() || file.getSize() < 8)
      return highGUID;

    auto const* data = file.getBuffer();
    auto const file_size = file.getSize();
    std::size_t pos = 0;

    while (pos + 8 <= file_size)
    {
      std::uint32_t chunk_size = 0;
      std::memcpy(&chunk_size, data + pos + 4, sizeof(chunk_size));
      const auto payload = pos + 8;
      if (chunk_size > file_size - payload)
      {
        LogError << "getHighestGUIDFromFile(): truncated chunk in " << scan_path
                 << " at offset " << pos << ". Skipping the rest of the file." << std::endl;
        break;
      }

      if (std::memcmp(data + pos, "FDDM", 4) == 0)
      {
        if (chunk_size % sizeof(ENTRY_MDDF) != 0)
          LogError << "getHighestGUIDFromFile(): invalid MDDF size in " << scan_path << std::endl;

        const auto count = chunk_size / sizeof(ENTRY_MDDF);
        for (std::size_t i = 0; i < count; ++i)
        {
          ENTRY_MDDF entry{};
          std::memcpy(&entry, data + payload + i * sizeof(entry), sizeof(entry));
          highGUID = std::max(highGUID, entry.uniqueID);
        }
      }
      else if (std::memcmp(data + pos, "FDOM", 4) == 0)
      {
        if (chunk_size % sizeof(ENTRY_MODF) != 0)
          LogError << "getHighestGUIDFromFile(): invalid MODF size in " << scan_path << std::endl;

        const auto count = chunk_size / sizeof(ENTRY_MODF);
        for (std::size_t i = 0; i < count; ++i)
        {
          ENTRY_MODF entry{};
          std::memcpy(&entry, data + payload + i * sizeof(entry), sizeof(entry));
          highGUID = std::max(highGUID, entry.uniqueID);
        }
      }

      pos = payload + chunk_size;
    }

    return highGUID;
}

// reloadable settings
void MapIndex::setLoadingRadius(int value)
{
  if (value < _unload_dist)
    _loading_radius = value;
}

void MapIndex::setUnloadDistance(int value)
{
  if (value > _loading_radius)
    _unload_dist = value;
}

void MapIndex::setUnloadInterval(int value)
{
  _unload_interval = value;
}

uint32_t MapIndex::newGUID()
{
  std::unique_lock<std::mutex> lock (_mutex);

  QSettings settings;

  if (settings.value ("project/mysql/enabled", false).toBool())
  {
    // update the highest uid in db, note that if the user don't save these uid won't be used (not really a problem tho) 
    Noggit::Sql::SqlUIDStorage::updateUIDinDB(_map_id, highestGUID + 1);
  }
  return ++highestGUID;
}

uid_fix_status MapIndex::fixUIDs (World* world, bool cancel_on_model_loading_error, bool projectOnly)
{
  if (Noggit::Application::NoggitApplication::instance()->clientData()->version()
      == BlizzardArchive::ClientVersion::RETAIL)
    return reviewAndFixUIDs(world, projectOnly);

  // clear all selection groups since UIDs will change.
  // TODO : update them instead.
    _world->clear_selection_groups();

  // pre-cond: mTiles[z][x].flags are set

  // unload any previously loaded tile, although there shouldn't be as
  // the fix is executed before loading the map
  for (int z = 0; z < 64; ++z)
  {
    for (int x = 0; x < 64; ++x)
    {
      if (mTiles[z][x].tile)
      {
        MapTile* tile = mTiles[z][x].tile.get();

        // don't unload half loaded tiles
        tile->wait_until_loaded();

        unloadTile(tile->index);
      }
    }
  }

  _uid_fix_all_in_progress = true;

  auto models = std::make_unique<std::forward_list<ModelInstance>>();
  auto wmos = std::make_unique<std::forward_list<WMOInstance>>();

  for (int z = 0; z < 64; ++z)
  {
    for (int x = 0; x < 64; ++x)
    {
      if (!(mTiles[z][x].flags & 1))
      {
        continue;
      }

      std::stringstream filename;
      filename << "World\\Maps\\" << basename << "\\" << basename << "_" << x << "_" << z << ".adt";
      BlizzardArchive::ClientFile file(filename.str(), Noggit::Application::NoggitApplication::instance()->clientData());

      if (file.isEof())
      {
        continue;
      }

      std::array<glm::vec3, 2> tileExtents;
      tileExtents[0] = { x*TILESIZE, 0, z*TILESIZE };
      tileExtents[1] = { (x+1)*TILESIZE, 0, (z+1)*TILESIZE };
      misc::minmax(&tileExtents[0], &tileExtents[1]);

      std::forward_list<ENTRY_MDDF> modelEntries;
      std::forward_list<ENTRY_MODF> wmoEntries;
      std::vector<std::string> modelFilenames;
      std::vector<std::string> wmoFilenames;

      uint32_t fourcc;
      uint32_t size;

      MHDR Header;

      // - MVER ----------------------------------------------
      uint32_t version;
      file.read(&fourcc, 4);
      file.seekRelative(4);
      file.read(&version, 4);
      assert(fourcc == 'MVER' && version == 18);

      // - MHDR ----------------------------------------------
      file.read(&fourcc, 4);
      file.seekRelative(4);
      assert(fourcc == 'MHDR');
      file.read(&Header, sizeof(MHDR));

      // - MDDF ----------------------------------------------
      file.seek(Header.mddf + 0x14);
      file.read(&fourcc, 4);
      file.read(&size, 4);
      assert(fourcc == 'MDDF');

      ENTRY_MDDF const* mddf_ptr = reinterpret_cast<ENTRY_MDDF const*>(file.getPointer());

      for (unsigned int i = 0; i < size / sizeof(ENTRY_MDDF); ++i)
      {
        bool add = true;
        ENTRY_MDDF const& mddf = mddf_ptr[i];

        if (!misc::pointInside({ mddf.pos[0], 0, mddf.pos[2] }, tileExtents))
        {
          continue;
        }

        // check for duplicates
        for (ENTRY_MDDF& entry : modelEntries)
        {
          if ( mddf.nameID == entry.nameID
            && misc::float_equals(mddf.pos[0], entry.pos[0])
            && misc::float_equals(mddf.pos[1], entry.pos[1])
            && misc::float_equals(mddf.pos[2], entry.pos[2])
            && misc::float_equals(mddf.rot[0], entry.rot[0])
            && misc::float_equals(mddf.rot[1], entry.rot[1])
            && misc::float_equals(mddf.rot[2], entry.rot[2])
            && mddf.scale == entry.scale
            )
          {
            add = false;
            break;
          }
        }

        if (add)
        {
          modelEntries.emplace_front(mddf);
        }
      }

      // - MODF ----------------------------------------------
      file.seek(Header.modf + 0x14);
      file.read(&fourcc, 4);
      file.read(&size, 4);
      assert(fourcc == 'MODF');

      ENTRY_MODF const* modf_ptr = reinterpret_cast<ENTRY_MODF const*>(file.getPointer());

      for (unsigned int i = 0; i < size / sizeof(ENTRY_MODF); ++i)
      {
        bool add = true;
        ENTRY_MODF const& modf = modf_ptr[i];

        if (!misc::pointInside({ modf.pos[0], 0, modf.pos[2] }, tileExtents))
        {
          continue;
        }

        // check for duplicates
        for (ENTRY_MODF& entry : wmoEntries)
        {
          if (modf.nameID == entry.nameID
            && misc::float_equals(modf.pos[0], entry.pos[0])
            && misc::float_equals(modf.pos[1], entry.pos[1])
            && misc::float_equals(modf.pos[2], entry.pos[2])
            && misc::float_equals(modf.rot[0], entry.rot[0])
            && misc::float_equals(modf.rot[1], entry.rot[1])
            && misc::float_equals(modf.rot[2], entry.rot[2])
            )
          {
            add = false;
            break;
          }
        }

        if (add)
        {
          wmoEntries.emplace_front(modf);
        }
      }

      // - MMDX ----------------------------------------------
      file.seek(Header.mmdx + 0x14);
      file.read(&fourcc, 4);
      file.read(&size, 4);
      assert(fourcc == 'MMDX');

      {
        char const* lCurPos = reinterpret_cast<char const*>(file.getPointer());
        char const* lEnd = lCurPos + size;

        while (lCurPos < lEnd)
        {
          modelFilenames.push_back(std::string(lCurPos));
          lCurPos += strlen(lCurPos) + 1;
        }
      }

      // - MWMO ----------------------------------------------
      file.seek(Header.mwmo + 0x14);
      file.read(&fourcc, 4);
      file.read(&size, 4);
      assert(fourcc == 'MWMO');

      {
        char const* lCurPos = reinterpret_cast<char const*>(file.getPointer());
        char const* lEnd = lCurPos + size;

        while (lCurPos < lEnd)
        {
          wmoFilenames.push_back(std::string(lCurPos));
          lCurPos += strlen(lCurPos) + 1;
        }
      }

      file.close();

      for (ENTRY_MDDF& entry : modelEntries)
      {
        models->emplace_front(modelFilenames[entry.nameID], &entry, _context);
      }
      for (ENTRY_MODF& entry : wmoEntries)
      {
        wmos->emplace_front(wmoFilenames[entry.nameID], &entry, _context);
      }
    }
  }

  // set all uids
  // for each tile save the m2/wmo present inside
  highestGUID = 0;

  auto uids_per_tile = std::make_unique<std::map<std::size_t, std::map<std::size_t, std::forward_list<std::uint32_t>>>>();

  bool loading_error = false;

  for (ModelInstance& instance : *models)
  {
    instance.uid = highestGUID++;
    instance.model->wait_until_loaded();
    instance.recalcExtents();

    loading_error |= instance.model->loading_failed();

    // to avoid going outside of bound
    std::size_t sx = std::max((std::size_t)(instance.getExtents()[0].x / TILESIZE), (std::size_t)0);
    std::size_t sz = std::max((std::size_t)(instance.getExtents()[0].z / TILESIZE), (std::size_t)0);
    std::size_t ex = std::min((std::size_t)(instance.getExtents()[1].x / TILESIZE), (std::size_t)63);
    std::size_t ez = std::min((std::size_t)(instance.getExtents()[1].z / TILESIZE), (std::size_t)63);

    auto const real_uid (world->add_model_instance (std::move(instance), false, false));

    for (std::size_t z = sz; z <= ez; ++z)
    {
      auto& row_map = (*uids_per_tile)[z];
      for (std::size_t x = sx; x <= ex; ++x)
      {
          auto& uid_list = row_map[x];
          uid_list.emplace_front(real_uid);
      }
    }
  }

  models.reset();

  for (WMOInstance& instance : *wmos)
  {
    instance.uid = highestGUID++;
    instance.wmo->wait_until_loaded();
    instance.recalcExtents();
    // no need to check if the loading is finished since the extents are stored inside the adt
    // to avoid going outside of bound
    std::size_t sx = std::max((std::size_t)(instance.getExtents()[0].x / TILESIZE), (std::size_t)0);
    std::size_t sz = std::max((std::size_t)(instance.getExtents()[0].z / TILESIZE), (std::size_t)0);
    std::size_t ex = std::min((std::size_t)(instance.getExtents()[1].x / TILESIZE), (std::size_t)63);
    std::size_t ez = std::min((std::size_t)(instance.getExtents()[1].z / TILESIZE), (std::size_t)63);

    auto const real_uid (world->add_wmo_instance (std::move(instance), false, false));

    for (std::size_t z = sz; z <= ez; ++z)
    {
      auto& row_map = (*uids_per_tile)[z];
      for (std::size_t x = sx; x <= ex; ++x)
      {
        auto& uid_list = row_map[x];
        uid_list.emplace_front(real_uid);
      }
    }
  }

  wmos.reset();

  if (cancel_on_model_loading_error && loading_error)
  {
    return uid_fix_status::failed;
  }

  // load each tile without the models and
  // save them with the models with the new uids
  for (int z = 0; z < 64; ++z)
  {
    for (int x = 0; x < 64; ++x)
    {
      if (!(mTiles[z][x].flags & 1))
      {
        continue;
      }

      // load even the tiles without models in case there are old ones
      // that shouldn't be there to avoid creating new duplicates

      std::stringstream filename;
      filename << "World\\Maps\\" << basename << "\\" << basename << "_" << x << "_" << z << ".adt";

      // load the tile without the models
      MapTile tile(x, z, filename.str(), mBigAlpha, false, use_mclq_green_lava(), false, world, _context, tile_mode::uid_fix_all);
      tile.finishLoading();

      // add the uids to the tile to be able to save the models
      // which have been loaded in world earlier
      for (std::uint32_t uid : (*uids_per_tile)[z][x])
      {
        tile.add_model(uid);
      }

      tile.saveTile(world);
    }
  }

  // override the db highest uid if used
  saveMaxUID();

  _uid_fix_all_in_progress = false;

  // force instances unloading
  world->unload_every_model_and_wmo_instance();

  return loading_error ? uid_fix_status::done_with_errors : uid_fix_status::done;
}


uid_fix_status MapIndex::reviewAndFixUIDs(World* world, bool projectOnly)
{
  using namespace Noggit::Formats::ADT;
  using Bytes = UidRepair::Bytes;
  auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
  bool const modern = true; // Retail split ADTs only.
  QString project = QString::fromStdString(Noggit::Project::CurrentProject::get()->ProjectPath);
  struct Original { std::string source; QString target; Bytes bytes; bool existed; };
  std::map<std::string, Original> originals;
  std::map<std::string, Bytes> updates;
  QVector<Noggit::Ui::UidRepairIssue> issues;
  QStringList report;
  UidGeometryPlan plan;
  std::map<std::string, std::pair<UidRepair::Reference,QByteArray>> assetStates;
  auto readAsset = [&](UidRepair::Reference const& asset, QByteArray& state)
  {
    try
    {
      auto key = asset.path.empty() ? BlizzardArchive::Listfile::FileKey(asset.fileId)
                                   : BlizzardArchive::Listfile::FileKey(asset.path);
      if (!client->exists(key)) { state="missing"; throw std::runtime_error("Asset is missing"); }
      BlizzardArchive::ClientFile file(key,client);
      if(file.isEof() || !file.getSize()) { state="unreadable"; throw std::runtime_error("Asset cannot be read"); }
      if(file.getSize()>INT_MAX) throw std::runtime_error("Asset exceeds supported size");
      state=QCryptographicHash::hash(QByteArray::fromRawData(file.getBuffer(),static_cast<int>(file.getSize())),QCryptographicHash::Sha256);
      return Bytes(file.getBuffer(),file.getBuffer()+file.getSize());
    }
    catch(...) { if(state.isEmpty())state="unreadable"; throw; }
  };
  bool ready = false;
  // Preflight must not write files or change UIDs, loaded models or selection groups.
  auto load = [&](std::string const& name)
  {
    BlizzardArchive::ClientFile file(name, client);
    if (file.isEof() || !file.getSize()) throw std::runtime_error("Empty/unreadable file: " + name);
    Bytes bytes(file.getBuffer(), file.getBuffer() + file.getSize());
    auto target = QString::fromStdString(client->getDiskPath(BlizzardArchive::Listfile::FileKey(name)));
    originals.emplace(name, Original{name,target,bytes,QFile::exists(target)});
    return bytes;
  };
  try
  {
    if (mHasAGlobalWMO) throw std::runtime_error("Global-WMO maps are not supported by terrain UID repair.");
    auto const projectTiles = Noggit::DerivedMapState::projectTiles(project.toStdString(), basename);
    if (projectOnly && projectTiles.empty())
      throw std::runtime_error("No edited tiles in the project. Use Get max UID to start editing a client map.");
    std::vector<UidTile> tiles;
    for (int z=0; z<64; ++z) for (int x=0; x<64; ++x)
    {
      if (!(mTiles[z][x].flags & 1)) continue;
      auto stem = "world/maps/"+basename+"/"+basename+"_"+std::to_string(x)+"_"+std::to_string(z);
      auto root = stem+".adt";
      if (!client->exists(root)) throw std::runtime_error("Required terrain is missing: "+root);
      auto name = modern ? stem+"_obj0.adt" : root;
      if (!client->exists(name)) throw std::runtime_error("Required object file is missing: "+name);
      UidTile tile;
      tile.x=x; tile.z=z; tile.path=name; tile.objects=load(name);
      tile.editable = !projectOnly || std::find(projectTiles.begin(), projectTiles.end(), TileIndex(x,z)) != projectTiles.end();
      if (modern && client->exists(stem+"_obj1.adt"))
      { tile.hasLod=true; tile.lod=load(stem+"_obj1.adt"); }
      tiles.push_back(std::move(tile));
    }
    if (tiles.empty()) throw std::runtime_error("No terrain tiles to repair.");
    auto reader = [&](UidRepair::Reference const& asset)
    {
      auto key=asset.path.empty()?"filedataid:"+std::to_string(asset.fileId):asset.path;
      auto& entry=assetStates[key];entry.first=asset;
      return readAsset(asset,entry.second);
    };
    auto canonical = [&](UidRepair::Record& record)
    {
      if (modern && !record.asset.path.empty())
        if (auto id=client->listfile()->getFileDataID(record.asset.path))
        {
          record.asset.fileId=id;
          record.identity.replace(2,record.identity.find('\0')-2,"#"+std::to_string(id));
        }
    };
    plan=planUidGeometry(std::move(tiles),modern,modern || Noggit::Application::NoggitApplication::instance()->getConfiguration()->modern_features,
      reader,canonical,ShadowlandsADTCodec::repairObjectLod,projectOnly);
    for(auto const& problem:plan.problems)
    {
      issues.push_back({QString::fromStdString(problem.asset),QString::fromStdString(problem.source),
        QString::number(problem.uid),QString::fromStdString(problem.reason)});
      report << QString("REMOVE: %1 | %2 | UID %3 | %4").arg(issues.back().asset,issues.back().source,issues.back().uid,issues.back().reason);
    }
    for(auto& tile:plan.tiles)
    {
      if(tile.objects!=originals.at(tile.path).bytes)updates.emplace(tile.path,std::move(tile.objects));
      if(tile.hasLod)
      {
        auto name=tile.path;name.replace(name.size()-9,9,"_obj1.adt");
        if(tile.lod!=originals.at(name).bytes)updates.emplace(name,std::move(tile.lod));
      }
    }
    if (projectOnly)
      for (auto const& tile : plan.tiles)
        if (!tile.editable)
          for (auto name : {tile.path, tile.path.substr(0, tile.path.size()-9) + "_obj1.adt"})
            if (updates.count(name))
            {
              auto path = QString::fromStdString(name);
              issues.push_back({"", path, "", "Neighbour OBJ reference update; no placements removed."});
              report << "NEIGHBOUR: " + path;
            }
    ready=true;
  }
  catch(std::exception const& error)
  {
    issues.push_back({"",QString::fromStdString(basename),"",QString::fromUtf8(error.what())});
    LogError << "[UID repair] Preflight: " << error.what() << std::endl;
  }
  QString summary = ready
    ? QString("Placements to remove: %1. Placements to update (UIDs, bounds, tile/chunk references): %2. LOD and instance data are kept.\n%3 files will change. Original files, the UID mapping and a report are backed up to the project's uid-repair folder. Cancel leaves the project unchanged.")
        .arg(plan.removed).arg(plan.sourceUids.size()).arg(updates.size())
    : QString("Repair is blocked by invalid or missing map data. No files were changed. Fix the listed problem and run the repair again.");
  if (projectOnly) summary.prepend("Scope: project tiles. Existing UIDs are kept unless they conflict. Required neighbour OBJ0/OBJ1 reference updates are listed below. ROOT/TEX files and unrelated placements are not changed.\n\n");
  else summary.prepend("Scope: whole map.\n\n");
  // Must not run inside initializeGL/paintGL; the GL context is restored after the modal review.
  auto context=QOpenGLContext::currentContext();
  auto surface=context?context->surface():nullptr;
  Noggit::Ui::UidRepairReview review(summary,issues,
    plan.removed ? "Remove listed placements and repair" : "Repair UIDs, bounds and tile references",ready,
    QApplication::activeWindow());
  if (review.exec()!=QDialog::Accepted || !ready) return uid_fix_status::cancelled;
  if(context && surface && !context->makeCurrent(surface))
  { LogError << "[UID repair] Could not restore OpenGL context after review." << std::endl; return uid_fix_status::failed; }

  auto backup=QDir(project).filePath("uid-repair/"+QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmss-")+QUuid::createUuid().toString(QUuid::WithoutBraces));
  auto write=[](QString const& target,Bytes const& bytes)
  {
    if(!QDir().mkpath(QFileInfo(target).absolutePath()))throw std::runtime_error("Cannot create backup/output directory");
    QSaveFile file(target);file.setDirectWriteFallback(false);
    if(!file.open(QIODevice::WriteOnly) || file.write(reinterpret_cast<char const*>(bytes.data()),bytes.size())!=static_cast<qint64>(bytes.size()) || !file.commit())
      throw std::runtime_error("Cannot write "+target.toStdString()+": "+file.errorString().toStdString());
  };
  auto saveReport=[&]() {auto text=report.join('\n').toUtf8();write(QDir(backup).filePath("report.txt"),Bytes(text.begin(),text.end()));};
  std::vector<std::string> written;
  written.reserve(updates.size());
  auto oldHighest=highestGUID;
  bool counterTouched=false;
  std::vector<TileIndex> dependencies;
  if (projectOnly)
    for (auto const& tile : plan.tiles)
      if (!tile.editable)
        for (auto name : {tile.path, tile.path.substr(0, tile.path.size()-9) + "_obj1.adt"})
          if (updates.count(name) && !originals.at(name).existed)
          { dependencies.emplace_back(tile.x, tile.z); break; }
  auto const projectPath = project.toStdString();
  // The review above is read-only. Hold the writer from validation through
  // publication and any rollback so a terrain rebuild cannot consume old OBJ1s.
  std::optional<Noggit::DerivedMapState::Writer> terrainWriter;
  try
  {
    terrainWriter.emplace(projectPath, basename);
  }
  catch (std::exception const& error)
  {
    LogError << "[UID repair] Cannot start: " << error.what() << std::endl;
    return uid_fix_status::failed;
  }
  try
  {
    // Dependencies are recorded before any OBJ file is written.
    if (!dependencies.empty())
    {
      auto const flagged = Noggit::DerivedMapState::pending(projectPath, basename,
        Noggit::DerivedMapState::ObjectDependency);
      std::erase_if(dependencies, [&](TileIndex const& tile)
        { return std::find(flagged.begin(), flagged.end(), tile) != flagged.end(); });
      terrainWriter->mark(dependencies, Noggit::DerivedMapState::ObjectDependency);
    }
    for(auto const& [name,asset]:assetStates)
    {
      QByteArray current;
      try { readAsset(asset.first,current); } catch(std::exception const&) {}
      if(current!=asset.second)throw std::runtime_error("Asset changed during review: "+name);
    }
    // All examined ADTs must be unchanged since preflight.
    for(auto const& [name,original]:originals)
    {
      BlizzardArchive::ClientFile current(name,client);
      if(current.getSize()!=original.bytes.size() || std::memcmp(current.getBuffer(),original.bytes.data(),original.bytes.size()) || QFile::exists(original.target)!=original.existed)
        throw std::runtime_error("Source changed during review: "+name);
    }
    for(auto const& [name,bytes]:updates)
    {
      write(QDir(backup).filePath(QString::fromStdString(name)),originals.at(name).bytes);
      report << QString::fromStdString("BACKUP: "+name+(originals.at(name).existed?" [existing override]":" [client original]"));
    }
    QByteArray uidMapping("old_uid,new_uid\n");
    for (std::size_t i=0;i<plan.sourceUids.size();++i)
      uidMapping += QByteArray::number(plan.sourceUids[i])+','+QByteArray::number(plan.targetUids[i])+'\n';
    write(QDir(backup).filePath("uid-mapping.csv"),Bytes(uidMapping.begin(),uidMapping.end()));
    report << "UID mapping: uid-mapping.csv";
    report << QString("Confirmed: projectOnly=%1, removed=%2, valid placements=%3, tile references=%4")
      .arg(projectOnly).arg(plan.removed).arg(plan.sourceUids.size()).arg(plan.references);
    saveReport();
    // Persist stale aggregate object bounds before publishing any changed OBJ1.
    // Keep these flags on failure too: rollback may itself fail, and retrying
    // derived generation is safe even when the original OBJ files were restored.
    std::vector<TileIndex> pendingObjectLod;
    for (auto const& coordinates : plan.changedObjectLodTiles)
      pendingObjectLod.emplace_back(coordinates[0], coordinates[1]);
    terrainWriter->mark(pendingObjectLod, Noggit::DerivedMapState::Lod);
    _uid_fix_all_in_progress=true;
    for(int z=0;z<64;++z)for(int x=0;x<64;++x)if(mTiles[z][x].tile)
    {mTiles[z][x].tile->wait_until_loaded();unloadTile(mTiles[z][x].tile->index);}
    world->unload_every_model_and_wmo_instance();
    for(auto const& [name,bytes]:updates){write(originals.at(name).target,bytes);written.push_back(name);}
    highestGUID=projectOnly ? std::max(oldHighest,plan.highest) : plan.highest;
    counterTouched=true;saveMaxUID();
    if (plan.removed || plan.sourceUids != plan.targetUids) world->clear_selection_groups();
    _uid_fix_all_in_progress=false;
    report << "Complete.";
    try{saveReport();}catch(std::exception const& e){LogError << e.what() << std::endl;}
    Log << "[UID repair] Complete. Report/backups: " << backup.toStdString() << std::endl;
    return uid_fix_status::done;
  }
  catch(std::exception const& error)
  {
    _uid_fix_all_in_progress=false;highestGUID=oldHighest;
    for(auto it=written.rbegin();it!=written.rend();++it)
      try{auto const& original=originals.at(*it);if(original.existed)write(original.target,original.bytes);else if(!QFile::remove(original.target))throw std::runtime_error("Cannot remove new override");}
      catch(std::exception const& e){report << QString("ROLLBACK FAILED: ")+QString::fromStdString(*it)+": "+e.what();}
    if(counterTouched)try{saveMaxUID();}catch(std::exception const& e){report << QString("COUNTER RESTORE FAILED: ")+e.what();}
    try{Noggit::DerivedMapState::clear(projectPath,basename,dependencies,Noggit::DerivedMapState::ObjectDependency);}
    catch(std::exception const& e){report << QString("PROVENANCE RESTORE FAILED: ")+e.what();}
    report << QString("FAILED: ")+error.what();
    try{saveReport();}catch(std::exception const& e){LogError << e.what() << std::endl;}
    LogError << "[UID repair] " << error.what() << "; backup/report: " << backup.toStdString() << std::endl;
    return uid_fix_status::failed;
  }
}

void MapIndex::searchMaxUID()
{
  for (int z = 0; z < 64; ++z)
  {
    for (int x = 0; x < 64; ++x)
    {
      if (!(mTiles[z][x].flags & 1))
      {
        continue;
      }

      std::stringstream filename;
      filename << "World\\Maps\\" << basename << "\\" << basename << "_" << x << "_" << z << ".adt";

      if (!Noggit::Application::NoggitApplication::instance()->clientData()->exists(filename.str()))
      {
        LogError << "searchMaxUID(): ADT(" << x << "_" << z << ") referenced by WDT does not exist. Skipping." << std::endl;
        continue;
      }

      highestGUID = std::max(highestGUID, getHighestGUIDFromFile(filename.str()));
    }
  }

  saveMaxUID();
}

void MapIndex::saveMaxUID()
{
  QSettings settings;

  if (settings.value ("project/mysql/enabled", false).toBool())
  {
    if (Noggit::Sql::SqlUIDStorage::hasMaxUIDStoredDB(_map_id))
    {
      Noggit::Sql::SqlUIDStorage::updateUIDinDB(_map_id, highestGUID);
    }
    else
    {
      Noggit::Sql::SqlUIDStorage::insertUIDinDB(_map_id, highestGUID);
    }
  }
  // save the max UID on the disk (always save to sync with the db if used
  uid_storage::saveMaxUID (_map_id, highestGUID);
}

void MapIndex::loadMaxUID()
{
  highestGUID = uid_storage::getMaxUID (_map_id);
  QSettings settings;

  if (settings.value ("project/mysql/enabled", false).toBool())
  {
    highestGUID = std::max(Noggit::Sql::SqlUIDStorage::getGUIDFromDB(_map_id), highestGUID);
    // save to make sure the db and disk uid are synced
    saveMaxUID();
  }
}

void MapIndex::loadMinimapMD5translate()
{
  auto& minimap_md5translate = Noggit::Application::NoggitApplication::instance()->clientData()->_minimap_md5translate;

  // already loaded.
  if (minimap_md5translate.empty())
    return;

  if (!Noggit::Application::NoggitApplication::instance()->clientData()->exists("textures/minimap/md5translate.trs"))
  {
    LogError << "md5translate.trs was not found. "
                "Noggit will generate a new one in the project directory on minimap save." << std::endl;
    return;
  }

  BlizzardArchive::ClientFile md5trs_file("textures/minimap/md5translate.trs", Noggit::Application::NoggitApplication::instance()->clientData());

  size_t size = md5trs_file.getSize();
  void* buffer_raw = std::malloc(size);
  md5trs_file.read(buffer_raw, size);

  QByteArray md5trs_bytes(static_cast<char*>(buffer_raw), static_cast<int>(size));

  QTextStream md5trs_stream(md5trs_bytes, QIODevice::ReadOnly);

  QString cur_dir = "";
  while (!md5trs_stream.atEnd())
  {
    QString line = md5trs_stream.readLine();

    if (!line.length())
    {
      continue;
    }

    if (line.startsWith("dir: ", Qt::CaseInsensitive))
    {
      QStringList dir_line_split = line.split(" ");
      cur_dir = dir_line_split[1];
      continue;
    }

    QStringList line_split = line.split(QRegExp("[\t]"));

    if (line_split.length() < 2)
    {
        std::string text = "Failed to read md5translate.trs.\nLine \"" + line.toStdString() + "\n has no tab spacing. Spacing must be only a tab character and not spaces.";
        LogError << text << std::endl;
        throw  std::logic_error(text);
    }

    if (cur_dir.length())
    {
      minimap_md5translate[cur_dir.toStdString()][line_split[0].toStdString()] = line_split[1].toStdString();
    }

  }

}

void MapIndex::saveMinimapMD5translate()
{
  QString str = QString(Noggit::Project::CurrentProject::get()->ProjectPath.c_str());
  if (!(str.endsWith('\\') || str.endsWith('/')))
  {
    str += "/";
  }

  QString filepath = str + "/textures/minimap/md5translate.trs";

  QFile file = QFile(filepath);
  if (file.open(QIODevice::WriteOnly | QIODevice::Text | QFile::Truncate))
  {
    QTextStream out(&file);

    auto const& minimap_md5translate = Noggit::Application::NoggitApplication::instance()->clientData()->_minimap_md5translate;

    for (auto it = minimap_md5translate.begin(); it != minimap_md5translate.end(); ++it)
    {
      out << "dir: " << it->first.c_str() << "\n"; // save dir

      for (auto it_ = it->second.begin(); it_ != it->second.end(); ++it_)
      {
        out << it_->first.c_str() << "\t" << it_->second.c_str() << "\n";
      }
    }

    file.close();
  }
  else
  {
    LogError << "Failed saving md5translate.trs. File can't be opened." << std::endl;
  }




}

void MapIndex::addTile(const TileIndex& tile)
{
  std::stringstream filename;
  filename << "World\\Maps\\" << basename << "\\" << basename << "_" << tile.x << "_" << tile.z << ".adt";

  mTiles[tile.z][tile.x].tile = std::make_unique<MapTile> (static_cast<int>(tile.x), static_cast<int>(tile.z), filename.str(),
      mBigAlpha, true, use_mclq_green_lava(), false, _world, _context);

  mTiles[tile.z][tile.x].flags |= 0x1;
  mTiles[tile.z][tile.x].tile->changed = true;

  // Wizard placeholders have no chunks until saveChanged initializes them.
  _world->horizon.update_minimap_tile(static_cast<int>(tile.z), static_cast<int>(tile.x), true);
  _n_existing_tiles = -1;

  changed = true;
}

void MapIndex::removeTile(const TileIndex &tile)
{
  mTiles[tile.z][tile.x].flags &= ~0x1;

  std::stringstream filename;
  filename << "World\\Maps\\" << basename << "\\" << basename << "_" << tile.x << "_" << tile.z << ".adt";
  mTiles[tile.z][tile.x].tile = std::make_unique<MapTile> (static_cast<int>(tile.x), static_cast<int>(tile.z), filename.str(),
     mBigAlpha, true, use_mclq_green_lava(), false, _world, _context);

  mTiles[tile.z][tile.x].tile->changed = true;
  mTiles[tile.z][tile.x].onDisc = false;

  _world->horizon.remove_horizon_tile(tile.z, tile.x);
  _n_existing_tiles = -1;

  changed = true;
}

void MapIndex::addGlobalWmo(std::string path, ENTRY_MODF entry)
{
    mHasAGlobalWMO = true;
    globalWMOName = std::move(path);
    wmoEntry = std::move(entry);
}

void MapIndex::removeGlobalWmo()
{
    mHasAGlobalWMO = false;
    globalWMOName.clear();
    wmoEntry = {};
}

unsigned MapIndex::getNumExistingTiles()
{
  if (_n_existing_tiles >= 0)
    return _n_existing_tiles;

  _n_existing_tiles = 0;
  for (int i = 0; i < 4096; ++i)
  {
    TileIndex index(i / 64, i % 64);

    if (hasTile(index))
    {
      _n_existing_tiles++;
    }
  }

  return _n_existing_tiles;
}

// todo: find out how wow choose to use the green lava in outland
bool MapIndex::use_mclq_green_lava() const
{
  return _map_id == 530;
}

bool MapIndex::uid_fix_all_in_progress() const
{
  return _uid_fix_all_in_progress;
}

void MapIndex::set_basename(const std::string &pBasename)
{
  basename = pBasename;

  for (int z = 0; z < 64; ++z)
  {
    for (int x = 0; x < 64; ++x)
    {
      if (!mTiles[z][x].tile)
      {
        continue;
      }

      std::stringstream filename;
      filename << "World\\Maps\\" << basename << "\\" << basename << "_" << x << "_" << z << ".adt";

      mTiles[z][x].tile->setFilename(filename.str());
    }
  }
}

void MapIndex::create_empty_wdl() const
{
    // for new map creation, creates a new WDL with all heights as 0
    std::stringstream filename;
    filename << "World\\Maps\\" << basename << "\\" << basename << ".wdl"; // mapIndex.basename ? 
    //Log << "Saving WDL \"" << filename << "\"." << std::endl;

    util::sExtendableArray wdlFile;
    int curPos = 0;

    // MVER
    //  {
    wdlFile.Extend(8 + 0x4);
    SetChunkHeader(wdlFile, curPos, 'MVER', 4);

    // MVER data
    *(wdlFile.GetPointer<int>(8)) = 18; // write version 18
    curPos += 8 + 0x4;
    //  }

    // MWMO
    //  {
    wdlFile.Extend(8);
    SetChunkHeader(wdlFile, curPos, 'MWMO', 0);

    curPos += 8;
    //  }

    // MWID
    //  {
    wdlFile.Extend(8);
    SetChunkHeader(wdlFile, curPos, 'MWID', 0);

    curPos += 8;
    //  }

    // MODF
    //  {
    wdlFile.Extend(8);
    SetChunkHeader(wdlFile, curPos, 'MODF', 0);

    curPos += 8;
    //  }

    uint32_t* mare_offsets = new uint32_t[4096]();
    // uint32_t mare_offsets[4096] = { 0 }; // [64][64];
    // MAOF
    //  {
    wdlFile.Extend(8);
    SetChunkHeader(wdlFile, curPos, 'MAOF', 64 * 64 * 4);
    curPos += 8;

    uint32_t mareoffset = curPos + 64 * 64 * 4;

    for (int y = 0; y < 64; ++y)
    {
        for (int x = 0; x < 64; ++x)
        {
            TileIndex index(x, y);

            bool has_tile = hasTile(index);

            // if (tile_exists)
            if (has_tile) // TODO check if tile exists
            {
                // write offset in MAOF entry
                wdlFile.Insert(curPos, 4, (char*)&mareoffset);
                mare_offsets[y * 64 + x] = mareoffset;
                mareoffset += 1138; // mare + maho
            }
            else
                wdlFile.Extend(4);
            curPos += 4;

        }
    }

    for (int i = 0; i < 4096; ++i)
    {
        uint32_t offset = mare_offsets[i];
        if (!offset)
            continue;

        // MARE
        //  {
        wdlFile.Extend(8);
        SetChunkHeader(wdlFile, curPos, 'MARE', (2 * (17 * 17)) + (2 * (16 * 16))); // outer heights+inner heights
        curPos += 8;

        // write inner and outer heights
        wdlFile.Extend((2 * (17 * 17)) + (2 * (16 * 16)));
        curPos += (2 * (17 * 17)) + (2 * (16 * 16));
        //  }

        // MAHO (maparea holes)
        //  {
        wdlFile.Extend(8);
        SetChunkHeader(wdlFile, curPos, 'MAHO', 2 * 16); // 1 hole mask for each chunk
        curPos += 8;

        wdlFile.Extend(32);
        curPos += 32;
    }
    delete[] mare_offsets;

    BlizzardArchive::ClientFile f(filename.str(), Noggit::Application::NoggitApplication::instance()->clientData(),
    BlizzardArchive::ClientFile::NEW_FILE);
    f.setBuffer(wdlFile.all_data());
    f.save();
    f.close();
}

MapTileEntry::~MapTileEntry()
{
}

MapTileEntry::MapTileEntry()
  : flags(0)
  , tile(nullptr)
  , onDisc(false)
{
}
