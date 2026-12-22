#pragma once

#include <Listfile.hpp>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>

namespace BlizzardArchive
{
  class ClientData
  {
  public:
    Listfile::Listfile* definitions = nullptr;
    std::string projectRoot;
    Listfile::Listfile* listfile() const { return definitions; }

    std::string getDiskPath(Listfile::FileKey const& key)
    {
      auto path = key.hasFilepath() ? key.filepath()
          : definitions ? definitions->getPath(key.fileDataID()) : std::string{};
      if (path.empty()) path = "unknown_files/" + std::to_string(key.fileDataID());
      return (std::filesystem::path(projectRoot) / normalizeFilenameInternal(path)).string();
    }

    static std::string normalizeFilenameInternal(std::string value)
    {
      std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c)
      {
        return c == '\\' ? '/' : static_cast<char>(std::tolower(c));
      });
      return value;
    }

    static std::string normalizeFilenameWoW(std::string value)
    {
      std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c)
      {
        return c == '/' ? '\\' : static_cast<char>(std::toupper(c));
      });
      return value;
    }
  };
}
