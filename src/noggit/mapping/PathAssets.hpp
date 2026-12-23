// This file is part of Noggit3, licensed under GNU General Public License (version 3).
#pragma once

#include <glm/vec3.hpp>
#include <array>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class MapView;
class QJsonArray;
class SceneObject;

namespace Noggit::Mapping
{
  class PathAssets
  {
  public:
    explicit PathAssets(MapView& view);
    ~PathAssets();
    void clear();
    std::array<glm::vec3, 2> bounds(std::string const& path, bool fitBase);
    int sharedPost(std::string const& section, std::string const& post);
    void ground(QJsonArray& placements, bool snap);
    void apply(QJsonArray const& placements, bool snap);

  private:
    struct Asset;
    Asset& asset(std::string const& path);
    std::vector<std::shared_ptr<SceneObject>> prepare(QJsonArray& placements, bool snap, bool committing);

    MapView& _view;
    std::unordered_map<std::string, std::unique_ptr<Asset>> _assets;
  };
}
