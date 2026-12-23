# Native Editor DB2 Schemas

The editable map/environment tables from the bundled extended WoWDBDefs set.
These supplement older definitions with layouts used by modern clients, including
9.2.7.45745. The writer requires an exact on-disk layout hash match and preserves
the source WDC version; it does not convert the database to a guessed expansion.

Schema project: https://github.com/wowdev/WoWDBDefs

## Retail 12.1.7.71423

The DBDs here come from WoWDBDefs d6d39ad49a6. CMake overlays them
on the runtime definitions after copying the base submodule. Keep the two
output directories in sync when distributing the editor. Runtime-only
publication preserves existing definitions on the destination machine.

Keep LiquidTypeXTexture (layout `7BEECC7F`) and LiquidObject
(`CB0D39E8`) with LiquidType and LiquidMaterial. The former supplies
ordered FileDataIDs for textures without usable paths. The latter supplies
default object IDs for new liquid layers. On 12.1.5.70575, check the
startup log for 4,289 texture references and 141 default liquid objects.
Liquid type 1163 on Azeroth tile 39_21 should use native material 12.

Particulate (layout `458CF691`) links each local volume in a map's
`_mpv.wdt` to a map and an optional PlayerConditionID. On 12.1.5.70575,
the native table has 663 rows. The sky preview condition also applies to
these volumes.

SkySceneXPlayerCondition (layout `B57B5277` on 12.1.5.70575) filters
MSSN/MSSO placements by PlayerConditionID in the preview. Changing the
preview condition leaves the sky scenes on disk intact.

Compared with 12.1.5.70575, Map adds OceanLiquidTypeID, AreaTable adds
ExplorationLevel, and LightParams and LightData gain additional fields.
LightData layout 360DA016 has an inline first ID, including in the hotfix
blob. Keep unknown fields intact. WowPacketParser 15fa1e0df routes 71423
through the 12.1.7 packet family. Packet versions do not select DB2 layouts.

Use retail_db2_smoke <definitions> <stock-directory> <table> 12.1.7.71423
for stock tables and retail_light_sql --native <core> <stock-directory>
<definitions> <output.sql> 71423 for the lighting export check.
