// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include "LiquidTextureManager.hpp"
#include "opengl/context.inl"
#include "noggit/DBC.h"
#include "noggit/application/NoggitApplication.hpp"
#include <noggit/TextureManager.h>
#include <noggit/AsyncLoader.h>
#include <noggit/Log.h>
#include <noggit/MapHeaders.h>
#include <ClientData.hpp>
#include <opengl/shader.hpp>
#include <QtGlobal>

#include <climits>
#include <vector>

using namespace Noggit::Rendering;
namespace Liquid = Noggit::ClientData::Liquid;

void LiquidTextureManager::upload()
{
  if (_uploaded)
    return;

  unsigned skipped_invalid_profiles = 0;
  _debug_view = qEnvironmentVariableIntValue("NOGGIT_LIQUID_DEBUG");
  if (_debug_view < 0 || _debug_view > 7) _debug_view = 0;
  auto* client = Noggit::Application::NoggitApplication::instance()->clientData();
  _retail = client && client->version() == BlizzardArchive::ClientVersion::RETAIL;
  for (int i = 0; !_retail && i < gLiquidTypeDB.getRecordCount(); ++i)
  {
    const DBCFile::Record record = gLiquidTypeDB.getRecord(i);
    unsigned liquid_type_id = record.getInt(LiquidTypeDB::ID);
    int type = record.getInt(LiquidTypeDB::Type);
    glm::vec2 anim = {record.getFloat(LiquidTypeDB::AnimationX), record.getFloat(LiquidTypeDB::AnimationY)};
    int shader_type = record.getInt(LiquidTypeDB::ShaderType);

    std::string filename;

    // procedural water hack fix
    if (shader_type == 3)
    {
      filename = "XTextures\\river\\lake_a.";
      // default param for water
      anim = glm::vec2(1.f, 0.f);
    }
    else
    [[likely]]
    {
      try
      {
        std::string db_string_template = record.getString(LiquidTypeDB::TextureFilenames);
        if (db_string_template.length() <= 6)
        {
          ++skipped_invalid_profiles;
          continue;
        }
        filename = db_string_template.substr(0, db_string_template.length() - 6);
      }
      catch (...)
      {
        filename = "XTextures\\river\\lake_a.";
      }
    }

    GLuint array = 0;
    gl.genTextures(1, &array);
    gl.bindTexture(GL_TEXTURE_2D_ARRAY, array);

    blp_texture tex(filename + "1.blp", _context);
    tex.finishLoading();

    int width_ = tex.width();
    int height_ = tex.height();
    const unsigned mip_level = tex.mip_level();
    const bool is_uncompressed = !tex.compression_format();

    constexpr unsigned N_FRAMES = 30;

    if (is_uncompressed)
    {
      for (unsigned int j = 0; j < mip_level; ++j)
      {
        gl.texImage3D(GL_TEXTURE_2D_ARRAY, j, GL_RGBA8, width_, height_, N_FRAMES, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                      nullptr);
        width_ = std::max(width_ >> 1, 1);
        height_ = std::max(height_ >> 1, 1);
      }
    }
    else
    [[likely]]
    {
      for (unsigned int j = 0; j < mip_level; ++j)
      {
        gl.compressedTexImage3D(GL_TEXTURE_2D_ARRAY, j, tex.compression_format().value(), width_, height_, N_FRAMES,
                                0, static_cast<GLsizei>(tex.compressed_data()[j].size() * N_FRAMES), nullptr);
        width_ = std::max(width_ >> 1, 1);
        height_ = std::max(height_ >> 1, 1);
      }
    }

    unsigned n_frames = 30;
    for (int j = 0; j < N_FRAMES; ++j)
    {
      if (!Noggit::Application::NoggitApplication::instance()->clientData()->exists(filename + std::to_string((j + 1)) + ".blp"))
      {
        n_frames = j;
        break;
      }

      blp_texture tex_frame(filename + std::to_string(j + 1) + ".blp", _context);
      tex_frame.finishLoading();

      if (tex_frame.height() != tex.height() || tex_frame.width() != tex.width())
        LogError << "Liquid texture resolution mismatch. Make sure all textures within a liquid type use identical format." << std::endl;
      else if (tex_frame.compression_format() != tex.compression_format())
        LogError << "Liquid texture compression mismatch. Make sure all textures within a liquid type use identical format." << std::endl;
      else if (tex_frame.mip_level() != tex.mip_level())
        LogError << "Liquid texture mip level mismatch. Make sure all textures within a liquid type use identical format." << std::endl;
      else
      [[likely]]
      {
        tex_frame.uploadToArray(j);
        continue;
      }

      tex.uploadToArray(j);
    }

    gl.texParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, std::max(0, int(mip_level) - 3));
    gl.texParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    gl.texParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    _texture_frames_map[liquid_type_id] = std::make_tuple(array, anim, type, n_frames);
  }

  if (skipped_invalid_profiles)
  {
    LogDebug << "[ModernADT][WaterRender] Skipped " << skipped_invalid_profiles
             << " LiquidType profile(s) with no usable texture filename."
             << std::endl;
  }

  // Modern clients do not expose the legacy LiquidType.dbc profiles Noggit's
  // water shader expects. Keep MH2O geometry authoritative and bootstrap the
  // shader with small, low-energy ripple textures. The special compatibility
  // types 4/5 tell liquid_frag.glsl to derive a visible water tint from the
  // current scene lighting instead of trusting missing/black River/Ocean colors.
  if (_texture_frames_map.empty())
  {
    constexpr unsigned fallback_frames = 4;
    constexpr unsigned fallback_width = 4;
    constexpr unsigned fallback_height = 4;

    auto install_modern_profile = [&](unsigned liquid_id, int liquid_type, glm::vec2 anim)
    {
      std::vector<unsigned char> pixels(
        fallback_width * fallback_height * fallback_frames * 4u, 0u);

      for (unsigned frame = 0; frame < fallback_frames; ++frame)
      {
        for (unsigned y = 0; y < fallback_height; ++y)
        {
          for (unsigned x = 0; x < fallback_width; ++x)
          {
            const unsigned pixel_index =
              (((frame * fallback_height + y) * fallback_width + x) * 4u);

            // Moving diagonal ripple with a very small additive contribution.
            const unsigned wave = (x * 3u + y * 5u + frame * 4u) % 13u;
            pixels[pixel_index + 0] = static_cast<unsigned char>(3u + wave / 3u);
            pixels[pixel_index + 1] = static_cast<unsigned char>(5u + wave / 2u);
            pixels[pixel_index + 2] = static_cast<unsigned char>(8u + wave);
            pixels[pixel_index + 3] = 255u;
          }
        }
      }

      GLuint array = 0;
      gl.genTextures(1, &array);
      gl.bindTexture(GL_TEXTURE_2D_ARRAY, array);
      gl.texImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8,
                    fallback_width, fallback_height, fallback_frames,
                    0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
      gl.texParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, 0);
      gl.texParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      gl.texParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      gl.texParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
      gl.texParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);

      _texture_frames_map[liquid_id] =
        std::make_tuple(array, anim, liquid_type, fallback_frames);
    };

    // Compatibility-only shader types:
    //   4 = modern river/lake
    //   5 = modern ocean
    // They are intentionally outside the legacy 0..3 LiquidType meanings.
    install_modern_profile(5u, 4, glm::vec2(1.0f, 0.0f));
    install_modern_profile(1u, 4, glm::vec2(0.9f, 6.0f));
    install_modern_profile(2u, 5, glm::vec2(0.7f, 12.0f));

    LogDebug << "[ModernADT][WaterRender] Prepared emergency ripple textures. "
             << "Client material profiles: " << (_retail ? Liquid::profiles.size() : 0) << std::endl;
  }

  _uploaded = true;
}

namespace
{
  BlizzardArchive::Listfile::FileKey frameKey(Liquid::Frame const& frame)
  {
    using BlizzardArchive::Listfile::FileKey;
    return frame.fileId ? FileKey(frame.fileId) :
      FileKey(BlizzardArchive::ClientData::normalizeFilenameInternal(frame.path));
  }
}

struct LiquidTextureManager::PreparedMaterial final : AsyncObject
{
  using Key = std::pair<unsigned, bool>;

  PreparedMaterial(Key key, Liquid::Profile profile, NoggitRenderContext context)
    : AsyncObject(BlizzardArchive::Listfile::FileKey("liquid-material/" + std::to_string(key.first))),
      key(key), profile(std::move(profile)), context(context)
  {
  }

  ~PreparedMaterial() override
  {
    if (AsyncLoader::instance)
      AsyncLoader::instance->ensure_deletable(this);
  }

  async_priority loading_priority() const override { return async_priority::medium; }
  void waitForChildrenLoaded() override {}

  void finishLoading() override
  {
    unsigned mask = 0;
    switch (profile.material)
    {
    case 1: case 3: case 5: mask = 0b001101; break;
    case 2: case 10: mask = 0b000001; break;
    case 4: mask = 0b000111; break;
    case 12: case 14: mask = 0b011111; break;
    case 13: case 18: mask = 0b111111; break;
    default: reason = "unsupported material " + std::to_string(profile.material); break;
    }
    auto* client = Application::NoggitApplication::instance()->clientData();
    for (unsigned i = 0; i < layers.size() && reason.empty(); ++i)
    {
      if (!(mask & (1u << i))) continue;
      auto& slot = layers[i];
      try
      {
        slot.frames = Liquid::resolve(profile, i, [&](Liquid::Frame const& frame) {
          return client->exists(frameKey(frame));
        });
        if (slot.frames.empty() && required(i))
          throw std::runtime_error("missing texture or incomplete sequence");
        for (auto const& frame : slot.frames)
        {
          auto texture = std::make_unique<blp_texture>(frameKey(frame), context);
          texture->finishLoading();
          slot.textures.push_back(std::move(texture));
        }
      }
      catch (std::exception const& error)
      {
        slot = {};
        if (required(i))
          reason = "cannot read slot " + std::to_string(i) + ": " + error.what();
        else
          LogDebug << "[ModernADT][WaterRender] LiquidType " << key.first << " skipping optional slot "
                   << i << ": " << error.what() << std::endl;
      }
    }
    complete_loading();
  }

  bool required(unsigned slot) const
  {
    return (profile.material == 3 && slot == 2) ||
           (profile.material != 3 && slot == 0) ||
           (profile.material == 12 && slot == 2);
  }

  struct Slot
  {
    std::vector<Liquid::Frame> frames;
    std::vector<std::unique_ptr<blp_texture>> textures;
  };

  Key key;
  Liquid::Profile profile;
  NoggitRenderContext context;
  std::array<Slot, 6> layers;
  std::string reason;
};

LiquidTextureManager::LiquidTextureManager(Noggit::NoggitRenderContext context)
  : _context(context)
{
}

LiquidTextureManager::~LiquidTextureManager() = default;

GLuint LiquidTextureManager::uploadFrames(PreparedMaterial& prepared, unsigned slot)
{
  auto& [frames, textures] = prepared.layers[slot];
  if (auto found = _arrays.find(frames); found != _arrays.end()) return found->second;
  GLuint array = 0;
  gl.genTextures(1, &array);
  gl.bindTexture(GL_TEXTURE_2D_ARRAY, array);
  try
  {
    int width = 0, height = 0;
    unsigned levels = 0;
    std::optional<GLint> compression;
    for (unsigned frame = 0; frame < frames.size(); ++frame)
    {
      auto& texture = *textures[frame];
      if (!frame)
      {
        width = texture.width();
        height = texture.height();
        levels = texture.mip_level();
        compression = texture.compression_format();
        if (width <= 0 || height <= 0 || !levels || (compression && !*compression))
          throw std::runtime_error("invalid BLP format");
        int w = width, h = height;
        auto const count = static_cast<GLsizei>(frames.size());
        for (unsigned level = 0; level < levels; ++level)
        {
          if (compression)
          {
            auto const bytes = texture.compressed_data().at(level).size();
            if (!bytes || bytes > static_cast<std::size_t>(INT_MAX) / frames.size())
              throw std::runtime_error("invalid compressed array size");
            gl.compressedTexImage3D(GL_TEXTURE_2D_ARRAY, level, *compression, w, h, count, 0,
                                    static_cast<GLsizei>(bytes * frames.size()), nullptr);
          }
          else
            gl.texImage3D(GL_TEXTURE_2D_ARRAY, level, GL_RGBA8, w, h, count, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
          w = std::max(1, w / 2);
          h = std::max(1, h / 2);
        }
      }
      else if (texture.width() != width || texture.height() != height ||
               texture.mip_level() != levels || texture.compression_format() != compression)
        throw std::runtime_error("mismatched liquid frame size, mips or compression");
      texture.uploadToArray(frame);
    }
    gl.texParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, levels - 1);
    gl.texParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    gl.texParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (gl.has_extension("GL_EXT_texture_filter_anisotropic")
        || gl.has_extension("GL_ARB_texture_filter_anisotropic"))
    {
      constexpr GLenum max_anisotropy = 0x84FF, texture_anisotropy = 0x84FE;
      GLfloat limit = 1.f;
      gl.getFloatv(max_anisotropy, &limit);
      if (limit > 1.f)
        gl.texParameterf(GL_TEXTURE_2D_ARRAY, texture_anisotropy, std::min(8.f, limit));
    }
    _arrays.emplace(frames, array);
    return array;
  }
  catch (...)
  {
    gl.deleteTextures(1, &array);
    throw;
  }
}

LiquidTextureManager::Material LiquidTextureManager::finishMaterial(PreparedMaterial& prepared)
{
  auto const [id, ocean] = prepared.key;
  auto const& profile = prepared.profile;
  auto reason = prepared.reason;
  if (prepared.loading_failed()) reason = "background load failed";
  Material result;
  for (unsigned i = 0; i < result.arrays.size() && reason.empty(); ++i)
  {
    if (prepared.layers[i].frames.empty()) continue;
    try
    {
      result.arrays[i] = uploadFrames(prepared, i);
      result.counts[i] = static_cast<int>(prepared.layers[i].frames.size());
    }
    catch (std::exception const& error)
    {
      if (prepared.required(i))
        reason = "cannot upload slot " + std::to_string(i) + ": " + error.what();
      else
        LogDebug << "[ModernADT][WaterRender] LiquidType " << id << " skipping optional slot "
                 << i << ": " << error.what() << std::endl;
    }
  }
  if (!reason.empty())
  {
    LogDebug << "[ModernADT][WaterRender] LiquidType " << id << " using fallback (" << reason << ")" << std::endl;
    return fallbackMaterial(id, ocean || profile.ocean());
  }

  result.native = static_cast<int>(profile.material);
  result.kind = ocean || profile.ocean() ? 5 : 4;
  auto const& p = profile.parameters;
  result.animation = {p[0], p[1]};
  for (auto color : profile.colors)
    result.values.emplace_back(glm::vec4((color >> 16) & 255, (color >> 8) & 255,
                                         color & 255, color >> 24) / 255.f);
  result.values.emplace_back(profile.maxDarkenDepth, profile.ambientDarken, profile.directDarken, profile.fogDarken);
  for (int i = 0; i < 16; i += 4)
    result.values.emplace_back(p[i], p[i+1], p[i+2], p[i+3]);
  LogDebug << "[ModernADT][WaterRender] LiquidType " << id << " native material " << profile.material
           << ", frames " << result.counts[0] << "/" << result.counts[1] << "/"
           << result.counts[2] << "/" << result.counts[3] << "/" << result.counts[4]
           << "/" << result.counts[5] << std::endl;
  return result;
}

LiquidTextureManager::Material LiquidTextureManager::fallbackMaterial(unsigned id, bool ocean) const
{
  auto it = _texture_frames_map.find(_retail ? (ocean ? 2u : 5u) : id);
  if (it == _texture_frames_map.end()) it = _texture_frames_map.begin();
  auto const& [array, anim, type, count] = it->second;
  Material result;
  result.arrays[0] = array;
  result.counts[0] = static_cast<int>(std::max(1u, count));
  result.animation = anim;
  result.kind = type;
  if (_retail && (id == LIQUID_WATER || id == LIQUID_OCEAN || id == 5u)) result.kind |= 8;
  return result;
}

void LiquidTextureManager::bindMaterial(unsigned id, OpenGL::Scoped::use_program& shader,
                                        bool wmo, bool ocean)
{
  if (!_uploaded) upload();
  // Keep the vertex texture on unit 0 intact while loading new arrays.
  gl.activeTexture(GL_TEXTURE0 + 2);
  auto const key = std::make_pair(id, ocean || id == LIQUID_OCEAN || id == LIQUID_WMO_Ocean);
  if (_pending && _pending->finishedLoading())
  {
    _materials.emplace(_pending->key, finishMaterial(*_pending));
    _pending.reset();
  }

  auto it = _materials.find(key);
  Material fallback;
  if (it == _materials.end())
  {
    auto const profile = Liquid::profiles.find(id);
    if (_retail && profile != Liquid::profiles.end())
    {
      fallback = fallbackMaterial(id, key.second || profile->second.ocean());
      if (!_pending)
      {
        _pending = std::make_unique<PreparedMaterial>(key, profile->second, _context);
        AsyncLoader::instance->queue_for_load(_pending.get());
      }
    }
    else
      it = _materials.emplace(key, fallbackMaterial(id, key.second)).first;
  }
  auto& material = it == _materials.end() ? fallback : it->second;
  ++material.draws;
  for (unsigned i = 0; i < material.arrays.size(); ++i)
  {
    if (!material.arrays[i]) continue;
    gl.activeTexture(GL_TEXTURE0 + 2 + i);
    gl.bindTexture(GL_TEXTURE_2D_ARRAY, material.arrays[i]);
  }
  shader.uniform("liquid_material", material.native);
  shader.uniform("liquid_debug", _debug_view);
  if (_debug_view == 4) shader.uniform("liquid_id", static_cast<int>(id));
  shader.uniform("liquid_kind", material.kind);
  shader.uniform("liquid_anim", material.animation);
  shader.uniform("liquid_counts", material.counts.data(), material.counts.size());
  if (material.native) shader.uniform("liquid_values", material.values);
  if (wmo)
  {
    // A global WMO can be drawn without any ADT buffer bound. Its vertices
    // bypass chunk lookup, but GL still requires the active block binding.
    constexpr auto bytes = sizeof(OpenGL::LiquidChunkInstanceDataUniformBlock) * 256;
    if (!_wmo_params)
    {
      gl.genBuffers(1, &_wmo_params);
      gl.bindBuffer(GL_UNIFORM_BUFFER, _wmo_params);
      gl.bufferData(GL_UNIFORM_BUFFER, bytes, nullptr, GL_STATIC_DRAW);
    }
    gl.bindBufferRange(GL_UNIFORM_BUFFER, OpenGL::ubo_targets::CHUNK_LIQUID_INSTANCE_INDEX, _wmo_params, 0, bytes);
  }
}

void LiquidTextureManager::unload()
{
  _pending.reset();
  for (auto& [frames, array] : _arrays) gl.deleteTextures(1, &array);
  _arrays.clear();
  if (_wmo_params) gl.deleteBuffers(1, &_wmo_params);
  _wmo_params = 0;
  for (auto const& [key, material] : _materials)
    LogDebug << "[ModernADT][WaterRender] LiquidType " << key.first << " draws=" << material.draws
             << " native=" << material.native << std::endl;
  _materials.clear();
  for (auto& pair : _texture_frames_map)
  {
    GLuint array = std::get<0>(pair.second);
    gl.deleteTextures(1, &array);
  }

  _texture_frames_map.clear();
  _uploaded = false;
}
