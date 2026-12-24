// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#pragma once

#include <math/frustum.hpp>

#include <noggit/tool_enums.hpp>
#include <noggit/WMO.h>
#include <noggit/MapHeaders.h>
#include <noggit/formats/RetailSkyScenes.hpp>
#include <noggit/TileIndex.hpp>

#include <opengl/texture.hpp>
#include <opengl/scoped.hpp>
#include <opengl/shader.fwd.hpp>

#include <QtGui/QImage>

#include <memory>
#include <array>
#include <vector>

class MapIndex;
class MapTile;
class MapView;
class World;

namespace Noggit
{

struct map_horizon_tile
{
    int16_t height_17[17][17];
    int16_t height_16[16][16];
    int16_t holes[16]{};
};

struct map_horizon_batch
{
  GLint vertex_start = 0;
  GLsizei index_count = 0;
  std::uintptr_t index_offset = 0;
  glm::vec3 min_bound{};
  glm::vec3 max_bound{};
};

class map_horizon
{
public:
  struct render
  {
    render(const map_horizon& horizon);

    void draw(glm::mat4x4 const& model_view
             , glm::mat4x4 const& projection
             , MapIndex *index
             , const glm::vec3& color
             , const float& cull_distance
             , bool retail
             , const glm::vec3& camera 
             );

    std::vector<GLint> _bases;
    std::vector<GLsizei> _counts;
    std::vector<GLvoid const*> _offsets;
    map_horizon_batch _batches[64][64];

    OpenGL::Scoped::deferred_upload_vertex_arrays<1> _vaos;
    GLuint const& _vao = _vaos[0];
    OpenGL::Scoped::buffers<2> _buffers;
    GLuint const& _index_buffer = _buffers[0];
    GLuint const& _vertex_buffer = _buffers[1];
    std::unique_ptr<OpenGL::program> _map_horizon_program;
  };

  class minimap : public OpenGL::texture
  {
  public:
    minimap(const map_horizon& horizon);
  };

  map_horizon(const std::string& basename, World * const world);

  void update_minimap_tile(int y, int x, bool has_data);

  void set_minimap(const MapIndex* const index, bool set_empty = false);

  void remove_horizon_tile(int y, int x);

  Noggit::map_horizon_tile* get_horizon_tile(int y, int x);

  QImage _qt_minimap;

  void update_horizon_tile(MapTile* mTile);

  void save_wdl(World* world, bool regenerate = false, std::vector<TileIndex> const* scope = nullptr);

  bool wmoHasLowRes(WMOInstance* instance);
  std::vector<Formats::RetailSkyScene> const& skyScenes() const { return _skyScenes; }
  // void updateWmoLowRes(WMOInstance* instance);

  // note : access those two with ENTRY_MODF.nameID
  // TODO make a proper structure instead of raw access to wow chunks
  std::vector<std::string> mWMOFilenames;
  std::vector<ENTRY_MODF> lWMOInstances;

  std::vector<scoped_wmo_reference> wmos;

private:
  int16_t getWdlheight(MapTile* tile, float x, float y);

  std::string _filename;
  std::vector<Formats::RetailSkyScene> _skyScenes;

  std::unique_ptr<map_horizon_tile> _tiles[64][64];
};

}
