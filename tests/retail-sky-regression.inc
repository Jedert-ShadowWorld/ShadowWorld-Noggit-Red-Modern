// Execute the complete compatibility bridge; DB2 IO and the DBC sink are test doubles.
#include <noggit/client_data/RetailLightCoordinates.hpp>
#include <noggit/client_data/RetailFog.hpp>
#include <noggit/client_data/RetailSky.hpp>
#include <blizzard-database-library/include/structures/FileStructures.h>
#include <QStringList>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using Row = BlizzardDatabaseLib::Structures::BlizzardDatabaseRow;
using Fields = std::map<std::string, std::string>;
std::map<std::string, std::vector<Fields>> input;
std::vector<std::string> nativeReads;
struct OldTable {
  unsigned RecordCount() const { return 0; }
  Row RecordByPosition(unsigned) const { return {}; }
};
struct Database {
  template<class F> OldTable& LoadTable(std::string const&, F) {
    throw std::runtime_error("Retail used the legacy DB2 decoder");
  }
};
namespace BlizzardDatabaseLib::Stream {
  struct IMemStream { IMemStream(char const*, std::size_t) {} };
}
namespace BlizzardArchive {
  struct Listfile {
    std::string getPath(unsigned id) { return "sky/" + std::to_string(id) + ".m2"; }
  };
  struct ClientData { Listfile files; Listfile* listfile() { return &files; } };
  struct ClientFile {
    ClientFile(std::string const&, ClientData*) {}
    bool isEof() const { return true; }
    std::size_t getSize() const { return 0; }
    char const* getBuffer() const { return nullptr; }
  };
}
namespace Noggit::Project {
  enum class ProjectVersion { RETAIL, SHADOWLANDS };
  struct Project {
    ProjectVersion projectVersion=ProjectVersion::RETAIL;
    std::shared_ptr<Database> ClientDatabase=std::make_shared<Database>();
  };
  struct CurrentProject { static Project* get() { static Project project; return &project; } };
}
namespace Noggit::ClientData {
  std::vector<QStringList> supplementalRows(std::string const& name,
      std::string const&, std::vector<std::string> const& columns) {
    nativeReads.push_back(name);
    std::vector<QStringList> result;
    for(auto const& row:input.at(name)) {
      QStringList values;
      for(auto const& column:columns) {
        auto found=row.find(column);
        values.push_back(QString::fromStdString(found==row.end() ? "0" : found->second));
      }
      result.push_back(values);
    }
    return result;
  }
}
struct LightDB { enum { ID, Map, PositionX, PositionY, PositionZ, RadiusInner, RadiusOuter, DataIDs }; };
struct LightParamsDB { enum { ID, highlightSky, skybox, cloudTypeID, glow,
  water_shallow_alpha, water_deep_alpha, ocean_shallow_alpha, ocean_deep_alpha, flags }; };
struct LightIntBandDB { enum { Entries=1, Times=2, Values=18 }; };
using LightFloatBandDB=LightIntBandDB;
struct LightSkyboxDB { enum { filename=1, flags=2 }; };
struct DBCFile {
  struct Data { std::map<unsigned,double> numbers; std::map<unsigned,std::string> strings; };
  struct Record {
    Data* data;
    template<class T> void write(unsigned field,T value) { data->numbers[field]=value; }
    void writeString(unsigned field,std::string const& value) { data->strings[field]=value; }
  };
  std::map<unsigned,Data> rows;
  std::vector<unsigned> ids;
  static DBCFile createNew(char const*,unsigned,unsigned) { return {}; }
  static DBCFile createNewWithIds(char const*,unsigned,unsigned,std::vector<unsigned> const& ids) {
    DBCFile table; table.ids=ids;
    for(auto id:ids) table.rows[id]={};
    return table;
  }
  Record getRecord(std::size_t index) { return {&rows.at(ids.at(index))}; }
  Record addRecord(unsigned id) { return {&rows[id]}; }
  void overwriteWith(DBCFile const& other) { rows=other.rows; }
};
DBCFile gLightDB,gLightParamsDB,gLightIntBandDB,gLightFloatBandDB,gLightSkyboxDB;
std::ostringstream Log, LogError;
// ACTUAL_BRIDGE

void check(bool ok,char const* message) { if(!ok) throw std::runtime_error(message); }
int main(int argc, char** argv) {
  try {
    input["Light"]={
      {{"ID","1"},{"LightParamsID[0]","12"},{"LightParamsID[4]","3"}},
      {{"ID","2688"},{"GameCoords[0]","-819.083984"},{"GameCoords[1]","-504.390625"},
       {"GameCoords[2]","15.2268343"},{"GameFalloffStart","104.107224"},{"GameFalloffEnd","139.946121"},
       {"LightParamsID[0]","981"},{"LightParamsID[4]","3"}},
      {{"ID","9000"},{"LightParamsID[4]","3"}},
      {{"ID","9001"},{"LightParamsID[0]","123456"},{"LightParamsID[1]","13"},{"LightParamsID[4]","3"}}
    };
    // IDs deliberately differ from row positions, as do materialized WDC copies.
    input["LightParams"]={{{"ID","3"},{"LightSkyboxID","81"}},{{"ID","981"}},
                           {{"ID","12"}},{{"ID","13"},{"LightSkyboxID","82"}}};
    input["LightSkybox"]={{{"ID","81"},{"SkyboxFileDataID","123"}},
                           {{"ID","82"},{"CelestialSkyboxFileDataID","456"}}};
    input["LightData"]={{{"ID","999"},{"LightParamID","981"},{"Time","1440"},{"AmbientColor","65280"},{"FogDensity","6"},{"FogHeight","90"},{"EndFogColor","16711680"},
                          {"FogHeightCoefficients[1]","0.5"},{"FogHeightCoefficients[2]","0.25"},{"FogHeightCoefficients[3]","0.25"},
                          {"SunFogColor","255"},{"SunFogStrength","0.5"},{"SunFogAngle","0.75"},
                          {"FogZScalar","28"},{"FogStartOffset","250"},{"FogScaler","0.125"},
                          {"MainFogEndDist","800"},{"MainFogCoefficients[1]","1"},{"HeightDensityFogCoeff[2]","1"}},
                         {{"ID","888"},{"LightParamID","981"},{"Time","0"},{"AmbientColor","255"}}};
    check(Noggit::ClientData::loadShadowlandsSkyDB2Bridge(std::make_shared<BlizzardArchive::ClientData>()),
          "Bridge failed");
    auto fog = Noggit::ClientData::sampleFog(Noggit::ClientData::retailFogTracks, 981, 720);
    auto const& overlay = Noggit::ClientData::retailSkiesByParam.at(13);
    check(overlay.id == 82 && overlay.base == 0 && overlay.celestial == 456 &&
          overlay.celestialPath == "sky/456.m2", "Independent celestial overlay lost");
    check(fog.density.x == 3.f && fog.density.z == 45.f && fog.farColor.r == .5f,
          "Retail fog did not follow LightParamID, time or packed color");
    check(fog.heightCurve==glm::vec4(0.f,.25f,.125f,.625f) && fog.sun==glm::vec4(0.f,0.f,.5f,.25f)
          && fog.params==glm::vec4(125.f,14.f,.375f,.0625f), "Height curve, offsets or sun lost");
    check(fog.curveWeight==.5f && fog.range.y==800.f && fog.mainCurve.y==1.f && fog.densityCurve.z==1.f,
          "Authored curve faded twice");
    auto midnight = Noggit::ClientData::sampleFog(Noggit::ClientData::retailFogTracks,981,2880);
    check(midnight.heightCurve==glm::vec4(0.f,0.f,0.f,1.f) && midnight.curveWeight==0.f,
          "Missing height coefficients must fall back to cubic at midnight");
    auto before = Noggit::ClientData::sampleFog(Noggit::ClientData::retailFogTracks,981,-720);
    check(before.params==fog.params && before.heightCurve==fog.heightCurve, "Fog interpolation across midnight");
    auto partial = Noggit::ClientData::RetailFog::blend({},fog,.5f);
    check(partial.range.w==.5f && partial.density==fog.density, "Legacy transition applied density weight twice");
    check(nativeReads==std::vector<std::string>({"Light","LightParams","LightData","LightSkybox"}),
          "Not all Retail sky tables used the native reader");
    check(gLightDB.rows.at(1).numbers.at(LightDB::DataIDs)==12,"Normal global light lost its ID");
    check(gLightDB.rows.at(9000).numbers.at(LightDB::DataIDs)==0,"Death state promoted to clear");
    check(gLightDB.rows.at(9001).numbers.at(LightDB::DataIDs)==0,"Unresolved clear promoted to underwater");
    check(gLightDB.rows.at(9001).numbers.at(LightDB::DataIDs+4)==3,"Explicit death state was lost");
    check(gLightDB.rows.at(1).numbers.at(LightDB::PositionX)==0,"Global sentinel moved");
    auto const& local=gLightDB.rows.at(2688).numbers;
    glm::vec3 editor(local.at(LightDB::PositionX)/36.,local.at(LightDB::PositionY)/36.,local.at(LightDB::PositionZ)/36.);
    glm::vec3 world(-819.083984f,-504.390625f,15.2268343f);
    auto distance=[](glm::vec3 v){return std::sqrt(v.x*v.x+v.y*v.y+v.z*v.z);};
    check(distance(editor-glm::vec3(ZEROPOINT-world.y,world.z,ZEROPOINT-world.x))<.01f,"Wrong Retail/editor axes");
    check(distance(Noggit::ClientData::editorLightToRetail(editor)-world)<.01f,"Light coordinates do not round trip");
    check(Noggit::ClientData::editorLightToRetail({0,0,0})==glm::vec3(0),"Global sentinel does not round trip");
    auto camera=Noggit::ClientData::retailLightToEditor({-895.473938f,-503.309509f,86.785484f});
    auto dist=distance(camera-editor);
    check(dist>104.f && dist<106.f && local.at(LightDB::RadiusOuter)/36.>dist,"Southshore light missed reported green position");
    check(gLightSkyboxDB.rows.size()==1 && !gLightSkyboxDB.rows.contains(82),"Celestial overlay replaced base sky");
    auto const& band=gLightIntBandDB.rows.at(981*18-17+1).numbers;
    check(band.at(1)==2 && band.at(2)==0 && band.at(3)==1440 && band.at(18)==255 && band.at(19)==65280,
          "LightData relationship or time bands lost");
    std::cout<<Log.str()<<"PASS: native sky rows, conditional slots, coordinates and timed bands\n";
    // Optional read-only corpus emitted by the local native DB2 diagnostic.
    // CTest uses synthetic rows only; client data stays outside the repository.
    if(argc==2) {
      QFile file(QString::fromLocal8Bit(argv[1]));
      check(file.open(QIODevice::ReadOnly),"Cannot open native sky corpus");
      QJsonParseError error;
      auto doc=QJsonDocument::fromJson(file.readAll(),&error);
      check(error.error==QJsonParseError::NoError && doc.isObject(),"Invalid native sky corpus");
      input.clear(); nativeReads.clear(); Log.str({});
      auto tables=doc.object();
      for(auto t=tables.begin();t!=tables.end();++t) {
        for(auto const value:t.value().toArray()) {
          Fields fields; auto object=value.toObject();
          for(auto c=object.begin();c!=object.end();++c)
            fields[c.key().toStdString()]=c.value().toString().toStdString();
          input[t.key().toStdString()].push_back(std::move(fields));
        }
      }
      check(Noggit::ClientData::loadShadowlandsSkyDB2Bridge(std::make_shared<BlizzardArchive::ClientData>()),
            "Native corpus bridge failed");
      check(gLightDB.rows.size()==input.at("Light").size(),"Native light rows lost");
      check(gLightParamsDB.rows.size()==input.at("LightParams").size(),"Native parameter rows lost");
      for(auto const& light:input.at("Light")) {
        auto const& row=gLightDB.rows.at(std::stoul(light.at("ID"))).numbers;
        for(unsigned i=0;i<8;++i) {
          auto id=std::stoul(light.at("LightParamsID["+std::to_string(i)+"]"));
          check(!id || gLightParamsDB.rows.contains(id),"Native parameter reference unresolved");
          check(row.at(LightDB::DataIDs+i)==id,"Native state slot changed");
        }
      }
      std::cout<<Log.str()<<"PASS: full native corpus preserves every light, profile and state reference\n";
    }
  } catch(std::exception const& e) { std::cerr<<e.what()<<'\n'<<LogError.str(); return 1; }
}
