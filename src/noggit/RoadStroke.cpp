// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "RoadStroke.hpp"

#include <noggit/ActionManager.hpp>
#include <noggit/MapChunk.h>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/World.h>
#include <noggit/application/NoggitApplication.hpp>
#include <ClientData.hpp>
#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>

namespace Noggit::Road
{
  namespace
  {
    constexpr std::size_t maxVertices = 1024;
    constexpr std::size_t maxChunks = 512;

    struct ChunkEdit
    {
      TileIndex tile;
      MapChunk* chunk;
      std::vector<std::pair<int, Coverage>> texels;
      std::vector<std::pair<int, float>> vertices;
      bool reused = false;
    };

    bool valid(float value, float low, float high)
    {
      return std::isfinite(value) && value >= low && value <= high;
    }
  }

  void simplify(Branch& branch, float tolerance)
  {
    auto& vertices = branch.vertices;
    if (vertices.size() < 3 || tolerance <= 0.f)
      return;
    std::vector<bool> keep(vertices.size(), false);
    keep.front() = keep.back() = true;
    std::vector<std::pair<std::size_t, std::size_t>> pending{{0, vertices.size() - 1}};
    while (!pending.empty())
    {
      auto const [first, last] = pending.back();
      pending.pop_back();
      auto const a = horizontal(vertices[first].position), b = horizontal(vertices[last].position);
      float maxError = tolerance;
      std::size_t split = first;
      for (std::size_t i = first + 1; i < last; ++i)
      {
        auto const p = horizontal(vertices[i].position);
        float const error = glm::length(p - glm::mix(a, b, project(p, a, b)));
        if (error > maxError)
        {
          maxError = error;
          split = i;
        }
      }
      if (split != first)
      {
        keep[split] = true;
        pending.emplace_back(first, split);
        pending.emplace_back(split, last);
      }
    }
    std::size_t dest = 0;
    for (std::size_t i = 0; i < vertices.size(); ++i)
      if (keep[i])
        vertices[dest++] = vertices[i];
    vertices.resize(dest);
  }

  void Preview::clear(MapView& view)
  {
    if (chunks.empty()) return;
    if (auto* world = view.getWorld())
      for (auto const& entry : chunks)
      {
        auto const [x,z] = entry.first;
        auto* tile = world->mapIndex.getTile(TileIndex(x/16,z/16));
        if (tile && tile->finishedLoading() && !tile->loading_failed())
          if (auto* chunk = tile->getChunk(x%16,z%16))
            chunk->texture_set->setPaintPreview(nullptr);
      }
    chunks.clear();
  }

  bool available()
  {
    auto* app = Application::NoggitApplication::instance();
    return app && app->hasClientData() && app->clientData()->version() == BlizzardArchive::ClientVersion::RETAIL;
  }

  Result edit(MapView& view, Stroke const& stroke, scoped_blp_texture_reference const* surface,
              scoped_blp_texture_reference const* shoulder, bool apply, Preview* preview)
  {
    auto fail = [&](std::string error) {
      if (!apply && preview) preview->clear(view);
      Result result;
      result.error = std::move(error);
      return result;
    };
    if (apply && NOGGIT_CUR_ACTION)
      return fail("Finish the current editor action before applying the road.");
    if (!available())
      return fail("The road tool is available for Retail maps.");
    if (!surface && !stroke.grade)
      return fail("Choose a surface material or a height profile.");
    if (!valid(stroke.width, .25f, 160.f) || !valid(stroke.leftShoulder, 0.f, 80.f)
        || !valid(stroke.rightShoulder, 0.f, 80.f) || !valid(stroke.opacity, .01f, 1.f))
      return fail("The road width, shoulders, or opacity are outside the supported ranges.");

    auto const& spray = stroke.spray;
    if (!valid(stroke.cornerReach,0.f,80.f) || !valid(spray.amount,0.f,1.f)
        || !valid(spray.spread,0.f,12.f) || !valid(spray.patchSize,.5f,32.f))
      return fail("Invalid corner rounding or spray settings.");
    std::map<std::pair<int, int>, std::vector<Segment>> candidates;
    std::size_t vertexCount = 0;
    for (auto const& branch : stroke.branches)
    {
      vertexCount += branch.vertices.size();
      if (branch.vertices.size() < 2 || vertexCount > maxVertices)
        return fail("Each branch must contain at least two points. A stroke supports up to 1024 points.");
      for (auto const& vertex : branch.vertices)
        if (!valid(vertex.position.x, 0.f, TILESIZE * 64.f) || !valid(vertex.position.z, 0.f, TILESIZE * 64.f)
            || !valid(vertex.position.y, -10000.f, 10000.f)
            || !valid(vertex.rounding, -1.f, 160.f)
            || (vertex.width != 0.f && !valid(vertex.width, .25f, 160.f)))
          return fail("A road point or its width is outside the supported ranges.");
    }
    for (std::size_t branch = 0; branch < stroke.branches.size(); ++branch)
    {
      auto const curve = rounded(stroke.branches,branch,stroke.width,stroke.cornerReach);
      for (std::size_t i = 1; i < curve.vertices.size(); ++i)
      {
        Segment segment{curve.vertices[i - 1], curve.vertices[i]};
        auto const a = horizontal(segment.start.position), b = horizontal(segment.end.position);
        if (glm::length(b - a) < .01f)
          continue;
        if (segment.start.width == 0.f) segment.start.width = stroke.width;
        if (segment.end.width == 0.f) segment.end.width = stroke.width;
        float const pad = .5f * std::max(segment.start.width, segment.end.width)
                        + std::max({stroke.leftShoulder, stroke.rightShoulder, TEXDETAILSIZE})
                        + 1.55f * spray.spread * spray.amount;
        int const startX = static_cast<int>(std::floor((std::min(a.x, b.x) - pad) / CHUNKSIZE));
        int const startZ = static_cast<int>(std::floor((std::min(a.y, b.y) - pad) / CHUNKSIZE));
        int const endX = static_cast<int>(std::floor((std::max(a.x, b.x) + pad) / CHUNKSIZE));
        int const endZ = static_cast<int>(std::floor((std::max(a.y, b.y) + pad) / CHUNKSIZE));
        // Reject chunks whose centre cannot reach the padded segment.
        for (int z = startZ; z <= endZ; ++z)
          for (int x = startX; x <= endX; ++x)
          {
            glm::vec2 centre((x + .5f) * CHUNKSIZE, (z + .5f) * CHUNKSIZE);
            if (glm::distance(centre, glm::mix(a, b, project(centre, a, b))) > pad + CHUNKSIZE * .708f)
              continue;
            candidates[{x, z}].push_back(segment);
            if (candidates.size() > maxChunks)
              return fail("The road covers too many chunks. Apply it in smaller sections.");
          }
      }
    }
    if (candidates.empty())
      return fail("Draw a line containing at least two distinct terrain points.");

    auto& world = *view.getWorld();
    Result result;
    std::vector<ChunkEdit> edits;
    std::set<TileIndex> touched, conflicts;
    bool const separateShoulder = surface && shoulder && *surface != *shoulder
                                  && (stroke.leftShoulder > 0.f || stroke.rightShoulder > 0.f);
    for (auto* material : {surface, separateShoulder ? shoulder : nullptr})
    {
      if (!material) continue;
      if (apply && !preview) material->get()->wait_until_loaded();
      if (material->get()->loading_failed())
        return fail("A road material could not be loaded.");
      if (preview && !material->get()->finishedLoading())
      {
        result.pending = true;
        result.error = "Loading road textures. Please wait.";
        return result;
      }
    }
    Preview next;
    std::map<TileIndex, TextureSet::MaterialSettings> tileSettings;
    for (auto const& [coordinate, segments] : candidates)
    {
      auto const [cx, cz] = coordinate;
      if (cx < 0 || cz < 0 || cx >= 1024 || cz >= 1024)
        return fail("The footprint would extend outside the map.");
      TileIndex const index(cx / 16, cz / 16);
      auto* tile = world.mapIndex.getTile(index);
      if (!tile || !tile->finishedLoading() || tile->loading_failed())
        return fail("Load tile [" + std::to_string(index.x) + ',' + std::to_string(index.z) + "] before editing the road.");
      auto* chunk = tile->getChunk(cx % 16, cz % 16);
      if (!chunk)
        return fail("A chunk under the road is unavailable.");
      ChunkEdit item{index, chunk, {}, {}};
      if (surface)
      {
        auto const holes = chunk->getHighResHoleMask();
        auto& textures = *chunk->texture_set;
        int const surfaceLayer = textures.texture_id(*surface);
        int const shoulderLayer = separateShoulder ? textures.texture_id(*shoulder) : 0;
        auto settings = [&]() -> TextureSet::MaterialSettings const& {
          auto [it, inserted] = tileSettings.try_emplace(index);
          if (inserted) it->second = tile->textureMaterialSettings();
          return it->second;
        };
        if (preview && !apply)
        {
          auto materialKey = [&](scoped_blp_texture_reference const& texture, int layer,
                                 std::optional<texture_heightmapping_data> parameters) {
            auto const& key = texture->file_key();
            if (layer >= 0)
              parameters = textures.effectiveHeightMappingData(layer);
            else if (key.hasFileDataID())
            {
              auto const& table = settings();
              if (auto it = table.find(key.fileDataID()); it != table.end())
                parameters = it->second;
              else if (!parameters && key.hasFilepath())
                parameters = tile->GetTextureHeightMappingData(key.filepath());
            }
            Preview::Material identity{key.stringRepr(), {}};
            if (parameters)
              identity.settings = std::make_tuple(parameters->uvScale, parameters->heightScale, parameters->heightOffset);
            return identity;
          };
          Preview::Chunk state{
            {stroke.leftShoulder, stroke.rightShoulder, stroke.opacity, spray, holes, chunk->detailDoodadStamp(), segments},
            materialKey(*surface, surfaceLayer, stroke.surfaceSettings),
            separateShoulder ? materialKey(*shoulder, shoulderLayer, stroke.shoulderSettings) : Preview::Material{}
          };
          auto const old = preview->chunks.find(coordinate);
          item.reused = old != preview->chunks.end() && textures.renderLayers() != &textures && old->second == state;
          next.chunks.emplace(coordinate, std::move(state));
        }
        for (int z = 0; !item.reused && z < 64; ++z)
          for (int x = 0; x < 64; ++x)
          {
            if ((holes >> ((z / 8) * 8 + x / 8)) & 1)
              continue;
            auto mask = coverage({chunk->xbase + (x + .5f) * TEXDETAILSIZE,
                                  chunk->zbase + (z + .5f) * TEXDETAILSIZE}, segments, stroke.leftShoulder, stroke.rightShoulder, spray);
            if (mask.footprint > 0.f)
              item.texels.emplace_back(z * 64 + x, mask);
          }
        if (item.reused || !item.texels.empty())
        {
          auto const needed = static_cast<std::size_t>(surfaceLayer < 0) + (shoulderLayer < 0);
          auto const limit = textures.paintLayerLimit();
          if ((needed && textures.num() + needed > limit) ||
              surfaceLayer >= static_cast<int>(limit) || shoulderLayer >= static_cast<int>(limit))
            return fail("Tile [" + std::to_string(index.x) + ',' + std::to_string(index.z)
                      + "] has no visible slot for the road material. Compact or swap layers in Texture Picker.");
          auto differs = [&](scoped_blp_texture_reference const& texture, int layer,
                             std::optional<texture_heightmapping_data> const& setting) {
            if (!setting)
              return false;
            if (layer >= 0)
              return textures.effectiveHeightMappingData(layer).uvScale != setting->uvScale;
            auto const& key = texture->file_key();
            if (!key.hasFileDataID())
              return false;
            auto const& table = settings();
            auto const material = table.find(key.fileDataID());
            return material != table.end() && material->second.uvScale != setting->uvScale;
          };
          if (differs(*surface, surfaceLayer, stroke.surfaceSettings)
              || (separateShoulder && differs(*shoulder, shoulderLayer, stroke.shoulderSettings)))
            conflicts.insert(index);
          if (textures.num() + needed == 1 && !needed)
            item.texels.clear();
          else if (needed)
            settings(); // One snapshot per tile for all new layers in this edit.
        }
        if (!item.reused && item.texels.empty())
          next.chunks.erase(coordinate);
      }
      if (stroke.grade)
      {
        auto const* vertices = chunk->getHeightmap();
        for (int i = 0; i < mapbufsize; ++i)
        {
          auto const& vertex = vertices[i];
          auto const mask = coverage(horizontal(vertex), segments, stroke.leftShoulder, stroke.rightShoulder);
          if (mask.grade <= 0.f)
            continue;
          float const next = std::lerp(vertex.y, mask.height, mask.grade * stroke.opacity);
          float const delta = next - vertex.y;
          if (std::abs(delta) <= 1e-4f)
            continue;
          result.maxRaise = std::max(result.maxRaise, delta);
          result.maxCut = std::max(result.maxCut, -delta);
          item.vertices.emplace_back(i, next);
        }
      }
      if (item.reused || !item.texels.empty() || !item.vertices.empty())
      {
        touched.insert(index);
        edits.push_back(std::move(item));
      }
    }
    for (auto const& index : touched)
      result.tiles.push_back({static_cast<int>(index.x), static_cast<int>(index.z)});
    for (auto const& index : conflicts)
      result.scaleConflicts.push_back({static_cast<int>(index.x), static_cast<int>(index.z)});
    result.ok = true;
    result.changedChunks = edits.size();
    if (preview && (apply || edits.empty())) preview->clear(view);
    if ((!apply && !preview) || edits.empty())
      return result;

    view.makeCurrent();
    OpenGL::context::scoped_setter const glContext(::gl, view.context());
    auto paint = [&](TextureSet& textures, ChunkEdit const& item) {
      int body = textures.texture_id(*surface);
      if (body < 0) body = textures.addTexture(*surface, stroke.surfaceSettings, &tileSettings.at(item.tile));
      int edge = body;
      if (separateShoulder)
      {
        edge = textures.texture_id(*shoulder);
        if (edge < 0) edge = textures.addTexture(*shoulder, stroke.shoulderSettings, &tileSettings.at(item.tile));
      }
      textures.create_temporary_alphamaps_if_needed();
      if (auto& alpha = textures.getTempAlphamaps())
        for (auto const& [index, mask] : item.texels)
        {
          float const weight = mask.footprint * stroke.opacity;
          float const centre = std::min(mask.surface, mask.footprint) * stroke.opacity;
          for (std::size_t i = 0; i < textures.num(); ++i)
            (*alpha)[i][index] *= 1.f - weight;
          (*alpha)[body][index] += centre * 255.f;
          (*alpha)[edge][index] += (weight - centre) * 255.f;
        }
    };
    if (!apply)
    {
      // No actions or temporary paint buffers on the real terrain. Discarding
      // the render copies queues an upload of the original layers.
      for (auto const& entry : next.chunks)
        preview->chunks.erase(entry.first);
      preview->clear(view); // Only old coordinates no longer under the road.
      preview->chunks.swap(next.chunks);
      for (auto const& item : edits)
      {
        if (item.texels.empty()) continue;
        auto& current = *item.chunk->texture_set;
        auto draft = current.makePaintPreview();
        paint(*draft,item);
        current.setPaintPreview(std::move(draft));
      }
      return result;
    }

    NOGGIT_ACTION_MGR->beginAction(&view, (surface ? eCHUNKS_TEXTURE : 0) | (stroke.grade ? eCHUNKS_TERRAIN : 0));
    std::vector<MapChunk*> graded;
    for (auto const& item : edits)
    {
      auto* chunk = item.chunk;
      if (!item.texels.empty())
      {
        NOGGIT_CUR_ACTION->registerChunkTextureChange(chunk);
        auto& textures = *chunk->texture_set;
        paint(textures,item);
        textures.markDirty();
      }
      if (!item.vertices.empty())
      {
        NOGGIT_CUR_ACTION->registerChunkTerrainChange(chunk);
        auto* vertices = chunk->getHeightmap();
        for (auto const [index, height] : item.vertices)
          vertices[index].y = height;
        chunk->registerChunkUpdate(ChunkUpdateFlags::VERTEX);
        graded.push_back(chunk);
      }
    }
    for (auto* chunk : graded)
      chunk->recalcNorms();
    NOGGIT_ACTION_MGR->endAction();
    result.changed = true;
    return result;
  }
}
