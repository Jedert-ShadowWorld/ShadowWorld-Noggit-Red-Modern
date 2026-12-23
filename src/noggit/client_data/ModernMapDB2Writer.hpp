#pragma once

#include <cstdint>
#include <array>
#include <span>

class QWidget;
class DBCFile;
class Sky;
#include <string>
#include <vector>
#include <QStringList>
#include <QString>

namespace Noggit::ClientData
{
  struct RetailLightingExportOptions
  {
    QString coreSourceDirectory;
    QString outputFile;
    std::int32_t pushId = 0;
    std::uint32_t firstUniqueId = 0;
    std::uint32_t lastUniqueId = 0;
  };

  struct RetailLightingExportResult
  {
    std::uint32_t records = 0;
    std::uint32_t clientBuild = 0;
    QStringList tables;
    QStringList blobTables;
  };

  struct RetailLightingChangeSummary
  {
    std::uint32_t added = 0;
    std::uint32_t updated = 0;
    std::uint32_t removed = 0;

    std::uint64_t records() const { return std::uint64_t{added} + updated + removed; }
  };

  // Exports the project DB2 differences from CASC, validating the selected core's layouts.
  RetailLightingExportResult exportRetailLightingHotfix(RetailLightingExportOptions const& options);
  RetailLightingChangeSummary retailLightingChangeSummary();

  // Rows of a supplemental table: native DB2 for Retail projects, the CSV otherwise.
  std::vector<QStringList> supplementalRows(std::string const& table,
      std::string const& legacyCsv, std::vector<std::string> const& columns);
  struct RetailZoneLightPointEdit
  {
    std::uint32_t id;
    float editorX;
    float editorZ;
    float savedEditorX;
    float savedEditorZ;
  };

  // Returns the persisted light ID and the profile IDs for all eight states.
  std::uint32_t saveRetailLight(Sky const& light, int mapId, std::array<unsigned, 8>& profiles,
                                std::span<RetailZoneLightPointEdit const> zoneEdits = {});
  void removeRetailLight(unsigned id, int mapId);
  // The wizard updates gMapDB first; this writes the corresponding native row.
  // False means the user cancelled. Failures throw without replacing the DB2.
  bool saveModernMapDB2(std::uint32_t map_id, QWidget* parent);
  void removeModernMapDB2(std::uint32_t map_id);
  struct MapCopyInfo { std::string directory; std::uint32_t wdtId; };
  MapCopyInfo mapCopyInfo(std::uint32_t id);
  int suggestMapCopyId();
  void checkMapCopyDestination(std::uint32_t id, std::string const& directory);
  void duplicateModernMapDB2(std::uint32_t sourceId, std::uint32_t targetId,
                             std::string const& directory, std::string const& displayName,
                             std::uint32_t wdtId);
  void saveModernEditorDB2(DBCFile& legacy, std::string const& filename);
  void loadModernEditorSoundDB2();
  bool loadModernWMOAreaDB2();
  void loadRetailLiquidDB2();
  bool saveEditorDatabase(DBCFile& table, QWidget* parent);
}
