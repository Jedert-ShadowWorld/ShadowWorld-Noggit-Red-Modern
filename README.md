# ShadowWorld Noggit Red Modern

ShadowWorld's multi-client fork of Noggit Red. One executable provides project
targets for Wrath of the Lich King, Shadowlands 9.2.7, Retail 12.1, and
Forever 1.60.x; these are not separate client builds.

This fork is based on Natsirt867's Noggit Red
`terrain-texture-layers-authoring` work and extends the editor to newer
World of Warcraft map formats.

> **Supported builds and backups**
>
> The core project, map, terrain, object, and save workflows are available for
> the four targets above in a single build. Forever is a beta client and its
> data layouts may change between updates. Keep backups of maps before editing
> and verify important changes in the matching game client.

Shadowlands, Retail, and Forever terrain edits and M2/WMO placements are saved
in their respective modern map formats. WotLK projects continue to save in the
WotLK format. Cross-version conversion is planned for a later release; saving
a project does not convert it to another client version.

The editor stores up to **16 terrain texture layers per chunk**. For Retail
12.1.7, the game and editor display **slots 1–8**. Ordinary painting, stamps
and roads use these eight slots. Existing layers 9–16 are kept when saving.
Other project types keep their existing layer limits.

In the texture picker, choose a target slot from the list. **Replace** applies
the palette texture without losing that slot's painted weight. **Swap with...**
exchanges layers and weights, including between visible and hidden slots.
Use the arrows to reorder, **Remove** to delete or **+** to add the palette
texture. Adding a hidden layer requires confirmation. Ctrl+Z undoes edits.

For chunks with extra layers, **Remove zero-weight (>8)** clears unused
hidden slots. **Compact to 8** reclaims unused slots across the chunk when
the weighted layers fit. If more than eight layers have weight, decide which
ones to move or remove explicitly.

## Preview

### Terrain Editing

![ShadowWorld Noggit Red Modern terrain editor](docs/images/shadowworld-noggit-red-modern-editor-16layer.png)

*ShadowWorld Noggit Red Modern running the existing Noggit terrain and texture editing workflow. The editor shown here also includes the terrain texture layer authoring work this project builds upon.*

### Modern Client Project Creation

![Shadowlands project creation](docs/images/shadowlands-project-creation.png)

*Project creation supports WotLK, Shadowlands, Retail, and Forever targets.*

## Workflow

### Local object tools

Press **9** for **Objects**. In the **Asset browser**, search by name or path.
**Favorites** and the 40 most recent models are kept separately for each project.

- **Scatter** — drag M2 files onto the brush, Ctrl+click a placed model,
  paste copied M2s with **Ctrl+V** or choose **From → Selection**.
  Drag on terrain to move the preview. Release to check slope and spacing.
  Clear **Preview models**
  to use colored flags instead.
  Change spacing, slope, scale or seed, then **Apply**. The placed models
  stay selected. **Ctrl+Z** removes the entire stamp.
- **Objects → Prefabs** — name a selection and save it under the project's
  `.noggit/prefabs`. Choose **Pick on map**, click the terrain and adjust
  rotation, scale and vertical offset before **Place copies**.
- In the gizmo bar, choose independent movement and rotation increments.
  Use the center, first or last selected object as the pivot. Enable
  **Rotate around pivot point** in **Movement Options** for group rotation.
- **Path** — choose a wall in **Repeat**, then drag on the terrain.
  Right-click a selected object in **Objects → Use selected in Path** or
  open the slot menu for the current selection, clipboard or **Pick on map**.
  **Ctrl+V** takes the file and scale from Noggit's object clipboard.
  **Ctrl+click** samples a model on the map. If models overlap, pick one
  from the list under the cursor.
  Click to extend, click a segment to insert a node, drag nodes to adjust.
  **Start** and **End** take optional towers. **Start → End** copies the first
  tower. Use **Between** for intermediate towers at interior nodes, and
  **Repeat after** for intervals of N sections within each segment. Select a
  node to toggle its tower or press **Delete** to remove the node.
  **Lock section size** keeps the chosen scale and snaps joints to whole
  sections by default. Uncheck it to resize sections to reach exact nodes.
  **Reuse matching fence posts** uses an embedded Between mesh at a joint
  once. Disable it to force separate posts.
  Under **Scale, rotation and joints**, use **Inset** to extend sections into
  a support. **Fit to WMO foundations** uses centerline samples near the base.
  **Place** creates the whole path as one undoable edit.
- **Select / Join → Select objects by floor** — pick a surface or use the last selected
  object. Filter loaded M2 and WMO origins by radius and vertical range.
- **Select / Join → Join two objects** — select the fixed module first, then Shift-click
  the moving one. Choose bounding-box faces, preview the joint and click **Join objects**.
- **Show viewport hints** toggles the selection and transform readout.
- **3 → Road → Place objects along line** — draw the path, pick one model and
  choose **Space objects along line → Copy selected object → Fit model bounds**.
  Set **Edge gap** and check the preview for possible overlaps in red.

### Latest release: KKOE 1.4.8

Press **3** in Retail to switch between **Texture**, **Grass** and **Road**.
In Road, select **Paint road**, **Shape terrain height** or **Place objects along line**.
Click **Surface** or **Shoulder** to browse materials for that slot. **Use current**
copies the painter selection. **Reset slot** restores the current texture for the
surface or blends the shoulder into the terrain. Switching tabs keeps the draft.
**Live preview** shows the painted road directly on the terrain. Turn off **Guides**
to inspect the textures, or toggle the preview to compare with the original.
**Spray** offers clean edges, worn cobbles and dirt trails. **Tune** adjusts the
strength, spread, patch size and pattern without changing the materials.
**Round corners** controls how early a bend starts. Select a node and use
**Sharpen** or **Round** to override it. **Close loop** connects the ends.
**Apply** paints the road as one undoable edit. **Esc** discards the draft.
In height mode, **Check** reports the affected area and height changes.
The Retail lighting editor now supports sky profiles, zone boundaries and map point lights.
Thanks to Allen for contributing these tools and the split-ADT save improvements in [PR #10](https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern/pull/10).

See the [KKOE 1.4.8 changes and download instructions](docs/releases/1.4.8.md)
and [GitHub releases](https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern/releases/latest).

### Native DB2 Release (v1.4.3)

- Modern map creation and metadata editing write native `Map.db2`.
- Area, trigger, light, ground effect, music and ambience edits write the
  corresponding modern DB2 tables. WotLK retains its existing DBC save path.
- The writer retains the loaded container/layout and unedited fields.
  Unknown layouts and unresolved encrypted sections fail visibly.
- Eleven Shadowlands editor-table round-trip tests passed. Native Map tests
  passed on Shadowlands WDC3 and Retail WDC5. The project author confirmed
  new-map save/reopen on Shadowlands `Teszt-1`, with six texture layers,
  M2 placements and water.
- Full SoundKit/SoundKitEntry editing and cross-version conversion are not
  included. Other client builds/layouts still require matching definitions
  and validation; this is not a claim of universal client compatibility.

See [Native DB2 release notes](docs/releases/v1.4.3-native-db2.md).

### SaveFix Update (v1.4.3)

- Shadowlands split-ADT saving accepts shipped OBJ1 layouts without optional
  `MLDL` or `MLFD` chunks, including empty object lists.
- Split ADT parts are staged before replacement. If a later commit fails,
  the writer attempts to restore the previously committed project overrides.
- Incomplete saves display an error, retain failed tiles as changed and keep
  undo history instead of reporting a successful save.
- Shadowlands save/reopen was checked on Hillsbrad and Lost Isles. The Lost
  Isles test saved 40 loaded tiles without a save error; edited terrain and
  objects survived reopening. Automated tests cover 36 original Hillsbrad
  OBJ1 files and file-write failure/rollback cases.

See [SaveFix release notes](docs/releases/v1.4.3-savefix.md). This update does
not claim to resolve every modern-client rendering issue or convert maps
between client generations.

The goal is to work with multiple WoW client/map generations in one editor
without requiring maps to be converted back to WotLK. The workflow is:

-   Select the target client/map version when creating a Noggit project.
-   Read assets and map data directly from the selected client.
-   Edit terrain and objects using the appropriate format/features.
-   Save terrain and M2/WMO placement changes in the selected project's native
    map format.

Version-specific readers and writers handle the differences between clients.

### Desktop OpenGL

Noggit requests OpenGL 4.6 Core and retries with 4.1 Core if the driver
cannot provide it. See the startup and MapView versions in log.txt.
Set NOGGIT_GL_LEGACY=1 before launch to force the 4.1 request.
On 4.6, NOGGIT_GL_MULTIBIND=1 enables experimental terrain texture
batching for one pass at a time. It is off by default because performance
varies with the driver and texture count. Legacy mode takes precedence.

NOGGIT_GL_MDI selects experimental indexed Multi-Draw Indirect in a
4.6 world pass. Set it before launch to 1 for instanced M2s, 2 for Retail
WMO groups, or 3 for both. Leave it unset for normal rendering. The M2
path keeps adjacent compatible passes together and can address individual
transforms via baseInstance. WMO commands preserve the original material
ranges inside each packed draw. These paths can cost more than the existing
instancing and contiguous index packing. The indirect_draw GPU test checks
index offsets, instance counts, framebuffer pixels and binding restoration.

NOGGIT_GL_SSBO selects shared geometry for 4.6 world rendering. Use 1 for
instanced M2s, 2 for Retail WMO groups or 3 for both. It is off by default.
Static vertices, WMO material records and 16-bit indices share 16 MiB pages
within a context. The world uploads model transforms once per pass. Shared
meshes take precedence over NOGGIT_GL_MDI. Preview LODs, oversized meshes
and unsupported layouts use the original buffers, which remain allocated
for fallback and other views.

NOGGIT_GL_BATCH enables experimental cross-model material batching for
the corresponding NOGGIT_GL_SSBO bits (1 M2, 2 WMO, 3 both). Set both
variables to 3 to try both paths on 4.6. Leave BATCH unset for ordinary
shared draws. Each pass preserves draw order and uses gl_DrawID to index
its material SSBO. Consecutive opaque and alpha-key WMO groups can share
15 texture arrays. Static single-stage Retail M2s share up to three.
Blend passes, bone animation, decals and incompatible materials retain
the direct path. The shared_geometry GPU test checks both shader variants,
texture slot remapping, overflow and shared geometry offsets.

NOGGIT_GL_STREAM controls the upload path within GL_BATCH on OpenGL 4.6.
Level 0 uses transient uploads. Level 1 adds a persistent coherent buffer
with three fenced slots per context and model type. If the GPU still owns
all three slots the pass falls back to transient uploads. Level 2 also
tracks GL state between adjacent packets and skips direct setup for opaque
WMO groups. Level 3 (default within GL_BATCH) reuses the packed commands,
sampler slots and material records when their ordered inputs match.
A slot holds 4096 commands. Excess draws use the direct path. The two
streams reserve about 5.34 MiB of GPU storage per active context, plus
CPU-side cache data. Changing a material, placement, texture, index range
or visibility can invalidate a run. Animated poses and M2 instance matrices
are still updated by their own paths. The shared_geometry test checks the
ring, nested acquisition, cache invalidation and framebuffer colors.

For experimental visibility in the main 3D viewport, set NOGGIT_GL_CULL
to frustum or hiz before starting the editor. Both request batch and SSBO
mask 3 unless overridden. OpenGL 4.1 keeps the CPU path. The compute pass
filters compatible M2 instances and WMO draw commands in a separate buffer.
The hiz mode uses current-frame terrain depth for WMO and adds WMO depth for
M2. Unsupported depth attachments fall back to frustum tests. Direct draws
and unsupported materials keep their existing rendering path.

NOGGIT_WMO_LOD=distance uses authored Retail GFID group meshes with projected
diameter thresholds of 256, 96 and 32 pixels and 15% hysteresis. Values 0
through 3 request a fixed level for inspection. Missing or pending levels
use the nearest ready finer mesh. Picking and selected objects use primary
geometry. For both switches auto (the default) and off keep the previous
rendering policy. These experiments have no proven general frame-time win.

For the modern_terrain_shader test only, NOGGIT_GL_BENCH selects 41
(legacy), 46-single (preferred context with standard bindings), or 46
(preferred context with batching). Check the reported GL version and
multi flag for fallback. BENCH columns are target width, occupied slots,
draws, sample index, CPU submission ms, synchronized wall ms and GPU ms.
These offscreen batches measure terrain work in isolation.

### Startup and listfile updates

The project folder setting identifies a collection, so opening the menu does
not load a project from that folder. Automatic opening uses the explicit
favorite-project preference. Client validation follows the selected project;
Retail uses CASC and does not require a WotLK `realmlist.wtf`.

Modern projects reuse an unchanged, recently checked listfile without a network
request for six hours. Later checks use the release ETag before downloading a
changed CSV. A failed check retains a usable local file and waits ten minutes
before retrying; missing or changed files bypass this cache. MPQ clients use
their archive file lists. Startup logs separately time the update check and
client/archive initialization. CASC root names are hydrated once per opening,
without an extra full CSV scan for diagnostics.

### Retail Models and Preview

Retail model loading, layered materials, asynchronous texture readiness and
preview controls are described in [Retail models](docs/retail-models.md),
including version boundaries, regression checks and remaining limitations.

### Retail Map Saving and Repair

Retail projects generate diffuse and terrain-normal maptextures in
`world/maptextures/<map>/` when saving, alongside terrain LOD height updates
and closure of obsolete LOD holes. The Minimap Editor also offers generation for
selected or pending tiles. Results that still need updating are recorded in the project.
See [Retail derived map results](docs/derived-map-results.md) for output formats,
save behavior and supported edits.

For maps with broken object references, **Review and fix UIDs...** lists
problematic placements before applying changes. Confirmation saves backups and
a report, removes the listed placements, and rebuilds UIDs, bounds and tile
references for valid placements. Full-map repair transfers their LOD and instance
data across tiles and rebuilds local dictionary references.
See [Retail UID repair](docs/uid-repair.md).

These workflows are specific to Retail; the other project targets retain their
existing save and repair behavior.

## Current Capabilities

### Available in This Build

-   Existing WotLK/Noggit functionality remains the current editing
    foundation.
-   The project selector and project creation offer **WotLK, Shadowlands,
    Retail, and Forever** in the same executable.
-   Modern CASC client initialization has been extended.
-   WoW `_retail_` client paths can be resolved to the installation root
    containing `.build.info`.
-   Client build detection using `.build.info` has been added.
-   Shadowlands **9.2.7** and Retail **12.1** client data are read through
    CASC; terrain, M2s, and WMOs are handled by version-aware paths.
-   Forever **1.60.x** CASC and its distinct `Map.db2` WDC5 layout have
    dedicated support. New beta client layouts can still require updates.
-   The project list can be forced at startup with
    `noggit.exe --project-selector`.
-   Modern `Map.db2` and `LiquidType.db2` definitions/layouts have been
    added, including layout-hash selection for the supported builds.
-   When a newly updated modern client build is not yet listed in a DBD file,
    WDC4/WDC5 tables can use an existing definition with the same layout
    hash. A genuinely new layout still needs a matching definition.
-   WDC4 format detection has been added to the database library.
-   WDC4 data is currently routed through the WDC5 reader where
    compatible.
-   WDC3 record/section handling has additional bounds and safety
    checks.
-   Modern `Map.db2` field/layout differences are handled in several
    map/project UI paths.
-   Additional guards have been added around map, tile, asset and
    asynchronous loading.
-   Asset and asynchronous loading diagnostics help identify unsupported
    client data and map failures.
-   Terrain texture loading, painting, and rendering support up to **16
    texture layers per chunk**. This is a code limit, not a guarantee that
    every target client accepts every combination.
-   Modern split ADT saving writes terrain/texture and M2/WMO placement parts
    in the selected modern format, including `_obj1.adt` and `_lod.adt` where
    applicable. WotLK retains its existing ADT save path.
-   The project selector uses a Shadow-World themed, animated Qt interface.
-   The project selector scales down for smaller available screen sizes.
-   Alphamap PNG import/export supports layers 1 through 15 (the base
    texture has no alphamap). A target chunk must already contain the
    corresponding texture layer before its PNG can be imported.

### Compatibility Notes

-   Client-specific DB2 layouts can change, especially in Forever beta builds;
    a matching table hash does not always imply an identical record layout.
-   Some modern materials, lighting, particles, liquids, and WMO variants may
    render differently from the game client.
-   Test important saved terrain and object changes in the matching game
    client. The four targets have not been exhaustively regression-tested
    after every change.

### Outside the Current Scope

-   Automatic creation of every database file needed by a completely new
    modern map.
-   Two-way WotLK/modern map conversion. This is planned for a later release,
    not performed by the current save operation.

## Version Direction

The modern reader and writer keep **9.2.7 / Shadowlands** support alongside
version-aware paths for **Retail 12.1** and **Forever 1.60.x**. WotLK
retains its existing editing and WotLK-format saving behavior.

Definitions for later WoW builds may be included without full editor support
for those builds. A matching DB2 layout hash establishes table compatibility,
not end-to-end map editing compatibility.

Future development is intended to add explicit two-way conversion between
client formats rather than treating all post-WotLK clients as one generic
"modern" format.

## Modern Terrain Texture Layers

This fork is based on the `terrain-texture-layers-authoring` development
branch. The 16-layer path is enabled for terrain loading, painting, rendering,
and saving across WotLK, Shadowlands, Retail, and Forever projects. The target
client's format and renderer still decide which layer combinations can be used
in game.

## Modern ADT Development

Modern split ADTs are loaded from the selected client's storage. The writer
preserves and updates supported root, texture, and object parts rather than
down-converting the map to WotLK. Unsupported layouts or assets may still
fail; diagnostics and safety guards remain enabled. Check the saved result
in the matching game client before relying on it.

## ShadowWorld Dependencies

This fork uses ShadowWorld-maintained branches of several Noggit
dependencies:

-   **ShadowWorld-Blizzard-Archive-Library**
    -   Modern CASC client path handling.
    -   `_retail_` installation root handling.
    -   CASC locale fallback required by the current modern-client
        workflow.
-   **ShadowWorld-Blizzard-Database-Library**
    -   WDC4 format recognition.
    -   WDC4/WDC5 reader compatibility work.
    -   Safer WDC3 section and record handling.
-   **ShadowWorld-DBD-Definitions**
    -   Extended `Map.db2` definitions.
    -   Shadowlands 9.2.7 layouts.
    -   Additional later-client `Map.db2` layouts used for future
        development.

These repositories are included as Git submodules.

Clone recursively:

``` bash
git clone --recursive --branch retail/more_worked git@github.com:rp-s-tech/Noggit.git
```

For an existing clone:

``` bash
git submodule update --init --recursive
```

Example Windows build with Visual Studio 2022 and Qt 5.15:

``` powershell
cmake -S . -B build -A x64 -DQt5_DIR="<Qt-install>/lib/cmake/Qt5"
cmake --build build --config Release --target noggit -j 8
```

The executable is written to `build/bin/Release`. Run
`noggit.exe --project-selector` to always open the project selection
window instead of automatically loading the configured or favorite
project.

## Development Philosophy

The goal is not to replace WotLK support with one hard-coded modern
client version.

The intended direction is a version-aware Noggit architecture where
projects can select their target client/map format and the appropriate
readers, writers and features can be used for that target.

The supported client paths share one executable while retaining
version-specific parsing and saving behavior. New client builds may
require updates to those paths.

## Community

Development discussion, testing and progress updates for ShadowWorld
Noggit Red Modern are available on the ShadowWorld Discord:

**Discord:** https://discord.gg/sgsRdfDWkD

## Contributions and Testing

Testing, research and contributions from other WoW modding developers
are welcome.

Especially useful areas currently include:

-   Shadowlands 9.2.7 ADT parsing.
-   Modern ADT chunk/layout research.
-   Modern `Map.db2` handling.
-   CASC asset loading.
-   Modern WMO loading.
-   Version-aware map readers/writers.
-   Testing modern terrain data in actual clients.

If you test this fork, please include the exact WoW client build and
relevant logs when reporting problems.

## Credits

This project builds upon the work of the Noggit community and the
developers of Noggit Red.

Special credit to:

-   [Allen K. McWood](https://github.com/Allen-K-McWood), contributing developer,
    for his substantial help and development work on modern model rendering,
    terrain texturing, loading stability and deferred map generation in PRs
    #8 and #9. Thank you, Allen, for your expertise, time and continued support!
-   Noggit / Noggit Red contributors.
-   Natsirt867 for the `terrain-texture-layers-authoring` branch and
    modern terrain-related work.
-   T1ti and contributors for the Blizzard archive/database libraries.
-   Prophecy-RP contributors for the build/DBD definition
    infrastructure.

ShadowWorld-specific modern client experimentation and integration is
maintained in this fork.

## Disclaimer

This is community-developed software intended for WoW modding and
research. Back up project data before editing, especially when using
new or beta client builds.

World of Warcraft and related assets/formats are property of Blizzard
Entertainment.

No Blizzard game assets are distributed with this repository.

------------------------------------------------------------------------

# Original Noggit Red Documentation

The documentation below originates from the upstream Noggit Red project
and is retained for build instructions, development information,
licensing information, and coding guidelines.

# Releases

Prebuilt executable are availables in the discord:
https://discord.gg/NqvM3xE5uS

# LICENSE

This software is open source software licensed under GPL3, as found in
the COPYING file.

# BUILDING

This project requires CMake to be built.

It also requires the following libraries:

-   OpenGL
-   StormLib (by Ladislav Zezula)
-   CascLib (by Ladislav Zezula)
-   Qt5
-   Lua5.x

On Windows you only need to install Qt5 yourself, the rest of the
dependencies are pulled through FetchContent automatically. Supporting
for Linux and Mac for this feature is coming in the future. In case
FetchContent is not available (e.g. no internet connection), the find
scripts will look for system installed libraries.

Further following libraries are required for MySQL GUID Storage builds:

-   LibMySQL
-   MySQLCPPConn See below for detailed instructions

## Windows

Text in `<brackets>` below are up to your choice but shall be replaced
with the same choice every time the same text is contained.

### MSVC++

Any recent version of Microsoft Visual C++ should work. Be sure to
remember which version you chose as later on you will have to pick
corresponding versions for other dependencies.

### CMake

Any recent CMake 3.x version should work. Just take the latest.

### Qt5

Install Qt5 to `<Qt-install>`, downloading a pre-built package from
https://www.qt.io/download-open-source/#section-2.

Note that during installation you only need **one** version of Qt and
also only **one** compiler version. If download size is noticably large
(more than a few hundred MB), you're probably downloading way too much.

### StormLib

This step is only required if pulling the dependency from FetchContent
is not available. Download StormLib from
https://github.com/ladislav-zezula/StormLib (any recent version).

-   open CMake GUI
-   set `CMAKE_INSTALL_PREFIX` (path) to `<Stormlib-install>` (folder
    should not yet exist). No other things should need to be configured.
-   open solution with visual studio
-   build ALL_BUILD
-   build INSTALL
-   Repeat for both release and debug.

### MySQL

Required for MySQL GUID Storage builds. download MySQL server
https://dev.mysql.com/downloads/installer/ and MySQL C++ Connector
https://dev.mysql.com/downloads/connector/cpp/ \* open CMake GUI \* set
`MYSQL_LIBRARY` (path) to `libmysql.lib` from your MYSQL server install.
e.g `"C:/Program Files/MySQL/MySQL Server 8.0/lib/libmysql.lib"` Note :
In new connector versions, developments components aren't included by
default anymore in the "Typical" setting, you need to enable
`Legacy JDBC API->Development Components` during installation. \* set
`MYSQLCPPCONN_INCLUDE` (path) to the folder containing
`cppconn/driver.h` from your MYSQL Connector C++ install. e.g
`"C:/Program Files/MySQL/Connector C++ 8.0/include/jdbc"` \* set
`MYSQLCPPCONN_LIBRARY` (path) to `mysqlcppconn.lib` from your MYSQL
Connector C++ install. e.g
`"C:/Program Files/MySQL/Connector C++ 8.0/lib64/vs14/mysqlcppconn.lib"`
\* Don't forget to set your SQL settings and enable the feature in the
noggit settings menu to use it.

### Noggit

-   open CMake GUI
-   set `CMAKE_PREFIX_PATH` (path) to
    `"<Qt-install>;<Stormlib-install>"`,
    e.g. `"C:/Qt/5.6/msvc2015;D:/StormLib/install"`
-   set `BOOST_ROOT` (path) to `<boost-install>`,
    e.g. `"C:/local/boost_1_60_0"`
-   (**unlikely to be required:**) move the libraries of Boost from
    where they are into `BOOST_ROOT/lib` so that CMake finds them
    automatically or set `BOOST_LIBRARYDIR` to where your lib are (.dll
    and .lib). Again, this is **highly** unlikely to be required.
-   set `CMAKE_INSTALL_PREFIX` (path) to an empty destination, e.g. 
    `"C:/Users/blurb/Documents/noggitinstall`
-   configure, generate
-   open solution with visual studio
-   build ALL_BUILD
-   build INSTALL

To launch noggit you will need the following DLLs from Qt loadable.
Install them in the system, or copy them from `C:/Qt/X.X/msvcXXXX/bin`
into the directory containing noggit.exe, i.e. `CMAKE_INSTALL_PREFIX`
configured.

-   release: Qt5Core, Qt5OpenGL, Qt5Widgets, Qt5Gui
-   debug: Qt5Cored, Qt5OpenGLd, Qt5Widgetsd, Qt5Guid

## Linux

On **Ubuntu** you can install the building requirements using:

``` bash
sudo apt install freeglut3-dev libboost-all-dev qt5-default libstorm-dev
```

Compile and build using:

``` bash
mkdir build
cd build
cmake ..
make -j $(nproc)
```

Instead of `make -j $(nproc)` you may want to pick a bigger number than
`$(nproc)`, e.g. the number of `CPU cores * 1.5`.

If the build pass correctly without errors, you can go into build/bin/
and run noggit. Note that `make install` will probably work but is not
tested, and nobody has built distributable packages in years.

# SUBMODULES

The `cmake` submodule uses SSH access to
`git@github.com:rp-s-tech/Noggit.build-dependencies.git`. After migrating
an existing checkout, run `git submodule sync -- cmake` first.

Initialize and update the submodules at the revisions recorded by the
superproject. Run the following command at the root directory.

``` bash
git submodule update --init --recursive
```

To advance only the CMake dependency, start with a clean submodule and
run the following commands. Review and test the new revision before
committing the updated pin in Noggit.

```bash
git submodule update --init --remote --merge -- cmake
git diff --submodule=log -- cmake
git add -- cmake
```

# CODING GUIDELINES

File naming rules:

`.hpp` - is used for header files (C++ language).

`.h` - is used **only** for header files or modules written in C
language.

`.c` - is used **only** for implementation files or modules written in C
language.

`.cpp` - is used for project implementation files.

`.inl` - is used for include files providing template instantiations.

`.ui` - is used for QT UI definitions (output of QtDesigner/QtCreator).

### Project structure:

`/src/Noggit` - is the main directory hosting .cpp, .hpp, .inl, .ui
files of the project.

Within this directory the subdirs should correspond to namespace names
(case sensitive).

File names should use PascalCase (e.g. `FooBan.hpp`) and either
correspond to the type defined in the file, or represent sematics of the
module.

`/src/External` - is the directory of hosting included libraries and
subprojects. This is external or modified external code, so no rules
from Noggit project apply to its content.

`/src/Glsl` - is the directory to store .glsl shaders for the OpenGL
renderer. It is not recommended, but not strictly prohibited to inline
shader code as strings to `.cpp` implementation files.

### Code style

Following is an example for file `src/Noggit/Ui/FooBan.hpp`.

``` cpp
#ifndef INCLUDE_GUARD_BASED_ON_FILENAME
#define INCLUDE_GUARD_BASED_ON_FILENAME
// We do not use #pragma once in headers as it is technically not cross-platform.
// Use include guards instead. For example, CLion IDE creates them automatically on .hpp file creation.

// <> are prefered for includes.
// Local imports go here
#include <SomeLocalFile.hpp>

// Lib imports go here
#include <external/SomeLibCode.hpp

// STL imports go here
#include <string>
#include <mutex>
#include <vector> // etc

// Forward declarations in headers are encouraged. That prevents type leaking into bigger scopes
// Also reduces compile time
namespace Parent::SomeOtherChild
{
  class ForwardDeclaredClass;
}

// Namespaces are defined as PascalCase names. Namespace concatenation for nested namespaces
// is adviced, but not strictly enforced.
namespace Parent::Child
{
  // types are name in PascalCase,
  class Test : public TestBase
  {
    public:
      Test();
     
      int x; // public fields like that are discourged, but occur here and there through the project. 
      // Subject to refactoring.
      
      // methods are named in camelCase.
      // trivial getter methods are declared in the header file.
      int somePrivateMember() { return _some_private_member; } const;

      // trivial setters are declared in the header file. Preceded by "set" prefix.
      void setSomePrivateMember(int a) { _some_private_member = a; };
    
    // private members are snake lower case, separated by underscore, preceded by underscore to indicate they're private.
    private:
      int _some_private_member;
      ForwardDeclaredClass* _some_other_private_member_using_forward_decl;
      std::mutex _mutex;

    // static methods

    private:
      static void someStaticMethod();
    
  };
}

#endif
```

Following is an example for file `src/Noggit/Ui/FooBan.cpp`.

``` cpp
// the header of this .cpp comes first
// <> are prefered for includes.
#include <Noggit/Ui/FooBan.hpp>

// same order of includes as in header.

using namespace Parent::Child;

Test::Test()
: TestBase("some_arg")
, _some_private_member(0)
, _some_other_private_member_using_forward_decl(new ForwardDeclaredClass()) // do not forget to import ForwardDeclaredClass in .cpp
{
// body of ctor
}

void Test::someStaticMethod()
{
// local variables are named in snake_case, no preceding underscore.
int local_var = 0;

// preceding underscore is used on variables that are used for RAII patterns, such as scoped stuff (e.g. a scoped mutex)
std::lock_guard<std::mutex> _lock (_mutex); // _lock is never accessed later, it just needs to live as long as the scope lives.
// So, it has an underscore prefix.

someFunc(local_var); // free floating functions use the same naming rules as methods
}
```

Additional examples:

``` cpp

constexpr unsigned SOME_CONSTANT = 10; // constants are named in SCREAMING_CASE
#define SOME_MACRO // macro definitions are named in SCREAMING_CASE
```
