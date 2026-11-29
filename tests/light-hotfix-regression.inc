#include <noggit/client_data/ModernDB2Delta.hpp>
#include <noggit/client_data/ModernMapDB2Writer.hpp>
#include <noggit/client_data/RetailLightCoordinates.hpp>
#include <formats/BinaryTable.h>
#include <schema/DbdParser.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QLockFile>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QTextStream>
#include <iostream>
#include <limits>

// The production operations below run with real Qt files and native table
// rows. Only application/project access and the viewport model are substituted.
struct AssetKey
{
  unsigned fileDataID() const { return 235313; }
  bool hasFileDataID() const { return true; }
  bool hasFilepath() const { return true; }
  std::string filepath() const { return "environments/test,\"sky\".m2"; }
  void deduceOtherComponent(int) {}
};
struct Model { AssetKey file_key() const { return {}; } };
struct Client
{
  int listfile() const { return 0; }
  bool exists(AssetKey) const { return true; }
};
namespace Noggit::Project
{
  struct Project { std::string ProjectPath; Client* ClientData; };
  struct CurrentProject
  {
    static Project* get()
    {
      static Client client;
      static Project project{"", &client};
      return &project;
    }
  };
}
struct DBCFile
{
  struct Record
  {
    std::array<float, 7> fields{};
    float getFloat(std::size_t field) const { return fields.at(field); }
  };
  Record row;
  Record getByID(unsigned) const { return row; }
} gLightDB;
struct LightDB { enum { PositionX=2, PositionY, PositionZ, RadiusInner, RadiusOuter }; };
constexpr int DAY_DURATION = 2880, NUM_SkyColorNames = 18;
struct SkyColor { int time; glm::vec3 color; };
struct SkyParam
{
  std::vector<SkyColor> colorRows[NUM_SkyColorNames];
  struct Box { Model* model; };
  std::optional<Box> skybox;
  unsigned skyboxFlags = 0;
  bool retailSkyboxEdited = false;
  bool highlight_sky() const { return false; }
  float glow() const { return .5f; }
  float river_shallow_alpha() const { return .5f; }
  float river_deep_alpha() const { return 1.f; }
  float ocean_shallow_alpha() const { return .75f; }
  float ocean_deep_alpha() const { return 1.f; }
};
struct Sky
{
  int Id = 0;
  unsigned skyParams[8]{};
  bool global = false;
  glm::vec3 pos{};
  float r1 = 25.f, r2 = 100.f;
  SkyParam saved;
  std::map<int, SkyParam> edits;
  std::optional<SkyParam const*> getSavedParam(int) const { return &saved; }
  auto const& retailEdits() const { return edits; }
};
static std::map<std::string, dbc::Table> source;
struct NativeTable
{
  std::string name;
  dbc::Table table;
  NativeTable(std::string const& key, bool) : name(key), table(source.at(key)) {}
  std::size_t idColumn() const
  {
    return std::find_if(table.columns.begin(), table.columns.end(), [](auto const& col) { return col.id; }) - table.columns.begin();
  }
  auto find(unsigned id)
  {
    return std::find_if(table.rows.begin(), table.rows.end(), [&](auto const& row) {
      return dbc::CellToString(row.cells.at(idColumn())) == std::to_string(id);
    });
  }
};

// PRODUCTION_CODE

void check(bool success, char const* message)
{
  if (!success) throw std::runtime_error(message);
}

void seed(std::string const& name, std::initializer_list<dbc::Column> columns,
          std::initializer_list<std::vector<dbc::CellValue>> rows)
{
  auto& table = source[name];
  table.columns = columns;
  for (auto const& cells : rows) table.rows.push_back({table.nextStableId++, cells});
}

int main(int argc, char** argv)
{
  QCoreApplication app(argc, argv);
  try
  {
    using V = dbc::ValueType;
    auto u = [](unsigned value) { return std::uint64_t(value); };
    dbc::Column id{"ID", V::UnsignedInteger, true};
    Sky light;
    unsigned sourceId = 2688, sourceProfile = 981;
    if (argc == 3)
    {
      for (std::string name : {"Light", "LightParams", "LightData", "LightSkybox", "ZoneLight"})
      {
        std::string error;
        auto input = std::filesystem::path(argv[1]) / (name + ".db2");
        auto header = dbc::InspectHeader(input, error);
        auto schema = dbc::DbdParser::Parse(std::filesystem::path(argv[2]) / (name + ".dbd"), error);
        check(schema.has_value(), error.c_str());
        auto selected = dbc::SelectSchema(*schema, dbc::Profile(dbc::GameVersion::Forever), {}, header.layoutHash, error);
        check(selected.has_value(), error.c_str());
        auto table = dbc::BinaryTableCodec::LoadWdc(input, dbc::FlattenForWdc5(*schema, selected->version), error);
        check(table.has_value(), error.c_str());
        source.emplace(name, std::move(*table));
      }
    }
    else
    {
      seed("Light", {id, {"ContinentID",V::UnsignedInteger}, {"GameCoords[0]",V::Float}, {"GameCoords[1]",V::Float},
        {"GameCoords[2]",V::Float}, {"GameFalloffStart",V::Float}, {"GameFalloffEnd",V::Float}}, {});
      auto& table = source.at("Light");
      for (int i = 0; i < 8; ++i) table.columns.push_back({"LightParamsID[" + std::to_string(i) + "]",V::UnsignedInteger});
      table.rows.push_back({1, {u(sourceId),u(0),-810.,-490.,10.,125.,100.,u(sourceProfile),u(0),u(sourceProfile),u(0),u(0),u(0),u(0),u(0)}});
      table.rows.push_back({2, {u(1),u(0),0.,0.,0.,0.,0.,u(sourceProfile),u(0),u(0),u(0),u(0),u(0),u(0),u(0)}});
      table.nextStableId = 3;
      seed("LightParams", {id, {"LightSkyboxID",V::UnsignedInteger}, {"Hidden",V::UnsignedInteger}}, {{u(sourceProfile),u(0),u(255)}});
      seed("LightData", {id, {"LightParamID",V::UnsignedInteger}, {"Time",V::UnsignedInteger},
        {"AmbientColor",V::UnsignedInteger}, {"Hidden",V::Float}}, {{u(1),u(sourceProfile),u(0),u(0),.25},
        {u(2),u(sourceProfile),u(1440),u(0),.75}});
      seed("LightSkybox", {id, {"Name",V::String}, {"SkyboxFileDataID",V::UnsignedInteger}, {"Flags",V::UnsignedInteger}}, {});
      seed("ZoneLight", {id, {"LightID",V::UnsignedInteger}}, {{u(1),u(999)}});
      seed("ZoneLightPoint", {id, {"Pos[0]",V::Float}, {"Pos[1]",V::Float},
        {"PointOrder",V::UnsignedInteger}, {"ZoneLightID",V::UnsignedInteger}},
        {{u(71),355.12345,-270.25,u(3),u(1)}});
    }
    QTemporaryDir project;
    check(project.isValid(), "Temporary project unavailable");
    Noggit::Project::CurrentProject::get()->ProjectPath = project.path().toStdString();
    check(Noggit::ClientData::retailLightingChangeSummary().records() == 0, "An empty saved overlay reported changes");
    NativeTable lights("Light", true), params("LightParams", true);
    auto raw = *lights.find(sourceId);
    auto originalProfile = *params.find(sourceProfile);
    for (int i = 0; i < 8; ++i)
      light.skyParams[i] = readUInt(raw, columnIndex(lights, "LightParamsID[" + std::to_string(i) + "]"));
    light.pos = Noggit::ClientData::retailLightToEditor({
        std::get<double>(raw.cells[columnIndex(lights,"GameCoords[0]")]),
        std::get<double>(raw.cells[columnIndex(lights,"GameCoords[1]")]),
        std::get<double>(raw.cells[columnIndex(lights,"GameCoords[2]")])});
    auto const innerColumn = columnIndex(lights, "GameFalloffStart");
    auto const outerColumn = columnIndex(lights, "GameFalloffEnd");
    gLightDB.row.fields = {0,0,light.pos.x*36,light.pos.y*36,light.pos.z*36,
        static_cast<float>(std::get<double>(raw.cells[innerColumn])) * 36.f,
        static_cast<float>(std::get<double>(raw.cells[outerColumn])) * 36.f};
    light.r1 = gLightDB.row.getFloat(LightDB::RadiusInner) / 36.f;
    light.r2 = gLightDB.row.getFloat(LightDB::RadiusOuter) / 36.f;
    light.Id = sourceId;
    std::array<unsigned, 8> profiles{};
    // A position edit must preserve both client falloffs, even when their
    // authored ordering would be invalid for a new radius edit.
    light.pos.y += 2.f;
    Noggit::ClientData::saveRetailLight(light, 0, profiles);
    NativeTable afterMove("Light", true);
    LightingHotfix{}.apply(afterMove);
    check(afterMove.find(sourceId)->cells[innerColumn] == raw.cells[innerColumn] &&
          afterMove.find(sourceId)->cells[outerColumn] == raw.cells[outerColumn], "Untouched client falloff was changed");
    if (argc != 3)
    {
      using Noggit::ClientData::RetailZoneLightPointEdit;
      float const editorZ = ZEROPOINT - 355.12345f;
      std::array const edits{RetailZoneLightPointEdit{71, ZEROPOINT + 300.f, editorZ, ZEROPOINT + 270.25f, editorZ}};
      Noggit::ClientData::saveRetailLight(light, 0, profiles, edits);
      LightingHotfix const overlay;
      auto const& fields = overlay.tables.at("ZoneLightPoint").at(71).fields;
      check(fields.size() == 1 && fields.contains("Pos[1]"), "A one-axis drag modified unrelated values");
      NativeTable points("ZoneLightPoint", true);
      overlay.apply(points);
      auto const point = points.find(71);
      check(point != points.table.rows.end() && point->cells[1] == dbc::CellValue{355.12345}
        && point->cells[2] == dbc::CellValue{-300.} && point->cells[3] == dbc::CellValue{u(3)}
        && point->cells[4] == dbc::CellValue{u(1)}, "Moved vertex did not round trip with its order and zone link");
      bool conflict = false;
      std::array const staleEdits{RetailZoneLightPointEdit{71, ZEROPOINT + 310.f, editorZ, ZEROPOINT + 270.25f, editorZ}};
      try { Noggit::ClientData::saveRetailLight(light, 0, profiles, staleEdits); }
      catch (std::runtime_error const&) { conflict = true; }
      check(conflict && LightingHotfix{}.tables.at("ZoneLightPoint").at(71).fields.at("Pos[1]") == "-300",
        "A concurrent edit overwrote a saved zone coordinate");
    }
    float const originalInner = light.r1;
    light.r1 = 454.11f;
    light.r2 = 189.95f;
    bool rejected = false;
    try { Noggit::ClientData::saveRetailLight(light, 0, profiles); }
    catch (std::runtime_error const&) { rejected = true; }
    check(rejected, "Invalid new radius edit was accepted");
    light.r1 = originalInner;
    light.r2 = 150;
    light.saved.colorRows[1] = {{0,glm::vec3(0.f)}, {1440,glm::vec3(0.f)}};
    light.edits[0] = light.saved;
    light.edits[0].colorRows[1][1].color.g = 1.f;
    light.edits[0].colorRows[1].insert(light.edits[0].colorRows[1].begin() + 1, {720, glm::vec3(.5f)});
    Model model;
    light.edits[0].skybox = SkyParam::Box{&model};
    light.edits[0].retailSkyboxEdited = true;
    check(Noggit::ClientData::saveRetailLight(light, 0, profiles) == sourceId, "Editing changed the light ID");
    check(profiles[0] != sourceProfile && profiles[2] == light.skyParams[2], "Shared state was overwritten");
    LightingHotfix reopened;
    reopened.apply(lights);
    reopened.apply(params);
    check(*params.find(sourceProfile) == originalProfile, "Source profile was modified");
    auto edited = *lights.find(sourceId);
    check(readUInt(edited,columnIndex(lights,"LightParamsID[0]")) == profiles[0] &&
          std::get<double>(edited.cells[columnIndex(lights,"GameFalloffEnd")]) == 150., "Light edit was lost on reopen");
    NativeTable data("LightData", true), boxes("LightSkybox", true);
    reopened.apply(data);
    reopened.apply(boxes);
    auto linkedBox = readUInt(*params.find(profiles[0]),columnIndex(params,"LightSkyboxID"));
    check(dbc::CellToString(boxes.find(linkedBox)->cells[columnIndex(boxes,"Name")]) == AssetKey{}.filepath(),
          "Skybox CSV quoting did not round trip");
    bool foundColor = false;
    bool foundNewKey = false;
    for (auto const& row : data.table.rows)
      if (readUInt(row,columnIndex(data,"LightParamID")) == profiles[0])
      {
        auto time = readUInt(row,columnIndex(data,"Time"));
        if (time == 1440) foundColor = (readUInt(row,columnIndex(data,"AmbientColor")) & 0xffffffu) == 0x00ff00;
        if (time == 720)
          foundNewKey = argc == 3 || std::get<double>(row.cells[columnIndex(data,"Hidden")]) == .5;
      }
    check(foundColor, "Edited color did not round trip");
    check(foundNewKey, "Inserted time key did not preserve other channels");
    auto const privateProfile = profiles[0];
    std::copy(profiles.begin(), profiles.end(), light.skyParams);
    light.saved = light.edits[0];
    light.edits[0].skybox.reset();
    Noggit::ClientData::saveRetailLight(light, 0, profiles);
    NativeTable afterClear("LightParams", true);
    LightingHotfix{}.apply(afterClear);
    check(profiles[0] == privateProfile &&
          readUInt(*afterClear.find(privateProfile), columnIndex(afterClear,"LightSkyboxID")) == 0,
          "Removing a skybox did not update the existing private profile");
    light.Id = 0;
    light.edits.clear();
    std::copy(profiles.begin(), profiles.end(), light.skyParams);
    auto added = Noggit::ClientData::saveRetailLight(light, 0, profiles);
    Noggit::ClientData::removeRetailLight(sourceId, 0);
    NativeTable finalLights("Light", true);
    LightingHotfix{}.apply(finalLights);
    check(finalLights.find(added) != finalLights.table.rows.end(), "New light disappeared on reopen");
    check(finalLights.find(sourceId) == finalLights.table.rows.end(), "Deleted client light reappeared");
    Noggit::ClientData::removeRetailLight(added, 0);
    NativeTable afterDelete("Light", true);
    LightingHotfix{}.apply(afterDelete);
    check(afterDelete.find(added) == afterDelete.table.rows.end(), "Deleted custom light reappeared");
    auto const tombstones = LightingHotfix{};
    check(tombstones.tables.at("Light").at(added).operation == "delete", "An exported custom light lost its deletion tombstone");
    check(tombstones.nextId(afterDelete) > added, "A deleted exported light ID could be reused");
    auto const summary = Noggit::ClientData::retailLightingChangeSummary();
    std::size_t expectedRecords = 0;
    for (auto const& [table, entries] : tombstones.tables) expectedRecords += entries.size();
    check(summary.records() == expectedRecords && summary.removed == 2 && summary.added > 0,
      "Saved lighting change summary does not match the overlay");
    bool protectedGlobal = false;
    try { Noggit::ClientData::removeRetailLight(1, 0); }
    catch (std::runtime_error const&) { protectedGlobal = true; }
    check(protectedGlobal, "A global light could be deleted");
    std::cout << "PASS: light/profile/key/skybox save and reopen, shared state isolation, add and delete\n";
    return 0;
  }
  catch (std::exception const& error)
  {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
