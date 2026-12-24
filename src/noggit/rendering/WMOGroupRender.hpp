// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#ifndef NOGGIT_WMOGROUPRENDER_HPP
#define NOGGIT_WMOGROUPRENDER_HPP

#include <noggit/rendering/BaseRender.hpp>
#include <memory>
#include <opengl/scoped.hpp>
#include <array>
#include <vector>
#include <glm/glm.hpp>

namespace OpenGL::Scoped
{
  struct use_program;
}

namespace math
{
  class frustum;
}

class WMOGroup;

namespace Noggit::Rendering
{
  class DynamicShadows;
  class WMOGroupRender;

  struct WMORenderBatch
  {
    std::uint32_t flags;
    std::uint32_t shader;
    std::uint32_t tex_array0;
    std::uint32_t tex_array1;
    std::uint32_t tex0;
    std::uint32_t tex1;
    std::uint32_t alpha_test_mode;
    std::uint32_t sidn_color;
    // Slots 2..8: sampler-array index and layer. Padding keeps RGBA32UI alignment.
    std::uint32_t extra_textures[16]{};
    std::uint32_t& sampler(unsigned slot) { return slot == 0 ? tex_array0 : slot == 1 ? tex_array1 : extra_textures[(slot - 2) * 2]; }
    std::uint32_t& layer(unsigned slot) { return slot == 0 ? tex0 : slot == 1 ? tex1 : extra_textures[(slot - 2) * 2 + 1]; }
  };

  static_assert(sizeof(WMORenderBatch) == 96);

  enum WMORenderBatchFlags
  {
    eWMOBatch_ExteriorLit = 0x1,
    eWMOBatch_HasMOCV = 0x2,
    eWMOBatch_Unlit = 0x4,
    eWMOBatch_Unfogged = 0x8,
    eWMOBatch_Collision = 0x10,
    eWMOBatch_SIDN = 0x20,
    eWMOBatch_RetailMaterials = 0x40,
    eWMOBatch_NoEnvironment = 0x80,
    eWMOBatch_OutdoorTransition = 0x20000,
    eWMOBatch_TerrainTransition = 0x40000
  };
  // Retail flags bits 8..16 indicate absent on-disk texture slots 0..8.

  struct WMOCombinedDrawCall
  {
    std::array<int, 15> samplers;
    std::uint32_t index_start = 0;
    std::uint32_t index_count = 0;
    std::uint32_t n_used_samplers = 0;
    bool backface_cull = false;
    bool terrain_transition = false;
    int blend_mode = -1; // Legacy groups retain their existing caller-owned state.
    glm::vec3 sort_center{};

    bool canQueueOpaque() const { return !terrain_transition && (blend_mode == 0 || blend_mode == 1); }
  };

  // Only non-depth-writing Retail materials need the late pass. The terrain
  // transition and alpha-key batches must still populate the opaque depth.
  constexpr bool wmoTransparent(int mode)
  {
    return mode >= 2 && mode <= 13 && mode != 8 && mode != 9;
  }

  struct WmoTransparency
  {
    struct Item
    {
      WMOGroupRender const* group;
      WMOCombinedDrawCall const* call;
      glm::mat4 transform;
      std::array<glm::vec3, 3> ambient;
      float viewZ;
    };

    // Resources belong to the same visible instances as the liquid list.
    // Consume this queue within WorldRender::draw, before any tile unload.
    std::vector<Item> items;
    std::vector<Item> terrain;
    bool empty() const { return items.empty(); }
    bool hasTerrain() const { return !terrain.empty(); }
    void drawTerrain(OpenGL::Scoped::use_program& shader);
    void draw(OpenGL::Scoped::use_program& shader);

  private:
    static void composite(OpenGL::Scoped::use_program& shader, std::vector<Item>& queue);
  };

  class WMOGroupRender : public BaseRender
  {
    friend class DynamicShadows;
    friend struct WmoTransparency;

  public:
    WMOGroupRender(WMOGroup* wmo_group);

    void upload() override;

    // Only switch away from the primary mesh once all LOD texture bindings
    // and buffers are usable. A pending texture permits a later retry.
    bool prepare()
    {
      if (!_uploaded && !_upload_attempted) upload();
      return _uploaded;
    }
    bool uploadFailed() const { return !_uploaded && _upload_attempted; }

    void unload() override;

    void draw( OpenGL::Scoped::use_program& wmo_shader
        , glm::mat4 const& model_view
        , glm::mat4 const& transform
        , std::array<glm::vec3, 3> const& ambient
        , WmoTransparency* transparency
    );

    void initRenderBatches();

  private:

    void setupVao(OpenGL::Scoped::use_program& wmo_shader);
    void packLegacyBatches();
    bool packRetailBatches();

    WMOGroup* _wmo_group;

    std::vector<unsigned> _render_batch_mapping;
    std::vector<WMORenderBatch> _render_batches;
    std::vector<WMOCombinedDrawCall> _draw_calls;

    OpenGL::Scoped::deferred_upload_vertex_arrays<1> _vertex_array;
    GLuint const& _vao = _vertex_array[0];
    OpenGL::Scoped::deferred_upload_buffers<12> _buffers;
    GLuint const& _vertices_buffer = _buffers[0];
    GLuint const& _normals_buffer = _buffers[1];
    GLuint const& _texcoords_buffer = _buffers[2];
    GLuint const& _texcoords_buffer_2 = _buffers[3];
    GLuint const& _vertex_colors_buffer = _buffers[4];
    GLuint const& _indices_buffer = _buffers[5];
    GLuint const& _render_batch_mapping_buffer = _buffers[6];
    GLuint const& _render_batch_tex_buffer = _buffers[7];

    GLuint const& _texcoords_buffer_3 = _buffers[8];
    GLuint const& _texcoords_buffer_4 = _buffers[9];
    GLuint const& _material_weights_buffer = _buffers[10];
    GLuint const& _material_blend_alpha_buffer = _buffers[11];

    GLuint _render_batch_tex = 0;

    std::shared_ptr<struct SharedMesh> _shared_mesh;
    bool _uploaded = false;
    bool _reload_before_upload = false;
    bool _upload_attempted = false;
    bool _vao_is_setup = false;

  };
}

#endif //NOGGIT_WMOGROUPRENDER_HPP
