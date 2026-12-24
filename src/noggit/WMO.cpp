// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <ClientFile.hpp>
#include <noggit/AsyncLoader.h>
#include <noggit/rendering/WmoLodFrame.hpp>
#include <noggit/formats/WmoPlaneGroup.hpp>
#include <noggit/formats/WmoGroupIds.hpp>
#include <math/frustum.hpp>
#include <math/ray.hpp>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/Log.h> // LogDebug
#include <noggit/Model.h>
#include <noggit/ModelInstance.h>
#include <noggit/ModelManager.h> // ModelManager
#include <noggit/TextureManager.h> // TextureManager, Texture
#include <noggit/WMO.h>
#include <noggit/formats/WmoVertexColors.hpp>
#include <noggit/formats/WmoMaterial.hpp>
#include <noggit/wmo_liquid.hpp>

#include <algorithm>
#include <cstring>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <vector>


// The root owns each optional mesh until its worker is detached. Workers only
// decode CPU geometry. Upload and selection run in the current render context.
class WMO::LodTask final : public AsyncObject
{
public:
  LodTask(WMO* owner, int index, std::uint32_t id)
    : AsyncObject(BlizzardArchive::Listfile::FileKey(id)), mesh(owner, index, id) {}

  async_priority loading_priority() const override { return async_priority::low; }
  void waitForChildrenLoaded() override {}
  void finishLoading() override
  {
    mesh.load();
    if (!mesh.drawTriangles()) throw std::runtime_error("Empty optional WMO LOD.");
    complete_loading();
  }

  WMOGroup mesh;
};

WMO::WMO(BlizzardArchive::Listfile::FileKey const& file_key, Noggit::NoggitRenderContext context)
  : AsyncObject(file_key)
  , _context(context)
  , _renderer(this)
{
}

WMO::~WMO()
{
  releaseLods(false);
}

void WMO::releaseLods(bool unload)
{
  for (auto& task : _lodTasks)
  {
    if (!task) continue;
    if (AsyncLoader::instance) AsyncLoader::instance->ensure_deletable(task.get());
    if (unload) task->mesh.renderer()->unload();
  }
  _lodTasks.clear();
}

WMOGroup& WMO::renderGroup(std::size_t index, unsigned& level, Noggit::Rendering::WmoLodStats& stats)
{
  auto const& ids = _groupIds[index];
  auto const target = ids.level(level);
  level = target;
  if (!level) return groups[index];
  if (_lodTasks.empty()) _lodTasks.resize(_groupIds.size() * 3);

  // Only request the best matching file. While pending, reuse a resident
  // finer mesh or LOD0. A broken optional file may try the next finer one.
  bool pending = false;
  for (; level; --level)
  {
    auto const file = ids.files[level];
    if (!file) continue;
    auto& task = _lodTasks[index * 3 + level - 1];
    if (!task)
    {
      if (pending) continue;
      if (AsyncLoader::instance && stats.queued < 32)
      {
        task = std::make_unique<LodTask>(this, static_cast<int>(index), file);
        AsyncLoader::instance->queue_for_load(task.get());
        ++stats.queued;
      }
    }
    else if (task->finishedLoading())
    {
      auto* renderer = task->mesh.renderer();
      if (task->loading_failed()) { ++stats.failed; continue; }
      if (renderer->prepare()) break;
      if (renderer->uploadFailed()) { ++stats.failed; continue; }
    }
    pending = true;
  }
  if (pending) ++stats.pending;
  if (level != target) ++stats.fallback;
  return level ? _lodTasks[index * 3 + level - 1]->mesh : groups[index];
}

void WMO::finishLoading ()
{
  auto* source = Noggit::Application::NoggitApplication::instance()->clientData();
  bool const retail = source->version() == BlizzardArchive::ClientVersion::RETAIL;
  BlizzardArchive::ClientFile f(retail ? _file_key : BlizzardArchive::Listfile::FileKey(_file_key.filepath()), source);
  if (f.isEof()) {
    // mark as failed instead of leaving the object un-finished forever, which
    // silently skips every instance and hangs wait_until_loaded()
    error_on_loading();
    return;
  }

  if (retail)
    _groupIds = Noggit::Format::readWmoGroupIds({f.getBuffer(), f.getSize()});

  struct RootChunk
  {
    std::uint32_t tag;
    std::size_t payload_offset;
    std::uint32_t size;
  };

  std::vector<RootChunk> root_chunks;
  std::vector<std::uint32_t> modern_doodad_file_ids;
  for (std::size_t chunk_offset = 0; chunk_offset + 8 <= f.getSize();)
  {
    std::uint32_t chunk_tag = 0;
    std::uint32_t chunk_size = 0;
    std::memcpy(&chunk_tag, f.getBuffer() + chunk_offset, sizeof(chunk_tag));
    std::memcpy(&chunk_size, f.getBuffer() + chunk_offset + 4, sizeof(chunk_size));

    auto const payload_offset = chunk_offset + 8;
    if (chunk_size > f.getSize() - payload_offset)
      throw std::runtime_error("Invalid WMO chunk size in \"" + _file_key.stringRepr() + "\".");

    root_chunks.push_back({chunk_tag, payload_offset, chunk_size});

    if (chunk_tag == 'MODI' && chunk_size % sizeof(std::uint32_t) == 0)
    {
      modern_doodad_file_ids.resize(chunk_size / sizeof(std::uint32_t));
      std::memcpy(modern_doodad_file_ids.data(), f.getBuffer() + payload_offset, chunk_size);
    }

    chunk_offset = payload_offset + chunk_size;
  }

  auto const find_root_chunk = [&root_chunks](std::uint32_t tag) -> RootChunk const*
  {
    auto const it = std::find_if(root_chunks.begin(), root_chunks.end(),
      [tag](RootChunk const& chunk) { return chunk.tag == tag; });
    return it == root_chunks.end() ? nullptr : &*it;
  };

  uint32_t fourcc;
  uint32_t size;

  float ff[3];

  char const* ddnames = nullptr;
  char const* groupnames = nullptr;

  // - MVER ----------------------------------------------

  uint32_t version;

  f.read (&fourcc, 4);
  f.seekRelative (4);
  f.read (&version, 4);

  assert (fourcc == 'MVER' && version == 17);

  // - MOHD ----------------------------------------------

  f.read (&fourcc, 4);
  f.seekRelative (4);

  assert (fourcc == 'MOHD');

  CArgb ambient_color;
  unsigned int nTextures, nGroups, nP, nLights, nModels, nDoodads, nDoodadSets;
  // header
  f.read (&nTextures, 4);
  f.read (&nGroups, 4);
  f.read (&nP, 4);
  f.read (&nLights, 4);
  f.read (&nModels, 4);
  f.read (&nDoodads, 4);
  f.read (&nDoodadSets, 4);
  f.read (&ambient_color, 4);
  f.read (&WmoId, 4);
  f.read (ff, 12);
  extents[0] = ::glm::vec3 (ff[0], ff[1], ff[2]);
  f.read (ff, 12);
  extents[1] = ::glm::vec3 (ff[0], ff[1], ff[2]);
  f.read(&flags, 2);

  f.seekRelative (2);

  ambient_light_color.x = static_cast<float>(ambient_color.r) / 255.f;
  ambient_light_color.y = static_cast<float>(ambient_color.g) / 255.f;
  ambient_light_color.z = static_cast<float>(ambient_color.b) / 255.f;
  ambient_light_color.w = static_cast<float>(ambient_color.a) / 255.f;
  ambient_volumes.clear();
  retail_lights.clear();
  if (retail)
  {
    if (auto const* chunk = find_root_chunk('MNLD'))
      retail_lights = Noggit::Format::readWmoLights(
          {reinterpret_cast<char const*>(f.getBuffer() + chunk->payload_offset), chunk->size});
    std::map<std::uint32_t, glm::vec3> cookies;
    for (auto& light : retail_lights)
    {
      if (!light.cookieId) continue;
      auto [it, first] = cookies.try_emplace(light.cookieId, 1.f);
      if (first)
      {
        try
        {
          BlizzardArchive::ClientFile mask(BlizzardArchive::Listfile::FileKey(light.cookieId), source);
          if (!mask.isEof())
            it->second = Noggit::Format::wmoCookieProfile({mask.getBuffer(), mask.getSize()});
        }
        catch (std::exception const& error)
        {
          LogDebug << "WMO light cookie " << light.cookieId << ": " << error.what() << std::endl;
        }
      }
      light.cookie = it->second;
    }
    if (auto const* chunk = find_root_chunk('MAVG'))
      ambient_volumes = Noggit::Format::read_wmo_ambient_volumes(
          {reinterpret_cast<std::uint8_t const*>(f.getBuffer() + chunk->payload_offset), chunk->size});
    if (ambient_volumes.empty())
      if (auto const* chunk = find_root_chunk('MAVD'))
      {
        ambient_volumes = Noggit::Format::read_wmo_ambient_volumes(
            {reinterpret_cast<std::uint8_t const*>(f.getBuffer() + chunk->payload_offset), chunk->size});
        if (!ambient_volumes.empty()) ambient_volumes.resize(1);
      }
  }

  // Modern WMOs store FileDataIDs directly in MOMT and omit MOTX.
  f.read (&fourcc, 4);
  f.read (&size, 4);

  bool const uses_file_data_ids = fourcc == 'MOMT';
  _uses_file_data_ids = uses_file_data_ids;
  std::vector<char> texbuf;

  if (!uses_file_data_ids)
  {
    if (fourcc != 'MOTX' || size > f.getSize() - f.getPos())
      throw std::runtime_error("Invalid WMO texture-name chunk in \"" + _file_key.stringRepr() + "\".");

    texbuf.resize(size);
    f.read(texbuf.data(), texbuf.size());

    f.read(&fourcc, 4);
    f.read(&size, 4);
  }

  if (fourcc != 'MOMT' || size > f.getSize() - f.getPos() || size % sizeof(WMOMaterial) != 0)
    throw std::runtime_error("Invalid WMO material chunk in \"" + _file_key.stringRepr() + "\".");

  std::size_t const num_materials (size / 0x40);
  materials.resize (num_materials);
  material_textures.resize(num_materials);
  material_missing_textures.assign(num_materials, 0);

  // note: used to map to size_t, but our other values don't support that.
  //std::map<std::uint32_t, std::size_t> texture_offset_to_inmem_index;
  std::map<std::uint32_t, std::uint32_t> texture_offset_to_inmem_index;

  auto* client_data = Noggit::Application::NoggitApplication::instance()->clientData();

  auto load_texture
    ( [&] (std::uint32_t texture_ref)
      {
        BlizzardArchive::Listfile::FileKey texture("textures/shanecube.blp");
        if (uses_file_data_ids)
        {
          if (texture_ref != 0)
          {
            auto const resolved = client_data->listfile()->getPath(texture_ref);
            texture = BlizzardArchive::Listfile::FileKey(
                resolved.empty() ? "unknown/" + std::to_string(texture_ref) + ".blp" : resolved,
                texture_ref);

            if (resolved.empty())
              LogError << "Unresolved WMO texture FileDataID " << texture_ref
                       << " in \"" << _file_key.stringRepr()
                       << "\"; loading directly by ID." << std::endl;
          }
        }
        else if (texture_ref < texbuf.size() && texbuf[texture_ref])
        {
          texture = BlizzardArchive::Listfile::FileKey(&texbuf[texture_ref]);
        }

        auto const mapping
          (texture_offset_to_inmem_index.emplace(texture_ref, static_cast<std::uint32_t>(textures.size())));

        if (mapping.second)
        {
          textures.emplace_back(texture, _context);
        }
        return mapping.first->second;
      }
    );

  for (size_t i(0); i < num_materials; ++i)
  {
    f.read(&materials[i], sizeof(WMOMaterial));

    uint32_t shader = materials[i].shader;
    // Retail shader 23 repurposes color/runtime fields as FileDataIDs. Capture
    // them before the legacy texture1/texture2 runtime aliases overwrite them.
    auto const& m = materials[i];
    std::array<std::uint32_t, 9> const refs{m.texture_offset_1, m.texture_offset_2,
        m.texture_offset_3, m.color_2, m.flag_2, m.runtime_data[0], m.runtime_data[1], m.texture1, m.texture2};
    auto const count = Noggit::Format::wmo_texture_count(shader, retail && uses_file_data_ids);
    if (retail && uses_file_data_ids)
      material_missing_textures[i] = Noggit::Format::wmo_missing_texture_mask(refs, count);
    for (unsigned slot = 0; slot < count; ++slot)
      material_textures[i][slot] = load_texture(refs[slot]);
    materials[i].texture1 = material_textures[i][0];
    if (count > 1) materials[i].texture2 = material_textures[i][1];
    else material_textures[i][1] = materials[i].texture1;
  }

  if (uses_file_data_ids)
  {
    auto const require_chunk = [&](std::uint32_t tag, char const* name) -> RootChunk const&
    {
      auto const* chunk = find_root_chunk(tag);
      if (!chunk)
        throw std::runtime_error("Modern WMO is missing " + std::string(name)
          + " in \"" + _file_key.stringRepr() + "\".");
      return *chunk;
    };

    auto const& mogn = require_chunk('MOGN', "MOGN");
    groupnames = reinterpret_cast<char const*>(f.getBuffer() + mogn.payload_offset);

    auto const& mogi = require_chunk('MOGI', "MOGI");
    if (mogi.size < static_cast<std::size_t>(nGroups) * 0x20)
      throw std::runtime_error("Truncated modern WMO MOGI in \"" + _file_key.stringRepr() + "\".");
    f.seek(mogi.payload_offset);
    groups.reserve(nGroups);
    for (unsigned int i = 0; i < nGroups; ++i)
      groups.emplace_back(this, &f, i, groupnames);

    if (auto const* mosb = find_root_chunk('MOSB'); mosb && mosb->size > 4)
    {
      auto const* skybox_name = reinterpret_cast<char const*>(f.getBuffer() + mosb->payload_offset);
      auto const max_length = static_cast<std::size_t>(mosb->size);
      auto const* terminator = static_cast<char const*>(std::memchr(skybox_name, '\0', max_length));
      if (terminator)
      {
        auto path = BlizzardArchive::ClientData::normalizeFilenameInternal(
          std::string(skybox_name, terminator));
        auto const extension = path.rfind(".mdx");
        if (extension != std::string::npos)
          path.replace(extension, 4, ".m2");
        if (!path.empty() && client_data->exists(path))
          skybox = scoped_model_reference(path, _context);
      }
    }

    auto const& molt = require_chunk('MOLT', "MOLT");
    if (molt.size < static_cast<std::size_t>(nLights) * 0x30)
      throw std::runtime_error("Truncated modern WMO MOLT in \"" + _file_key.stringRepr() + "\".");
    f.seek(molt.payload_offset);
    lights.reserve(nLights);
    for (size_t i = 0; i < nLights; ++i)
    {
      WMOLight light;
      light.init(&f);
      lights.push_back(light);
    }

    auto const& mods = require_chunk('MODS', "MODS");
    if (mods.size < static_cast<std::size_t>(nDoodadSets) * 0x20)
      throw std::runtime_error("Truncated modern WMO MODS in \"" + _file_key.stringRepr() + "\".");
    f.seek(mods.payload_offset);
    doodadsets.reserve(nDoodadSets);
    for (size_t i = 0; i < nDoodadSets; ++i)
    {
      WMODoodadSet doodad_set;
      f.read(&doodad_set, 0x20);
      doodadsets.push_back(doodad_set);
    }

    auto const& modd = require_chunk('MODD', "MODD");
    if (modd.size % 0x28 != 0 || (modd.size && modern_doodad_file_ids.empty()))
      throw std::runtime_error("Invalid modern WMO MODD/MODI in \"" + _file_key.stringRepr() + "\".");
    f.seek(modd.payload_offset);
    modelis.reserve(modd.size / 0x28);
    for (size_t i = 0; i < modd.size / 0x28; ++i)
    {
      auto const after_entry = f.getPos() + 0x28;
      std::uint32_t header;
      f.read(&header, sizeof(header));
      auto const name_offset = header & 0x00ffffffu;
      auto const file_data_id = name_offset < modern_doodad_file_ids.size()
        ? modern_doodad_file_ids[name_offset]
        : 0;
      auto const path = client_data->listfile()->getPath(file_data_id);
      BlizzardArchive::Listfile::FileKey doodad_key(
        path.empty() ? "unknown/" + std::to_string(file_data_id) + ".m2" : path,
        file_data_id);
      modelis.emplace_back(doodad_key, &f, _context,
          Noggit::Format::usesWmoDoodadLight(static_cast<std::uint8_t>(header >> 24)));
      model_nearest_light_vector.emplace_back();
      f.seek(after_entry);
    }

    auto const& mfog = require_chunk('MFOG', "MFOG");
    if (mfog.size % 0x30 != 0)
      throw std::runtime_error("Invalid modern WMO MFOG in \"" + _file_key.stringRepr() + "\".");
    f.seek(mfog.payload_offset);
    fogs.reserve(mfog.size / 0x30);
    for (size_t i = 0; i < mfog.size / 0x30; ++i)
    {
      WMOFog fog;
      fog.init(&f);
      fogs.push_back(std::move(fog));
    }

    Log << "[ModernWMO] Resolved root \"" << _file_key.stringRepr()
        << "\": material textures=" << textures.size()
        << ", doodad instances=" << modelis.size()
        << ", MODI entries=" << modern_doodad_file_ids.size() << std::endl;

    for (auto& group : groups)
      group.load();

    complete_loading();
    return;
  }

  // - MOGN ----------------------------------------------

  f.read (&fourcc, 4);
  f.read (&size, 4);

  assert (fourcc == 'MOGN');

  groupnames = reinterpret_cast<char const*> (f.getPointer ());

  f.seekRelative (size);

  // - MOGI ----------------------------------------------

  f.read (&fourcc, 4);
  f.read (&size, 4);

  assert (fourcc == 'MOGI');

  groups.reserve(nGroups);
  for (unsigned int i (0); i < nGroups; ++i) {
    groups.emplace_back (this, &f, i, groupnames);
  }

  // - MOSB ----------------------------------------------

  f.read (&fourcc, 4);
  f.read (&size, 4);

  assert (fourcc == 'MOSB');

  if (size > 4)
  {
    std::string path = BlizzardArchive::ClientData::normalizeFilenameInternal(std::string (reinterpret_cast<char const*>(f.getPointer ())));
    auto from = std::string("mdx");
    auto to = std::string("m2");
    size_t start_pos = 0;
    while ((start_pos = path.find(from, start_pos)) != std::string::npos) {
        path.replace(start_pos, from.length(), to);
        start_pos += to.length(); // Handles case where 'to' is a substring of 'from'
    }

    if (path.length())
    {
      if (Noggit::Application::NoggitApplication::instance()->clientData()->exists(path))
      {
        skybox = scoped_model_reference(path, _context);
      }
    }
  }

  f.seekRelative (size);

  // - MOPV ----------------------------------------------

  f.read (&fourcc, 4);
  f.read(&size, 4);

  assert (fourcc == 'MOPV');

  f.seekRelative (size);

  /*
  std::vector<glm::vec3> portal_vertices;

  for (size_t i (0); i < size / 12; ++i) {
    f.read (ff, 12);
    portal_vertices.push_back(glm::vec3(ff[0], ff[2], -ff[1]));
  }

   */

  // - MOPT ----------------------------------------------

  f.read (&fourcc, 4);
  f.read (&size, 4);

  assert (fourcc == 'MOPT');

  f.seekRelative (size);

  // - MOPR ----------------------------------------------

  f.read (&fourcc, 4);
  f.read (&size, 4);

  assert(fourcc == 'MOPR');

  f.seekRelative (size);

  // - MOVV ----------------------------------------------

  f.read (&fourcc, 4);
  f.read (&size, 4);

  assert (fourcc == 'MOVV');

  f.seekRelative (size);

  // - MOVB ----------------------------------------------

  f.read (&fourcc, 4);
  f.read (&size, 4);

  assert (fourcc == 'MOVB');

  f.seekRelative (size);

  // - MOLT ----------------------------------------------

  f.read (&fourcc, 4);
  f.seekRelative (4);

  assert (fourcc == 'MOLT');

  lights.reserve(nLights);
  for (size_t i (0); i < nLights; ++i) {
    WMOLight l;
    l.init (&f);
    lights.push_back (l);
  }

  // - MODS ----------------------------------------------

  f.read (&fourcc, 4);
  f.seekRelative (4);

  assert (fourcc == 'MODS');

  doodadsets.reserve(nDoodadSets);
  for (size_t i (0); i < nDoodadSets; ++i) {
    WMODoodadSet dds;
    f.read (&dds, 32);
    doodadsets.push_back (dds);
  }

  // Modern WMOs omit MODN and store a FileDataID in each MODD entry.
  f.read (&fourcc, 4);
  f.read (&size, 4);

  bool const doodads_use_file_data_ids = fourcc == 'MODD';
  if (!doodads_use_file_data_ids)
  {
    if (fourcc != 'MODN' || size > f.getSize() - f.getPos())
      throw std::runtime_error("Invalid WMO doodad-name chunk in \"" + _file_key.stringRepr() + "\".");

    if (size)
      ddnames = reinterpret_cast<char const*> (f.getPointer ());
    f.seekRelative (size);

    f.read(&fourcc, 4);
    f.read(&size, 4);
  }

  if (fourcc != 'MODD' || size > f.getSize() - f.getPos() || size % 0x28 != 0)
    throw std::runtime_error("Invalid WMO doodad chunk in \"" + _file_key.stringRepr() + "\".");

  if (doodads_use_file_data_ids && size && modern_doodad_file_ids.empty())
    throw std::runtime_error("Modern WMO is missing its MODI table in \"" + _file_key.stringRepr() + "\".");

  modelis.reserve(size / 0x28);
  for (size_t i (0); i < size / 0x28; ++i)
  {
    struct
    {
      uint32_t name_offset : 24;
      uint32_t flag_AcceptProjTex : 1;
      uint32_t flag_0x2 : 1;
      uint32_t flag_0x4 : 1;
      uint32_t flag_0x8 : 1;
      uint32_t flags_unused : 4;
    } x;

    size_t after_entry (f.getPos() + 0x28);
    f.read (&x, sizeof (x));

    BlizzardArchive::Listfile::FileKey doodad_key;
    if (doodads_use_file_data_ids)
    {
      auto const file_data_id = x.name_offset < modern_doodad_file_ids.size()
        ? modern_doodad_file_ids[x.name_offset]
        : 0;
      auto const path = client_data->listfile()->getPath(file_data_id);
      doodad_key = BlizzardArchive::Listfile::FileKey(
        path.empty() ? "unknown/" + std::to_string(file_data_id) + ".m2" : path,
        file_data_id);
    }
    else
    {
      if (!ddnames)
        throw std::runtime_error("Missing WMO doodad names in \"" + _file_key.stringRepr() + "\".");
      doodad_key = BlizzardArchive::Listfile::FileKey(ddnames + x.name_offset);
    }

    modelis.emplace_back(doodad_key, &f, _context);
    model_nearest_light_vector.emplace_back();

    f.seek (after_entry);
  }

  if (uses_file_data_ids || doodads_use_file_data_ids)
  {
    Log << "[ModernWMO] Resolved root \"" << _file_key.stringRepr()
        << "\": material textures=" << textures.size()
        << ", doodad instances=" << modelis.size()
        << ", MODI entries=" << modern_doodad_file_ids.size() << std::endl;
  }

  // - MFOG ----------------------------------------------

  f.read (&fourcc, 4);
  f.read (&size, 4);

  assert (fourcc == 'MFOG');

  int nfogs = size / 0x30;
  fogs.reserve(nfogs);

  for (size_t i (0); i < nfogs; ++i)
  {
    WMOFog fog;
    fog.init (&f);
    fogs.push_back (std::move(fog));
  }

  for (auto& group : groups)
    group.load();

  complete_loading();
}

void WMO::waitForChildrenLoaded()
{
  for (auto& tex : textures)
  {
    tex.get()->wait_until_loaded();
  }

  for (auto& doodad : modelis)
  {
    doodad.model->wait_until_loaded();
    doodad.model->waitForChildrenLoaded();
  }
}

std::vector<float> WMO::intersect (math::ray const& ray, bool do_exterior, bool do_interior, bool first_occurence) const
{
  std::vector<float> results;

  if (!finishedLoading() || loading_failed())
  {
    return results;
  }

  for (auto& group : groups)
  {
    if (!do_exterior && !group.is_indoor())
      continue;

    else if (!do_interior && group.is_indoor())
      continue;

    group.intersect (ray, &results, first_occurence);
  }

  if (!do_exterior && results.size())
  {
      // dirty way to find the furthest face and ignore back culled(invisible) faces, cleaner way would be to do a direction check on faces
      // float max = *std::max_element(std::begin(results), std::end(results));
      // results.clear();
      // results.push_back(max);

      // other way, ignore the closest intersect, works well
      if (results.size() > 1)
      {
        auto it = std::min_element(results.begin(), results.end());
        results.erase(it);
      }
  }

  return results;
}

[[nodiscard]]
bool WMO::is_hidden() const
{
  return _hidden;
}

void WMO::toggle_visibility()
{
  _hidden = !_hidden;
}

void WMO::show()
{
  _hidden = false;
}

void WMO::hide()
{
  _hidden = true;
}

[[nodiscard]]
bool WMO::is_required_when_saving() const
{
  return true;
}

[[nodiscard]]
Noggit::Rendering::WMORender* WMO::renderer()
{
  return &_renderer;
}

void WMOLight::init(BlizzardArchive::ClientFile* f)
{
  char type[4];
  f->read(&type, 4);
  f->read(&color, 4);
  f->read(&pos, 12);
  f->read(&intensity, 4);
  f->read(unk, 4 * 5);
  f->read(&r, 4);

  pos = glm::vec3(pos.x, pos.z, -pos.y);

  // rgb? bgr? hm
  float fa = ((color & 0xff000000) >> 24) / 255.0f;
  float fr = ((color & 0x00ff0000) >> 16) / 255.0f;
  float fg = ((color & 0x0000ff00) >> 8) / 255.0f;
  float fb = ((color & 0x000000ff)) / 255.0f;

  fcolor = glm::vec4(fr, fg, fb, fa);
  fcolor *= intensity;
  fcolor.w = 1.0f;

  /*
  // light logging
  gLog("Light %08x @ (%4.2f,%4.2f,%4.2f)\t %4.2f, %4.2f, %4.2f, %4.2f, %4.2f, %4.2f, %4.2f\t(%d,%d,%d,%d)\n",
  color, pos.x, pos.y, pos.z, intensity,
  unk[0], unk[1], unk[2], unk[3], unk[4], r,
  type[0], type[1], type[2], type[3]);
  */
}

void WMOLight::setup(GLint)
{
  // not used right now -_-
}

void WMOLight::setupOnce(GLint, glm::vec3, glm::vec3)
{
  //glm::vec4position(dir, 0);
  //glm::vec4position(0,1,0,0);

  //glm::vec4ambient = glm::vec4(light_color * 0.3f, 1);
  //glm::vec4diffuse = glm::vec4(light_color, 1);


  //gl.enable(light);
}



WMOGroup::WMOGroup(WMO *_wmo, BlizzardArchive::ClientFile* f, int _num, char const* names)
  : wmo(_wmo)
  , num(_num)
  , _renderer(this)
{
  // extract group info from f
  std::uint32_t flags; // not used, the flags are in the group header
  f->read(&flags, 4);
  float ff[3];
  f->read(ff, 12);
  VertexBoxMax = glm::vec3(ff[0], ff[1], ff[2]);
  f->read(ff, 12);
  VertexBoxMin = glm::vec3(ff[0], ff[1], ff[2]);
  int nameOfs;
  f->read(&nameOfs, 4);

  //! \todo  get proper name from group header and/or dbc?
  if (nameOfs > 0) {
    name = std::string(names + nameOfs);
  }
  else name = "(no name)";
}

WMOGroup::WMOGroup(WMO* owner, int index, std::uint32_t lodFile)
  : wmo(owner), num(index), _lodFile(lodFile), _renderer(this)
{
}

WMOGroup::WMOGroup(WMOGroup const& other)
  : BoundingBoxMin(other.BoundingBoxMin)
  , BoundingBoxMax(other.BoundingBoxMax)
  , VertexBoxMin(other.VertexBoxMin)
  , VertexBoxMax(other.VertexBoxMax)
  , use_outdoor_lights(other.use_outdoor_lights)
  , name(other.name)
  , wmo(other.wmo)
  , header(other.header)
  , center(other.center)
  , rad(other.rad)
  , num(other.num)
  , _lodFile(other._lodFile)
  , _drawTriangles(other._drawTriangles)
  , fog(other.fog)
  , _doodad_ref(other._doodad_ref)
  , _batches(other._batches)
  , _material_blend_alpha(other._material_blend_alpha)
  , _vertices(other._vertices)
  , _normals(other._normals)
  , _texcoords(other._texcoords)
  , _texcoords_2(other._texcoords_2)
  , _texcoords_3(other._texcoords_3)
  , _texcoords_4(other._texcoords_4)
  , _material_weights(other._material_weights)
  , _vertex_colors(other._vertex_colors)
  , _indices(other._indices)
  , _renderer(this)
{
  if (other.lq)
  {
    lq = std::make_shared<wmo_liquid>(*other.lq);
  }
}

namespace
{
  glm::vec4 colorFromInt(unsigned int col)
  {
    GLubyte r, g, b, a;
    a = (col & 0xFF000000) >> 24;
    r = (col & 0x00FF0000) >> 16;
    g = (col & 0x0000FF00) >> 8;
    b = (col & 0x000000FF);
    return glm::vec4(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
  }
}


void WMOGroup::load()
{
  auto* source = Noggit::Application::NoggitApplication::instance()->clientData();
  bool const retail = source->version() == BlizzardArchive::ClientVersion::RETAIL;
  std::string fname;
  BlizzardArchive::Listfile::FileKey group_key;
  if (!retail)
  {
    // open group file
    std::stringstream curNum;
    curNum << "_" << std::setw (3) << std::setfill ('0') << num;

    fname = wmo->file_key().filepath();
    fname.insert (fname.find (".wmo"), curNum.str ());
    group_key = BlizzardArchive::Listfile::FileKey(fname);
  }
  else
  {
    auto const group_id = _lodFile ? _lodFile : wmo->primary_group_file_id(num);
    group_key = [&]() -> BlizzardArchive::Listfile::FileKey {
      if (group_id)
        return BlizzardArchive::Listfile::FileKey(group_id);
      std::stringstream suffix;
      suffix << "_" << std::setw(3) << std::setfill('0') << num;
      if (!wmo->file_key().hasFilepath())
        throw std::runtime_error("WMO has no GFID or known group filename: " + wmo->file_key().stringRepr());
      std::string path = wmo->file_key().filepath();
      auto extension = path.rfind(".wmo");
      if (extension == std::string::npos)
        throw std::runtime_error("WMO has no GFID or group filename: " + wmo->file_key().stringRepr());
      path.insert(extension, suffix.str());
      return BlizzardArchive::Listfile::FileKey(path);
    }();
    fname = group_key.stringRepr();
  }
  BlizzardArchive::ClientFile f(group_key, source);
  if (f.isEof()) {
    if (retail)
      throw std::runtime_error("Error loading WMO group \"" + fname + "\".");
    LogError << "Error loading WMO \"" << fname << "\"." << std::endl;
    return;
  }

  if (retail)
    Noggit::Format::validateRetailWmoGroup({f.getBuffer(), f.getSize()});

  // load() also runs again for a cached group after its GPU resources were freed;
  // optional chunks must not keep streams from the previous load.
  _vertices.clear();
  _drawTriangles = 0;
  _normals.clear();
  _texcoords.clear();
  _indices.clear();
  _batches.clear();
  _doodad_ref.clear();
  _material_infos.clear();
  _texcoords_2.clear();
  _texcoords_3.clear();
  _texcoords_4.clear();
  _vertex_colors.clear();
  _material_weights.clear();
  _material_blend_alpha.clear();
  _bsp_tree_nodes.reset();
  _bsp_indices.reset();
  lq.reset();

  uint32_t fourcc;
  uint32_t size;

  // - MVER ----------------------------------------------

  f.read (&fourcc, 4);
  f.seekRelative (4);

  uint32_t version;

  f.read (&version, 4);

  assert (fourcc == 'MVER' && version == 17);

  // - MOGP ----------------------------------------------

  f.read (&fourcc, 4);
  f.seekRelative (4);

  assert (fourcc == 'MOGP');

  f.read (&header, sizeof (wmo_group_header));

  unsigned fog_index = header.fogs[0];

  // downport hack
  if (fog_index >= wmo->fogs.size())
  {
      fog_index = 0;
  }
  fog = wmo->fogs.empty() || wmo->fogs[fog_index].r2 <= 0 ? -1 : static_cast<int>(fog_index);

  BoundingBoxMin = ::glm::vec3 (header.box1[0], header.box1[2], -header.box1[1]);
  BoundingBoxMax = ::glm::vec3 (header.box2[0], header.box2[2], -header.box2[1]);

  struct GroupChunk
  {
    std::uint32_t tag;
    std::size_t payload_offset;
    std::uint32_t size;
  };

  std::vector<GroupChunk> group_chunks;
  for (std::size_t chunk_offset = f.getPos(); chunk_offset + 8 <= f.getSize();)
  {
    std::uint32_t chunk_tag = 0;
    std::uint32_t chunk_size = 0;
    std::memcpy(&chunk_tag, f.getBuffer() + chunk_offset, sizeof(chunk_tag));
    std::memcpy(&chunk_size, f.getBuffer() + chunk_offset + 4, sizeof(chunk_size));
    auto const payload_offset = chunk_offset + 8;
    if (chunk_size > f.getSize() - payload_offset)
      throw std::runtime_error("Invalid WMO group chunk size in \"" + fname + "\".");
    group_chunks.push_back({chunk_tag, payload_offset, chunk_size});
    chunk_offset = payload_offset + chunk_size;
  }

  auto const find_group_chunks = [&group_chunks](std::uint32_t tag)
  {
    std::vector<GroupChunk const*> matches;
    for (auto const& chunk : group_chunks)
      if (chunk.tag == tag)
        matches.push_back(&chunk);
    return matches;
  };

  if (Noggit::Format::isPlaneOnlyGroup(
        Noggit::Application::NoggitApplication::instance()->clientData()->version()
          == BlizzardArchive::ClientVersion::RETAIL,
        header.flags.value,
        header.transparency_batches_count + header.interior_batch_count + header.exterior_batch_count
          + header.padding_or_batch_type_d,
        {f.getBuffer() + f.getPos(), f.getSize() - f.getPos()}))
  {
    VertexBoxMin = glm::min(BoundingBoxMin, BoundingBoxMax);
    VertexBoxMax = glm::max(BoundingBoxMin, BoundingBoxMax);
    center = (VertexBoxMin + VertexBoxMax) * 0.5f;
    rad = glm::distance(center, VertexBoxMax);
    use_outdoor_lights = !header.flags.indoor;
    _renderer.initRenderBatches();
    LogDebug << "[ModernWMOGroup] Loaded plane-only group \"" << fname << "\"." << std::endl;
    return;
  }

  bool const modern_chunk_layout = wmo->uses_file_data_ids()
    || !find_group_chunks('MOBS').empty()
    || !find_group_chunks('MOPB').empty();

  if (modern_chunk_layout)
  {
    auto const require_chunk = [&](std::uint32_t tag, char const* name) -> GroupChunk const&
    {
      auto const matches = find_group_chunks(tag);
      if (matches.empty())
        throw std::runtime_error("Modern WMO group is missing " + std::string(name)
          + " in \"" + fname + "\".");
      return *matches.front();
    };

    auto const& movi = require_chunk('MOVI', "MOVI");
    if (movi.size % sizeof(std::uint16_t) != 0)
      throw std::runtime_error("Invalid modern WMO MOVI in \"" + fname + "\".");
    _indices.resize(movi.size / sizeof(std::uint16_t));
    f.seek(movi.payload_offset);
    f.read(_indices.data(), movi.size);

    auto const& movt = require_chunk('MOVT', "MOVT");
    if (movt.size % sizeof(glm::vec3) != 0)
      throw std::runtime_error("Invalid modern WMO MOVT in \"" + fname + "\".");
    auto const* vertices = reinterpret_cast<glm::vec3 const*>(f.getBuffer() + movt.payload_offset);
    _vertices.resize(movt.size / sizeof(glm::vec3));
    VertexBoxMin = glm::vec3(std::numeric_limits<float>::max());
    VertexBoxMax = glm::vec3(std::numeric_limits<float>::lowest());
    for (std::size_t i = 0; i < _vertices.size(); ++i)
    {
      _vertices[i] = glm::vec3(vertices[i].x, vertices[i].z, -vertices[i].y);
      VertexBoxMin = glm::min(VertexBoxMin, _vertices[i]);
      VertexBoxMax = glm::max(VertexBoxMax, _vertices[i]);
    }
    center = (VertexBoxMax + VertexBoxMin) * 0.5f;
    rad = glm::distance(center, VertexBoxMax);

    auto const& monr = require_chunk('MONR', "MONR");
    if (monr.size % sizeof(glm::vec3) != 0)
      throw std::runtime_error("Invalid modern WMO MONR in \"" + fname + "\".");
    _normals.resize(monr.size / sizeof(glm::vec3));
    f.seek(monr.payload_offset);
    f.read(_normals.data(), monr.size);
    for (auto& normal : _normals)
      normal = {normal.x, normal.z, -normal.y};

    auto const motv_chunks = find_group_chunks('MOTV');
    if (motv_chunks.empty())
    {
      Log << "[ModernWMOGroup] No MOTV chunk in \"" << fname
          << "\"; using zero texture coordinates for " << _vertices.size()
          << " vertices." << std::endl;
      _texcoords.assign(_vertices.size(), glm::vec2(0.f));
    }
    else
    {
      auto const primary_motv_bytes = motv_chunks.front()->size
        - (motv_chunks.front()->size % sizeof(glm::vec2));
      if (primary_motv_bytes == 0)
        throw std::runtime_error("Invalid modern WMO MOTV in \"" + fname + "\".");
      if (primary_motv_bytes != motv_chunks.front()->size)
        Log << "[ModernWMOGroup] Ignoring "
            << (motv_chunks.front()->size - primary_motv_bytes)
            << " trailing MOTV padding bytes in \"" << fname << "\"." << std::endl;
      _texcoords.resize(primary_motv_bytes / sizeof(glm::vec2));
      f.seek(motv_chunks.front()->payload_offset);
      f.read(_texcoords.data(), primary_motv_bytes);
      if (motv_chunks.size() > 1)
      {
        auto const secondary_motv_bytes = motv_chunks[1]->size
          - (motv_chunks[1]->size % sizeof(glm::vec2));
        if (secondary_motv_bytes == 0)
          throw std::runtime_error("Invalid modern WMO secondary MOTV in \"" + fname + "\".");
        if (secondary_motv_bytes != motv_chunks[1]->size)
          Log << "[ModernWMOGroup] Ignoring "
              << (motv_chunks[1]->size - secondary_motv_bytes)
              << " trailing secondary MOTV padding bytes in \"" << fname << "\"." << std::endl;
        _texcoords_2.resize(secondary_motv_bytes / sizeof(glm::vec2));
        f.seek(motv_chunks[1]->payload_offset);
        f.read(_texcoords_2.data(), secondary_motv_bytes);
      }
    }

    auto const moba_chunks = find_group_chunks('MOBA');
    if (moba_chunks.empty())
    {
      Log << "[ModernWMOGroup] No MOBA chunk in \"" << fname
          << "\"; treating the group as non-rendered geometry." << std::endl;
    }
    else
    {
      auto const& moba = *moba_chunks.front();
      if (moba.size % sizeof(wmo_batch) != 0)
        throw std::runtime_error("Invalid modern WMO MOBA in \"" + fname + "\".");
      _batches.resize(moba.size / sizeof(wmo_batch));
      f.seek(moba.payload_offset);
      f.read(_batches.data(), moba.size);
    }

    if (_lodFile && (_vertices.empty() || _normals.size() != _vertices.size()
        || motv_chunks.empty() || _texcoords.size() != _vertices.size()))
      throw std::runtime_error("Incomplete optional WMO LOD vertex streams.");
    if (_normals.size() != _vertices.size())
    {
      LogError << "[ModernWMOGroup] MONR vertex count mismatch in \"" << fname
               << "\": vertices=" << _vertices.size() << " normals=" << _normals.size()
               << ". Padding/truncating normals." << std::endl;
      _normals.resize(_vertices.size(), glm::vec3(0.f, 1.f, 0.f));
    }
    if (_texcoords.size() != _vertices.size())
    {
      LogError << "[ModernWMOGroup] MOTV vertex count mismatch in \"" << fname
               << "\": vertices=" << _vertices.size() << " texcoords=" << _texcoords.size()
               << ". Padding/truncating texture coordinates." << std::endl;
      _texcoords.resize(_vertices.size(), glm::vec2(0.f));
    }

    // Additional authored UV sets are used by Retail's four-layer materials.
    auto read_extra_uv = [&](std::size_t index, std::vector<glm::vec2>& target)
    {
      if (index >= motv_chunks.size()) { target = _texcoords; return; }
      auto const& chunk = *motv_chunks[index];
      if (chunk.size < _vertices.size() * sizeof(glm::vec2))
        throw std::runtime_error("Truncated modern WMO material UV set in \"" + fname + "\".");
      target.resize(_vertices.size());
      f.seek(chunk.payload_offset);
      f.read(target.data(), target.size() * sizeof(glm::vec2));
    };
    if (retail)
    {
      read_extra_uv(2, _texcoords_3);
      read_extra_uv(3, _texcoords_4);
      if (_texcoords_2.empty()) _texcoords_2 = _texcoords;
      else _texcoords_2.resize(_vertices.size(), glm::vec2(0.f));
      header.flags.has_two_motv = true;
    }

    auto const invalid_index = std::find_if(_indices.begin(), _indices.end(), [this](std::uint16_t index)
    {
      return index >= _vertices.size();
    });
    if (invalid_index != _indices.end())
      throw std::runtime_error("Modern WMO MOVI references a missing vertex in \"" + fname + "\".");

    auto const old_batch_count = _batches.size();
    _batches.erase(std::remove_if(_batches.begin(), _batches.end(), [this](wmo_batch const& batch)
    {
      auto const index_start = static_cast<std::size_t>(batch.index_start);
      auto const index_count = static_cast<std::size_t>(batch.index_count);
      return index_start > _indices.size()
        || index_count > _indices.size() - index_start
        || batch.vertex_start >= _vertices.size()
        || batch.vertex_end >= _vertices.size()
        || batch.vertex_end < batch.vertex_start;
    }), _batches.end());
    if (_lodFile)
    {
      if (_batches.size() != old_batch_count || _batches.empty())
        throw std::runtime_error("Invalid optional WMO LOD batches.");
      for (auto const& batch : _batches)
      {
        std::uint16_t const material = (batch.flags & 2) ? batch.unused[5] : batch.texture;
        if (batch.index_count % 3 || material >= wmo->materials.size())
          throw std::runtime_error("Invalid optional WMO LOD material or indices.");
      }
    }
    if (_batches.size() != old_batch_count)
      LogError << "[ModernWMOGroup] Dropped " << (old_batch_count - _batches.size())
               << " invalid render batches from \"" << fname << "\"." << std::endl;

    auto const modr_chunks = find_group_chunks('MODR');
    if (!_lodFile && !modr_chunks.empty())
    {
      auto const& modr = *modr_chunks.front();
      if (modr.size % sizeof(std::int16_t) != 0)
        throw std::runtime_error("Invalid modern WMO MODR in \"" + fname + "\".");
      _doodad_ref.resize(modr.size / sizeof(std::int16_t));
      f.seek(modr.payload_offset);
      f.read(_doodad_ref.data(), modr.size);
    }

    auto const mocv_chunks = find_group_chunks('MOCV');
    if (retail) _material_blend_alpha.assign(_vertices.size(), 1.f);
    if (retail && header.flags.has_vertex_color)
      // No lighting stream means no baked light and no outdoor visibility.
      _vertex_colors.assign(_vertices.size(), glm::vec4(0.f));
    if (retail)
      for (auto const* chunk : mocv_chunks)
        if (chunk->size < _vertices.size() * sizeof(CImVector))
          throw std::runtime_error("Truncated modern WMO MOCV in \"" + fname + "\".");
    // With CVERTS2 and no lighting colors, the first MOCV is already the
    // material blend stream. Its alpha must not undergo lighting fixups.
    auto const color_streams = Noggit::Format::wmo_color_streams(
        !retail || header.flags.has_vertex_color,
        !retail || header.flags.use_mocv2_for_texture_blending, mocv_chunks.size());
    if (color_streams.lighting)
    {
      f.seek(mocv_chunks.front()->payload_offset);
      load_mocv(f, mocv_chunks.front()->size, retail);
    }
    if (color_streams.blending)
    {
      auto const& blend_colors = *mocv_chunks[*color_streams.blending];
      if (blend_colors.size % sizeof(CImVector) != 0)
        throw std::runtime_error("Invalid modern WMO secondary MOCV in \"" + fname + "\".");
      auto const* colors = reinterpret_cast<CImVector const*>(f.getBuffer() + blend_colors.payload_offset);
      auto const color_count = blend_colors.size / sizeof(CImVector);
      if (!retail && _vertex_colors.empty())
        _vertex_colors.resize(color_count, glm::vec4(0.f));
      auto const count = std::min(retail ? _material_blend_alpha.size() : _vertex_colors.size(), color_count);
      for (std::size_t i = 0; i < count; ++i)
        if (retail)
          _material_blend_alpha[i] = static_cast<float>(colors[i].a) / 255.f;
        else
          _vertex_colors[i].w = static_cast<float>(colors[i].a) / 255.f;
    }

    // MOC2 stores material blend weights, independent of vertex lighting MOCV.
    if (retail) _material_weights.assign(_vertices.size(), glm::vec4(0.f));
    auto const moc2_chunks = find_group_chunks('MOC2');
    if (retail && !moc2_chunks.empty())
    {
      auto const& chunk = *moc2_chunks.front();
      if (chunk.size < _vertices.size() * sizeof(CImVector))
        throw std::runtime_error("Truncated modern WMO MOC2 in \"" + fname + "\".");
      auto const* colors = reinterpret_cast<CImVector const*>(f.getBuffer() + chunk.payload_offset);
      for (std::size_t i = 0; i < _vertices.size(); ++i)
        _material_weights[i] = glm::vec4(colors[i].r, colors[i].g, colors[i].b, colors[i].a) / 255.f;
    }

    // Transition batches inspect the decoded primary MOCV alpha. Building
    // them before loading MOCV silently disabled all indoor/outdoor blends.
    _renderer.initRenderBatches();

    auto const mliq_chunks = find_group_chunks('MLIQ');
    if (!_lodFile && !mliq_chunks.empty() && mliq_chunks.front()->size >= 0x1E)
    {
      auto const& mliq = *mliq_chunks.front();
      f.seek(mliq.payload_offset);
      WMOLiquidHeader liquid_header{};
      f.read(&liquid_header, 0x1E);

      bool valid_liquid = mliq_chunks.size() == 1 && liquid_header.A > 0 && liquid_header.B > 0;
      std::size_t vertex_count = 0;
      std::size_t tile_count = 0;
      if (valid_liquid)
      {
        auto const width = static_cast<std::size_t>(liquid_header.A);
        auto const height = static_cast<std::size_t>(liquid_header.B);
        valid_liquid = width <= 512 && height <= 512
          && liquid_header.X == liquid_header.A + 1 && liquid_header.Y == liquid_header.B + 1
          && width <= (std::numeric_limits<std::size_t>::max() / height);
        if (valid_liquid)
        {
          tile_count = width * height;
          vertex_count = (width + 1) * (height + 1);
          auto const required_size = std::size_t{0x1E}
            + vertex_count * sizeof(WmoLiquidVertex)
            + tile_count * sizeof(SMOLTile);
          // Liquid rendering uses uint16 indices and emits four vertices per visible tile.
          valid_liquid = tile_count <= (std::numeric_limits<std::uint16_t>::max() / 4)
            && required_size <= mliq.size;
        }
      }

      if (valid_liquid)
      {
        lq = std::make_shared<wmo_liquid>(&f, liquid_header, header.group_liquid,
          static_cast<bool>(wmo->flags.use_liquid_type_dbc_id),
          static_cast<bool>(header.flags.ocean));
      }
      else
      {
        LogError << "[ModernWMOGroup] Skipping invalid MLIQ in \"" << fname
                 << "\": size=" << mliq.size << " dimensions=" << liquid_header.A
                 << "x" << liquid_header.B << "." << std::endl;
      }
    }

    Log << "[ModernWMOGroup] Loaded \"" << fname << "\": vertices="
        << _vertices.size() << ", indices=" << _indices.size()
        << ", batches=" << _batches.size() << ", chunks=" << group_chunks.size()
        << std::endl;
  }
  else
  {

  // - MOPY ----------------------------------------------

  f.read (&fourcc, 4);
  f.read (&size, 4);

  assert (fourcc == 'MOPY');
  f.seekRelative (size);

  // - MOVI ----------------------------------------------

  f.read (&fourcc, 4);
  f.read (&size, 4);

  assert (fourcc == 'MOVI');

  _indices.resize (size / sizeof (uint16_t));

  f.read (_indices.data (), size);

  // - MOVT ----------------------------------------------

  f.read (&fourcc, 4);
  f.read (&size, 4);

  assert (fourcc == 'MOVT');

  // let's hope it's padded to 12 bytes, not 16...
  ::glm::vec3 const* vertices = reinterpret_cast< ::glm::vec3 const*>(f.getPointer ());

  VertexBoxMin = ::glm::vec3 (std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
  VertexBoxMax = ::glm::vec3 (std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest());

  rad = 0;

  _vertices.resize(size / sizeof (::glm::vec3));

  for (size_t i = 0; i < _vertices.size(); ++i)
  {
    _vertices[i] = glm::vec3(vertices[i].x, vertices[i].z, -vertices[i].y);

    ::glm::vec3& v = _vertices[i];

    if (v.x < VertexBoxMin.x) VertexBoxMin.x = v.x;
    if (v.y < VertexBoxMin.y) VertexBoxMin.y = v.y;
    if (v.z < VertexBoxMin.z) VertexBoxMin.z = v.z;
    if (v.x > VertexBoxMax.x) VertexBoxMax.x = v.x;
    if (v.y > VertexBoxMax.y) VertexBoxMax.y = v.y;
    if (v.z > VertexBoxMax.z) VertexBoxMax.z = v.z;
  }

  center = (VertexBoxMax + VertexBoxMin) * 0.5f;
  rad = glm::distance(center, VertexBoxMax);

  f.seekRelative (size);

  // - MONR ----------------------------------------------

  f.read (&fourcc, 4);
  f.read (&size, 4);

  assert (fourcc == 'MONR');

  _normals.resize (size / sizeof (::glm::vec3));

  f.read (_normals.data(), size);

  for (auto& n : _normals)
  {
    n = {n.x, n.z, -n.y};
  }

  // - MOTV ----------------------------------------------

  f.read (&fourcc, 4);
  f.read (&size, 4);

  assert (fourcc == 'MOTV');

  _texcoords.resize (size / sizeof (glm::vec2));

  f.read (_texcoords.data (), size);

  // - MOBA ----------------------------------------------

  f.read (&fourcc, 4);
  f.read (&size, 4);

  assert (fourcc == 'MOBA');

  _batches.resize (size / sizeof (wmo_batch));
  f.read (_batches.data (), size);

  _renderer.initRenderBatches();

  // - MOLR ----------------------------------------------
  if (header.flags.has_light)
  {
    f.read (&fourcc, 4);
    f.read (&size, 4);

    if (fourcc != 'MOLR')
    {
      LogError << "Broken header in WMO \"" << fname << "\". Trying to continue reading." << std::endl;
      f.seek (f.getPos() - 8);
    }
    else
    {
      f.seekRelative (size);
    }

  }
  // - MODR ----------------------------------------------
  if (header.flags.has_doodads)
  {
    f.read (&fourcc, 4);
    f.read (&size, 4);

    if (fourcc != 'MODR')
    {
      LogError << "Broken header in WMO \"" << fname << "\". Trying to continue reading." << std::endl;
      f.seek (f.getPos() - 8);
    }
    else
    {
      _doodad_ref.resize (size / sizeof (int16_t));
      f.read (_doodad_ref.data (), size);
    }

  }
  // - MOBN ----------------------------------------------
  if (header.flags.has_bsp_tree)
  {
    f.read (&fourcc, 4);
    f.read (&size, 4);

    if (fourcc != 'MOBN')
    {
      LogError << "Broken header in WMO \"" << fname << "\". Trying to continue reading." << std::endl;
      f.seek (f.getPos() - 8);
    }
    else
    {
      f.seekRelative(size);
    }

  }
  // - MOBR ----------------------------------------------
  if (header.flags.has_bsp_tree)
  {
    f.read (&fourcc, 4);
    f.read (&size, 4);

    if (fourcc != 'MOBR')
    {
      LogError << "Broken header in WMO \"" << fname << "\". Trying to continue reading." << std::endl;
      f.seek (f.getPos() - 8);
    }
    else
    {
      f.seekRelative (size);
      // std::vector<uint16_t> bsp_indices;
      // bsp_indices.resize(size / sizeof(uint16_t));
      // f.read(bsp_indices.data(), size);
      // _bsp_indices = bsp_indices;
    }
  }
  
  if (header.flags.flag_0x400)
  {
    // - MPBV ----------------------------------------------
    f.read (&fourcc, 4);
    f.read (&size, 4);

    if (fourcc != 'MPBV')
    {
      LogError << "Broken header in WMO \"" << fname << "\". Trying to continue reading." << std::endl;
      f.seek (f.getPos() - 8);
    }
    else
    {
      f.seekRelative (size);
    }

    // - MPBP ----------------------------------------------
    f.read (&fourcc, 4);
    f.read (&size, 4);

    if (fourcc != 'MPBP')
    {
      LogError << "Broken header in WMO \"" << fname << "\". Trying to continue reading." << std::endl;
      f.seek (f.getPos() - 8);
    }
    else
    {
      f.seekRelative (size);
    }

    // - MPBI ----------------------------------------------
    f.read (&fourcc, 4);
    f.read (&size, 4);

    if (fourcc != 'MPBI')
    {
      LogError << "Broken header in WMO \"" << fname << "\". Trying to continue reading." << std::endl;
      f.seek (f.getPos() - 8);
    }
    else
    {
      f.seekRelative (size);
    }

    // - MPBG ----------------------------------------------
    f.read (&fourcc, 4);
    f.read (&size, 4);

    if (fourcc != 'MPBG')
    {
      LogError << "Broken header in WMO \"" << fname << "\". Trying to continue reading." << std::endl;
      f.seek (f.getPos() - 8);
    }
    else
    {

      f.seekRelative (size);
    }
  }
  // - MOCV ----------------------------------------------
  if (header.flags.has_vertex_color)
  {
    f.read (&fourcc, 4);
    f.read (&size, 4);

    if (fourcc != 'MOCV')
    {
      LogError << "Broken header in WMO \"" << fname << "\". Trying to continue reading." << std::endl;
      f.seek (f.getPos() - 8);
    }
    else
    {
      load_mocv(f, size, retail);
    }

  }
  // - MLIQ ----------------------------------------------
  if (header.flags.has_water)
  {
    f.read (&fourcc, 4);
    f.read (&size, 4);

    if (fourcc != 'MLIQ')
    {
      LogError << "Broken header in WMO \"" << fname << "\". Trying to continue reading." << std::endl;
      f.seek (f.getPos() - 8);
    }
    else
    {
      WMOLiquidHeader hlq;
      f.read(&hlq, 0x1E);

      lq = std::make_shared<wmo_liquid> ( &f
          , hlq
          // , wmo->materials[hlq.material_id] // some models have mat_id = -1, eg "world/wmo/dungeon/md_fishinghole/md_fishingholeice_001.wmo"
          , header.group_liquid
          , (bool)wmo->flags.use_liquid_type_dbc_id
          , (bool)header.flags.ocean
      );

      // creating the wmo liquid doesn't move the position
      f.seekRelative(size - 0x1E);
    }

  }
  if (header.flags.has_mori_morb)
  {
    // - MORI ----------------------------------------------
    f.read (&fourcc, 4);
    f.read (&size, 4);

    if (fourcc != 'MORI')
    {
      LogError << "Broken header in WMO \"" << fname << "\". Trying to continue reading." << std::endl;
      f.seek (f.getPos() - 8);
    }
    else
    {
      f.seekRelative (size);
    }

    // - MORB ----------------------------------------------
    f.read(&fourcc, 4);
    f.read(&size, 4);

    if (fourcc != 'MORB')
    {
      LogError << "Broken header in WMO \"" << fname << "\". Trying to continue reading." << std::endl;
      f.seek (f.getPos() - 8);
    }
    else
    {
      f.seekRelative (size);
    }

  }

  // - MOTV ----------------------------------------------
  if (header.flags.has_two_motv)
  {
    f.read (&fourcc, 4);
    f.read (&size, 4);

    if (fourcc != 'MOTV')
    {
      LogError << "Broken header in WMO \"" << fname << "\". Trying to continue reading." << std::endl;
      f.seek (f.getPos() - 8);
    }
    else
    {
      _texcoords_2.resize(size / sizeof(glm::vec2));
      f.read(_texcoords_2.data(), size);
    }

  }
  // - MOCV ----------------------------------------------
  if (header.flags.use_mocv2_for_texture_blending)
  {
    f.read (&fourcc, 4);
    f.read (&size, 4);

    if (fourcc != 'MOCV')
    {
      LogError << "Broken header in WMO \"" << fname << "\". Trying to continue reading." << std::endl;
      f.seek (f.getPos() - 8);
    }
    else
    {
      std::vector<CImVector> mocv_2(size / sizeof(CImVector));
      f.read(mocv_2.data(), size);

      for (int i = 0; i < mocv_2.size(); ++i)
      {
        float alpha = static_cast<float>(mocv_2[i].a) / 255.f;

        // the second mocv is used for texture blending only
        if (header.flags.has_vertex_color)
        {
          _vertex_colors[i].w = alpha;
        }
        else // no vertex coloring, only texture blending with the alpha
        {
          _vertex_colors.emplace_back(0.f, 0.f, 0.f, alpha);
        }
      }
    }

  }
  }

  for (auto const& batch : _batches) _drawTriangles += batch.index_count / 3;

  //dl_light = 0;
  // "real" lighting?
  if (header.flags.indoor && header.flags.has_vertex_color)
  {
    ::glm::vec3 dirmin(1, 1, 1);
    float lenmin;

    for (auto doodad : _doodad_ref)
    {
      if (doodad >= wmo->modelis.size())
      {
          continue;
          LogError << "The WMO file currently loaded is potentially corrupt. Non-existing doodad referenced." << std::endl;
      }

      lenmin = 999999.0f * 999999.0f;
      ModelInstance& mi = wmo->modelis[doodad];
      for (unsigned int j = 0; j < wmo->lights.size(); j++)
      {
        WMOLight& l = wmo->lights[j];
        ::glm::vec3 dir = l.pos - mi.pos;

        float ll = glm::length(dir) * glm::length(dir);
        if (ll < lenmin)
        {
          lenmin = ll;
          dirmin = dir;
        }
      }
      wmo->model_nearest_light_vector[doodad] = dirmin;
    }

    use_outdoor_lights = false;
  }
  else
  {
    use_outdoor_lights = true;
  }
}

void WMOGroup::load_mocv(BlizzardArchive::ClientFile& f, uint32_t size, bool retail)
{
  if (size % sizeof(uint32_t) != 0)
  {
    LogError << "Invalid WMO MOCV size " << size << ". Ignoring trailing bytes." << std::endl;
  }

  uint32_t const* colors = reinterpret_cast<uint32_t const*> (f.getPointer());
  _vertex_colors.resize(size / sizeof(uint32_t));

  for (size_t i(0); i < size / sizeof(uint32_t); ++i)
  {
    _vertex_colors[i] = colorFromInt(colors[i]);
  }

  if (wmo->flags.do_not_fix_vertex_color_alpha)
  {
    // The client doubles precomputed light in its shader. Our shader consumes
    // light directly: the other path folds that factor into its fixup, but
    // roots that skip RGB fixup still need it (without scaling blend alpha).
    if (retail)
      for (auto& color : _vertex_colors)
        color = glm::vec4(glm::vec3(color) * 2.f, color.w);

    int interior_batchs_start = 0;

    if (header.transparency_batches_count > 0 && header.transparency_batches_count <= _batches.size())
    {
      interior_batchs_start = _batches[header.transparency_batches_count - 1].vertex_end + 1;
    }

    for (int n = interior_batchs_start; n < _vertex_colors.size(); ++n)
    {
      _vertex_colors[n].w = (header.flags.exterior || (retail && header.flags.exterior_lit)) ? 1.f : 0.f;
    }
  }
  else
  {
    fix_vertex_color_alpha(retail);
  }

  // there's no read so this is required
  f.seekRelative(size);
}

void WMOGroup::fix_vertex_color_alpha(bool retail)
{
  int interior_batchs_start = 0;

  if (header.transparency_batches_count > 0 && header.transparency_batches_count <= _batches.size())
  {
    interior_batchs_start = _batches[header.transparency_batches_count - 1].vertex_end + 1;
  }

  glm::vec4 wmo_ambient_color;

  if (wmo->flags.use_unified_render_path)
  {
    wmo_ambient_color = {0.f, 0.f, 0.f, 0.f};
  }
  else
  {
    wmo_ambient_color = wmo->ambient_light_color;
    // w is not used, set it to 0 to avoid changing the vertex color alpha
    wmo_ambient_color.w = 0.f;
  }

  for (int i = 0; i < _vertex_colors.size(); ++i)
  {
    auto& color = _vertex_colors[i];
    float r = color.x;
    float g = color.y;
    float b = color.z;
    float a = color.w;

    // I removed the color = color/2 because it's just multiplied by 2 in the shader afterward in blizzard's code
    if (i >= interior_batchs_start)
    {
      // MOCV RGB is normalized, but the authored intensity is byte alpha / 64.
      // Keep the original path for older clients.
      float const intensity = a * (retail ? 255.f : 1.f) / 64.f;
      r += ((r * intensity) - wmo_ambient_color.x);
      g += ((g * intensity) - wmo_ambient_color.y);
      b += ((b * intensity) - wmo_ambient_color.z);
    }
    else
    {
      r -= wmo_ambient_color.x;
      g -= wmo_ambient_color.y;
      b -= wmo_ambient_color.z;

      r = (r * (1.f - a));
      g = (g * (1.f - a));
      b = (b * (1.f - a));
    }

    // Removing the client's divide-by-two and shader multiply-by-two leaves
    // a normalized upper bound of two, not a byte-domain bound of 255.
    float const maximum = retail ? 2.f : 255.f;
    color.x = std::min(maximum, std::max(0.f, r));
    color.y = std::min(maximum, std::max(0.f, g));
    color.z = std::min(maximum, std::max(0.f, b));
    color.w = 1.f; // default value used in the shader so I simplified it here,
                   // it can be overriden by the 2nd mocv chunk
  }
}

bool WMOGroup::is_visible( glm::mat4x4 const& transform
                         , math::frustum const& frustum
                         , float const& cull_distance
                         , glm::vec3 const& camera
                         , display_mode display
                         ) const
{
   // glm::vec3 pos = transform * glm::vec4(center, 0);
   // 
    // glm::vec3 pos = transform[3] * glm::vec4(center, 1.0f);
    // glm::vec3 test_pos = transform[3] + glm::vec4(center, 0);
    // glm::vec3 test_pos2 = transform[3];


    // TODO center is just the center of the group vertex box, and rad is distance from box max to center.
    // to do operation on group we need to get its true position
    // 
    // adjusted group transform mat = 
    glm::vec3 pos = transform *  glm::vec4(center, 1.0f);

  float dist = display == display_mode::in_3D
    ? glm::distance(pos, camera) - rad
    : std::abs(pos.y - camera.y) - rad;

  // Camera is within the bounding sphere, always draw
  if (dist < 0)
      return true;

  float cull = cull_distance;

  if (dist > cull_distance)
      return false;


  if (!frustum.intersects(pos + BoundingBoxMin, pos + BoundingBoxMax))
  {
    return false;
  }

  return true;
}

[[nodiscard]]
std::vector<uint16_t> const& WMOGroup::doodad_ref() const
{
  return _doodad_ref;
}

[[nodiscard]]
bool WMOGroup::has_skybox() const
{
  return header.flags.skybox;
}

[[nodiscard]]
bool WMOGroup::is_indoor() const
{
  return header.flags.indoor;
}

[[nodiscard]]
Noggit::Rendering::WMOGroupRender* WMOGroup::renderer()
{
  return &_renderer;
}

void WMOGroup::intersect (math::ray const& ray, std::vector<float>* results, bool first_occurence) const
{
  if (!ray.intersect_bounds (VertexBoxMin, VertexBoxMax))
  {
    return;
  }

  //! \todo Also allow clicking on doodads and liquids.
  for (auto&& batch : _batches)
  {
    for (int i (batch.index_start); i < batch.index_start + batch.index_count; i += 3)
    {
      // TODO : only intersect visible triangles
      // TODO : option to only check collision
      if ( auto&& distance
         = ray.intersect_triangle ( _vertices[_indices[i + 0]]
                                  , _vertices[_indices[i + 1]]
                                  , _vertices[_indices[i + 2]]
                                  )
         )
      {
        results->emplace_back (*distance);
        if (first_occurence)
          return;
      }
    }
  }
}

void WMOGroup::setupFog (bool draw_fog, std::function<void (bool)> setup_fog)
{
  if (use_outdoor_lights || fog == -1) {
    setup_fog (draw_fog);
  }
  else {
    wmo->fogs[fog].setup();
  }
}

void WMOFog::init(BlizzardArchive::ClientFile* f)
{
  f->read(this, 0x30);
  color = glm::vec4(((color1 & 0x00FF0000) >> 16) / 255.0f, ((color1 & 0x0000FF00) >> 8) / 255.0f,
    (color1 & 0x000000FF) / 255.0f, ((color1 & 0xFF000000) >> 24) / 255.0f);
  float temp;
  temp = pos.y;
  pos.y = pos.z;
  pos.z = -temp;
  fogstart = fogstart * fogend * 1.5f;
  fogend *= 1.5;
}

void WMOFog::setup()
{

}

// WMOManager::_ is defined in AsyncObjectManagers.cpp to fix static destruction order.

void WMOManager::report()
{
  std::string output = "Still in the WMO manager:\n";
  _.apply ( [&] (BlizzardArchive::Listfile::FileKey const& key, WMO const&)
            {
              output += " - " + key.stringRepr() + "\n";
            }
          );
  LogDebug << output;
}

void WMOManager::clear_hidden_wmos()
{
  _.apply ( [&] (BlizzardArchive::Listfile::FileKey const&, WMO& wmo)
            {
              wmo.show();
            }
          );
}

void WMOManager::unload_all(Noggit::NoggitRenderContext context)
{
    _.context_aware_apply(
        [&] (BlizzardArchive::Listfile::FileKey const&, WMO& wmo)
        {
            wmo.renderer()->unload();
        }
        , context
    );
}

bool wmo_triangle_material_info::isTransFace() const
{
  return flags.flag_0x01 && (flags.detail || flags.render);
}

bool wmo_triangle_material_info::isColor() const
{
  return !flags.collision;
}

bool wmo_triangle_material_info::isRenderFace() const
{
  return flags.render && !flags.detail;
}

bool wmo_triangle_material_info::isCollidable() const
{
  return flags.collision || isRenderFace();
}

bool wmo_triangle_material_info::isCollision() const
{
  return texture == 0xff;
}
