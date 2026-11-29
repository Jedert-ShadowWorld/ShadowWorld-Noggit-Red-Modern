# AGENTS — ShadowWorld-Noggit-Red-Modern

Навигационная карточка агента для этого репозитория. Канон документации рабочей папки — [`../ProjectDocs/`](../ProjectDocs/) (профильный раздел: [`ProjectDocs/Noggit/README.md`](../ProjectDocs/Noggit/README.md); файловый реестр и символы: [`ProjectDocs/Indexes/`](../ProjectDocs/Indexes/)).

## Текущее состояние (2026-11-29)

- Ветка `retail/skybox-and-light`, HEAD `019a656c` (2026-11-01), версия в [`VERSION`](VERSION) — 1.4.6.
- В индексе ~200 staged-файлов (порядка +24.6k/−1.6k). Темы: Retail-освещение и Hotfix SQL (`client_data/Retail*`, `RetailLightingHotfixSql`, `ui/tools/LightEditor/`, `rendering/MapLightGrid.hpp`), Mapping MCP (`src/noggit/mapping/`, `tools/mapping-mcp/`, `resources/mapping-*`), RoadEditor (`tools/RoadEditor.cpp`, `RoadStroke*`), `SplitAdtSaveTransaction` и `RetailResourceSave` (`formats/adt/`).
- **Без явного запроса не коммитить, не сбрасывать, не переставлять индекс.**
- Все шесть submodules инициализированы на записанных коммитах; у `cmake`, `dist/definitions`, `src/external/blizzard-archive-library` есть незакоммиченные правки внутри — их тоже не трогать.
- Untracked: нет (viewport-регрессия теперь staged, `SD1872424.7z`/`.txt` в дереве отсутствует).

## Маршруты

- Запуск и проект: `src/noggit/application/`, `src/noggit/project/` (`CurrentProject`).
- Modern ADT: `src/noggit/MapTile.cpp` → `src/noggit/formats/adt/ShadowlandsADTCodec.cpp` (`loadBackingStore`, `saveFromLegacy`, `rewrite_obj1`), `SplitAdtSaveTransaction.cpp`, `RetailResourceSave.cpp`, `TerrainLodUpdater.cpp`.
- Retail-освещение: [`docs/retail-lighting.md`](docs/retail-lighting.md), `src/noggit/client_data/RetailMapLightFile.*`, `src/noggit/rendering/MapLightGrid.hpp` / `MapLightSelection.hpp`, `src/noggit/formats/wdt/RetailMapLights.*`.
- Mapping MCP: `src/noggit/mapping/`, `tools/mapping-mcp/`, [`../ProjectDocs/Noggit/MCP.md`](../ProjectDocs/Noggit/MCP.md).
- Тесты: [`tests/`](tests/) — standalone-набор (C++20, CMake ≥ 3.16, Qt через `CMAKE_PREFIX_PATH`); фикстуры готовят `tools/prepare-*-regression.ps1`; команды — [`tests/README.md`](tests/README.md).
- Релизные ноты: [`docs/releases/`](docs/releases/) (v1.4.3 … 1.4.6).
- Локальная сборка: `../LocalTools/Noggit/build-local.cmd` (зависимости — `../LocalTools/Noggit/dependencies`, результат — `../LocalTools/Noggit/build/editor/bin`).

## Правила

1. Описания сверять с [`ProjectDocs/Noggit/README.md`](../ProjectDocs/Noggit/README.md); номера строк в `ProjectDocs/Indexes/symbols.csv` — кандидаты, проверять по текущему коду.
2. [`TEST_PREVIEW.md`](TEST_PREVIEW.md) синхронизирован с реализацией native split-ADT save на 2026-11-29; детали — в `MapTile.cpp`, `ShadowlandsADTCodec.cpp` и `SplitAdtSaveTransaction.cpp`.
3. Требования сборки: CMake, C++20, Qt5, OpenGL 4.1, StormLib, CascLib, Lua; MySQL/Connector — только для варианта SQL UID storage.
4. Не путать корневой [`../WoWDBDefs`](../WoWDBDefs/) с submodule `dist/definitions` — разные деревья и revisions.
