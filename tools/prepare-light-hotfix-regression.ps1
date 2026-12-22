param([Parameter(Mandatory=$true)][string]$OutputPath)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$fixture = [IO.File]::ReadAllText((Join-Path $root 'tests/light-hotfix-regression.inc'))
$source = [IO.File]::ReadAllText((Join-Path $root 'src/noggit/client_data/ModernMapDB2Writer.cpp'))
function Select-Code([string]$start, [string]$end) {
    $first = $source.IndexOf($start)
    $last = $source.IndexOf($end, $first + $start.Length)
    if ($first -lt 0 -or $last -lt 0) { throw "Missing lighting fixture marker $start" }
    return $source.Substring($first, $last - $first)
}
$helpers = (Select-Code '  bool parseCell(' '  struct NativeTable') +
    (Select-Code '  dbc::CellValue defaultValue(' '  enum class LegacyKind') +
    (Select-Code '  std::size_t columnIndex(' '  std::string legacyValue(') +
    (Select-Code '  void setCell(' '  void saveEditorTable(') +
    (Select-Code '  struct LightBand' '  std::map<std::uint32_t, double> bandKeys(') +
    (Select-Code '  double sampleBand(' '  void saveLightData()') +
    (Select-Code '  unsigned readUInt(' 'std::vector<QStringList> Noggit::ClientData::supplementalRows(')
$entry = Select-Code 'std::uint32_t Noggit::ClientData::saveRetailLight(' 'Noggit::ClientData::RetailLightingExportResult Noggit::ClientData::exportRetailLightingHotfix('
$entry += Select-Code 'Noggit::ClientData::RetailLightingChangeSummary Noggit::ClientData::retailLightingChangeSummary(' 'bool Noggit::ClientData::saveModernMapDB2('
[IO.File]::WriteAllText($OutputPath, $fixture.Replace('// PRODUCTION_CODE', "namespace {`n" + $helpers + $entry))
