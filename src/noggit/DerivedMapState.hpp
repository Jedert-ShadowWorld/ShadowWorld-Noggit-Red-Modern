// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <noggit/TileIndex.hpp>

#include <QByteArray>
#include <QLockFile>
#include <array>
#include <string>
#include <functional>
#include <vector>

namespace Noggit
{
  // Per-tile derived data pending after an ADT save, stored in
  // <project>/.noggit/derived-maps/<map>.json. Independent of in-memory dirty flags.
  class DerivedMapState
  {
  public:
    // Wdl is tracked separately from Lod: the WDL is written once per save.
    // ObjectDependency is provenance, not pending work: the tile's only project
    // files are OBJ0/OBJ1 written by a project-scope UID repair of a neighbour.
    enum Flag : unsigned
    {
      Diffuse = 1, Normal = 2, Lod = 4, Wdl = 8, All = Diffuse | Normal | Lod | Wdl,
      ObjectDependency = 16, Known = All | ObjectDependency
    };

    using Flags = std::array<unsigned, 64 * 64>;
    // Serialize Retail ADT/OBJ publication and terrain export for the same map.
    class Writer
    {
    public:
      Writer(std::string const& projectPath, std::string const& mapName);
      void mark(std::vector<TileIndex> const& tiles, unsigned flags = All);
    private:
      QString _path;
      QLockFile _lock;
    };

    class Export
    {
    public:
      Export(std::string const& projectPath, std::string const& mapName, Flags const& planned);
      void writeTexturePair(TileIndex const& tile, std::function<QByteArray()> const& encodeDiffuse,
                            std::function<QByteArray()> const& encodeNormal);
      void complete(TileIndex const& tile, unsigned flags);
      void checkpoint(bool force);
    private:
      std::string _project, _map;
      QString _path, _generation;
      Writer _writer;
      Flags _planned, _completed{};
      unsigned _count = 0;
    };

    // Every operation rereads the file. Writes are locked and atomic and throw on failure.
    static std::array<unsigned, 64 * 64> pendingFlags(std::string const& projectPath,
                                                     std::string const& mapName);
    static std::vector<TileIndex> pending(std::string const& projectPath,
                                         std::string const& mapName, unsigned flags = All);
    // Tiles with ROOT/TEX0/OBJ0/OBJ1 files in the project. LOD/map texture files
    // and OBJ files recorded as ObjectDependency do not select a tile.
    static std::vector<TileIndex> projectTiles(std::string const& projectPath,
                                              std::string const& mapName);
    static void mark(std::string const& projectPath, std::string const& mapName,
                     TileIndex const& tile, unsigned flags = All);
    static void mark(std::string const& projectPath, std::string const& mapName,
                     std::vector<TileIndex> const& tiles, unsigned flags = All);
    static void clear(std::string const& projectPath, std::string const& mapName,
                      TileIndex const& tile, unsigned flags);
    static void clear(std::string const& projectPath, std::string const& mapName,
                      std::vector<TileIndex> const& tiles, unsigned flags);
    // Encode both BLPs in memory before publishing changed files. A failed
    // commit restores files already replaced and leaves the pair pending.
    static void writeTexturePair(std::string const& projectPath, std::string const& mapName,
                                 TileIndex const& tile,
                                 std::function<QByteArray()> const& encodeDiffuse,
                                 std::function<QByteArray()> const& encodeNormal);
  };
}
