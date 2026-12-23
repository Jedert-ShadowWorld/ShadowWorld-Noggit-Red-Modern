// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <noggit/wmo_liquid.hpp>
#include <noggit/rendering/LiquidTextureManager.hpp>
#include <math/frustum.hpp>
#include <opengl/context.hpp>
#include <opengl/context.inl>
#include <opengl/shader.hpp>
#include <ClientFile.hpp>

wmo_liquid::wmo_liquid(BlizzardArchive::ClientFile* file, WMOLiquidHeader const& header,
                       unsigned group_liquid, bool use_dbc_type, bool is_ocean)
  : _ocean(is_ocean)
{
  if (file->getPos() > file->getSize()) return;
  _mesh = Noggit::Format::readWmoLiquidMesh({file->getPointer(), file->getSize() - file->getPos()},
      header.A, header.B, header.pos, group_liquid, use_dbc_type, is_ocean);
}

wmo_liquid::wmo_liquid(wmo_liquid const& other)
  : _mesh(other._mesh), _ocean(other._ocean)
{
}

bool wmo_liquid::visible(glm::mat4 const& transform, math::frustum const& frustum) const
{
  if (_mesh.indices.empty()) return false;
  auto const center = glm::vec3(transform * glm::vec4((_mesh.lower + _mesh.upper) * .5f, 1.f));
  auto const extent = (_mesh.upper - _mesh.lower) * .5f;
  auto const world_extent = glm::abs(glm::vec3(transform[0])) * extent.x
                          + glm::abs(glm::vec3(transform[1])) * extent.y
                          + glm::abs(glm::vec3(transform[2])) * extent.z;
  return frustum.intersects(center + world_extent, center - world_extent);
}

void wmo_liquid::upload(OpenGL::Scoped::use_program& shader)
{
  _buffer.upload();
  _vertex_array.upload();
  OpenGL::Scoped::vao_binder const vao(_vao);
  gl.bufferData<GL_ELEMENT_ARRAY_BUFFER, std::uint16_t>(_indices_buffer, _mesh.indices, GL_STATIC_DRAW);
  gl.bufferData<GL_ARRAY_BUFFER, glm::vec3>(_vertices_buffer, _mesh.positions, GL_STATIC_DRAW);
  gl.bufferData<GL_ARRAY_BUFFER, glm::vec2>(_tex_coord_buffer, _mesh.texcoords, GL_STATIC_DRAW);
  gl.bufferData<GL_ARRAY_BUFFER, float>(_depth_buffer, _mesh.depths, GL_STATIC_DRAW);
  shader.attrib("position", _vertices_buffer, 3, GL_FLOAT, GL_FALSE, 0, 0);
  shader.attrib("tex_coord", _tex_coord_buffer, 2, GL_FLOAT, GL_FALSE, 0, 0);
  shader.attrib("depth", _depth_buffer, 1, GL_FLOAT, GL_FALSE, 0, 0);
  gl.bindBuffer(GL_ELEMENT_ARRAY_BUFFER, _indices_buffer);
}

void wmo_liquid::unload()
{
  _vertex_array.unload();
  _buffer.unload();
}

void wmo_liquid::draw(glm::mat4 const& transform, OpenGL::Scoped::use_program& shader,
                      Noggit::Rendering::LiquidTextureManager& manager)
{
  if (_mesh.indices.empty()) return;
  if (!_vertex_array.buffer_generated()) upload(shader);
  shader.uniform("transform", transform);
  OpenGL::Scoped::vao_binder const vao(_vao);
  for (auto const& range : _mesh.ranges)
  {
    manager.bindMaterial(range.id, shader, true, _ocean || range.id == LIQUID_WMO_Ocean);
    gl.drawElements(GL_TRIANGLES, static_cast<GLsizei>(range.count), GL_UNSIGNED_SHORT,
                    reinterpret_cast<void const*>(range.first * sizeof(std::uint16_t)));
  }
}
