// Execute the production root-listfile preload against recording CascLib calls.
// This fixture does not open a client archive or claim a wall-clock speedup.
#include <QTemporaryFile>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
using DWORD = std::uint32_t;
using HANDLE = void*;
#define INVALID_HANDLE_VALUE reinterpret_cast<HANDLE>(~std::uintptr_t{0})
#define MAX_PATH 260
enum { CascStorageFeatures, CascStoragePathProduct };
struct CASC_FIND_DATA
{
  char szFileName[MAX_PATH]{};
  DWORD dwFileDataId = 0, FileSize = 0, dwLocaleFlags = 0, dwContentFlags = 0;
  bool bFileAvailable = true;
  unsigned NameType = 0;
};
struct SearchCall { std::string mask; bool suppliedCsv; };
std::vector<SearchCall> calls;
unsigned hydrations = 0, nextCalls = 0, closes = 0;
bool failSearch = false, invalidClose = false;
bool CascGetStorageInfo(HANDLE, unsigned info, void* buffer, std::size_t, void*)
{
  if (info == CascStorageFeatures) *static_cast<DWORD*>(buffer) = 0x1f6;
  else std::strcpy(static_cast<char*>(buffer), "fixture*wow");
  return true;
}
DWORD GetCascError() { return 2; }
HANDLE CascFindFirstFile(HANDLE, char const* mask, CASC_FIND_DATA* data, char const* csv)
{
  calls.push_back({mask, csv != nullptr});
  if (csv) ++hydrations;
  if (failSearch) return INVALID_HANDLE_VALUE;
  // CascLib's WoW root consumes all CSV rows before returning its first result.
  if (!hydrations) throw std::runtime_error("Root names were not hydrated before lookup");
  std::strcpy(data->szFileName, mask[0] == '*' ? "fixture.blp" : mask);
  data->dwFileDataId = mask[0] == '*' ? 21 : 775971;
  return reinterpret_cast<HANDLE>(calls.size());
}
bool CascFindNextFile(HANDLE, CASC_FIND_DATA*) { ++nextCalls; return false; }
bool CascFindClose(HANDLE handle)
{
  if (!handle || handle == INVALID_HANDLE_VALUE) invalidClose = true;
  else ++closes;
  return !invalidClose;
}
}

namespace BlizzardArchive::Listfile
{
  struct Listfile
  {
    std::string path;
    std::string const& csvPath() const { return path; }
  };
}
namespace
{
// ACTUAL_CASC_PRELOAD
}

void testCascPreload()
{
  auto require = [](bool condition, char const* message)
  { if (!condition) throw std::runtime_error(message); };
  QTemporaryFile csv;
  require(csv.open(), "Create preload CSV fixture");
  require(csv.write("21;fixture.blp\n775971;world/maps/azeroth/azeroth.wdt\n") > 0,
    "Write preload CSV fixture");
  csv.close();
  BlizzardArchive::Listfile::Listfile listfile{csv.fileName().toStdString()};
  auto const storage = reinterpret_cast<HANDLE>(1);
  auto const diagnostics = preload_wow_root_listfile(storage, &listfile);
  require(calls.size() == 2 && calls[0].mask == "*" && calls[0].suppliedCsv,
    "First search must hydrate CascLib's complete root names from CSV");
  require(!calls[1].suppliedCsv && hydrations == 1,
    "Diagnostic name lookup must not parse the full listfile a second time");
  require(nextCalls == 0, "Startup must not enumerate 25000 files for diagnostics");
  require(closes == 2 && !invalidClose && diagnostics.find("azeroth_direct_find={") != std::string::npos,
    "Direct root lookup remains available and releases valid handles");

  calls.clear(); hydrations = nextCalls = closes = 0;
  failSearch = true;
  auto const failed = preload_wow_root_listfile(storage, &listfile);
  require(closes == 0 && !invalidClose && failed.find("preload_find_error=2") != std::string::npos
      && failed.find("azeroth_direct_find_error=2") != std::string::npos,
    "Invalid CascLib handles must be reported without closing or enumerating them");

  calls.clear();
  auto const missing = preload_wow_root_listfile(storage, nullptr);
  require(calls.empty() && missing.find("listfile preload skipped") != std::string::npos,
    "Missing listfile skips all root-listfile operations");
}
