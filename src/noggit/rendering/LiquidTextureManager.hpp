// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#ifndef NOGGIT_LIQUIDTEXTUREMANAGER_HPP
#define NOGGIT_LIQUIDTEXTUREMANAGER_HPP

#include <noggit/ContextObject.hpp>
#include <noggit/client_data/RetailLiquidProfile.hpp>

#include <opengl/types.hpp>

#include <external/tsl/robin_map.h>
#include <external/glm/vec2.hpp>
#include <external/glm/vec4.hpp>

#include <tuple>
#include <array>
#include <map>
#include <memory>
#include <vector>

namespace OpenGL::Scoped { struct use_program; }

/*
template<typename ... Args>
std::string string_format(const std::string& format, Args ... args)
{
    int size_s = std::snprintf(nullptr, 0, format.c_str(), args ...) + 1; // Extra space for '\0'
    if (size_s <= 0) { throw std::runtime_error("Error during formatting."); }
    auto size = static_cast<size_t>(size_s);
    auto buf = std::make_unique<char[]>(size);
    std::snprintf(buf.get(), size, format.c_str(), args ...);
    return std::string(buf.get(), buf.get() + size - 1); // We don't want the '\0' inside
}
*/

namespace Noggit::Rendering
{
  class LiquidTextureManager
  {
  public:

    explicit LiquidTextureManager(Noggit::NoggitRenderContext context);
    LiquidTextureManager() = delete;
    ~LiquidTextureManager();

    void upload();
    void unload();

    // Called after visibility filtering. Resolve only materials actually drawn.
    void bindMaterial(unsigned id, OpenGL::Scoped::use_program& shader,
                      bool wmo = true, bool ocean = false);

  private:
    bool _uploaded = false;

    // liquidTypeRecID : (array, (animation_x, animation_y), liquid_type)
    tsl::robin_map<unsigned, std::tuple<GLuint, glm::vec2, int, unsigned>> _texture_frames_map;
    struct Material
    {
      std::array<GLuint, 6> arrays{};
      std::array<int, 6> counts{};
      glm::vec2 animation{1.f, 0.f};
      int kind = 0;
      int native = 0;
      std::vector<glm::vec4> values;
      std::size_t draws = 0;
    };
    struct PreparedMaterial;
    Material finishMaterial(PreparedMaterial& prepared);
    Material fallbackMaterial(unsigned id, bool ocean) const;
    GLuint uploadFrames(PreparedMaterial& prepared, unsigned slot);
    // Limit outstanding decoded BLP data to one material per renderer.
    std::unique_ptr<PreparedMaterial> _pending;
    // A WMO can request ocean shading for a type also drawn by the ADT.
    std::map<std::pair<unsigned, bool>, Material> _materials;
    std::map<std::vector<ClientData::Liquid::Frame>, GLuint> _arrays;
    GLuint _wmo_params = 0;
    bool _retail = false;
    int _debug_view = 0;

    Noggit::NoggitRenderContext _context;
  };

}


#endif //NOGGIT_LIQUIDTEXTUREMANAGER_HPP
