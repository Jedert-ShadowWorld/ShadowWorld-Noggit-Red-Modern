param([string]$OutputPath = (Join-Path $env:TEMP 'noggit-obj1-regression.cpp'))
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$source = [IO.File]::ReadAllText((Join-Path $root 'src\noggit\formats\adt\ShadowlandsADTCodec.cpp'))
function Slice([string]$start, [string]$end) {
  $a = $source.IndexOf($start)
  $b = $source.IndexOf($end, $a)
  if ($a -lt 0 -or $b -lt 0) { throw 'Source extraction marker missing' }
  $source.Substring($a, $b - $a)
}
$includes = @'
#include <noggit/MapHeaders.h>
#include <noggit/formats/adt/RetailRootLayout.hpp>
#include <noggit/formats/adt/ShadowlandsADTCodec.hpp>
#include <noggit/formats/adt/TextureAlpha.hpp>
using Noggit::Formats::ADT::ShadowEdit;
using Noggit::Formats::ADT::RetailShadowEdits;
using Noggit::Formats::ADT::TextureAlpha;
using Noggit::Formats::ADT::decodeTextureAlpha;
using Noggit::Formats::ADT::finalizeRetailRootLayout;
#include <noggit/formats/adt/RetailObjectTables.hpp>
#include <noggit/formats/adt/RetailObjectTransfer.hpp>
#include <noggit/formats/adt/RetailTerrainPatch.hpp>
namespace RetailObjectTables = Noggit::Formats::ADT::RetailObjectTables;
namespace RetailObjectTransfer = Noggit::Formats::ADT::RetailObjectTransfer;
namespace RetailTerrainPatch = Noggit::Formats::ADT::RetailTerrainPatch;
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>
'@
$mock = @'
#include <cctype>
namespace BlizzardArchive {
  struct ClientData {
    static std::string normalizeFilenameInternal(std::string path) {
      for (char& ch : path)
        ch = ch == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      if (path.ends_with(".mdx") || path.ends_with(".mdl")) path.replace(path.size()-4,4,".m2");
      return path;
    }
  };
  enum class ClientVersion { WOTLK, SL, RETAIL, FOREVER };
}
struct TestListfile {
  unsigned int getFileDataID(std::string const& text) { return static_cast<unsigned int>(std::stoul(text)); }
};
struct TestClient {
  TestListfile entries;
  TestListfile* listfile() { return &entries; }
  BlizzardArchive::ClientVersion version() { return BlizzardArchive::ClientVersion::RETAIL; }
};
namespace Noggit::Application {
  struct NoggitApplication {
    TestClient client;
    static NoggitApplication* instance() { static NoggitApplication app; return &app; }
    TestClient* clientData() { return &client; }
  };
}
'@
$code = $includes + "`n" + $mock + "`n" + (Slice '    struct ChunkView' '    constexpr std::size_t part_index') + (Slice '    std::vector<ChunkView> parse_chunks' '    std::vector<std::uint8_t> chunk_bytes') + (Slice '    struct TexturePaletteRemap' '    std::vector<std::uint8_t> rewrite_obj0_refs(') + (Slice '    std::vector<std::uint8_t> uint32_payload' '    void validate_tex0_alpha_layout') + (Slice '    std::string indexed_path' '    void transaction_log') + [IO.File]::ReadAllText((Join-Path $root 'tests\obj1-regression-main.inc'))
[IO.File]::WriteAllText($OutputPath, $code)
