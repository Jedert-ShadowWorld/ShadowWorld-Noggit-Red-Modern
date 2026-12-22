# Modern Client Test Preview

This branch and its compiled package are an experimental test preview. They are
not a production-ready Noggit release.

## Verified

- Wrath of the Lich King editing remains available, including 16 texture layers.
- Shadowlands 9.2.7 CASC reading, map selection, and map entry work.
- Retail 12.1 CASC reading, map selection, and map entry work.
- Modern M2 and WMO rendering is approximately 85-90% complete.

## Known limitations

- Modern M2/WMO materials, effects, lighting, and some textures still have
  rendering defects.
- Native split-ADT saving for Shadowlands and Retail is implemented
  (`SplitAdtSaveTransaction`, `RetailResourceSave`). See [README.md](README.md)
  and [docs/derived-map-results.md](docs/derived-map-results.md) for the save
  and terrain-rebuild behavior. This preview is still not a production-ready
  release; verify saved tiles before publishing map data.
