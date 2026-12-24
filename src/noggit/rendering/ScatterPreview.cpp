// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include "ScatterPreview.hpp"

#include <noggit/Model.h>
#include <noggit/ModelInstance.h>
#include <noggit/WMOInstance.h>
#include <noggit/formats/WmoPlaneGroup.hpp>
#include <noggit/TextureManager.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/rendering/DetailDoodadBlend.hpp>
#include <ClientData.hpp>
#include <QColor>
#include <QDebug>
#include <QJsonArray>
#include <QJsonObject>
#include <QOpenGLBuffer>
#include <QOpenGLContext>
#include <QOpenGLFunctions_4_1_Core>
#include <QOpenGLVertexArrayObject>
#include <QScopeGuard>
#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <set>
#include <vector>

namespace Noggit::Rendering
{
  namespace
  {
    using GL = QOpenGLFunctions_4_1_Core;
    using Key = BlizzardArchive::Listfile::FileKey;

    constexpr char vertex[] = R"GLSL(#version 410 core
      layout(location=0) in vec3 position;
      layout(location=1) in vec3 normal;
      layout(location=2) in vec2 uv0;
      layout(location=3) in vec2 uv1;
      layout(location=4) in mat4 instance;
      uniform mat4 mvp;
      out vec4 uv;
      out float light;
      void main() {
        gl_Position = mvp * instance * vec4(position,1);
        uv = vec4(uv0, uv1);
        vec3 n = mat3(instance) * normal;
        light = .65 + .35 * abs(dot(n,vec3(.36,.8,.48))) / max(.0001,length(n));
      }
    )GLSL";
    constexpr char fragment[] = R"GLSL(#version 410 core
      uniform sampler2DArray diffuse;
      uniform float layer;
      uniform bool secondUV;
      uniform bool cutout;
      uniform vec3 tint;
      in vec4 uv;
      in float light;
      out vec4 color;
      void main() {
        vec4 albedo = layer < 0. ? vec4(tint,1) : texture(diffuse, vec3(secondUV ? uv.zw : uv.xy, layer));
        if (cutout && albedo.a < .42) discard;
        color = vec4(mix(albedo.rgb * light, tint, .32), .44);
      }
    )GLSL";

    glm::vec3 vector3(QJsonValue const& value)
    {
      auto a = value.toArray();
      return {a.at(0).toDouble(), a.at(1).toDouble(), a.at(2).toDouble()};
    }
  }

  struct ScatterPreview::Mesh
  {
    struct Batch
    {
      GLuint start, count;
      bool secondUV, cutout;
      std::unique_ptr<scoped_blp_texture_reference> texture;
    };

    // Reuse SceneObject's transform calculation for exact placement parity.
    std::shared_ptr<SceneObject> sample;
    unsigned slot;
    bool building;
    std::size_t wmoTriangles = 0;
    std::vector<glm::mat4> transforms;
    std::vector<Batch> batches;
    QOpenGLBuffer vertices, indices{QOpenGLBuffer::IndexBuffer}, instances;
    QOpenGLVertexArrayObject vao;
    bool attempted = false;
    bool dirty = false;
    std::size_t count = 0;
    std::size_t capacity = 0;

    Mesh(Key const& key, NoggitRenderContext context, unsigned index, bool wmo)
      : slot(index), building(wmo)
    {
      if (building) sample = std::make_shared<WMOInstance>(key, context);
      else sample = std::make_shared<ModelInstance>(key, context);
    }

    void append(QJsonObject const& row)
    {
      sample->pos = vector3(row["position"]);
      sample->dir = vector3(row["rotation"]);
      sample->scale = float(row["scale"].toDouble());
      sample->updateTransformMatrix();
      auto const matrix = sample->transformMatrix();
      if (count == transforms.size())
      {
        transforms.push_back(matrix);
        dirty = true;
      }
      else if (transforms[count] != matrix)
      {
        transforms[count] = matrix;
        dirty = true;
      }
      ++count;
    }

    bool syncInstances()
    {
      if (!dirty) return true;
      if (!instances.bind()) return false;
      if (count > capacity)
      {
        capacity = std::max(count, capacity * 2);
        instances.allocate(int(capacity * sizeof(glm::mat4)));
      }
      instances.write(0, transforms.data(), int(count * sizeof(glm::mat4)));
      dirty = false;
      return true;
    }

    bool setupInstances(GL& f)
    {
      instances.setUsagePattern(QOpenGLBuffer::DynamicDraw);
      if (!instances.bind()) return false;
      for (unsigned i = 0; i < 4; ++i)
      {
        f.glEnableVertexAttribArray(4 + i);
        f.glVertexAttribDivisor(4 + i, 1);
        f.glVertexAttribPointer(4 + i, 4, GL_FLOAT, GL_FALSE, sizeof(glm::mat4),
                                reinterpret_cast<void*>(i * sizeof(glm::vec4)));
      }
      return true;
    }

    void uploadBuilding(GL& f)
    {
      auto const& wmo = *static_cast<WMOInstance&>(*sample).wmo.get();
      if (!wmo.finishedLoading()) return;
      attempted = true;
      if (wmo.loading_failed()) return;

      // Merge visible WMO batches into one untextured silhouette. Collision
      // triangles and decorative M2s are not part of this placement preview.
      struct Vertex { glm::vec3 position, normal; };
      std::vector<Vertex> points;
      std::vector<GLuint> triangles;
      for (auto const& group : wmo.groups)
      {
        if (!group.drawTriangles() || Format::isWmoHelperGroup(wmo.uses_file_data_ids(), group.groupFlags()))
          continue;
        if (group._vertices.empty() || group._indices.empty() || group._batches.empty()
            || points.size() + group._vertices.size() > 250000
            || triangles.size() / 3 + group.drawTriangles() > 200000) return;
        auto const base = GLuint(points.size());
        for (std::size_t i = 0; i < group._vertices.size(); ++i)
        {
          // WMOGroupRender releases CPU normals after its first upload.
          auto const normal = i < group._normals.size() ? group._normals[i] : glm::vec3(0.f, 1.f, 0.f);
          points.push_back({group._vertices[i], normal});
        }
        for (auto const& batch : group._batches)
        {
          if (batch.index_count % 3 || batch.index_start > group._indices.size()
              || batch.index_count > group._indices.size() - batch.index_start) return;
          for (std::size_t i = 0; i < batch.index_count; ++i)
          {
            auto const idx = group._indices[batch.index_start + i];
            if (idx >= group._vertices.size()) return;
            triangles.push_back(base + idx);
          }
        }
      }
      if (triangles.empty() || !vao.create() || !vertices.create()
          || !indices.create() || !instances.create()) return;
      vao.bind();
      if (!vertices.bind()) return;
      vertices.allocate(points.data(), int(points.size() * sizeof(Vertex)));
      f.glEnableVertexAttribArray(0);
      f.glEnableVertexAttribArray(1);
      f.glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), nullptr);
      f.glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                              reinterpret_cast<void*>(offsetof(Vertex, normal)));
      if (!indices.bind()) return;
      indices.allocate(triangles.data(), int(triangles.size() * sizeof(GLuint)));
      if (!setupInstances(f)) return;
      wmoTriangles = triangles.size() / 3;
      batches.push_back({0, GLuint(triangles.size()), false, false, {}});
    }

    void upload(GL& f, NoggitRenderContext context)
    {
      if (building)
      {
        uploadBuilding(f);
        return;
      }
      Model& m = *static_cast<ModelInstance&>(*sample).model.get();
      if (!m.finishedLoading()) return;
      attempted = true;
      auto const& v = m.vertexData();
      auto const& e = m.indexData();
      if (m.loading_failed() || m.skin_load_failed() || v.empty() || e.empty()) return;
      if (!vao.create() || !vertices.create() || !indices.create() || !instances.create()) return;
      vao.bind();
      vertices.bind();
      vertices.allocate(v.data(), int(v.size() * sizeof(ModelVertex)));
      auto attrib = [&](GLuint index, int size, std::size_t offset) {
        f.glEnableVertexAttribArray(index);
        f.glVertexAttribPointer(index, size, GL_FLOAT, GL_FALSE, sizeof(ModelVertex), reinterpret_cast<void*>(offset));
      };
      attrib(0, 3, offsetof(ModelVertex, position));
      attrib(1, 3, offsetof(ModelVertex, normal));
      attrib(2, 2, offsetof(ModelVertex, texcoords));
      attrib(3, 2, offsetof(ModelVertex, texcoords) + sizeof(glm::vec2));
      indices.bind();
      indices.allocate(e.data(), int(e.size() * sizeof(std::uint16_t)));
      if (!setupInstances(f)) return;

      // Draw the base texture once per visible submesh. Stacked material effects
      // would overdraw the same surface until the preview becomes opaque.
      std::set<std::pair<GLuint, GLuint>> seen;
      for (auto const& pass : m.renderer()->renderPasses())
      {
        if (!pass.index_count || pass.surface_decal || pass.submesh >= m.showGeosets.size()
            || !m.showGeosets[pass.submesh] || pass.index_start > e.size()
            || pass.index_count > e.size() - pass.index_start
            || !seen.emplace(pass.index_start, pass.index_count).second) continue;
        Batch batch{pass.index_start, pass.index_count, pass.tu_lookups[0] == texture_unit_lookup::t2,
                    pass.blend_mode != 0, {}};
        if (pass.texture_count && pass.textures[0] < m.textureLookup().size())
        {
          auto i = m.textureLookup()[pass.textures[0]];
          if (i < m._textureFilenames.size())
          {
            auto id = i < m._textureFileDataIds.size() ? m._textureFileDataIds[i] : 0u;
            auto const& name = m._textureFilenames[i];
            if (id || !name.empty())
              batch.texture = std::make_unique<scoped_blp_texture_reference>(id ? Key(name, id) : Key(name), context);
          }
        }
        batches.push_back(std::move(batch));
      }
    }
  };

  ScatterPreview::ScatterPreview() = default;
  ScatterPreview::~ScatterPreview() = default;

  void ScatterPreview::clear()
  {
    _meshes.clear();
  }

  void ScatterPreview::updateInstances(QJsonArray const& placements, NoggitRenderContext context)
  {
    if (placements.isEmpty())
    {
      clear();
      return;
    }
    if (context != _context)
    {
      clear();
      _context = context;
    }
    auto* client = Application::NoggitApplication::instance()->clientData();
    if (!client)
    {
      clear();
      return;
    }
    // Keep the CPU and GPU capacities when shortening a path. Unchanged
    // prefixes can be redrawn with a smaller instance count and no upload.
    for (auto& entry : _meshes) entry.second->count = 0;
    try
    {
      for (auto const& value : placements)
      {
        auto const row = value.toObject();
        auto const index = unsigned(row["palette_index"].toInt(-1));
        auto const asset = row["asset"].toString();
        if (index >= 32 || asset.isEmpty()) continue;
        auto& mesh = _meshes[{index, asset}];
        if (!mesh)
        {
          Key key(asset.toStdString());
          key.deduceOtherComponent(client->listfile());
          mesh = std::make_unique<Mesh>(key, context, index, asset.endsWith(".wmo", Qt::CaseInsensitive));
        }
        mesh->append(row);
      }
      std::erase_if(_meshes, [](auto const& entry){ return entry.second->count == 0; });
      for (auto& entry : _meshes) entry.second->transforms.resize(entry.second->count);
    }
    catch (...)
    {
      clear();
      throw;
    }
  }

  unsigned ScatterPreview::draw(QJsonArray const& placements, NoggitRenderContext context, glm::mat4 const& mvp)
  {
    auto* ctx = QOpenGLContext::currentContext();
    auto* api = ctx ? ctx->versionFunctions<GL>() : nullptr;
    if (placements.isEmpty())
    {
      clear();
      return 0;
    }
    if (!api || _failed) return 0;
    GL& f = *api;
    if (!_shader.isLinked() && (!_shader.addShaderFromSourceCode(QOpenGLShader::Vertex, vertex)
      || !_shader.addShaderFromSourceCode(QOpenGLShader::Fragment, fragment) || !_shader.link()))
    {
      _failed = true;
      qWarning() << "Scatter preview unavailable:" << _shader.log();
      return 0;
    }

    if (_meshes.empty() || _context != context) updateInstances(placements, context);
    if (_meshes.empty()) return 0;

    GLint vao, buffer, program, active, texture, sampler;
    f.glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    f.glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
    f.glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    f.glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    f.glActiveTexture(GL_TEXTURE0);
    f.glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &texture);
    f.glGetIntegerv(GL_SAMPLER_BINDING, &sampler);
    bool const depth = f.glIsEnabled(GL_DEPTH_TEST), cull = f.glIsEnabled(GL_CULL_FACE);
    auto restore = qScopeGuard([&]{
      f.glBindVertexArray(vao);
      f.glBindBuffer(GL_ARRAY_BUFFER, buffer);
      f.glUseProgram(program);
      f.glBindTexture(GL_TEXTURE_2D_ARRAY, texture);
      f.glBindSampler(0, sampler);
      f.glActiveTexture(active);
      if (!depth) f.glDisable(GL_DEPTH_TEST);
      if (cull) f.glEnable(GL_CULL_FACE);
    });
    DetailDoodadBlend blend(*ctx->functions());
    blend.apply(2);
    f.glEnable(GL_DEPTH_TEST);
    f.glDisable(GL_CULL_FACE);
    f.glBindSampler(0, 0);
    if (!_shader.bind()) return 0;
    f.glUniformMatrix4fv(_shader.uniformLocation("mvp"), 1, GL_FALSE, glm::value_ptr(mvp));
    _shader.setUniformValue("diffuse", 0);
    unsigned drawn = 0;
    std::size_t remainingWmoTriangles = 1500000;
    for (auto& entry : _meshes)
    {
      auto& mesh = entry.second;
      if (!mesh->attempted) mesh->upload(f, context);
      if (mesh->batches.empty()) continue;
      if (mesh->wmoTriangles > remainingWmoTriangles / mesh->count) continue;
      remainingWmoTriangles -= mesh->wmoTriangles * mesh->count;
      if (!mesh->syncInstances()) continue;
      mesh->vao.bind();
      auto tint = QColor::fromHsv((166 + mesh->slot * 137) % 360, 165, 255);
      f.glUniform3f(_shader.uniformLocation("tint"), tint.redF(), tint.greenF(), tint.blueF());
      for (auto& batch : mesh->batches)
      {
        float layer = -1.f;
        if (batch.texture)
        {
          auto* t = batch.texture->get();
          if (!t->is_uploaded()) t->upload();
          if (!t->is_uploaded()) continue;
          f.glBindTexture(GL_TEXTURE_2D_ARRAY, t->texture_array());
          layer = float(t->array_index());
        }
        _shader.setUniformValue("layer", layer);
        _shader.setUniformValue("secondUV", int(batch.secondUV));
        _shader.setUniformValue("cutout", int(batch.cutout));
        f.glDrawElementsInstanced(GL_TRIANGLES, batch.count, mesh->building ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT,
          reinterpret_cast<void*>(batch.start * sizeof(std::uint16_t)), GLsizei(mesh->count));
        drawn |= 1u << mesh->slot;
      }
    }
    return drawn;
  }
}
