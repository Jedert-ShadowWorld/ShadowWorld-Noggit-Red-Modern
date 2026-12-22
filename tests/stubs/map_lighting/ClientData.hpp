#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace BlizzardArchive::Listfile
{
  struct FileKey
  {
    explicit FileKey(std::string filename) : path(std::move(filename)) {}
    explicit FileKey(std::uint32_t fileDataId) : id(fileDataId) {}

    std::string path;
    std::uint32_t id = 0;
  };
}

namespace BlizzardArchive
{
  // Archive boundary double. The production map-light model still performs all
  // file reads, conflict detection, locking and atomic writes through real Qt.
  struct ClientData
  {
    std::filesystem::path root;
    std::vector<char> archive;
    std::uint32_t expectedId = 42;
    unsigned archiveReads = 0;
    bool archiveAvailable = true;

    std::string getDiskPath(Listfile::FileKey const& key)
    {
      return (key.path.empty() ? root / "unknown_files" / std::to_string(key.id) : root / key.path).string();
    }

    bool readFile(Listfile::FileKey const& key, std::vector<char>& bytes)
    {
      ++archiveReads;
      if (!archiveAvailable || key.id != expectedId)
        return false;
      bytes = archive;
      return true;
    }
  };
}
