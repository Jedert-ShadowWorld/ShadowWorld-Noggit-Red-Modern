# Retail lighting and patch handoff

The Lighting Editor source selector identifies which data controls the effect
being edited. It displays the current map, project output path, FileDataID and
whether a map satellite comes from the project or the referenced client file.
Expand **Files and patch export** for the output path and patch actions.

## Choose the source

| Source | Editor support | Patch output |
|---|---|---|
| Atmosphere and sky, DB2 | Local sources, radii, zone boundary vertices, state-specific profiles, color bands and skybox selection | Save changed DB2 tables in the project’s `dbfilesclient` folder |
| Map point lights, `_lgt.wdt` | Add, edit, delete, discard and reload `MPL3` sources | Include the saved map satellite in the client patch |
| Terrain colors, ADT `MCCV` | Shader Painter and the vertex-color preview switch | Include the saved split ADT files in the client patch |
| Baked terrain shadows, ADT `MCSH` | Inspect, set or erase an individual shadow cell with undo and redo | Save the map and include the edited ADT shown in the inspector |
| Painted vertex lighting, ADT `MCLV` | Preserved by the Retail writer, with editing and preview pending | Retain this section when modifying ADTs externally |
| Terrain occlusion, `_occ.wdt` | Derived terrain-height rebuilding | Include the rebuilt satellite and related terrain results in the client patch |
| Sky scenes, WDL | Scene sections preserved during horizon rebuilding, with scene editing pending | External scene tools must preserve conditions, references and offsets |
| Fog volumes, `_fogs.wdt` | Source information, with volume editing and preview pending | Include an externally edited satellite in the client patch |

**Local DB2 atmosphere** and **Map point lights** independently control the
viewport preview. Turning off local DB2 atmosphere keeps the map's global
profile. These switches help identify the contribution of each source.
**Distance fog (F12)** toggles the active atmosphere's distance fog. It shares
the **View → Draw fog** setting and is independent of the local `_fogs.wdt` volumes.
The terrain page exposes the existing **Vertex colors** and **Baked shadows**
switches and links to **Shader Painter**. Preview switches do not author data.

The point-light preview distributes its budget over a 7 × 4 screen grid.
Each region gets up to 16 visible sources and can use spare capacity for up
to 32. A selected light takes priority in the regions it illuminates. `MSLT` spot lights,
projected textures and flicker are retained in the saved file, with preview
and editing support pending.

## Edit a map satellite

1. Select **Map point lights (_lgt.wdt)**. Left-click the center of a light,
   its visible sphere, or the illuminated terrain. The sphere shows the outer
   radius. The inspector opens with the point ID, file and
   editable values. A surface click selects the strongest contributing point
   from that part of the viewport.
2. To pick from a list, use **Nearby points (64 closest)** or **All points on
   this map** and filter by ID. Click the row to open it. The back button
   returns to that list. **Preview this point only** isolates its contribution
   while you adjust it.
3. Drag the translation arrows or plane handles to move the selected light.
   Its position and illuminated surface update together. Click empty space
   to leave the inspector. Position, color, radii, intensity, additions and
   deletions stay in the draft until **Save Map Lights**.
4. Review the added, edited and deleted counts. **Discard** restores the last
   loaded or saved version. **Reload** reads the effective project/client file
   after confirmation if a draft exists.
5. Save, then include the displayed output in the client patch. A file changed
   by another editor session causes a save conflict so the newer disk version
   can be reviewed before retrying.

The native writer retains existing IDs, auxiliary fields, animation and texture
palettes, spot lights and unknown chunks. New point IDs are allocated above the
existing point and spot IDs. If the root WDT has no light-satellite FileDataID,
the patch author must allocate one and set the `MPHD` light-file reference for
the client to load the new satellite.

### Place a light in a model

For a map point light, use Ctrl+X to cut or Ctrl+C to copy. Point at the luminous
part of a lamp and press Ctrl+V to place it immediately. **Object placement**
offers **Model surface under cursor** and **Model pivot under cursor**. Terrain
hits use the ground surface in either mode. There is no Pick button or pending
click. A cursor outside the viewport, over the sky or outside valid map bounds
leaves the clipboard and map unchanged.

**Use Selected Object Pivot** moves a selected local light to the single model
selected in Object Editor. This also works for local DB2 light anchors.

The inspector identifies the reference model and UID, its world X/height/Z,
and the source's game XYZ. Adjust **Local X**, **Local height (Y)** and **Local Z**
to place the source inside the lamp. These offsets follow the reference model's
rotation and scale, with a spin-button step of 0.05 local units. The translation
gizmo and coordinate fields also update these offsets.

The reference captures the object's coordinate frame for the current editing
session. Selecting another light clears it. Saving writes the light's final
world coordinates to its existing lighting output. Later object movement
requires placing the light again. The same controls are available for local
DB2 light anchors.

`_occ.wdt` contains `MAOI` and `MAOH` terrain occlusion data. After sculpting
terrain, save it and use **Update Project Terrain Results**. A retained
occlusion surface above the edited terrain can hide valid geometry. WDL sky
scenes have separate conditions and schedules, which require matching scene
support before they can be previewed automatically.

## Inspect a baked terrain shadow

Choose **Terrain colors and shadows (ADT)** and left-click the ground. The
inspector identifies the tile, chunk, cell in the 64 × 64 mask, and backing
ADT. Enable **Baked shadows (MCSH)** to see the result of setting or erasing
the selected cell. Undo and redo apply to the shadow edit. Save the map to
write the change. **Back to terrain overview** clears the selection.

## Save DB2 work for the team

In **Atmosphere and sky (DB2)**, click a visible volume or polygon outline
to open its profile. You can also choose a light in the nearby or map-wide
list. A viewport miss clears the inspected source and leaves the source browser
on its current layer. The inspector identifies the Light ID and any linked
zone. A cyan outline marks the selected volume or zone boundary. Use the
gizmo to move a local light's anchor. To reshape a selected zone, drag a
cyan vertex along the displayed horizontal plane. The active vertex turns
gold and the inspector shows its ID and coordinates. Releasing outside the
map or viewport cancels the drag. Each release records one move for Ctrl+Z.
Enable **Hold atmosphere preview** to keep its profile active while moving
the camera. Return to the map-wide list to choose another profile, including
the global light. Save edits with **Save Project Lighting**.

Retail reads each table from the project's `dbfilesclient` directory first.
If the file is absent, Noggit reads it from CASC. Opening a map does not
create copies. An unreadable project file must be repaired or restored.

**Save Project Lighting** writes only changed tables. Moving a light can
create just `light.db2`. Profiles, time keys, skyboxes and polygon vertices
use `lightparams.db2`, `lightdata.db2`, `lightskybox.db2` and
`zonelightpoint.db2`. Noggit edits and validates rows in memory before
staging one replacement per changed table. It checks for changes during
the save and attempts rollback on a commit error. Keep backups because an
interrupted multi-file save can leave the project partially updated.

Shared and stock profiles are cloned for the edited light and state.
Later edits can reuse a private project profile. A boundary move retains
the vertex ID, order and zone reference. Reopen the map if another editor
changes the same vertex. Use Del or **Delete Selected Light** to remove a
local light. Global lights and those referenced by ZoneLight are protected.

Version the changed DB2 files together. Old `hotfix_Lighting.csv` files
are left on disk and no longer applied automatically. Check older projects
for CSV-only changes and migrate them before continuing work.

Optional SQL export compares saved project tables across all maps with the
current CASC data. It has no deployment history. Removing a project-only
light leaves no deletion record for SQL export, and its ID can be reused.
Track such removals separately if earlier additions were already deployed.

## Export a TrinityCore hotfix

1. On the DB2 source page, expand **Files and patch export** and choose
   **Optional: export DB2 differences to SQL**.
2. Select the target core source directory containing `src/server`. The
   exporter checks that core's DB2 metadata, loaded stores, field types and
   prepared-statement columns against the project's actual DB2 layouts.
3. Review the saved addition, update and deletion counts. Enter a Push ID and
   the first and last Unique IDs reserved by the server administrator.
   Both interval boundaries are included. The patch needs one Unique ID for
   every changed record, and export rejects a reservation that is too small.
   A new package uses a Push ID greater than existing pushes. Modified package
   values require newly reserved IDs because clients cache hotfix records.
4. Choose a SQL destination. Review the complete generated rows, table and
   layout hashes, client build and operation comments before sharing it.
5. Send the SQL to the administrator of the matching TrinityCore hotfixes
   database. Include any client map-file patch separately and follow the
   server's normal deployment and client-validation process.

The exporter writes complete rows for additions and updates. For a table with
an active server store, it populates that store's native hotfix table and
`hotfix_data`. For a table served through TrinityCore's generic path, it writes
the serialized record to `hotfix_blob` and its metadata to `hotfix_data`.
For a core with the configured light stores and generic zone-point delivery,
this means `light`, `light_params`, `light_skybox`, and the blob path for
`LightData` and `ZoneLightPoint`. The point layout check also verifies the
parent relationship that identifies its zone. Numeric blob records are
provided for all supported locales.

`hotfix_data.Status = 1` publishes a complete row and `Status = 2` publishes
a deletion. Custom typed rows use `VerifiedBuild = 0`, following TrinityCore's
custom-row loading order. The exported metadata records the actual client
build. Changed references must resolve to effective profiles, skyboxes, and zones.

The SQL package checks reserved ID collisions, newer superseding pushes and
identical payloads on replay. It requires the participating tables to use
InnoDB and applies data writes in a transaction. The import account needs
`CREATE ROUTINE` permission. Run the package through a MySQL/MariaDB client
with delimiter support, while other hotfix writers are stopped, without
forcing continuation after errors. After a failed import, correct its reported
cause and retry the same reviewed package. Its generated procedure is replaced
on retry and removed after success.

The selected source tree must represent the deployed core. Conditional target
registrations and unknown source/layout variants require an exporter update
or matching core definitions before export. Forks registering additional
lighting stores also need their matching hotfix schema migrations. New Record
ID conflicts are rejected during import. Coordinate Record ID ranges between
patch authors as well as Push and Unique IDs.

Exporting a SQL file is separate
from applying it, loading it on the server and checking the result in game.

### Point-light keyboard shortcuts

In the Retail point-light tool, Ctrl+C copies the selected source. Ctrl+X copies
and removes it in one undoable edit. Ctrl+V immediately creates a source at the
current mouse hit with a fresh ID and the copied light settings. The clipboard
survives deletion and supports repeated pastes. Del and **Delete Point** remove
the selected source without confirmation. Ctrl+Z restores the previous edit,
including creation, deletion and movement. After cut and paste, the first undo
removes the pasted source and the second restores the cut source.
The in-memory history holds up to 32 edits and resets on discard or reload.
Text and numeric entry fields retain their normal editing shortcuts.
