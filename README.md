# ShadowWorld Noggit Red Modern

ShadowWorld Noggit Red Modern is a multi-client World of Warcraft map editor. One Windows x64 build includes project creation, terrain and texture editing, M2 and WMO placement, and native saves for four client families. Retail has the most extensive lighting, mapping, and export tools.

[Download the Windows build and complete source](https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern/releases/latest)

## Screenshots and videos

The gallery includes earlier editor versions and shows terrain, object placement and the development of the lighting tools.

![Terrain and settlement in Noggit](docs/images/showcase/terrain-and-settlement.png)

![Noggit terrain texture layer authoring](docs/images/shadowworld-noggit-red-modern-editor-16layer.png)

*The editor can preserve up to 16 layers per chunk. Retail displays slots 1–8.*

<details>
<summary>Five more lighting screenshots</summary>

| Lighting volume | Wireframe preview |
| --- | --- |
| ![Lighting volume](docs/images/showcase/lighting-volume.png) | ![Lighting wireframe](docs/images/showcase/lighting-wireframe.png) |
| **Light parameters** | **Settlement lighting preview** |
| ![Light parameters](docs/images/showcase/light-parameters.png) | ![Settlement lighting preview](docs/images/showcase/settlement-light-preview.png) |
| **Active map lights** | |
| ![Active map lights](docs/images/showcase/active-map-lights.png) | |

</details>

### Recorded demos

- [2026-12-23 at 18:10:17](https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern/releases/download/v1.4.8-update1/noggit-demo-2026-12-23-18-10-17.mp4)
- [2026-11-12 at 14:01:21](https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern/releases/download/v1.4.8-update1/noggit-demo-2026-11-12-14-01-21.mp4)
- [2026-11-27 at 19:33:41](https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern/releases/download/v1.4.8-update1/noggit-demo-2026-11-27-19-33-41.mp4)
- [2026-12-23 at 18:51:02](https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern/releases/download/v1.4.8-update1/noggit-demo-2026-12-23-18-51-02.mp4)

## Supported clients

| Client | Storage | Editing and saving |
| --- | --- | --- |
| Wrath of the Lich King 3.3.5a | MPQ | Classic Noggit terrain, texturing, objects and native ADT saves |
| Shadowlands 9.2.7 | CASC | Version-aware terrain, textures and M2/WMO placement with split ADT saves |
| Retail 12.1.x | CASC | Split ADT editing, map creation and duplication, modern materials, lighting and derived terrain exports. The latest visual check used 12.1.7.71586 |
| Forever 1.60.x beta | CASC | Dedicated project target, Map.db2 layout support, terrain and object editing with native-format saves. Beta updates can require updated definitions |

For Retail, choose the installation folder containing `.build.info`. A path to `_retail_` can be resolved to that root. Later DB2 definitions, including layouts seen in 12.2, may be bundled for individual tables. Complete 12.2 PTR editing is unverified. Saving preserves the project format. Cross-client map conversion remains experimental and requires separate validation.

## Create, duplicate and link Retail maps

- **Create a terrain map** with a new Map ID and directory, WDT, WDL, split ADTs and project FileDataIDs. Add or remove tiles in the map wizard. Creation of new global WMO maps is outside this workflow.
- **Duplicate a map** to a different Map ID and directory with independent terrain and object files. The operation protects existing destinations and supports project-specific listfile registrations.
- **Link copies** for manual synchronization or updates after a tile save. The editor checks the baseline and reports independent edits at the destination before applying updates.
- **Save split ADTs** with journaled replacement of changed parts, placement metadata preservation and recovery of interrupted transactions. UID review can scope repairs to edited tiles or a whole custom map.
- **Generate derived terrain results** for LOD, map textures, heightmaps and terrain occlusion. Ordinary saves can leave these results pending so the source edit can be saved first. Update the pending results before publishing the map. [Derived terrain guide](docs/derived-map-results.md) · [UID repair guide](docs/uid-repair.md)

## Terrain, roads and vegetation

- Sculpt terrain, flatten and blur, edit holes and area IDs, paint vertex colors and textures, and work with water, heightmaps and alpha masks. Import and export alpha masks for existing non-base layers.
- Retail displays the first **eight** layers per chunk. The editor can hold and preserve up to **16**, including hidden layers 9–16. The texture picker can replace a layer while keeping its weight, swap textures and weights, reorder slots and remove zero-weight layers.
- **Road / Line** supports nodes and freehand strokes, live previews, separate surface and shoulder materials, rounded bends, sharp corners, closed loops, spray, and optional terrain shaping.
- **Grass** can sample existing ground effects, display its 8 × 8 grid, and block or restore regrowth under roads and buildings.
- **Road, Path and Scatter** retain drafts while editing. Undo and redo work on draft changes. Applying a draft groups the edits into an undoable operation.

## Models and object placement

- Browse M2 and WMO assets with project favorites and recent items. Modern rendering includes external skin and skeleton data, model animations, geometry LOD, layered materials, decals, particles and ribbons. Preview quality is adjustable. [Retail model guide](docs/retail-models.md)
- **Scatter** places groups drawn from up to 32 M2 models, with slope and spacing controls.
- **Path** repeats objects along walls and fences. Assign start, end and intermediate pieces, keep section size fixed or fit the sections between nodes.
- **Select / Join** supports selection by height and joining modules along their bounds. Rotate around the selection center, first object or last object. Store reusable groups as project prefabs.

## Retail lighting, skies and water

- Preview and edit **DB2 atmosphere and sky**, global and local light profiles, zone lighting and time of day. Preview WDL sky scenes and supported player conditions.
- Edit point lights in `_lgt.wdt`. Export supported lighting differences for TrinityCore as hotfix SQL. [Retail lighting guide](docs/retail-lighting.md)
- Toggle baked terrain shadows and dynamic shadows independently. Retail rendering includes regional fog, sky models and stars, water depth and shoreline blending, WMO interior lighting, and transitions toward exterior light.
- Choose basic water, reflection, refraction or both. Retail water material frames are decoded in the background. Temporary simplified water is displayed while detailed frames load.
- Windows requests **OpenGL 4.6 Core** and falls back to **4.1 Core**. Frame logs and optional GPU timings help isolate stalls. Experimental batch bindings and GPU visibility paths remain opt-in. The terrain fix in this update was visually checked on a Radeon RX 580 in Nerpa and around Stormwind. Long project and map loads can still occur.

## Interface and tooling

- The project selector provides recent projects, favorites and project creation. Select a language in the selector or the **Noggit** menu, then restart.
- English and **21 additional languages** are bundled. Coverage spans menus, dialogs, tools, settings and shortcut help. Many entries began as machine translations, and some labels and diagnostics can still appear in English. Community language packs can override or extend the bundled strings. [Language guide](docs/interface-languages.md)
- Other tools include the minimap editor, area triggers, zone and sound selection, brush stacks and node scripting. The optional Mapping MCP server exposes mapping workflows to compatible tools. [Mapping MCP](tools/mapping-mcp/README.md)
- Modern projects load assets through CASC and the community and project listfiles. Compatible WDC4/WDC5 DB2 tables can use a matching layout hash. The log shows the client build, failed assets and the OpenGL profile used by the viewport.

## Allen K. McWood's contributions

| Contribution | Features integrated into ShadowWorld Noggit |
| --- | --- |
| [PR #8](https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern/pull/8) | Modern M2/WMO materials and animation, Retail preview controls, split ADT metadata, scoped UID repair and derived-map workflows |
| [PR #9](https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern/pull/9) | Retail terrain layering and height blending, exact terrain holes, texture uploads, model rendering stability and deferred terrain generation |
| [PR #10](https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern/pull/10) | Road Editor, Retail DB2 atmosphere and zone boundaries, point lights, TrinityCore hotfix SQL and journaled split ADT saves |
| [PR #12](https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern/pull/12) | OpenGL 4.6, GPU timings, road and grass tools, object paths, scatter, snapping and pivots, water optics, and improvements to sky, fog, shadows, WMO lighting and visibility |

Thanks to [Allen K. McWood](https://github.com/Allen-K-McWood) for the major Retail editing and rendering work, and to the Noggit and Noggit Red contributors, Natsirt867 for terrain layer authoring, T1ti and the archive/database contributors, and Prophecy-RP for build infrastructure.

## Install and build

Extract the Windows x64 ZIP and run `Start-ShadowWorld-Noggit.cmd` or `noggit.exe`. Keep your projects and settings when updating. Verify important changes in the matching game client, especially with beta client builds.

For a source checkout, use the maintained Retail branch and initialize its dependencies.

```powershell
git clone --recursive --branch shadowworld-modern-retail-preview https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern.git
Set-Location ShadowWorld-Noggit-Red-Modern
./tools/apply-local-dependencies.ps1
cmake -S . -B build -A x64 -DQt5_DIR="<Qt-install>/lib/cmake/Qt5"
cmake --build build --config Release --target noggit
```

The build uses Visual Studio 2022 and Qt 5.15. The executable is written to `build/bin/Release`. The Complete Source ZIP includes dependency snapshots. See the [original Noggit Red build and contribution notes](docs/upstream-noggit-red.md) and [regression tests](tests/README.md).

Report issues with the exact client build, the map and tile, and the relevant part of `log.txt`. World of Warcraft and related assets belong to Blizzard Entertainment. Game assets are supplied by your client installation.
