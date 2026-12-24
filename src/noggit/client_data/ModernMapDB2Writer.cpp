#include "ModernMapDB2Writer.hpp"
#include "ModernDB2Delta.hpp"
#include "RetailLightCoordinates.hpp"
#include "RetailLiquidProfile.hpp"
#include "RetailLightingHotfixSql.hpp"

#include <noggit/DBC.h>
#include <noggit/database/ClientDatabase.h>
#include <noggit/Log.h>
#include <noggit/Model.h>
#include <noggit/Sky.h>
#include <noggit/application/NoggitApplication.hpp>
#include <noggit/project/CurrentProject.hpp>
#include <noggit/formats/adt/RetailLiquidLod.hpp>
#include <blizzard-archive-library/include/ClientFile.hpp>
#include <blizzard-database-library/include/BlizzardDatabase.h>
#include <core/Table.h>
#include <formats/BinaryTable.h>
#include <schema/DbdParser.h>

#include <QDialog>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHeaderView>
#include <QLockFile>
#include <QMessageBox>
#include <QSaveFile>
#include <QTableWidget>
#include <QTextStream>
#include <sstream>
#include "NativeLightingSave.hpp"
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <map>
#include <set>

namespace
{
  std::filesystem::path path(QString const& text) { return std::filesystem::path(text.toStdWString()); }

  bool parseCell(dbc::CellValue& value, dbc::Column const& column, std::string const& text, std::string& error)
  {
    if (!dbc::SetCellFromString(value, column.type, text, error)) return false;
    if (column.type == dbc::ValueType::Float)
    {
      auto number = static_cast<float>(std::get<double>(value));
      if (!std::isfinite(number)) { error = "Number exceeds the 32-bit float range."; return false; }
      value = static_cast<double>(number);
    }
    else if (column.type == dbc::ValueType::SignedInteger && column.storageBits && column.storageBits < 64)
    {
      auto number = std::get<std::int64_t>(value);
      auto limit = std::int64_t{1} << (column.storageBits - 1);
      if (number < -limit || number >= limit) { error = "Integer exceeds the field's signed range."; return false; }
    }
    else if (column.type == dbc::ValueType::UnsignedInteger && column.storageBits && column.storageBits < 64)
    {
      if (std::get<std::uint64_t>(value) >= (std::uint64_t{1} << column.storageBits))
      { error = "Integer exceeds the field's unsigned range."; return false; }
    }
    return true;
  }

  struct NativeTable
  {
    std::optional<QByteArray> previous;
    dbc::Table table;
    QString target;
    std::string definitionDirectory;
    std::string schemaBuild;
    std::string name;
    dbc::FileHeaderInfo header;

    explicit NativeTable(std::string tableName = "Map", bool readOnly = false, bool stockOnly = false) : name(std::move(tableName))
    {
      Log << "[ModernDB2][Native] Loading " << name << std::endl;
      auto project = Noggit::Project::CurrentProject::get();
      if (!project || !project->ClientData)
        throw std::runtime_error("No active modern client.");
      auto filename = BlizzardArchive::ClientData::normalizeFilenameInternal("dbfilesclient/" + name + ".db2");
      target = QString::fromStdString(project->ClientData->getDiskPath(
          BlizzardArchive::Listfile::FileKey(filename)));
      QByteArray input;
      if (!stockOnly && QFileInfo::exists(target))
      {
        previous = Noggit::ClientData::readLightingFile(target);
        input = *previous;
      }
      else if (stockOnly || project->projectVersion == Noggit::Project::ProjectVersion::RETAIL)
      {
        // ClientData::readFile reads the archive under the client's mutex.
        // Unlike ClientFile it bypasses loose files, also for the stock diff.
        std::vector<char> bytes;
        if (!project->ClientData->readFile(BlizzardArchive::Listfile::FileKey(filename), bytes)
            || bytes.size() > INT_MAX)
          throw std::runtime_error("Cannot read CASC " + name);
        input = QByteArray(bytes.data(), static_cast<int>(bytes.size()));
      }
      else
      {
        BlizzardArchive::ClientFile source(filename, project->ClientData.get());
        if (!source.isEof() && source.getSize() <= INT_MAX)
          input = QByteArray(source.getBuffer(), static_cast<int>(source.getSize()));
      }
      if (input.isEmpty()) throw std::runtime_error("Empty or missing " + name + ".db2");
      std::string error;
      std::istringstream prefix(input.left(256).toStdString(), std::ios::binary);
      header = dbc::InspectStream(prefix, error);
      if (!error.empty()) throw std::runtime_error(error);
      if (header.format < dbc::FileFormat::WDC1 || header.format > dbc::FileFormat::WDC5 || !header.layoutHash)
        throw std::runtime_error(name + ".db2 is not a supported WDC1-WDC5 table.");
      auto configuration = Noggit::Application::NoggitApplication::instance()->getConfiguration();
      std::optional<dbc::DbdFile> schema;
      std::optional<dbc::SchemaSelection> selection;
      auto executable = path(QCoreApplication::applicationDirPath());
      for (auto const& directory : {std::filesystem::path(configuration->ApplicationDatabaseDefinitionsPath),
                                   executable / "native-db2-definitions", executable / "definitions-forever"})
      {
        auto definition = directory / (name + ".dbd");
        if (!std::filesystem::exists(definition)) continue;
        schema = dbc::DbdParser::Parse(definition, error);
        if (!schema) continue;
        // Never substitute a guessed build for an unknown physical layout.
        selection = dbc::SelectSchema(*schema, dbc::Profile(dbc::GameVersion::Forever),
                                      {}, header.layoutHash, error);
        if (selection) { definitionDirectory = directory.string(); break; }
      }
      if (!selection) throw std::runtime_error(error);
      schemaBuild = selection->selectedBuild.ToString();
      Log << "[ModernDB2][Native] Decoding " << name << ", build=" << schemaBuild << std::endl;
      auto loaded = dbc::BinaryTableCodec::DecodeWdc({input.cbegin(), input.cend()},
          dbc::FlattenForWdc5(*schema, selection->version), error);
      if (!loaded) throw std::runtime_error(error);
      table = std::move(*loaded);
      Log << "[ModernDB2][Native] Loaded " << name << ", records=" << table.rows.size() << std::endl;
      if (!readOnly && !table.writable) throw std::runtime_error(table.readOnlyReason);
    }

    std::size_t idColumn() const
    {
      auto it = std::find_if(table.columns.begin(), table.columns.end(), [](auto const& c) { return c.id; });
      if (it == table.columns.end()) throw std::runtime_error(name + ".dbd has no ID field.");
      return static_cast<std::size_t>(it - table.columns.begin());
    }

    auto find(std::uint32_t id)
    {
      auto index = idColumn();
      return std::find_if(table.rows.begin(), table.rows.end(), [&](auto const& row) {
        return dbc::CellToString(row.cells.at(index)) == std::to_string(id);
      });
    }

    QByteArray encode() const
    {
      std::string error;
      std::string encoded;
      if (!dbc::BinaryTableCodec::EncodeWdc(table, encoded, error)) throw std::runtime_error(error);
      return QByteArray::fromStdString(encoded);
    }

    void commit()
    {
      auto bytes = encode();
      auto project = Noggit::Project::CurrentProject::get();
      if (name == "Map")
      {
      BlizzardDatabaseLib::BlizzardDatabase check(definitionDirectory,
          BlizzardDatabaseLib::Structures::Build(schemaBuild),
          project->projectVersion == Noggit::Project::ProjectVersion::FOREVER);
      auto& checked = check.LoadTable("Map", [&](std::string const&) {
        return std::make_shared<BlizzardDatabaseLib::Stream::IMemStream>(bytes.constData(), bytes.size());
      });
      if (checked.RecordCount() != table.rows.size())
        throw std::runtime_error("Noggit could not reread every saved Map.db2 record.");
      for (std::uint32_t i = 0; i < checked.RecordCount(); ++i)
      {
        auto decoded = checked.RecordByPosition(i);
        for (std::size_t c = 0; c < table.columns.size(); ++c)
        {
          auto const& column = table.columns[c];
          if (column.name != "Directory" && column.name != "MapName_lang") continue;
          auto const entry = decoded.Columns.find(column.name);
          if (entry == decoded.Columns.end()) throw std::runtime_error("Saved Map field is missing: " + column.name);
          auto const& value = entry->second.Value.empty() && !entry->second.Values.empty()
              ? entry->second.Values.front() : entry->second.Value;
          if (value != dbc::CellToString(table.rows[i].cells[c]))
            throw std::runtime_error("Noggit Map.db2 readback mismatch: " + column.name);
        }
      }
      }
      auto destination = path(target);
      std::filesystem::create_directories(destination.parent_path());
      if (std::filesystem::exists(destination))
      {
        auto backup = destination;
        backup += ".bak";
        std::filesystem::copy_file(destination, backup, std::filesystem::copy_options::overwrite_existing);
      }
      QSaveFile saved(target);
      saved.setDirectWriteFallback(false);
      if (!saved.open(QIODevice::WriteOnly) || saved.write(bytes) != bytes.size() || !saved.commit())
        throw std::runtime_error(name + ".db2 could not be committed atomically: " + saved.errorString().toStdString());
      Log << "[ModernDB2][" << name << "] Saved native DB2: " << target.toStdString()
          << ", records=" << table.rows.size() << std::endl;
    }
  };

  dbc::CellValue defaultValue(dbc::Column const& column)
  {
    switch (column.type)
    {
      case dbc::ValueType::String: return std::string{};
      case dbc::ValueType::Float: return 0.0;
      case dbc::ValueType::UnsignedInteger: return std::uint64_t{0};
      default: return std::int64_t{0};
    }
  }

  enum class LegacyKind { Integer, Float, String, Localized, FileDataID };
  struct EditorField
  {
    std::size_t offset;
    std::string name;
    LegacyKind kind = LegacyKind::Integer;
    double scale = 1.0;
  };

  std::vector<EditorField> editorFields(std::string const& name)
  {
    using K = LegacyKind;
    if (name == "AreaTable")
      return {{1,"ContinentID"},{2,"ParentAreaID"},{3,"AreaBit"},{4,"Flags[0]"},
              {5,"SoundProviderPref"},{6,"SoundProviderPrefUnderwater"},{7,"AmbienceID"},
              {8,"ZoneMusic"},{9,"IntroSound"},{10,"ExplorationLevel"},{11,"AreaName_lang",K::Localized},
              {28,"FactionGroupMask"},{29,"LiquidTypeID[0]"},{30,"LiquidTypeID[1]"},
              {31,"LiquidTypeID[2]"},{32,"LiquidTypeID[3]"},{33,"MinElevation",K::Float},
              {34,"Ambient_multiplier",K::Float},{35,"LightID"}};
    if (name == "AreaTrigger")
      return {{1,"ContinentID"},{2,"Pos[0]",K::Float},{3,"Pos[1]",K::Float},
              {4,"Pos[2]",K::Float},{5,"Radius",K::Float},{6,"Box_length",K::Float},
              {7,"Box_width",K::Float},{8,"Box_height",K::Float},{9,"Box_yaw",K::Float}};
    if (name == "Light")
    {
      std::vector<EditorField> fields{{1,"ContinentID"},{2,"GameCoords[0]",K::Float,36},{3,"GameCoords[1]",K::Float,36},
              {4,"GameCoords[2]",K::Float,36},{5,"GameFalloffStart",K::Float,36},
              {6,"GameFalloffEnd",K::Float,36},{7,"LightParamsID[0]"},{8,"LightParamsID[1]"},
              {9,"LightParamsID[2]"},{10,"LightParamsID[3]"},{11,"LightParamsID[4]"},
              {12,"LightParamsID[5]"},{13,"LightParamsID[6]"},{14,"LightParamsID[7]"}};
      if (Noggit::Project::CurrentProject::get()->projectVersion == Noggit::Project::ProjectVersion::RETAIL)
      {
        // Change detection must follow the same axis permutation as serialization.
        fields[1].offset = LightDB::PositionZ;
        fields[2].offset = LightDB::PositionX;
        fields[3].offset = LightDB::PositionY;
      }
      return fields;
    }
    if (name == "LightParams")
      return {{1,"HighlightSky"},{2,"LightSkyboxID"},{3,"CloudTypeID"},{4,"Glow",K::Float},
              {5,"WaterShallowAlpha",K::Float},{6,"WaterDeepAlpha",K::Float},
              {7,"OceanShallowAlpha",K::Float},{8,"OceanDeepAlpha",K::Float},{9,"Flags"}};
    if (name == "LightSkybox")
      return {{1,"SkyboxFileDataID",K::FileDataID},{2,"Flags"}};
    if (name == "GroundEffectDoodad")
      return {{1,"ModelFileID",K::FileDataID},{2,"Flags"}};
    if (name == "GroundEffectTexture")
      return {{1,"DoodadID[0]"},{2,"DoodadID[1]"},{3,"DoodadID[2]"},{4,"DoodadID[3]"},
              {5,"DoodadWeight[0]"},{6,"DoodadWeight[1]"},{7,"DoodadWeight[2]"},
              {8,"DoodadWeight[3]"},{9,"Density"},{10,"Sound"}};
    if (name == "SoundAmbience") return {{1,"AmbienceID[0]"},{2,"AmbienceID[1]"}};
    if (name == "ZoneMusic")
      return {{1,"SetName",K::String},{2,"SilenceIntervalMin[0]"},{3,"SilenceIntervalMin[1]"},
              {4,"SilenceIntervalMax[0]"},{5,"SilenceIntervalMax[1]"},{6,"Sounds[0]"},{7,"Sounds[1]"}};
    if (name == "ZoneIntroMusicTable")
      return {{1,"Name",K::String},{2,"SoundID"},{3,"Priority"},{4,"MinDelayMinutes"}};
    throw std::runtime_error(name + ": this legacy editor has no native DB2 adapter. No file was written.");
  }

  std::size_t columnIndex(NativeTable const& native, std::string name)
  {
    auto found = std::find_if(native.table.columns.begin(), native.table.columns.end(),
                             [&](auto const& c) { return c.name == name; });
    if (found == native.table.columns.end() && name == "Flags[0]")
      return columnIndex(native, "Flags");
    if (found == native.table.columns.end())
      throw std::runtime_error(native.name + ": the selected schema has no field " + name);
    return found - native.table.columns.begin();
  }

  std::string legacyValue(DBCFile::Record const& row, EditorField const& field, dbc::Column const& column)
  {
    switch (field.kind)
    {
      case LegacyKind::Float: return dbc::CellToString(static_cast<double>(row.getFloat(field.offset)));
      case LegacyKind::String:
      case LegacyKind::FileDataID: return row.getString(field.offset);
      case LegacyKind::Localized: return row.getLocalizedString(field.offset);
      default: return column.type == dbc::ValueType::SignedInteger
          ? std::to_string(row.getInt(field.offset)) : std::to_string(row.getUInt(field.offset));
    }
  }

  std::string nativeValue(DBCFile::Record const& row, EditorField const& field, dbc::Column const& column)
  {
    if (field.name.rfind("GameCoords[", 0) == 0
        && Noggit::Project::CurrentProject::get()->projectVersion == Noggit::Project::ProjectVersion::RETAIL)
    {
      auto const world = Noggit::ClientData::editorLightToRetail(glm::vec3(
          row.getFloat(LightDB::PositionX), row.getFloat(LightDB::PositionY),
          row.getFloat(LightDB::PositionZ)) / 36.f);
      return dbc::CellToString(static_cast<double>(world[field.name[11] - '0']));
    }
    auto value = legacyValue(row, field, column);
    if (field.kind == LegacyKind::Float)
      return dbc::CellToString(static_cast<double>(row.getFloat(field.offset)) / field.scale);
    if (field.kind != LegacyKind::FileDataID) return value;
    if (value.empty()) return "0";
    if (value.rfind("filedataid:", 0) == 0) return value.substr(11);
    auto project = Noggit::Project::CurrentProject::get();
    auto id = project->ClientData->listfile()->getFileDataID(
        BlizzardArchive::ClientData::normalizeFilenameInternal(value));
    if (!id) throw std::runtime_error("No FileDataID mapping for " + value + ". Add it to the project listfile first.");
    return std::to_string(id);
  }

  void setCell(NativeTable const& native, dbc::Row& row, std::size_t column, std::string const& text)
  {
    std::string error;
    if (!parseCell(row.cells.at(column), native.table.columns.at(column), text, error))
      throw std::runtime_error(native.name + "." + native.table.columns.at(column).name + " (" + text + ", " + std::to_string(native.table.columns.at(column).storageBits) + " bits): " + error);
  }

  dbc::Row emptyRow(NativeTable& native, std::uint32_t id)
  {
    dbc::Row row;
    row.stableId = native.table.nextStableId++;
    for (auto const& column : native.table.columns) row.cells.push_back(defaultValue(column));
    setCell(native, row, native.idColumn(), std::to_string(id));
    return row;
  }

  std::vector<Noggit::ClientData::LightingSqlTable> lightingDiff()
  {
    std::vector<Noggit::ClientData::LightingSqlTable> tables;
    for (std::string const name : {"Light", "LightParams", "LightData", "LightSkybox", "ZoneLightPoint", "ZoneLight"})
    {
      if (name == "ZoneLight" && tables.back().operations.empty()) continue;
      NativeTable native(name, true);
      Noggit::ClientData::LightingSqlTable table;
      table.name = name;
      table.tableHash = native.header.tableHash;
      table.layoutHash = native.header.layoutHash.value_or(0);
      if (native.previous && name != "ZoneLight")
      {
        NativeTable stock(name, true, true);
        if (native.header.layoutHash != stock.header.layoutHash || native.header.tableHash != stock.header.tableHash)
          throw std::runtime_error(name + " project layout differs from CASC.");
        std::map<unsigned, dbc::Row const*> original;
        auto id = native.idColumn();
        for (auto const& row : stock.table.rows)
          original.emplace(std::stoul(dbc::CellToString(row.cells[id])), &row);
        for (auto const& row : native.table.rows)
        {
          auto key = static_cast<unsigned>(std::stoul(dbc::CellToString(row.cells[id])));
          auto found = original.find(key);
          if (found == original.end()) table.operations[key] = "add";
          else
          {
            if (found->second->cells != row.cells) table.operations[key] = "update";
            original.erase(found);
          }
        }
        for (auto const& [key, row] : original) table.operations[key] = "delete";
      }
      table.data = std::move(native.table);
      tables.push_back(std::move(table));
    }
    return tables;
  }

  struct LightingEdits
  {
    static QString lockPath()
    {
      return QDir(QString::fromStdString(Noggit::Project::CurrentProject::get()->ProjectPath))
          .filePath(".lighting-db2.lock");
    }

    struct Pending
    {
      std::vector<Noggit::ClientData::NativeRowChange> changes;
      std::set<unsigned> removed;
      unsigned largest = 0;
    };
    std::map<NativeTable*, Pending> pending;

    unsigned nextId(NativeTable& native)
    {
      auto& largest = pending[&native].largest;
      if (!largest)
        for (auto const& row : native.table.rows)
          largest = std::max(largest, static_cast<unsigned>(std::stoul(dbc::CellToString(row.cells[native.idColumn()]))));
      if (largest >= INT_MAX) throw std::runtime_error(native.name + " ID space is exhausted.");
      return largest + 1;
    }

    void put(NativeTable& native, unsigned id, dbc::Row const& row, bool added,
             dbc::Row const* previous = nullptr)
    {
      Noggit::ClientData::NativeRowChange change{id, added, {}};
      for (std::size_t i = 0; i < native.table.columns.size(); ++i)
        if (!native.table.columns[i].id && (!previous || row.cells[i] != previous->cells[i]))
          change.fields.emplace(i, row.cells[i]);
      if (!added && change.fields.empty()) return;
      auto& batch = pending[&native];
      if (added) batch.largest = std::max(batch.largest, id);
      batch.changes.push_back(std::move(change));
    }

    void commit()
    {
      std::vector<Noggit::ClientData::LightingFile> files;
      for (auto& [native, batch] : pending)
      {
        if (batch.changes.empty() && batch.removed.empty()) continue;
        Noggit::ClientData::applyNativeEditorChanges(native->table, native->idColumn(), batch.changes, batch.removed);
        files.push_back({native->target, native->previous, native->encode()});
      }
      Noggit::ClientData::publishLighting(files);
    }
  };

  void saveEditorTable(DBCFile& legacy, std::string const& name)
  {
    auto fields = editorFields(name);
    auto baseline = legacy.saveBaseline();
    if (!baseline) throw std::runtime_error(name + ": the original editor snapshot is missing; reopen the project before saving.");
    NativeTable native(name);
    std::vector<std::size_t> columns;
    for (auto const& field : fields)
    {
      try { columns.push_back(columnIndex(native, field.name)); }
      catch (std::exception const&)
      {
        if (name != "AreaTable" || (field.name != "ExplorationLevel" && field.name != "MinElevation" && field.name != "LightID")) throw;
        columns.push_back(native.table.columns.size());
      }
    }
    auto comparisonColumn = [&](std::size_t index) {
      if (columns[index] < native.table.columns.size()) return native.table.columns[columns[index]];
      dbc::Column column;
      column.type = fields[index].kind == LegacyKind::Float ? dbc::ValueType::Float : dbc::ValueType::SignedInteger;
      return column;
    };
    std::vector<Noggit::ClientData::NativeRowChange> changes;
    std::set<std::uint32_t> removed;
    for (auto const& source : legacy)
    {
      auto id = source.getUInt(0);
      bool added = !baseline->CheckIfIdExists(id);
      auto previous = added ? source : baseline->getByID(id);
      bool changed = added;
      for (std::size_t i = 0; i < fields.size(); ++i)
        changed |= legacyValue(source, fields[i], comparisonColumn(i))
                != legacyValue(previous, fields[i], comparisonColumn(i));
      if (!changed) continue;
      Noggit::ClientData::NativeRowChange change{id, added, {}};
      if (added && name == "GroundEffectDoodad")
      {
        for (auto const* scale : {"Animscale", "Size_variation_min", "Size_variation_max"})
        {
          auto found = std::find_if(native.table.columns.begin(), native.table.columns.end(),
                                   [&](auto const& column) { return column.name == scale; });
          if (found == native.table.columns.end()) continue;
          auto value = defaultValue(*found);
          std::string error;
          if (!parseCell(value, *found, "1", error)) throw std::runtime_error(error);
          change.fields.emplace(found - native.table.columns.begin(), std::move(value));
        }
      }
      for (std::size_t i = 0; i < fields.size(); ++i)
      {
        auto const column = comparisonColumn(i);
        if (added || legacyValue(source, fields[i], column) != legacyValue(previous, fields[i], column))
        {
          if (columns[i] == native.table.columns.size())
          {
            // The area creation dialogs initialize the legacy elevation even on clients without this column.
            bool const usesLegacyAreaDefault = added && fields[i].name == "MinElevation"
                && source.getFloat(fields[i].offset) == -500.0f;
            if (!usesLegacyAreaDefault && legacyValue(source, fields[i], column) != "0")
              throw std::runtime_error(name + ": " + fields[i].name + " no longer exists in this client schema.");
            continue;
          }
          auto value = defaultValue(column);
          std::string error;
          if (!parseCell(value, column, nativeValue(source, fields[i], column), error))
            throw std::runtime_error(name + "." + column.name + ": " + error);
          change.fields.emplace(columns[i], std::move(value));
        }
      }
      changes.push_back(std::move(change));
    }
    // Rows hidden by the compatibility bridge are not deletions.
    for (auto const& old : *baseline)
      if (!legacy.CheckIfIdExists(old.getUInt(0)))
      {
        removed.insert(old.getUInt(0));
      }
    if (!changes.empty() || !removed.empty())
    {
      Noggit::ClientData::applyNativeEditorChanges(native.table, native.idColumn(), changes, removed);
      native.commit();
    }
  }

  struct LightBand
  {
    std::string field;
    std::map<std::uint32_t, double> keys;
    std::map<std::uint32_t, double> oldKeys;
    bool color = false;
    bool changed() const { return keys != oldKeys; }
  };

  constexpr std::array<char const*, 18> colorFields = {"DirectColor", "AmbientColor", "SkyTopColor", "SkyMiddleColor",
      "SkyBand1Color", "SkyBand2Color", "SkySmogColor", "SkyFogColor", "ShadowOpacity", "SunColor",
      "CloudSunColor", "CloudEmissiveColor", "CloudLayer1AmbientColor", "CloudLayer2AmbientColor",
      "OceanCloseColor", "OceanFarColor", "RiverCloseColor", "RiverFarColor"};

  std::map<std::uint32_t, double> bandKeys(DBCFile& file, std::uint32_t id, bool color)
  {
    std::map<std::uint32_t, double> result;
    if (!file.CheckIfIdExists(id)) return result;
    auto record = file.getByID(id);
    auto count = record.getUInt(1);
    if (count > 16) throw std::runtime_error("Light band exceeds the editor's 16-key limit.");
    for (std::uint32_t i = 0; i < count; ++i)
    {
      auto time = record.getUInt(2 + i);
      if (time >= 2880 || result.contains(time))
        throw std::runtime_error("Light band contains an invalid or duplicate time.");
      result.emplace(time, color ? static_cast<double>(record.getUInt(18 + i)) : record.getFloat(18 + i));
    }
    return result;
  }

  double sampleBand(LightBand const& band, std::uint32_t time)
  {
    return Noggit::ClientData::sampleNativeLightBand(band.keys, time, band.color && band.field != "ShadowOpacity");
  }

  void saveLightData()
  {
    auto oldColors = gLightIntBandDB.saveBaseline();
    auto oldFloats = gLightFloatBandDB.saveBaseline();
    if (!oldColors || !oldFloats) throw std::runtime_error("LightData: reopen the project to establish the original bands.");
    std::set<std::uint32_t> parameters;
    for (auto* file : {static_cast<DBCFile*>(&gLightIntBandDB), oldColors.get()})
      for (auto const& row : *file) if (row.getUInt(0)) parameters.insert((row.getUInt(0) - 1) / 18 + 1);
    for (auto* file : {static_cast<DBCFile*>(&gLightFloatBandDB), oldFloats.get()})
      for (auto const& row : *file) if (row.getUInt(0)) parameters.insert((row.getUInt(0) - 1) / 6 + 1);
    std::map<std::uint32_t, std::vector<LightBand>> changes;
    std::array<char const*, 6> const floatFields = {"FogEnd", "FogScaler", "", "CloudDensity", "", ""};
    for (auto param : parameters)
    {
      std::vector<LightBand> bands;
      bool changed = false;
      for (std::uint32_t i = 0; i < 24; ++i)
      {
        bool color = i < 18;
        auto index = color ? i : i - 18;
        auto id = (param - 1) * (color ? 18 : 6) + index + 1;
        LightBand band{color ? colorFields[index] : floatFields[index],
            bandKeys(color ? static_cast<DBCFile&>(gLightIntBandDB) : gLightFloatBandDB, id, color),
            bandKeys(color ? *oldColors : *oldFloats, id, color), color};
        if (band.changed())
        {
          if (band.field.empty()) throw std::runtime_error("This legacy float channel has no modern LightData equivalent.");
          if (band.keys.empty()) throw std::runtime_error("Deleting every key of a LightData channel is not supported.");
          changed = true;
        }
        bands.push_back(std::move(band));
      }
      if (changed) changes.emplace(param, std::move(bands));
    }
    if (changes.empty()) return;
    NativeTable native("LightData");
    auto relation = columnIndex(native, "LightParamID");
    auto timeColumn = columnIndex(native, "Time");
    auto idColumn = native.idColumn();
    std::uint32_t nextID = 1;
    for (auto const& row : native.table.rows)
    {
      auto id = std::stoull(dbc::CellToString(row.cells[idColumn]));
      if (id >= std::numeric_limits<std::uint32_t>::max()) throw std::runtime_error("LightData ID space is exhausted.");
      nextID = std::max(nextID, static_cast<std::uint32_t>(id + 1));
    }
    for (auto const& [param, bands] : changes)
    {
      std::set<std::uint32_t> times, oldTimes;
      for (auto const& band : bands)
      {
        for (auto const& [time, value] : band.keys) times.insert(time);
        for (auto const& [time, value] : band.oldKeys) oldTimes.insert(time);
      }
      std::map<std::uint32_t, dbc::Row> originals;
      for (auto const& row : native.table.rows)
        if (std::stoul(dbc::CellToString(row.cells[relation])) == param)
        {
          auto time = static_cast<std::uint32_t>(std::stoul(dbc::CellToString(row.cells[timeColumn])));
          if (!originals.emplace(time, row).second) throw std::runtime_error("Duplicate native LightData parameter/time.");
          // The compatibility bridge may show only the first 16 native keys.
          if (!oldTimes.contains(time)) times.insert(time);
        }
      std::erase_if(native.table.rows, [&](auto const& row) {
        return std::stoul(dbc::CellToString(row.cells[relation])) == param;
      });
      for (auto time : times)
      {
        auto existing = originals.find(time);
        bool added = existing == originals.end();
        dbc::Row row;
        if (!added) row = existing->second;
        else
        {
          if (!nextID) throw std::runtime_error("LightData ID space is exhausted.");
          row = originals.empty() ? emptyRow(native, nextID) : originals.begin()->second;
          row.stableId = native.table.nextStableId++;
          setCell(native, row, idColumn, std::to_string(nextID++));
          setCell(native, row, relation, std::to_string(param));
          setCell(native, row, timeColumn, std::to_string(time));
        }
        for (auto const& band : bands)
          if (!band.field.empty() && !band.keys.empty() && (added || (oldTimes.contains(time) && band.changed())))
          {
            auto column = columnIndex(native, band.field);
            double value = sampleBand(band, time);
            auto text = native.table.columns[column].type == dbc::ValueType::Float
                ? dbc::CellToString(value) : std::to_string(static_cast<std::uint32_t>(std::lround(value)));
            setCell(native, row, column, text);
          }
        native.table.rows.push_back(std::move(row));
      }
    }
    native.commit();
    gLightIntBandDB.markSaved();
    gLightFloatBandDB.markSaved();
  }

  unsigned readUInt(dbc::Row const& row, std::size_t column)
  {
    return static_cast<unsigned>(std::stoul(dbc::CellToString(row.cells[column])));
  }

  void setUInt(NativeTable const& table, dbc::Row& row, std::string const& column, unsigned value)
  {
    setCell(table, row, columnIndex(table, column), std::to_string(value));
  }

  void setFloat(NativeTable const& table, dbc::Row& row, std::string const& column, float value)
  {
    setCell(table, row, columnIndex(table, column), dbc::CellToString(static_cast<double>(value)));
  }

  std::map<std::uint32_t, double> colorKeys(std::vector<SkyColor> const& colors)
  {
    std::map<std::uint32_t, double> keys;
    for (auto const& key : colors)
    {
      unsigned rgb = 0;
      for (int component = 0; component < 3; ++component)
        rgb = (rgb << 8) | static_cast<unsigned>(std::lround(std::clamp(key.color[component], 0.f, 1.f) * 255.f));
      if (key.time < 0 || key.time >= DAY_DURATION || !keys.emplace(key.time, rgb).second)
        throw std::runtime_error("Lighting contains an invalid or duplicate time key.");
    }
    return keys;
  }

  void patchRetailLightData(LightingEdits& edits, NativeTable& data,
      unsigned source, unsigned target, std::vector<LightBand> const& bands)
  {
    if (source == target && std::none_of(bands.begin(), bands.end(), [](auto const& b) { return b.changed(); }))
      return;
    auto const relation = columnIndex(data, "LightParamID");
    auto const timeColumn = columnIndex(data, "Time");
    auto const idColumn = data.idColumn();
    std::map<unsigned, dbc::Row const*> originals;
    std::set<unsigned> times;
    for (auto const& row : data.table.rows)
    {
      if (readUInt(row, relation) != source) continue;
      auto time = readUInt(row, timeColumn);
      if (!originals.emplace(time, &row).second)
        throw std::runtime_error("Duplicate native LightData parameter/time.");
      times.insert(time);
    }
    if (originals.empty())
    {
      if (bands.empty()) return;
      throw std::runtime_error("The source light profile has no LightData rows.");
    }
    for (auto const& band : bands)
      for (auto const& [time, value] : band.keys)
        times.insert(time);
    if (times.size() > 16 && times.size() > originals.size())
      throw std::runtime_error("The lighting preview supports up to 16 distinct times per profile.");

    auto nextId = edits.nextId(data);
    for (auto time : times)
    {
      auto existing = originals.find(time);
      bool newTime = existing == originals.end();
      auto preceding = originals.upper_bound(time);
      auto const* original = (preceding == originals.begin() ? originals.rbegin()->second : std::prev(preceding)->second);
      auto row = *original;
      bool added = newTime || target != source;
      auto id = added ? nextId++ : readUInt(row, idColumn);
      if (added)
      {
        setCell(data, row, idColumn, std::to_string(id));
        setCell(data, row, relation, std::to_string(target));
        setCell(data, row, timeColumn, std::to_string(time));
      }
      if (newTime)
      {
        // A native time row covers all channels. Preserve their curves when
        // a key is inserted for just one color, and retain discrete values.
        auto left = preceding == originals.begin() ? std::prev(originals.end()) : std::prev(preceding);
        auto right = preceding == originals.end() ? originals.begin() : preceding;
        for (std::size_t column = 0; column < data.table.columns.size(); ++column)
        {
          auto const& field = data.table.columns[column];
          bool const packed = std::find(colorFields.begin(), colorFields.end(), field.name) != colorFields.end();
          bool const floating = field.type == dbc::ValueType::Float;
          if ((!packed && !floating) || left == right) continue;
          auto value = [&](auto const& sourceRow) {
            return floating ? std::get<double>(sourceRow.cells[column])
                            : static_cast<double>(readUInt(sourceRow, column));
          };
          double sample = Noggit::ClientData::sampleNativeLightBand(
              {{left->first, value(*left->second)}, {right->first, value(*right->second)}}, time, packed);
          if (floating)
            setCell(data, row, column, dbc::CellToString(sample));
          else
          {
            auto color = static_cast<unsigned>(sample);
            setCell(data, row, column, field.type == dbc::ValueType::SignedInteger
                ? std::to_string(static_cast<std::int32_t>(color)) : std::to_string(color));
          }
        }
      }
      for (auto const& band : bands)
      {
        if (band.keys.empty() || (!newTime && (!band.changed() ||
              (!band.oldKeys.contains(time) && !band.keys.contains(time))))) continue;
        auto column = columnIndex(data, band.field);
        auto rgb = static_cast<unsigned>(std::lround(sampleBand(band, time)));
        auto packed = (readUInt(row, column) & 0xff000000u) | rgb;
        auto text = data.table.columns[column].type == dbc::ValueType::SignedInteger
            ? std::to_string(static_cast<std::int32_t>(packed)) : std::to_string(packed);
        setCell(data, row, column, text);
      }
      edits.put(data, id, row, added, added ? nullptr : original);
    }
  }
}

std::vector<QStringList> Noggit::ClientData::supplementalRows(
    std::string const& name, std::string const& legacyCsv,
    std::vector<std::string> const& columns)
{
  std::vector<QStringList> rows;
  auto project = Noggit::Project::CurrentProject::get();
  if (project->projectVersion == Noggit::Project::ProjectVersion::RETAIL)
  {
    NativeTable native(name, true);
    std::vector<std::size_t> indices;
    for (auto const& column : columns) indices.push_back(columnIndex(native, column));
    rows.reserve(native.table.rows.size());
    for (auto const& row : native.table.rows)
    {
      QStringList values;
      for (auto index : indices)
        values.push_back(QString::fromStdString(dbc::CellToString(row.cells.at(index))));
      rows.push_back(std::move(values));
    }
  }
  else
  {
    auto configuration = Noggit::Application::NoggitApplication::instance()->getConfiguration();
    QFile file(QString::fromStdString(configuration->ApplicationNoggitDefinitionsPath + "/" + legacyCsv));
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
      throw std::runtime_error("Could not open supplemental CSV: " + legacyCsv);
    QTextStream input(&file);
    input.readLine();
    while (!input.atEnd())
    {
      auto values = input.readLine().split(',');
      rows.push_back(std::move(values));
    }
  }
  return rows;
}

std::uint32_t Noggit::ClientData::saveRetailLight(Sky const& light, int mapId, std::array<unsigned, 8>& profiles,
                                                 std::span<RetailZoneLightPointEdit const> zoneEdits)
{
  QLockFile lock(LightingEdits::lockPath());
  if (!lock.tryLock(0)) throw std::runtime_error("Could not lock the project's lighting file for saving.");
  LightingEdits edits;
  NativeTable lights("Light", true);
  bool const added = light.Id == 0;
  auto const id = added ? edits.nextId(lights) : static_cast<unsigned>(light.Id);
  auto const existing = lights.find(id);
  if (!added && (existing == lights.table.rows.end() ||
                 readUInt(*existing, columnIndex(lights, "ContinentID")) != static_cast<unsigned>(mapId)))
    throw std::runtime_error("This light is no longer present on the current map.");
  auto row = added ? emptyRow(lights, id) : *existing;
  if (added) setUInt(lights, row, "ContinentID", mapId);
  auto const coords = editorLightToRetail(light.pos);
  if (added || !light.global)
  {
    auto const previous = added ? std::optional<DBCFile::Record>{} : gLightDB.getByID(id);
    std::array<std::size_t, 3> const offsets{LightDB::PositionZ, LightDB::PositionX, LightDB::PositionY};
    std::array<float, 3> const positions{light.pos.z, light.pos.x, light.pos.y};
    bool positionChanged = added;
    for (int i = 0; !positionChanged && i < 3; ++i)
      positionChanged = previous->getFloat(offsets[i]) / 36.f != positions[i];
    if (positionChanged && (light.pos == glm::vec3(0.f) || coords == glm::vec3(0.f)))
      throw std::runtime_error("The zero position is reserved for the map's global light.");
    for (int i = 0; i < 3; ++i)
      if (added || previous->getFloat(offsets[i]) / 36.f != positions[i])
        setFloat(lights, row, "GameCoords[" + std::to_string(i) + "]", coords[i]);

    bool const innerChanged = added || previous->getFloat(LightDB::RadiusInner) / 36.f != light.r1;
    bool const outerChanged = added || previous->getFloat(LightDB::RadiusOuter) / 36.f != light.r2;
    // Some client lights have zero or reversed falloffs. Preserve those
    // authored values when the user only edits the position or the profile.
    if ((innerChanged || outerChanged) && (!std::isfinite(light.r1) || !std::isfinite(light.r2)
        || light.r1 < 0.f || light.r2 <= 0.f || light.r1 > light.r2))
      throw std::runtime_error("Use a nonnegative inner radius and a positive outer radius at least as large.");
    if (innerChanged)
      setFloat(lights, row, "GameFalloffStart", light.r1);
    if (outerChanged)
      setFloat(lights, row, "GameFalloffEnd", light.r2);
  }

  std::copy_n(light.skyParams, profiles.size(), profiles.begin());
  std::optional<NativeTable> params, data, skyboxes, stockParams, zonePoints;
  for (auto const& [slot, draft] : light.retailEdits())
  {
    auto const source = profiles.at(slot);
    auto const* baseline = light.getSavedParam(slot).value();
    std::vector<LightBand> bands;
    bool changed = draft.retailSkyboxEdited || draft.highlight_sky() != baseline->highlight_sky()
        || draft.glow() != baseline->glow() || draft.river_shallow_alpha() != baseline->river_shallow_alpha()
        || draft.river_deep_alpha() != baseline->river_deep_alpha()
        || draft.ocean_shallow_alpha() != baseline->ocean_shallow_alpha()
        || draft.ocean_deep_alpha() != baseline->ocean_deep_alpha();
    for (int i = 0; i < NUM_SkyColorNames; ++i)
    {
      auto const& old = baseline->colorRows[i];
      auto const& edited = draft.colorRows[i];
      if (old.size() == edited.size() && std::equal(old.begin(), old.end(), edited.begin(),
          [](auto const& a, auto const& b) { return a.time == b.time && a.color == b.color; }))
        continue;
      LightBand band{colorFields[i], colorKeys(edited), colorKeys(old), true};
      if (band.changed())
      {
        if (band.keys.empty()) throw std::runtime_error("A lighting color channel must retain a time key.");
        changed = true;
        bands.push_back(std::move(band));
      }
    }
    if (!changed) continue;
    if (!params)
    {
      params.emplace("LightParams", true);
      data.emplace("LightData", true);
    }
    auto original = params->find(source);
    if (original == params->table.rows.end()) throw std::runtime_error("The source light profile is missing.");

    // Reuse a private project profile. A shared or client-owned profile gets
    // a new ID so unrelated lights and other states retain their appearance.
    unsigned references = 0;
    for (std::size_t i = 0; i < profiles.size(); ++i)
    {
      auto column = columnIndex(lights, "LightParamsID[" + std::to_string(i) + "]");
      for (auto const& candidate : lights.table.rows)
        references += readUInt(candidate, column) == source;
    }
    if (params->previous && !stockParams) stockParams.emplace("LightParams", true, true);
    bool const clone = added || references != 1 || !stockParams || stockParams->find(source) != stockParams->table.rows.end();
    auto const target = clone ? edits.nextId(*params) : source;
    auto param = *original;
    if (clone) setCell(*params, param, params->idColumn(), std::to_string(target));
    if (draft.highlight_sky() != baseline->highlight_sky()) setUInt(*params, param, "HighlightSky", draft.highlight_sky());
    if (draft.glow() != baseline->glow()) setFloat(*params, param, "Glow", draft.glow());
    if (draft.river_shallow_alpha() != baseline->river_shallow_alpha())
      setFloat(*params, param, "WaterShallowAlpha", draft.river_shallow_alpha());
    if (draft.river_deep_alpha() != baseline->river_deep_alpha())
      setFloat(*params, param, "WaterDeepAlpha", draft.river_deep_alpha());
    if (draft.ocean_shallow_alpha() != baseline->ocean_shallow_alpha())
      setFloat(*params, param, "OceanShallowAlpha", draft.ocean_shallow_alpha());
    if (draft.ocean_deep_alpha() != baseline->ocean_deep_alpha())
      setFloat(*params, param, "OceanDeepAlpha", draft.ocean_deep_alpha());

    if (draft.retailSkyboxEdited)
    {
      unsigned boxId = 0;
      if (draft.skybox)
      {
        if (!skyboxes)
        {
          skyboxes.emplace("LightSkybox", true);
        }
        auto client = Noggit::Project::CurrentProject::get()->ClientData;
        auto key = draft.skybox->model->file_key();
        key.deduceOtherComponent(client->listfile());
        if (!key.hasFileDataID() || !client->exists(key))
          throw std::runtime_error("The skybox model needs a valid client FileDataID.");
        auto oldBox = skyboxes->find(readUInt(param, columnIndex(*params, "LightSkyboxID")));
        if (oldBox != skyboxes->table.rows.end()
            && readUInt(*oldBox, columnIndex(*skyboxes, "SkyboxFileDataID")) == key.fileDataID()
            && readUInt(*oldBox, columnIndex(*skyboxes, "Flags")) == static_cast<unsigned>(draft.skyboxFlags))
          boxId = readUInt(*oldBox, skyboxes->idColumn());
        else
        {
          boxId = edits.nextId(*skyboxes);
          auto box = oldBox == skyboxes->table.rows.end() ? emptyRow(*skyboxes, boxId) : *oldBox;
          setCell(*skyboxes, box, skyboxes->idColumn(), std::to_string(boxId));
          if (key.hasFilepath()) setCell(*skyboxes, box, columnIndex(*skyboxes, "Name"), key.filepath());
          setUInt(*skyboxes, box, "SkyboxFileDataID", key.fileDataID());
          setUInt(*skyboxes, box, "Flags", draft.skyboxFlags);
          edits.put(*skyboxes, boxId, box, true);
        }
      }
      setUInt(*params, param, "LightSkyboxID", boxId);
    }
    edits.put(*params, target, param, clone, clone ? nullptr : &*original);
    patchRetailLightData(edits, *data, source, target, bands);
    profiles[slot] = target;
  }

  for (std::size_t slot = 0; slot < profiles.size(); ++slot)
    if (added || profiles[slot] != light.skyParams[slot])
      setUInt(lights, row, "LightParamsID[" + std::to_string(slot) + "]", profiles[slot]);
  edits.put(lights, id, row, added, added ? nullptr : &*existing);
  if (!zoneEdits.empty())
  {
    auto& points = zonePoints.emplace("ZoneLightPoint", true);
    for (auto const& edit : zoneEdits)
    {
      auto const point = points.find(edit.id);
      if (point == points.table.rows.end())
        throw std::runtime_error("ZoneLightPoint " + std::to_string(edit.id) + " is no longer present.");
      auto updated = *point;
      auto updateAxis = [&](std::string const& column, float editorPosition, float savedPosition)
      {
        if (editorPosition == savedPosition) return;
        auto const nativePosition = std::get<double>(point->cells[columnIndex(points, column)]);
        auto const diskPosition = ZEROPOINT - static_cast<float>(nativePosition);
        if (diskPosition == editorPosition) return;
        if (diskPosition != savedPosition)
          throw std::runtime_error("ZoneLightPoint " + std::to_string(edit.id)
            + " changed on disk. Reopen the map before editing the same vertex coordinate.");
        setFloat(points, updated, column, ZEROPOINT - editorPosition);
      };
      updateAxis("Pos[0]", edit.editorZ, edit.savedEditorZ);
      updateAxis("Pos[1]", edit.editorX, edit.savedEditorX);
      edits.put(points, edit.id, updated, false, &*point);
    }
  }
  edits.commit();
  return id;
}

void Noggit::ClientData::removeRetailLight(unsigned id, int mapId)
{
  QLockFile lock(LightingEdits::lockPath());
  if (!lock.tryLock(0)) throw std::runtime_error("Could not lock the project's lighting file for saving.");
  LightingEdits edits;
  NativeTable lights("Light", true);
  auto light = lights.find(id);
  if (light == lights.table.rows.end() ||
      readUInt(*light, columnIndex(lights, "ContinentID")) != static_cast<unsigned>(mapId))
    throw std::runtime_error("This light is no longer present on the current map.");
  if (std::get<double>(light->cells[columnIndex(lights, "GameCoords[0]")]) == 0.0 &&
      std::get<double>(light->cells[columnIndex(lights, "GameCoords[1]")]) == 0.0 &&
      std::get<double>(light->cells[columnIndex(lights, "GameCoords[2]")]) == 0.0)
    throw std::runtime_error("The map's global light cannot be removed.");
  NativeTable zones("ZoneLight", true);
  auto lightColumn = columnIndex(zones, "LightID");
  if (std::any_of(zones.table.rows.begin(), zones.table.rows.end(), [&](auto const& zone) {
    return readUInt(zone, lightColumn) == id;
  })) throw std::runtime_error("This light is referenced by a ZoneLight polygon.");
  edits.pending[&lights].removed.insert(id);
  edits.commit();
}

Noggit::ClientData::RetailLightingExportResult Noggit::ClientData::exportRetailLightingHotfix(
    RetailLightingExportOptions const& options)
{
  auto const* project = Noggit::Project::CurrentProject::get();
  if (project->projectVersion != Noggit::Project::ProjectVersion::RETAIL)
    throw std::runtime_error("TrinityCore lighting export requires a Retail project.");
  if (options.outputFile.isEmpty() || !options.outputFile.endsWith(".sql", Qt::CaseInsensitive))
    throw std::runtime_error("Choose a .sql destination for the TrinityCore edits.");
  QLockFile lock(LightingEdits::lockPath());
  if (!lock.tryLock(0)) throw std::runtime_error("The project's lighting changes are being saved. Retry the export.");
  auto tables = lightingDiff();
  auto output = makeRetailLightingHotfixSql(tables, options,
    Noggit::Project::CurrentProject::get()->buildId());
  if (!QDir().mkpath(QFileInfo(options.outputFile).absolutePath()))
    throw std::runtime_error("Could not create the TrinityCore hotfix export directory.");
  QSaveFile destination(options.outputFile);
  destination.setDirectWriteFallback(false);
  if (!destination.open(QIODevice::WriteOnly) || destination.write(output.sql) != output.sql.size() || !destination.commit())
    throw std::runtime_error("Could not export the TrinityCore hotfix: " + destination.errorString().toStdString());
  return output.result;
}

Noggit::ClientData::RetailLightingChangeSummary Noggit::ClientData::retailLightingChangeSummary()
{
  RetailLightingChangeSummary summary;
  QLockFile lock(LightingEdits::lockPath());
  if (!lock.tryLock(0)) throw std::runtime_error("Lighting is being saved.");
  for (auto const& table : lightingDiff())
    for (auto const& [id, operation] : table.operations)
    {
      if (operation == "add") ++summary.added;
      else if (operation == "update") ++summary.updated;
      else if (operation == "delete") ++summary.removed;
    }
  return summary;
}

bool Noggit::ClientData::saveModernMapDB2(std::uint32_t map_id, QWidget* parent)
{
  NativeTable map;
  auto found = map.find(map_id);
  bool const created = found == map.table.rows.end();
  if (created)
  {
    dbc::Row row;
    row.stableId = map.table.nextStableId++;
    for (auto const& column : map.table.columns) row.cells.push_back(defaultValue(column));
    map.table.rows.push_back(std::move(row));
    found = std::prev(map.table.rows.end());
  }
  auto& row = *found;
  std::unordered_set<std::string> wizardFields;
  auto set = [&](std::string const& name, std::string const& value, bool wizard = true) {
    auto column = std::find_if(map.table.columns.begin(), map.table.columns.end(),
                              [&](auto const& c) { return c.name == name; });
    if (column == map.table.columns.end()) return;
    std::string error;
    if (!parseCell(row.cells[column - map.table.columns.begin()], *column, value, error))
      throw std::runtime_error(name + ": " + error);
    if (wizard) wizardFields.insert(name);
  };
  auto legacy = gMapDB.getByID(map_id);
  set("ID", std::to_string(map_id));
  set("Directory", legacy.getString(MapDB::InternalName));
  set("MapName_lang", legacy.getLocalizedString(MapDB::Name));
  set("MapDescription1_lang", legacy.getLocalizedString(MapDB::MapDescriptionAlliance));
  set("MapDescription0_lang", legacy.getLocalizedString(MapDB::MapDescriptionHorde));
  for (auto const& field : {std::pair{"InstanceType", MapDB::AreaType}, {"AreaTableID", MapDB::AreaTableID},
                           {"LoadingScreenID", MapDB::LoadingScreen}, {"CorpseMapID", MapDB::corpseMapID},
                           {"TimeOfDayOverride", MapDB::TimeOfDayOverride}, {"ExpansionID", MapDB::ExpansionID},
                           {"RaidOffset", MapDB::RaidOffset}, {"MaxPlayers", MapDB::NumberOfPlayers}})
    set(field.first, std::to_string(legacy.getInt(field.second)));
  for (auto const& field : {std::pair{"MinimapIconScale", MapDB::minimapIconScale},
                           {"Corpse[0]", MapDB::corpseX}, {"Corpse[1]", MapDB::corpseY},
                           {"CorpseX", MapDB::corpseX}, {"CorpseY", MapDB::corpseY}})
    set(field.first, dbc::CellToString(static_cast<double>(legacy.getFloat(field.second))));
  // The legacy wizard controls only bit 4, not the other modern Flags bits.
  for (auto const& name : {"Flags", "Flags[0]"})
  {
    auto col = std::find_if(map.table.columns.begin(), map.table.columns.end(),
                           [&](auto const& c) { return c.name == name; });
    if (col != map.table.columns.end())
    {
      auto bits = std::stoll(dbc::CellToString(row.cells[col - map.table.columns.begin()]));
      set(name, std::to_string((bits & ~16LL) | (legacy.getUInt(MapDB::Flags) & 16u)));
    }
  }
  if (created)
  {
    set("ParentMapID", "-1", false);
    set("CosmeticParentMapID", "-1", false);
    auto directory = std::string(legacy.getString(MapDB::InternalName));
    auto project = Noggit::Project::CurrentProject::get();
    auto id = project->ClientData->listfile()->getFileDataID(
        BlizzardArchive::ClientData::normalizeFilenameInternal("world/maps/" + directory + "/" + directory + ".wdt"));
    set("WdtFileDataID", std::to_string(id), false);
  }

  QDialog dialog(parent);
  dialog.setWindowTitle(QObject::tr("Map.db2 - native schema"));
  dialog.resize(720, 640);
  auto layout = new QVBoxLayout(&dialog);
  auto fields = new QTableWidget(static_cast<int>(map.table.columns.size()), 2, &dialog);
  fields->setHorizontalHeaderLabels({"Field", "Value"});
  fields->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
  for (int i = 0; i < fields->rowCount(); ++i)
  {
    auto const& column = map.table.columns[i];
    auto label = new QTableWidgetItem(QString::fromStdString(column.name));
    label->setFlags(label->flags() & ~Qt::ItemIsEditable);
    fields->setItem(i, 0, label);
    auto value = new QTableWidgetItem(QString::fromStdString(dbc::CellToString(row.cells[i])));
    if (wizardFields.contains(column.name)) value->setFlags(value->flags() & ~Qt::ItemIsEditable);
    fields->setItem(i, 1, value);
  }
  layout->addWidget(fields);
  auto buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
  layout->addWidget(buttons);
  QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
    auto cells = row.cells;
    std::string error;
    for (int i = 0; i < fields->rowCount(); ++i)
      if (!parseCell(cells[i], map.table.columns[i],
                                 fields->item(i, 1)->text().toStdString(), error))
      {
        QMessageBox::warning(&dialog, QObject::tr("Invalid Map field"), QString::fromStdString(map.table.columns[i].name + ": " + error));
        return;
      }
    row.cells = std::move(cells);
    dialog.accept();
  });
  if (dialog.exec() != QDialog::Accepted) return false;
  map.commit();
  return true;
}

namespace
{
  std::size_t mapCopyColumn(NativeTable const& map, std::string const& name)
  {
    auto field = std::find_if(map.table.columns.begin(), map.table.columns.end(),
                              [&](auto const& column) { return column.name == name; });
    if (field == map.table.columns.end()) throw std::runtime_error("Map.db2 has no " + name + " field.");
    return static_cast<std::size_t>(field - map.table.columns.begin());
  }

  void checkCopyDestination(NativeTable& map, std::uint32_t id, std::string const& directory)
  {
    if (!id || id > 32767 || map.find(id) != map.table.rows.end())
      throw std::runtime_error("Choose a free Map ID from 1 to 32767.");
    auto column = mapCopyColumn(map, "Directory");
    auto name = QString::fromStdString(directory);
    if (std::any_of(map.table.rows.begin(), map.table.rows.end(), [&](auto const& row) {
          return name.compare(QString::fromStdString(dbc::CellToString(row.cells.at(column))),
                              Qt::CaseInsensitive) == 0;
        }))
      throw std::runtime_error("This map directory is already registered in Map.db2.");
  }
}

Noggit::ClientData::MapCopyInfo Noggit::ClientData::mapCopyInfo(std::uint32_t id)
{
  NativeTable map("Map", true);
  auto row = map.find(id);
  if (row == map.table.rows.end()) throw std::runtime_error("Map ID " + std::to_string(id) + " was not found.");
  auto directory = dbc::CellToString(row->cells.at(mapCopyColumn(map, "Directory")));
  auto wdt = dbc::CellToString(row->cells.at(mapCopyColumn(map, "WdtFileDataID")));
  return {directory, static_cast<std::uint32_t>(std::stoul(wdt))};
}

int Noggit::ClientData::suggestMapCopyId()
{
  NativeTable map("Map", true);
  std::set<std::uint32_t> used;
  auto col = map.idColumn();
  for (auto const& row : map.table.rows)
    used.insert(static_cast<std::uint32_t>(std::stoul(dbc::CellToString(row.cells.at(col)))));
  for (int id = 2000; id <= 32767; ++id)
    if (!used.contains(id)) return id;
  for (int id = 1; id < 2000; ++id)
    if (!used.contains(id)) return id;
  throw std::runtime_error("There is no free Map ID.");
}

void Noggit::ClientData::checkMapCopyDestination(std::uint32_t id, std::string const& directory)
{
  NativeTable map("Map", true);
  checkCopyDestination(map, id, directory);
}

void Noggit::ClientData::duplicateModernMapDB2(std::uint32_t sourceId, std::uint32_t targetId,
                                               std::string const& directory,
                                               std::string const& displayName, std::uint32_t wdtId)
{
  NativeTable map;
  checkCopyDestination(map, targetId, directory);
  auto source = map.find(sourceId);
  if (source == map.table.rows.end()) throw std::runtime_error("Source map was not found.");
  auto row = *source;
  row.stableId = map.table.nextStableId++;
  auto set = [&](std::size_t index, std::string const& value) {
    std::string error;
    if (!parseCell(row.cells.at(index), map.table.columns.at(index), value, error))
      throw std::runtime_error(error);
  };
  set(map.idColumn(), std::to_string(targetId));
  set(mapCopyColumn(map, "Directory"), directory);
  set(mapCopyColumn(map, "MapName_lang"), displayName);
  set(mapCopyColumn(map, "WdtFileDataID"), std::to_string(wdtId));
  for (auto field : {"ParentMapID", "CosmeticParentMapID", "CorpseMapID"})
  {
    auto col = std::find_if(map.table.columns.begin(), map.table.columns.end(),
                            [&](auto const& c) { return c.name == field; });
    if (col == map.table.columns.end()) continue;
    auto index = static_cast<std::size_t>(col - map.table.columns.begin());
    if (dbc::CellToString(row.cells.at(index)) == std::to_string(sourceId))
      set(index, std::to_string(targetId));
  }
  map.table.rows.push_back(std::move(row));

  // The legacy adapter still serves some editor views. Keep its string table
  // intact while copying the source record into that adapter.
  auto previous = DBCFile::createNew("DBFilesClient\\Map.dbc", 66, 66 * sizeof(std::uint32_t));
  previous.overwriteWith(gMapDB);
  try
  {
    auto adapterSource = previous.getByID(sourceId);
    auto adapterTarget = gMapDB.addRecord(targetId);
    for (std::size_t i = 1; i < previous.getFieldCount(); ++i)
      adapterTarget.write(i, adapterSource.getUInt(i));
    adapterTarget.writeString(MapDB::InternalName, directory);
    for (std::size_t locale = 0; locale < 16; ++locale) adapterTarget.write(MapDB::Name + locale, 0u);
    adapterTarget.writeLocalizedString(MapDB::Name, displayName, 0);
    if (adapterTarget.getInt(MapDB::corpseMapID) == static_cast<int>(sourceId))
      adapterTarget.write(MapDB::corpseMapID, targetId);
    map.commit();
  }
  catch (...)
  {
    gMapDB.overwriteWith(previous);
    throw;
  }
  Noggit::ClientDatabase::invalidateClientTable("Map");
}

void Noggit::ClientData::removeModernMapDB2(std::uint32_t map_id)
{
  NativeTable map;
  auto row = map.find(map_id);
  if (row == map.table.rows.end()) throw std::runtime_error("Map.db2 record was not found.");
  map.table.rows.erase(row);
  map.commit();
}

void Noggit::ClientData::saveModernEditorDB2(DBCFile& legacy, std::string const& filename)
{
  auto leaf = filename.substr(filename.find_last_of("/\\") + 1);
  auto name = leaf.substr(0, leaf.find_last_of('.'));
  if (name == "LightIntBand" || name == "LightFloatBand") { saveLightData(); return; }
  saveEditorTable(legacy, name);
}

bool Noggit::ClientData::saveEditorDatabase(DBCFile& table, QWidget* parent)
{
  try { table.save(); return true; }
  catch (std::exception const& error)
  {
    LogError << "[ModernDB2] Editor database save failed: " << error.what() << std::endl;
    QMessageBox::warning(parent, QObject::tr("Database save failed"), QString::fromUtf8(error.what()));
    return false;
  }
}

bool Noggit::ClientData::loadModernWMOAreaDB2()
{
  try
  {
    // The native WDC codec supports the Retail layout without the legacy
    // record-buffer overflow. Build an in-memory view, never a replacement DB2.
    NativeTable native("WMOAreaTable", true);
    auto const id_column = native.idColumn();
    std::vector<unsigned int> ids;
    ids.reserve(native.table.rows.size());
    for (auto const& row : native.table.rows)
      ids.push_back(std::stoul(dbc::CellToString(row.cells.at(id_column))));
    auto out = DBCFile::createNewWithIds("DBFilesClient\\WMOAreaTable.dbc", 28, 112, ids);
    std::array<std::pair<std::size_t, char const*>, 10> const fields = {{{
      WMOAreaTableDB::WmoId, "WMOID"}, {WMOAreaTableDB::NameSetId, "NameSetID"},
      {WMOAreaTableDB::WMOGroupID, "WMOGroupID"},
      {WMOAreaTableDB::SoundProviderPreferences, "SoundProviderPref"},
      {WMOAreaTableDB::UnderwaterSoundProviderPreferences, "SoundProviderPrefUnderwater"},
      {WMOAreaTableDB::SoundAmbience, "AmbienceID"}, {WMOAreaTableDB::ZoneMusic, "ZoneMusic"},
      {WMOAreaTableDB::ZoneIntroMusicTable, "IntroSound"}, {WMOAreaTableDB::Flags, "Flags"},
      {WMOAreaTableDB::AreaTableRefId, "AreaTableID"}}};
    std::array<std::size_t, 10> columns;
    for (std::size_t i = 0; i < fields.size(); ++i)
      columns[i] = columnIndex(native, fields[i].second);
    auto const name_column = columnIndex(native, "AreaName_lang");
    for (std::size_t i = 0; i < native.table.rows.size(); ++i)
    {
      auto const& row = native.table.rows[i];
      auto record = out.getRecord(i);
      for (std::size_t field = 0; field < fields.size(); ++field)
        record.write(fields[field].first,
          static_cast<std::uint32_t>(std::stoll(dbc::CellToString(row.cells.at(columns[field])))));
      record.writeLocalizedString(WMOAreaTableDB::Name,
        dbc::CellToString(row.cells.at(name_column)), 0);
    }
    gWMOAreaTableDB.overwriteWith(out);
    Log << "[ModernDB2][WMOAreaTable] Native editor view ready: " << ids.size() << " rows" << std::endl;
    return true;
  }
  catch (std::exception const& error)
  {
    LogError << "[ModernDB2][WMOAreaTable] " << error.what() << std::endl;
    return false;
  }
}

namespace
{
  void loadLiquidProfiles(NativeTable const& table)
  {
    using namespace Noggit::ClientData::Liquid;
    auto const id = table.idColumn();
    auto const material = columnIndex(table, "MaterialID");
    auto const maxDepth = columnIndex(table, "MaxDarkenDepth");
    auto const fog = columnIndex(table, "FogDarkenIntensity");
    auto const amb = columnIndex(table, "AmbDarkenIntensity");
    auto const dir = columnIndex(table, "DirDarkenIntensity");
    auto columns = [&](std::string const& name, unsigned count) {
      std::vector<std::size_t> indices;
      for (unsigned i = 0; i < count; ++i)
        indices.push_back(columnIndex(table, name + "[" + std::to_string(i) + "]"));
      return indices;
    };
    auto const names = columns("Texture", 6), counts = columns("FrameCountTexture", 6);
    auto const colors = columns("Color", 3), params = columns("Float", 38);
    auto integer = [](dbc::Row const& row, std::size_t column) {
      auto const& value = row.cells.at(column);
      if (auto number = std::get_if<std::uint64_t>(&value)) return static_cast<unsigned>(*number);
      return static_cast<unsigned>(std::get<std::int64_t>(value));
    };
    for (auto const& row : table.table.rows)
    {
      try
      {
        auto number = [&](std::size_t column) {
          float value = static_cast<float>(std::get<double>(row.cells.at(column)));
          if (!std::isfinite(value)) throw std::runtime_error("non-finite liquid parameter");
          return value;
        };
        Profile data;
        data.material = integer(row, material);
        for (std::size_t i = 0; i < names.size(); ++i)
          data.textures[i] = {std::get<std::string>(row.cells.at(names[i])), integer(row, counts[i])};
        for (std::size_t i = 0; i < colors.size(); ++i) data.colors[i] = integer(row, colors[i]);
        for (std::size_t i = 0; i < params.size(); ++i) data.parameters[i] = number(params[i]);
        data.maxDarkenDepth = number(maxDepth);
        data.fogDarken = number(fog);
        data.ambientDarken = number(amb);
        data.directDarken = number(dir);
        profiles.emplace(integer(row, id), std::move(data));
      }
      catch (std::exception const& error)
      {
        LogError << "[ModernDB2][Liquid] Invalid profile " << dbc::CellToString(row.cells.at(id))
                 << ": " << error.what() << std::endl;
      }
    }

    // Not all CASC assets have names in the listfile. Read the native relation
    // before resolving names. Older clients may only have Texture[] paths.
    NativeTable refs("LiquidTypeXTexture", true);
    auto const owner = columnIndex(refs, "LiquidTypeID");
    auto const file = columnIndex(refs, "FileDataID");
    auto const index = columnIndex(refs, "OrderIndex");
    auto const type = columnIndex(refs, "Type");
    for (auto const& row : refs.table.rows)
    {
      auto profile = profiles.find(integer(row, owner));
      if (profile == profiles.end()) continue;
      auto const slot = integer(row, index);
      auto const kind = static_cast<std::int8_t>(integer(row, type));
      profile->second.references.emplace(slot, Reference{integer(row, file), kind});
    }
    Log << "[ModernDB2][Liquid] " << profiles.size() << " material profiles, "
        << refs.table.rows.size() << " ordered texture references." << std::endl;
  }
}

void Noggit::ClientData::loadRetailLiquidDB2()
{
  using namespace Noggit::Formats::ADT;
  Liquid::profiles.clear();
  RetailLiquid::vertex_formats = {{1,0},{2,2},{3,1},{4,1},{5,0}};
  RetailLiquid::default_objects = {{2,42}};
  try
  {
    auto pairs = [](NativeTable const& table, std::string const& field) {
      auto id = table.idColumn(), value = columnIndex(table,field);
      std::map<unsigned,unsigned> result;
      for (auto const& row : table.table.rows)
        result.emplace(static_cast<unsigned>(std::stoul(dbc::CellToString(row.cells.at(id)))),
                       static_cast<unsigned>(std::stoul(dbc::CellToString(row.cells.at(value)))));
      return result;
    };
    NativeTable liquidTypes("LiquidType", true);
    auto types = pairs(liquidTypes, "MaterialID");
    try { loadLiquidProfiles(liquidTypes); }
    catch (std::exception const& error)
    {
      LogError << "[ModernDB2][Liquid] " << error.what() << "; " << Liquid::profiles.size()
               << " profiles available for path-based texture resolution." << std::endl;
    }
    auto materials = pairs(NativeTable("LiquidMaterial", true), "LVF");
    // Default object IDs are only needed for new layers. A missing
    // LiquidObject layout must not discard the decoded vertex formats.
    std::map<unsigned, unsigned> objects;
    try
    {
      objects = pairs(NativeTable("LiquidObject", true), "LiquidTypeID");
    }
    catch (std::exception const& error)
    {
      LogError << "[ModernDB2][Liquid] " << error.what()
               << "; using built-in default liquid objects." << std::endl;
    }
    auto formats = RetailLiquid::vertex_formats, defaults = RetailLiquid::default_objects;
    for (auto const& [type,material] : types)
      if (materials.count(material) && materials.at(material) <= 5) formats[type] = materials.at(material);
    formats[2] = 2;
    RetailLiquid::vertex_formats = std::move(formats);
    for (auto const& [id,type] : objects)
      if (type && id >= 42 && id <= 65535 && (!defaults.count(type) || id < defaults.at(type)))
        defaults[type] = id;
    defaults[2] = 42;
    RetailLiquid::default_objects = std::move(defaults);
    Log << "[ModernDB2][Liquid] Loaded " << RetailLiquid::vertex_formats.size()
        << " vertex layouts and " << RetailLiquid::default_objects.size()
        << " default liquid objects." << std::endl;
  }
  catch (std::exception const& error)
  {
    LogError << "[ModernDB2][Liquid] " << error.what()
             << "; new liquid types without reference metadata will remain pending." << std::endl;
  }
}

void Noggit::ClientData::loadModernEditorSoundDB2()
{
  try
  {
    NativeTable preferences("SoundProviderPreferences", true);
    auto out = DBCFile::createNew("DBFilesClient\\SoundProviderPreferences.dbc", 2, 8);
    auto description = columnIndex(preferences, "Description");
    for (auto const& row : preferences.table.rows)
    {
      auto record = out.addRecord(std::stoul(dbc::CellToString(row.cells[preferences.idColumn()])));
      record.writeString(1, dbc::CellToString(row.cells[description]));
    }
    gSoundProviderPreferencesDB.overwriteWith(out);
  }
  catch (std::exception const& error)
  {
    LogError << "[ModernDB2][SoundProviderPreferences] " << error.what() << std::endl;
  }
  try
  {
    // A read-only compatibility view supplies SoundKit IDs to the existing
    // ambience/music pickers. It must never be written as SoundEntries.dbc.
    NativeTable kits("SoundKit", true);
    Log << "[ModernDB2][SoundKit] Building editor view" << std::endl;
    std::vector<unsigned int> ids;
    ids.reserve(kits.table.rows.size());
    auto const id_column = kits.idColumn();
    for (auto const& row : kits.table.rows)
    {
      auto const id = std::stoull(dbc::CellToString(row.cells.at(id_column)));
      if (id > std::numeric_limits<unsigned int>::max())
        throw std::out_of_range("SoundKit ID exceeds the legacy view's range");
      ids.push_back(static_cast<unsigned int>(id));
    }
    auto out = DBCFile::createNewWithIds("DBFilesClient\\SoundEntries.dbc", 30, 120, ids);
    std::array<EditorField, 8> const fields = {{{1,"SoundType"},{24,"VolumeFloat",LegacyKind::Float},
        {25,"Flags"},{26,"MinDistance",LegacyKind::Float},{27,"DistanceCutoff",LegacyKind::Float},
        {28,"EAXDef"},{29,"SoundKitAdvancedID"},{0,"ID"}}};
    std::array<std::size_t, 8> columns;
    for (std::size_t i = 0; i < fields.size(); ++i)
      columns[i] = columnIndex(kits, fields[i].name);
    for (std::size_t i = 0; i < kits.table.rows.size(); ++i)
    {
      auto const& row = kits.table.rows[i];
      auto record = out.getRecord(i);
      record.writeString(2, "SoundKit " + std::to_string(ids[i]));
      for (std::size_t f = 0; f < fields.size(); ++f)
      {
        auto const& field = fields[f];
        auto const value = dbc::CellToString(row.cells.at(columns[f]));
        if (field.kind == LegacyKind::Float) record.write(field.offset, std::stof(value));
        else record.write(field.offset, static_cast<std::uint32_t>(std::stoul(value)));
      }
    }
    gSoundEntriesDB.overwriteWith(out);
    Log << "[ModernDB2][SoundKit] Editor view ready" << std::endl;
  }
  catch (std::exception const& error)
  {
    LogError << "[ModernDB2][SoundKit] " << error.what() << std::endl;
  }
  for (auto const& entry : {std::pair{"SoundAmbience", static_cast<DBCFile*>(&gSoundAmbienceDB)},
                           {"ZoneMusic", static_cast<DBCFile*>(&gZoneMusicDB)},
                           {"ZoneIntroMusicTable", static_cast<DBCFile*>(&gZoneIntroMusicTableDB)}})
  {
    try
    {
      NativeTable native(entry.first);
      auto fields = editorFields(entry.first);
      auto count = entry.second->getFieldCount();
      if (!count) count = std::string(entry.first) == "SoundAmbience" ? 3 : std::string(entry.first) == "ZoneMusic" ? 8 : 5;
      auto out = DBCFile::createNew(std::string("DBFilesClient\\") + entry.first + ".dbc", count, count * 4);
      for (auto const& row : native.table.rows)
      {
        auto record = out.addRecord(std::stoul(dbc::CellToString(row.cells[native.idColumn()])));
        for (auto const& field : fields)
        {
          auto const value = dbc::CellToString(row.cells[columnIndex(native, field.name)]);
          if (field.kind == LegacyKind::String) record.writeString(field.offset, value);
          else record.write(field.offset, static_cast<std::uint32_t>(std::stoul(value)));
        }
      }
      entry.second->overwriteWith(out);
    }
    catch (std::exception const& e)
    {
      LogError << "[ModernDB2][Sound] " << e.what() << std::endl;
    }
  }
}
