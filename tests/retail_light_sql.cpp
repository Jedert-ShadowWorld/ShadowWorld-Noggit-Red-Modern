#include <noggit/client_data/RetailLightingHotfixSql.hpp>
#include <formats/BinaryTable.h>
#include <schema/DbdParser.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <iostream>
#include <algorithm>
#include <limits>
#include <stdexcept>

using namespace Noggit::ClientData;

namespace
{
  void require(bool condition, char const* message)
  {
    if (!condition) throw std::runtime_error(message);
  }

  template<class Function> void rejected(Function action, char const* message)
  {
    try { action(); }
    catch (std::exception const&) { return; }
    throw std::runtime_error(message);
  }

  void write(QDir const& root, QString const& name, QByteArray const& bytes)
  {
    auto const fileName = root.filePath(name);
    QDir().mkpath(QFileInfo(fileName).absolutePath());
    QFile file(fileName);
    require(file.open(QIODevice::WriteOnly), "Cannot open source fixture");
    require(file.write(bytes) == bytes.size(), "Cannot write source fixture");
  }

  dbc::Column column(std::string name, dbc::ValueType type, unsigned width, unsigned physical, bool id = false)
  {
    dbc::Column value;
    value.name = name;
    value.type = type;
    value.storageBits = width;
    value.physicalField = physical;
    value.id = id;
    value.nonInline = id;
    return value;
  }

  LightingSqlTable light()
  {
    LightingSqlTable result;
    result.name = "Light";
    result.tableHash = 0x12345678;
    result.layoutHash = 0x10203040;
    result.operations = {{42, "update"}, {43, "add"}, {44, "delete"}};
    result.data.columns = {
      column("ID", dbc::ValueType::UnsignedInteger, 32, UINT32_MAX, true),
      column("Position", dbc::ValueType::Float, 32, 0),
      column("Flags", dbc::ValueType::UnsignedInteger, 32, 1),
      column("Name", dbc::ValueType::String, 0, 2)
    };
    result.data.rows = {
      {1, {std::uint64_t{42}, 1.25, std::uint64_t{0xffffffff}, std::string{"name'\\; DROP TABLE light;"}}},
      {2, {std::uint64_t{43}, 2.5, std::uint64_t{7}, std::string{"unchanged value"}}}
    };
    return result;
  }

  LightingSqlTable lightData()
  {
    LightingSqlTable result;
    result.name = "LightData";
    result.tableHash = 0x87654321;
    result.layoutHash = 0x40302010;
    result.operations = {{10, "add"}};
    result.data.columns = {
      column("ID", dbc::ValueType::UnsignedInteger, 32, UINT32_MAX, true),
      column("Brightness", dbc::ValueType::Float, 32, 0),
      column("LightParamID", dbc::ValueType::UnsignedInteger, 16, 1)
    };
    result.data.rows = {{1, {std::uint64_t{10}, 0.75, std::uint64_t{257}}}};
    return result;
  }

  LightingSqlTable lightParams()
  {
    LightingSqlTable result;
    result.name = "LightParams";
    result.data.columns = {column("ID", dbc::ValueType::UnsignedInteger, 32, UINT32_MAX, true)};
    result.data.rows = {{1, {std::uint64_t{257}}}};
    return result;
  }

  LightingSqlTable zoneLight()
  {
    LightingSqlTable result;
    result.name = "ZoneLight";
    result.data.columns = {column("ID", dbc::ValueType::UnsignedInteger, 32, UINT32_MAX, true)};
    result.data.rows = {{1, {std::uint64_t{158}}}};
    return result;
  }

  LightingSqlTable zoneLightPoint()
  {
    LightingSqlTable result;
    result.name = "ZoneLightPoint";
    result.tableHash = 0x11223344;
    result.layoutHash = 0xDE2377FB;
    result.operations = {{71, "update"}};
    result.data.columns = {
      column("ID", dbc::ValueType::UnsignedInteger, 32, UINT32_MAX, true),
      column("Pos[0]", dbc::ValueType::Float, 32, 0),
      column("Pos[1]", dbc::ValueType::Float, 32, 0),
      column("PointOrder", dbc::ValueType::UnsignedInteger, 8, 1),
      column("ZoneLightID", dbc::ValueType::SignedInteger, 32, UINT32_MAX)
    };
    result.data.columns[2].arrayIndex = 1;
    result.data.columns[4].relation = true;
    result.data.columns[4].nonInline = true;
    result.data.rows = {{1, {std::uint64_t{71}, 1.25, -2.5, std::uint64_t{3}, std::int64_t{158}}}};
    return result;
  }
}

int main(int argc, char** argv)
{
  QCoreApplication app(argc, argv);
  try
  {
    if ((argc == 6 || argc == 7) && QString::fromLocal8Bit(argv[1]) == "--native")
    {
      std::vector<LightingSqlTable> tables;
      for (std::string const name : {"Light", "LightData", "LightParams", "LightSkybox"})
      {
        auto const file = std::filesystem::path(QDir(QString::fromLocal8Bit(argv[3])).filePath(QString::fromStdString(name + ".db2")).toStdWString());
        auto const definition = std::filesystem::path(QDir(QString::fromLocal8Bit(argv[4])).filePath(QString::fromStdString(name + ".dbd")).toStdWString());
        std::string error;
        auto const header = dbc::InspectHeader(file, error);
        auto const schema = dbc::DbdParser::Parse(definition, error);
        require(schema.has_value(), "Native corpus definition missing");
        auto const selection = dbc::SelectSchema(*schema, dbc::Profile(dbc::GameVersion::Forever), {}, header.layoutHash, error);
        require(selection.has_value(), "Native corpus layout missing");
        auto data = dbc::BinaryTableCodec::LoadWdc(file, dbc::FlattenForWdc5(*schema, selection->version), error);
        if (!data) throw std::runtime_error(error);
        auto const id = std::find_if(data->columns.begin(), data->columns.end(), [](auto const& col) { return col.id; }) - data->columns.begin();
        require(!data->rows.empty(), "Native corpus table empty");
        LightingSqlTable table;
        table.name = name;
        table.tableHash = header.tableHash;
        table.layoutHash = header.layoutHash.value_or(0);
        table.operations.emplace(static_cast<std::uint32_t>(std::stoul(dbc::CellToString(data->rows.front().cells[id]))), "update");
        table.data = std::move(*data);
        tables.push_back(std::move(table));
      }
      auto const output = makeRetailLightingHotfixSql(tables, {QString::fromLocal8Bit(argv[2]), {}, 2000000000, 2000000000, 2000000003}, argc == 7 ? std::stoul(argv[6]) : 70575);
      QFile exported(QString::fromLocal8Bit(argv[5]));
      require(exported.open(QIODevice::WriteOnly), "Cannot emit native acceptance SQL");
      require(exported.write(output.sql) == output.sql.size(), "Cannot write native acceptance SQL");
      std::cout << "Native lighting/core compatibility passed, records=" << output.result.records
        << ", blobs=" << output.result.blobTables.join(',').toStdString() << '\n';
      return 0;
    }
    QTemporaryDir temp;
    require(temp.isValid(), "Temporary core unavailable");
    QDir core(temp.path());
    write(core, "src/server/game/DataStores/DB2Metadata.h", R"(
struct LightMeta
{
  DB2MetaField Fields[3] = {
    { .Type = FT_FLOAT, .ArraySize = 1, .IsSigned = true },
    { .Type = FT_INT, .ArraySize = 1, .IsSigned = true },
    { .Type = FT_STRING_NOT_LOCALIZED, .ArraySize = 1, .IsSigned = true }
  };
  DB2Meta Instance = { .IndexField = -1, .LayoutHash = 0x10203040 };
};
struct LightDataMeta
{
  DB2MetaField Fields[2] = {
    { .Type = FT_FLOAT, .ArraySize = 1, .IsSigned = true },
    { .Type = FT_SHORT, .ArraySize = 1, .IsSigned = false }
  };
  DB2Meta Instance = { .IndexField = -1, .LayoutHash = 0x40302010 };
};
struct ZoneLightPointMeta
{
  DB2MetaField Fields[3] = {
    { .Type = FT_FLOAT, .ArraySize = 2, .IsSigned = true },
    { .Type = FT_BYTE, .ArraySize = 1, .IsSigned = false },
    { .Type = FT_INT, .ArraySize = 1, .IsSigned = true }
  };
  DB2Meta Instance = { .IndexField = -1, .ParentIndexField = 2, .FieldCount = 3, .FileFieldCount = 2,
    .LayoutHash = 0xDE2377FB };
};
)");
    write(core, "src/server/game/DataStores/DB2LoadInfo.h", R"(
struct LightLoadInfo
{
  DB2FieldMeta Fields[4] = {
    { .IsSigned = false, .Type = FT_INT, .Name = "ID" },
    { .IsSigned = false, .Type = FT_FLOAT, .Name = "Position" },
    { .IsSigned = true, .Type = FT_INT, .Name = "Flags" },
    { .IsSigned = false, .Type = FT_STRING_NOT_LOCALIZED, .Name = "Name" }
  };
  DB2LoadInfo Instance{ Fields, 4, &LightMeta::Instance, HOTFIX_SEL_LIGHT };
};
)");
    QByteArray const stores = R"(
DB2Storage<LightEntry> sLightStore("Light.db2", &LightLoadInfo::Instance);
LOAD_DB2(sLightStore);
Query("SELECT TableHash, RecordId, locale, Blob FROM hotfix_blob");
)";
    write(core, "src/server/game/DataStores/DB2Stores.cpp", stores);
    write(core, "src/server/game/DataStores/DB2Stores.h", "Valid = 1, RecordRemoved = 2;");
    QByteArray const statements = R"(
PrepareStatement(HOTFIX_SEL_LIGHT, "SELECT ID, Position, Flags, Name FROM light"
  " WHERE (`VerifiedBuild` > 0) = ?", CONNECTION_SYNCH);
)";
    write(core, "src/server/database/Database/Implementation/HotfixDatabase.cpp", statements);
    RetailLightingExportOptions options{temp.path(), {}, 1000, 2000, 2003};
    auto output = makeRetailLightingHotfixSql({light(), lightData(), lightParams()}, options, 70575);
    auto deletedCustom = light();
    deletedCustom.operations = {{43, "delete"}};
    std::erase_if(deletedCustom.data.rows, [](auto const& row) { return std::get<std::uint64_t>(row.cells[0]) == 43; });
    auto const deletion = makeRetailLightingHotfixSql({deletedCustom}, {temp.path(), {}, 1001, 2004, 2004}, 70575);
    require(deletion.sql.contains("(1001, 2004, 0x12345678, 43, 2, 70575)"), "Deleting a previously exported add needs a new removal push");
    require(output.result.records == 4 && output.result.clientBuild == 70575, "Export counts/build differ");
    require(output.result.blobTables == QStringList{"LightData"}, "Only absent server stores should use blobs");
    auto const zoneOutput = makeRetailLightingHotfixSql({zoneLight(), zoneLightPoint()}, options, 70424);
    require(zoneOutput.result.blobTables == QStringList{"ZoneLightPoint"}
      && zoneOutput.sql.contains("(0x11223344, 71, 'ruRU', 0x0000a03f000020c0039e000000, 0)")
      && zoneOutput.sql.contains("(1000, 2000, 0x11223344, 71, 1, 70424)"),
      "ZoneLightPoint hotfix did not serialize float coordinates, order, and its WDC relationship");
    rejected([&] { makeRetailLightingHotfixSql({zoneLightPoint()}, options, 70424); }, "An unknown zone parent was accepted");
    auto invalidParent = zoneLightPoint();
    invalidParent.data.columns[4].relation = false;
    rejected([&] { makeRetailLightingHotfixSql({zoneLight(), invalidParent}, options, 70424); },
      "An unrecognized non-inline ZoneLightPoint parent was accepted");
    auto const sql = QString::fromUtf8(output.sql);
    if (argc > 1)
    {
      QFile exported(QString::fromLocal8Bit(argv[1]));
      require(exported.open(QIODevice::WriteOnly), "Cannot emit SQL acceptance fixture");
      require(exported.write(output.sql) == output.sql.size(), "Cannot write SQL acceptance fixture");
      QFile deletionFile(exported.fileName() + ".delete.sql");
      require(deletionFile.open(QIODevice::WriteOnly), "Cannot emit custom-light deletion fixture");
      require(deletionFile.write(deletion.sql) == deletion.sql.size(), "Cannot write custom-light deletion fixture");
      QFile schema(exported.fileName() + ".schema.sql");
      require(schema.open(QIODevice::WriteOnly), "Cannot emit SQL acceptance schema");
      schema.write(R"(
CREATE TABLE hotfix_data (
  Id INT NOT NULL, UniqueId INT UNSIGNED NOT NULL, TableHash INT UNSIGNED NOT NULL,
  RecordId INT NOT NULL, Status TINYINT UNSIGNED NOT NULL, VerifiedBuild INT NOT NULL,
  PRIMARY KEY (Id, TableHash, RecordId)
) ENGINE=InnoDB;
CREATE TABLE hotfix_blob (
  TableHash INT UNSIGNED NOT NULL, RecordId INT NOT NULL, locale VARCHAR(4) NOT NULL,
  `Blob` BLOB, VerifiedBuild INT NOT NULL, PRIMARY KEY (TableHash, RecordId, locale)
) ENGINE=InnoDB;
CREATE TABLE light (
  ID INT UNSIGNED NOT NULL, Position FLOAT NOT NULL, Flags INT NOT NULL,
  Name TEXT NOT NULL, VerifiedBuild INT NOT NULL, PRIMARY KEY (ID, VerifiedBuild)
) ENGINE=InnoDB;
INSERT INTO light VALUES (42,99,3,'previous',0),(44,88,4,'removed',0);
)");
    }
    require(sql.contains("TableHash 0x12345678, LayoutHash 0x10203040"), "Table hash confused with layout hash");
    require(sql.contains("INSERT INTO `light` (`ID`, `Position`, `Flags`, `Name`, `VerifiedBuild`) VALUES (42, 1.25, -1, CONVERT(0x"), "Updated rows lost native fields or signed flags");
    require(!sql.contains("DROP TABLE light"), "A SQL string was not encoded safely");
    require(sql.contains("CAST(`Name` AS BINARY) <=> CAST("), "String replay must compare bytes independently of SQL collation");
    require(sql.contains("(1000, 2002, 0x12345678, 44, 2, 70575)"), "Delete must publish RecordRemoved=2");
    require(!sql.contains("VALUES (44,"), "A deleted typed row was recreated");
    require(sql.contains("(0x87654321, 10, 'ruRU', 0x0000403f0101, 0)"), "Blob must be little endian and omit the external ID");
    require(sql.contains("-- Brightness = 0.75") && sql.contains("-- LightParamID = 257"), "Blob values must be reviewable");
    require(sql.contains("DECLARE EXIT HANDLER FOR SQLEXCEPTION BEGIN ROLLBACK; RESIGNAL; END;"), "Failure must roll back the package");
    require(sql.contains("`UniqueId` BETWEEN 2000 AND 2003") && sql.contains("A newer push supersedes"), "Reserved range/retry guards missing");
    require(sql.contains("reserve or remap Record IDs") && sql.contains("FROM `light` WHERE `ID` = 43")
      && sql.contains("old.`Status` = 1"), "New additions must not overwrite other patches' records");

    auto incompatible = light();
    incompatible.layoutHash++;
    rejected([&] { makeRetailLightingHotfixSql({incompatible}, options, 70575); }, "Mismatched layout accepted");
    auto missing = light();
    missing.data.rows.clear();
    rejected([&] { makeRetailLightingHotfixSql({missing}, options, 70575); }, "Missing full native row accepted");
    auto invalidFloat = lightData();
    invalidFloat.data.rows[0].cells[1] = std::numeric_limits<double>::infinity();
    rejected([&] { makeRetailLightingHotfixSql({invalidFloat, lightParams()}, options, 70575); }, "Nonfinite payload accepted");
    rejected([&] { makeRetailLightingHotfixSql({lightData()}, options, 70575); }, "Missing profile dependency accepted");
    auto invalidId = options;
    invalidId.firstUniqueId = UINT32_MAX;
    invalidId.lastUniqueId = UINT32_MAX;
    rejected([&] { makeRetailLightingHotfixSql({light()}, invalidId, 70575); }, "Overflowing Unique ID range accepted");
    invalidId = options;
    invalidId.lastUniqueId = invalidId.firstUniqueId;
    rejected([&] { makeRetailLightingHotfixSql({light()}, invalidId, 70575); }, "Undersized administrator reservation accepted");
    invalidId.pushId = 0;
    rejected([&] { makeRetailLightingHotfixSql({light()}, invalidId, 70575); }, "Unreserved IDs accepted");
    rejected([&] { makeRetailLightingHotfixSql({}, options, 70575); }, "Empty export accepted");

    auto reordered = statements;
    reordered.replace("Position, Flags", "Flags, Position");
    write(core, "src/server/database/Database/Implementation/HotfixDatabase.cpp", reordered);
    rejected([&] { makeRetailLightingHotfixSql({light()}, options, 70575); }, "Prepared statement reorder accepted");
    write(core, "src/server/database/Database/Implementation/HotfixDatabase.cpp", statements);
    auto unloaded = stores;
    unloaded.replace("LOAD_DB2(sLightStore);", "");
    write(core, "src/server/game/DataStores/DB2Stores.cpp", unloaded);
    rejected([&] { makeRetailLightingHotfixSql({light()}, options, 70575); }, "Declared unloaded store was treated as a blob table");
    auto commented = stores;
    commented.replace("DB2Storage<LightEntry>", "// DB2Storage<LightEntry>");
    commented.replace("LOAD_DB2(sLightStore);", "/* LOAD_DB2(sLightStore); */");
    write(core, "src/server/game/DataStores/DB2Stores.cpp", commented);
    require(makeRetailLightingHotfixSql({light()}, options, 70575).result.blobTables == QStringList{"Light"},
      "Commented stores must use the generic blob path");
    write(core, "src/server/game/DataStores/DB2Stores.cpp", "#if 0\n" + stores + "\n#endif\n");
    rejected([&] { makeRetailLightingHotfixSql({light()}, options, 70575); }, "Conditional store registration accepted");
    write(core, "src/server/game/DataStores/DB2Stores.cpp", stores);
    // Reduced LightData fixture for the 71423 inline ID wire format.
    write(core, "src/server/game/DataStores/DB2Metadata.h", R"(
struct LightDataMeta
{
  DB2MetaField Fields[3] = {
    { .Type = FT_INT, .ArraySize = 1, .IsSigned = false },
    { .Type = FT_FLOAT, .ArraySize = 1, .IsSigned = true },
    { .Type = FT_SHORT, .ArraySize = 1, .IsSigned = false }
  };
  DB2Meta Instance = { .IndexField = 0, .LayoutHash = 0x360DA016 };
};
)");
    auto modern = lightData();
    modern.layoutHash = 0x360DA016;
    rejected([&] { makeRetailLightingHotfixSql({modern, lightParams()}, options, 71423); },
      "External ID accepted for inline LightData");
    modern.data.columns[0].nonInline = false;
    for (unsigned i = 0; i < modern.data.columns.size(); ++i)
      modern.data.columns[i].physicalField = i;
    auto const modernOutput = makeRetailLightingHotfixSql({modern, lightParams()}, options, 71423);
    require(modernOutput.sql.contains("(0x87654321, 10, 'ruRU', 0x0a0000000000403f0101, 0)"),
      "Inline LightData ID missing or duplicated");
    std::cout << "Retail lighting SQL export checks passed\n";
  }
  catch (std::exception const& error)
  {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
