// Exercise real FileKey parsing and scoped texture-reference methods without GL.
#include <noggit/scoped_blp_texture_reference.hpp>
#include <ClientData.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <functional>
#include <iostream>
#include <memory>
#include <map>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

using BlizzardArchive::Listfile::FileKey;
using Noggit::NoggitRenderContext;

void require(bool condition, char const* message)
{
  if (!condition) throw std::runtime_error(message);
}

// ACTUAL_KEY_IDENTITY

struct blp_texture
{
  FileKey key;
  NoggitRenderContext context;
  FileKey const& file_key() const { return key; }
  NoggitRenderContext getContext() const { return context; }
};

struct TexturePool
{
  struct Resource { std::unique_ptr<blp_texture> texture; std::size_t references = 0; };
  std::unordered_map<std::pair<int, FileKey>, Resource, pair_hash, pair_equal> resources;

  blp_texture* emplace(FileKey const& key, NoggitRenderContext context)
  {
    auto& entry = resources[{context, key}];
    if (!entry.texture) entry.texture = std::make_unique<blp_texture>(blp_texture{key, context});
    ++entry.references;
    return entry.texture.get();
  }

  void erase(FileKey const& key, NoggitRenderContext context)
  {
    auto const found = resources.find({context, key});
    require(found != resources.end(), "Release lost the original pooled texture key");
    if (!--found->second.references) resources.erase(found);
  }
};

struct TextureManager { inline static TexturePool _; };

namespace Noggit::Application
{
  struct NoggitApplication
  {
    BlizzardArchive::ClientData* client = nullptr;
    BlizzardArchive::ClientData* clientData() const { return client; }
    static NoggitApplication* instance() { static NoggitApplication app; return &app; }
  };
}

// ACTUAL_SCOPED_REFERENCE

struct texture_heightmapping_data { unsigned uvScale = 0; float heightScale = 0, heightOffset = 1; };
namespace Noggit::Project
{
  struct ExtraData
  {
    texture_heightmapping_data GetTextureHeightDataForADT(int, int, std::string const&) const
    { return {2, 0.25f, 0.75f}; }
  };
  struct Project { ExtraData ExtraMapData; };
  struct CurrentProject { static Project* get() { static Project value; return &value; } };
}
struct MapTile
{
  struct World { struct Index { int _map_id = 0; } mapIndex; } world;
  World* _world = &world;
  int index = 0;
  std::map<std::string, texture_heightmapping_data> retailTextureParameters;
  texture_heightmapping_data GetTextureHeightMappingData(std::string const& name) const;
};
// ACTUAL_TILE_TEXTURE_PARAMETERS

int main(int argc, char** argv)
{
  QCoreApplication app(argc, argv);
  MapTile tile;
  tile.retailTextureParameters["tileset/road.blp"] = {4, 0.5f, 0.125f};
  auto const native = tile.GetTextureHeightMappingData("tileset/road.blp");
  require(native.uvScale == 4 && native.heightScale == 0.5f && native.heightOffset == 0.125f,
    "new chunk layers resolve original Retail MTXP scale and heights from tile palette");
  require(tile.GetTextureHeightMappingData("tileset/other.blp").uvScale == 2,
    "textures without native palette metadata retain project fallback");
  MapTile otherTile;
  require(otherTile.GetTextureHeightMappingData("tileset/road.blp").uvScale == 2,
    "native texture scale is scoped to the owning tile");

  try
  {
    QTemporaryDir directory;
    require(directory.isValid(), "Temporary listfile directory unavailable");
    auto const csv = directory.filePath("listfile.csv");
    QFile file(csv);
    require(file.open(QIODevice::WriteOnly), "Cannot write listfile fixture");
    file.write("2023287;tileset/alias/grass.blp\n2023287;tileset/canonical/grass_s.blp\n2403613;tileset/stone_h.blp\n");
    file.close();
    BlizzardArchive::Listfile::Listfile listfile;
    listfile.initFromCSV(csv.toStdString());
    BlizzardArchive::ClientData client;
    client.definitions = &listfile;
    client.projectRoot = directory.filePath("project").toStdString();
    auto* application = Noggit::Application::NoggitApplication::instance();
    application->client = &client;

    {
      scoped_blp_texture_reference native(FileKey("tileset/canonical/grass_s.blp", 2023287u), Noggit::MAP_VIEW);
      scoped_blp_texture_reference path(std::string("TILESET\\CANONICAL\\GRASS_S.BLP"), Noggit::MAP_VIEW);
      scoped_blp_texture_reference alias(std::string("tileset/alias/grass.blp"), Noggit::MAP_VIEW);
      scoped_blp_texture_reference id(FileKey(2023287u), Noggit::MAP_VIEW);
      require(native.get() == path.get() && path.get() == id.get(),
              "Painting path and loaded native ID created different texture resources");
      require(native == path && path == alias && alias == id, "Equivalent texture references compare unequal");
      require(alias->file_key().filepath() == "tileset/alias/grass.blp", "Explicit alias path was replaced");
      scoped_blp_texture_reference preview(FileKey(2023287u), Noggit::ASSET_BROWSER_PREVIEW);
      require(preview.get() != native.get() && !(preview == native), "Render contexts shared a texture resource");
      scoped_blp_texture_reference stone(FileKey("tileset/canonical/grass_s.blp", 2403613u), Noggit::MAP_VIEW);
      require(!(stone == native), "Different native IDs were merged by a shared supplied path");
      require(stone->file_key().filepath() == "tileset/canonical/grass_s.blp", "Explicit path was replaced from its ID");
      scoped_blp_texture_reference stoneId(FileKey(2403613u), Noggit::MAP_VIEW);
      require(stoneId->file_key().filepath() == "tileset/stone_h.blp", "ID-only lookup inferred a texture suffix");
      scoped_blp_texture_reference copy(native);
      require(copy.get() == native.get(), "Copy construction lost canonical pooling");
    }
    require(TextureManager::_.resources.empty(), "Canonical texture references leaked after release");

    {
      auto const aliasPath = directory.filePath("project/tileset/alias/grass.blp");
      require(QDir().mkpath(QFileInfo(aliasPath).absolutePath()), "Cannot create override fixture directory");
      QFile aliasFile(aliasPath);
      require(aliasFile.open(QIODevice::WriteOnly), "Cannot write alias override fixture");
      aliasFile.write("local alias override");
      aliasFile.close();
      scoped_blp_texture_reference native(FileKey(2023287u), Noggit::MAP_VIEW);
      scoped_blp_texture_reference alias(std::string("tileset/alias/grass.blp"), Noggit::MAP_VIEW);
      scoped_blp_texture_reference explicitAlias(FileKey("tileset/alias/grass.blp", 2023287u), Noggit::MAP_VIEW);
      require(alias.get() == explicitAlias.get() && alias == explicitAlias,
              "The same explicit project override did not retain its identity");
      require(!(alias == native), "A project-local alias override was merged with the archive texture");
      auto const canonicalPath = directory.filePath("project/tileset/canonical/grass_s.blp");
      require(QDir().mkpath(QFileInfo(canonicalPath).absolutePath()), "Cannot create canonical override directory");
      QFile canonicalFile(canonicalPath);
      require(canonicalFile.open(QIODevice::WriteOnly), "Cannot write canonical override fixture");
      canonicalFile.write("different canonical override");
      canonicalFile.close();
      require(!(alias == native), "Different project overrides sharing an archive ID were merged");
      require(aliasFile.remove() && canonicalFile.remove(), "Cannot remove temporary override fixtures");
    }
    require(TextureManager::_.resources.empty(), "Project override texture references leaked after release");

    {
      scoped_blp_texture_reference unknownId(FileKey(90000001u), Noggit::MAP_VIEW);
      scoped_blp_texture_reference sameUnknownId(FileKey(90000001u), Noggit::MAP_VIEW);
      scoped_blp_texture_reference unknownAlias(FileKey("tileset/unknown_alias.blp", 90000001u), Noggit::MAP_VIEW);
      scoped_blp_texture_reference otherId(FileKey(90000002u), Noggit::MAP_VIEW);
      require(unknownId == sameUnknownId && !(unknownId == otherId), "Unknown FileDataIDs lost their identity");
      require(unknownId == unknownAlias, "An unlisted ID alias changed its archive identity");
      require(!unknownId->file_key().hasFilepath(), "Unknown FileDataID acquired a guessed path");
      auto const overridePath = directory.filePath("project/unknown_files/90000001");
      require(QDir().mkpath(QFileInfo(overridePath).absolutePath()), "Cannot create unlisted ID override directory");
      QFile overrideFile(overridePath);
      require(overrideFile.open(QIODevice::WriteOnly), "Cannot write unlisted ID override fixture");
      overrideFile.write("unlisted ID override");
      overrideFile.close();
      require(!(unknownId == unknownAlias), "An unlisted ID override was merged with a different explicit path");
      require(overrideFile.remove(), "Cannot remove temporary unlisted ID override");
      scoped_blp_texture_reference custom(std::string("TILESET\\CUSTOM.BLP"), Noggit::MAP_VIEW);
      scoped_blp_texture_reference sameCustom(std::string("tileset/custom.blp"), Noggit::MAP_VIEW);
      scoped_blp_texture_reference otherCustom(std::string("tileset/other_custom.blp"), Noggit::MAP_VIEW);
      require(custom.get() == sameCustom.get() && custom == sameCustom, "Unlisted custom path was not retained");
      require(!(custom == otherCustom), "Different unlisted custom paths were merged");
    }
    require(TextureManager::_.resources.empty(), "Unknown texture references leaked after release");

    {
      client.definitions = nullptr;
      scoped_blp_texture_reference old(std::string("tileset/canonical/grass_s.blp"), Noggit::MAP_VIEW);
      client.definitions = &listfile;
      scoped_blp_texture_reference current(FileKey(2023287u), Noggit::MAP_VIEW);
      require(old.get() != current.get() && old == current,
              "Existing path-only resource could not match a newly canonicalized reference");
    }
    require(TextureManager::_.resources.empty(), "Legacy alias resource release used a different key");

    pair_equal const equal;
    pair_hash const hash;
    std::pair<int, FileKey> const emptyA{Noggit::MAP_VIEW, FileKey{}}, emptyB{Noggit::MAP_VIEW, FileKey{}};
    require(equal(emptyA, emptyB) && hash(emptyA) == hash(emptyB), "Empty key contract changed");
    std::pair<int, FileKey> const pathOnly{Noggit::MAP_VIEW, FileKey("tileset/custom.blp")};
    std::pair<int, FileKey> const withId{Noggit::MAP_VIEW, FileKey("tileset/custom.blp", 99u)};
    require(!equal(pathOnly, withId), "Mixed pooled keys use nontransitive FileKey equality");
    require(equal(withId, withId) && hash(withId) == hash(withId), "Identical pooled keys violate their hash contract");
    std::cout << "Texture identity aliases, contexts and release checks passed\n";
    return 0;
  }
  catch (std::exception const& error)
  {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
