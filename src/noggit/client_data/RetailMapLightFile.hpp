#pragma once

#include <noggit/formats/wdt/RetailMapLights.hpp>

#include <QString>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace BlizzardArchive
{
  class ClientData;
}

namespace Noggit::ClientData
{
  class RetailMapLightFile
  {
  public:
    using PointLight = Formats::RetailMapLights::PointLight;

    static RetailMapLightFile load(BlizzardArchive::ClientData& client, std::string const& basename,
                                  std::uint32_t fileDataId);
    QString const& projectPath() const { return _projectPath; }
    std::string const& virtualPath() const { return _virtualPath; }
    std::uint32_t fileDataId() const { return _fileDataId; }
    bool fromProject() const { return _projectOverride; }
    Formats::RetailMapLights::PointChanges pendingChanges() const;
    bool hasUnsavedChanges() const { return !pendingChanges().empty(); }
    void discardChanges();
    void reload(BlizzardArchive::ClientData& client);
    std::uint32_t allocatePointId();
    void save(std::vector<PointLight> points);

    std::optional<std::vector<PointLight>> lights;
    std::size_t spotCount = 0;
    std::string error;

  private:
    QString _projectPath;
    std::string _basename;
    std::string _virtualPath;
    std::uint32_t _fileDataId = 0;
    Formats::RetailMapLights::Bytes _bytes;
    std::uint32_t _nextPointId = 0;
    bool _projectOverride = false;
  };
}
