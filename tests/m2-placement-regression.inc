// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#include <glm/gtc/matrix_transform.hpp>
#include <array>
#include <utility>

// Exercise the production move operations without opening a client archive.
// Clean extents suppress recomputation on arrival in the world storage.
struct SceneObject
{
  int _type, _context;
  unsigned uid = 0;
  glm::vec3 pos{}, dir{};
  float scale = 1.f, bounding_radius = 0.f;
  std::array<glm::vec3, 2> extents{};
  glm::mat4 _transform_mat{1.f}, _transform_mat_inverted{1.f};
  SceneObject(int type, int context) : _type(type), _context(context) {}
};
struct ModelInstance : SceneObject
{
  int model = 0, retailSource = 0, emitter_states = 0, light_color = 0;
  float size_cat = 0;
  bool _need_recalc_extents = false;
  explicit ModelInstance(unsigned id) : SceneObject(1, 0)
  {
    uid = id;
    pos = glm::vec3(20390.f + id, 1.f, 11060.f);
    scale = 2.f;
    bounding_radius = 3.f * scale;
    _transform_mat = glm::scale(glm::translate(glm::mat4(1.f), pos), glm::vec3(scale));
    _transform_mat_inverted = glm::inverse(_transform_mat);
  }
  ModelInstance(ModelInstance&&) noexcept;
  ModelInstance& operator=(ModelInstance&&) noexcept;
};

// MOVE_METHODS

int main()
{
  ModelInstance source(11), assigned(17);
  auto const matrix = source._transform_mat;
  auto const inverse = source._transform_mat_inverted;
  auto valid = [&](ModelInstance const& item) {
    return item.uid == 11 && !item._need_recalc_extents && item.bounding_radius == 6.f
      && item._transform_mat == matrix && item._transform_mat_inverted == inverse;
  };
  ModelInstance moved(std::move(source));
  if (!valid(moved)) return 1;
  assigned = std::move(moved);
  return valid(assigned) ? 0 : 2;
}
