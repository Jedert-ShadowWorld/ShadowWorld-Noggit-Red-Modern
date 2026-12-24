cmake_minimum_required(VERSION 3.16)
project(NoggitRegressionTests LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
enable_testing()

set(NOGGIT_SOURCE "${CMAKE_CURRENT_LIST_DIR}/../src")
function(noggit_test name)
  cmake_parse_arguments(TEST "" "" "ARGS" ${ARGN})
  add_executable(${name} ${TEST_UNPARSED_ARGUMENTS})
  target_include_directories(${name} PRIVATE "${NOGGIT_SOURCE}" "${NOGGIT_SOURCE}/external")
  add_test(NAME ${name} COMMAND ${name} ${TEST_ARGS})
endfunction()

find_package(Threads REQUIRED)
noggit_test(frame_workers frame-workers-main.cpp)
target_link_libraries(frame_workers PRIVATE Threads::Threads)

foreach(name IN ITEMS
    load_failures uid_repair retail_liquid_lod retail_asset_loading blp_bgra
    retail_skin wmo_group_ids map_preview_quality retail_m2_animation particle_uv
    retail_world_tables retail_map_texture retail_root_layout
    retail_object_tables retail_object_transfer terrain_holes modern_texture_metadata terrain_mask_weights
    road_stroke_geometry group_transform row_fit path_layout volume_select module_snap
    retail_terrain_patch mapping_masks mapping_batch_edit
    mapping_mask_painter mapping_height_audit)
  noggit_test(${name} ${name}.cpp)
endforeach()
noggit_test(horizon_coverage horizon_coverage.cpp)
noggit_test(far_object_lod far_object_lod.cpp)
noggit_test(retail_particulate retail_particulate.cpp)
noggit_test(retail_ground_effects retail_ground_effects.cpp "${NOGGIT_SOURCE}/math/frustum.cpp")
noggit_test(uid_geometry uid_geometry.cpp "${NOGGIT_SOURCE}/noggit/formats/adt/UidRepairGeometry.cpp")
noggit_test(terrain_lod_updater terrain_lod_updater.cpp
  "${NOGGIT_SOURCE}/noggit/formats/adt/TerrainLodUpdater.cpp")
noggit_test(retail_map_lights retail_map_lights.cpp
  "${NOGGIT_SOURCE}/noggit/formats/wdt/RetailMapLights.cpp")

find_package(Qt5 QUIET COMPONENTS Core Widgets)
if(Qt5_FOUND)
  qt5_add_resources(language_resources "${CMAKE_CURRENT_LIST_DIR}/../resources/languages.qrc")
  noggit_test(interface_language interface_language.cpp
    "${NOGGIT_SOURCE}/noggit/application/InterfaceLanguage.cpp" ${language_resources})
  target_link_libraries(interface_language PRIVATE Qt5::Widgets)
  set_tests_properties(interface_language PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  foreach(name IN ITEMS project_bookmark render_preview_settings scatter_brush prefab_data)
    noggit_test(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE Qt5::Core)
  endforeach()
  find_package(Lua 5.4 QUIET)
  if(LUA_FOUND)
    noggit_test(mapping_brush_script mapping_brush_script.cpp
      "${NOGGIT_SOURCE}/noggit/mapping/MappingBrushScript.cpp")
    target_include_directories(mapping_brush_script PRIVATE "${LUA_INCLUDE_DIR}")
    target_link_libraries(mapping_brush_script PRIVATE Qt5::Core ${LUA_LIBRARIES})
    set_tests_properties(mapping_brush_script PROPERTIES TIMEOUT 5)
  endif()
  find_package(Qt5Network QUIET CONFIG)
  find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
  if(TARGET Qt5::Network AND Python3_Interpreter_FOUND)
    qt5_add_resources(mapping_resources "${CMAKE_CURRENT_LIST_DIR}/../resources/mapping-browser.qrc")
    add_executable(mapping_endpoint_fixture mapping_endpoint_fixture.cpp ${mapping_resources}
      "${NOGGIT_SOURCE}/noggit/mapping/MappingBrowser.cpp"
      "${NOGGIT_SOURCE}/noggit/mapping/MappingEndpoint.cpp")
    target_include_directories(mapping_endpoint_fixture PRIVATE "${NOGGIT_SOURCE}")
    target_link_libraries(mapping_endpoint_fixture PRIVATE Qt5::Core Qt5::Gui Qt5::Network)
    add_test(NAME mapping_endpoint COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_LIST_DIR}/mapping_endpoint.py" "$<TARGET_FILE:mapping_endpoint_fixture>")
    add_test(NAME mapping_protocol COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover
      -s "${CMAKE_CURRENT_LIST_DIR}/../tools/mapping-mcp" -p test_server.py)
    set_tests_properties(mapping_endpoint mapping_protocol PROPERTIES TIMEOUT 30)
  endif()
  noggit_test(listfile_update listfile_update.cpp)
  target_compile_definitions(listfile_update PRIVATE NOMINMAX)
  target_link_libraries(listfile_update PRIVATE Qt5::Core)
  noggit_test(retail_map_light_file retail_map_light_file.cpp
    "${NOGGIT_SOURCE}/noggit/client_data/RetailMapLightFile.cpp"
    "${NOGGIT_SOURCE}/noggit/formats/wdt/RetailMapLights.cpp")
  target_include_directories(retail_map_light_file BEFORE PRIVATE "${CMAKE_CURRENT_LIST_DIR}/stubs/map_lighting")
  target_link_libraries(retail_map_light_file PRIVATE Qt5::Core)
  function(noggit_gl_test name)
    noggit_test(${name} ${name}.cpp ${ARGN})
    target_link_libraries(${name} PRIVATE Qt5::Widgets)
    if(WIN32)
      target_link_libraries(${name} PRIVATE opengl32)
    endif()
    set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77)
  endfunction()
  noggit_gl_test(shared_geometry ARGS "${NOGGIT_SOURCE}/noggit/rendering/glsl")
  noggit_gl_test(indirect_draw)
  noggit_gl_test(hiz)
  noggit_gl_test(liquid_depth)
  add_test(NAME liquid_depth_compat COMMAND liquid_depth compat)
  set_tests_properties(liquid_depth_compat PROPERTIES SKIP_RETURN_CODE 77)
  noggit_gl_test(liquid_shore ARGS "${NOGGIT_SOURCE}/noggit/rendering/glsl")
  noggit_gl_test(liquid_optics ARGS "${NOGGIT_SOURCE}/noggit/rendering/glsl")
  noggit_gl_test(shadow_receivers ARGS "${NOGGIT_SOURCE}/noggit/rendering/glsl")
  noggit_gl_test(dynamic_shadows ARGS "${NOGGIT_SOURCE}/noggit/rendering/glsl")
  noggit_gl_test(detail_doodad_shader ARGS "${NOGGIT_SOURCE}/noggit/rendering/glsl")
  noggit_gl_test(gpu_visibility)
  noggit_gl_test(m2_alpha_key ARGS "${NOGGIT_SOURCE}/noggit/rendering/glsl")
  noggit_gl_test(wmo_retail_material
    "${NOGGIT_SOURCE}/opengl/context.cpp" "${NOGGIT_SOURCE}/noggit/Log.cpp"
    ARGS "${NOGGIT_SOURCE}/noggit/rendering/glsl/wmo_frag.glsl")
  noggit_gl_test(shader_vao_state
    "${NOGGIT_SOURCE}/opengl/shader.cpp" "${NOGGIT_SOURCE}/opengl/context.cpp"
    "${NOGGIT_SOURCE}/opengl/texture.cpp" "${NOGGIT_SOURCE}/noggit/Log.cpp"
    "${NOGGIT_SOURCE}/noggit/Misc.cpp" "${NOGGIT_SOURCE}/math/bounding_box.cpp")
  noggit_gl_test(texture_upload_binding)
  noggit_gl_test(modern_terrain_shader
    "${NOGGIT_SOURCE}/opengl/context.cpp" "${NOGGIT_SOURCE}/noggit/Log.cpp"
    ARGS "${NOGGIT_SOURCE}/noggit/rendering/glsl")
  file(GLOB_RECURSE png_blp_sources CONFIGURE_DEPENDS "${NOGGIT_SOURCE}/external/PNG2BLP/*.c" "${NOGGIT_SOURCE}/external/PNG2BLP/*.cpp")
  noggit_test(map_texture_encoding map_texture_encoding.cpp ${png_blp_sources})
  target_include_directories(map_texture_encoding PRIVATE
    "${NOGGIT_SOURCE}/external/PNG2BLP/libimagequant"
    "${NOGGIT_SOURCE}/external/PNG2BLP/libpng"
    "${NOGGIT_SOURCE}/external/PNG2BLP/libtxc_dxtn"
    "${NOGGIT_SOURCE}/external/PNG2BLP/pngpp"
    "${NOGGIT_SOURCE}/external/PNG2BLP/zlib")
  target_link_libraries(map_texture_encoding PRIVATE Qt5::Widgets)
  noggit_gl_test(model_buffer_state
    "${NOGGIT_SOURCE}/opengl/context.cpp" "${NOGGIT_SOURCE}/noggit/Log.cpp")
  noggit_test(log_archive log_archive.cpp "${NOGGIT_SOURCE}/noggit/Log.cpp")
  target_link_libraries(log_archive PRIVATE Qt5::Core)
  noggit_test(uid_repair_review uid_repair_review.cpp)
  target_link_libraries(uid_repair_review PRIVATE Qt5::Widgets)
  set_tests_properties(uid_repair_review PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  noggit_test(derived_map_state derived_map_state.cpp
    "${NOGGIT_SOURCE}/noggit/DerivedMapState.cpp" "${NOGGIT_SOURCE}/noggit/TileIndex.cpp"
    "${NOGGIT_SOURCE}/noggit/Log.cpp")
  target_link_libraries(derived_map_state PRIVATE Qt5::Core)
  noggit_test(split_adt_save split_adt_save.cpp
    "${NOGGIT_SOURCE}/noggit/formats/adt/SplitAdtSaveTransaction.cpp")
  target_link_libraries(split_adt_save PRIVATE Qt5::Core)
  target_compile_definitions(split_adt_save PRIVATE NOMINMAX)
else()
  message(STATUS "Qt5 Core/Widgets SDK not found: Qt and OpenGL regressions are unavailable.")
endif()

# These fixtures execute selected production methods with lightweight test doubles.
# Keep their generated sources in the build directory, never in the checkout.
if(WIN32)
  function(noggit_method_test name fixture)
    set(output "${CMAKE_CURRENT_BINARY_DIR}/${fixture}-regression.cpp")
    set(script "${CMAKE_CURRENT_LIST_DIR}/../tools/prepare-${fixture}-regression.ps1")
    add_custom_command(OUTPUT "${output}"
      COMMAND powershell.exe -NoProfile -ExecutionPolicy Bypass -File "${script}" -OutputPath "${output}"
      DEPENDS "${script}" "${CMAKE_CURRENT_LIST_DIR}/${fixture}-regression.inc" ${ARGN}
      VERBATIM)
    noggit_test(${name} "${output}")
  endfunction()
  noggit_method_test(m2_placement_move m2-placement
    "${NOGGIT_SOURCE}/noggit/ModelInstance.cpp")
  noggit_method_test(m2_texture_lifecycle m2-lifecycle
    "${NOGGIT_SOURCE}/noggit/rendering/ModelRender.cpp" "${NOGGIT_SOURCE}/noggit/Model.cpp")
  noggit_method_test(line_render_lifecycle line-render
    "${NOGGIT_SOURCE}/noggit/rendering/Primitives.cpp")
  noggit_method_test(wmo_render_lifecycle wmo-render
    "${NOGGIT_SOURCE}/noggit/WMO.cpp"
    "${NOGGIT_SOURCE}/noggit/rendering/WMOGroupRender.cpp"
    "${NOGGIT_SOURCE}/noggit/rendering/WMOGroupRender.hpp"
    "${NOGGIT_SOURCE}/noggit/rendering/TileRender.cpp"
    "${NOGGIT_SOURCE}/noggit/rendering/TileRender.hpp"
    "${NOGGIT_SOURCE}/noggit/TextureManager.cpp"
    "${NOGGIT_SOURCE}/noggit/TextureManager.h"
    "${NOGGIT_SOURCE}/noggit/texture_set.cpp"
    "${NOGGIT_SOURCE}/opengl/types.hpp"
    "${NOGGIT_SOURCE}/opengl/ScopedTextureArrayBinding.hpp")
  noggit_method_test(object_clipboard object-clipboard "${NOGGIT_SOURCE}/noggit/ui/ObjectEditor.cpp")
  noggit_method_test(texture_paint texture-paint "${NOGGIT_SOURCE}/noggit/texture_set.cpp")
  noggit_method_test(async_completion async-completion "${NOGGIT_SOURCE}/noggit/AsyncObject.cpp")
  noggit_method_test(tile_removal tile-removal
    "${NOGGIT_SOURCE}/noggit/world_tile_update_queue.cpp" "${NOGGIT_SOURCE}/noggit/world_model_instances_storage.cpp")
  if(Qt5_FOUND)
    noggit_method_test(startup_project_selection startup-project
      "${NOGGIT_SOURCE}/noggit/ui/windows/projectSelection/NoggitProjectSelectionWindow.cpp")
    target_link_libraries(startup_project_selection PRIVATE Qt5::Core)
    set(casc_preload_fixture "${CMAKE_CURRENT_BINARY_DIR}/casc-preload-regression.cpp")
    add_custom_command(OUTPUT "${casc_preload_fixture}"
      COMMAND powershell.exe -NoProfile -ExecutionPolicy Bypass -File
        "${CMAKE_CURRENT_LIST_DIR}/../tools/prepare-casc-preload-regression.ps1"
        -OutputPath "${casc_preload_fixture}"
      DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../tools/prepare-casc-preload-regression.ps1"
        "${CMAKE_CURRENT_LIST_DIR}/casc-preload-regression.inc"
        "${NOGGIT_SOURCE}/external/blizzard-archive-library/src/CASCArchive.cpp"
      VERBATIM)
    target_sources(startup_project_selection PRIVATE "${casc_preload_fixture}")
    noggit_method_test(viewport_repaint viewport-repaint
      "${NOGGIT_SOURCE}/noggit/MapView.cpp")
    target_link_libraries(viewport_repaint PRIVATE Qt5::Widgets)
    set_tests_properties(viewport_repaint PROPERTIES SKIP_RETURN_CODE 77)
    noggit_method_test(retail_lighting_ui lighting-ui
      "${NOGGIT_SOURCE}/noggit/mapping/MappingLights.cpp"
      "${NOGGIT_SOURCE}/noggit/ui/tools/LightEditor/LightEditor.cpp"
      "${NOGGIT_SOURCE}/noggit/ui/tools/LightEditor/LightingSources.cpp"
      "${NOGGIT_SOURCE}/noggit/ui/tools/LightEditor/MapLightEditor.cpp"
      "${NOGGIT_SOURCE}/noggit/ui/tools/LightEditor/LightPlacement.cpp"
      "${NOGGIT_SOURCE}/noggit/ui/tools/LightEditor/TerrainLightInspector.cpp")
    target_sources(retail_lighting_ui PRIVATE
      "${NOGGIT_SOURCE}/noggit/BoolToggleProperty.hpp" "${NOGGIT_SOURCE}/noggit/TileIndex.cpp")
    set_target_properties(retail_lighting_ui PROPERTIES AUTOMOC ON)
    target_link_libraries(retail_lighting_ui PRIVATE Qt5::Widgets)
    set_tests_properties(retail_lighting_ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    noggit_method_test(texture_identity texture-identity
      "${NOGGIT_SOURCE}/noggit/MapTile.cpp"
      "${NOGGIT_SOURCE}/noggit/scoped_blp_texture_reference.cpp"
      "${NOGGIT_SOURCE}/noggit/AsyncObjectMultimap.hpp")
    target_sources(texture_identity PRIVATE "${NOGGIT_SOURCE}/external/blizzard-archive-library/src/Listfile.cpp")
    target_include_directories(texture_identity BEFORE PRIVATE
      "${CMAKE_CURRENT_LIST_DIR}/stubs/texture_identity"
      "${NOGGIT_SOURCE}/external/blizzard-archive-library/include")
    target_link_libraries(texture_identity PRIVATE Qt5::Core)
    add_subdirectory("${NOGGIT_SOURCE}/external/barebones-dbc-core" barebones-dbc-core)
    noggit_method_test(retail_light_hotfix light-hotfix
      "${NOGGIT_SOURCE}/noggit/client_data/ModernMapDB2Writer.cpp")
    target_link_libraries(retail_light_hotfix PRIVATE Qt5::Core barebones-dbc-core)
    noggit_test(retail_light_sql retail_light_sql.cpp
      "${NOGGIT_SOURCE}/noggit/client_data/RetailLightingHotfixSql.cpp")
    target_link_libraries(retail_light_sql PRIVATE Qt5::Core barebones-dbc-core)
    noggit_method_test(retail_sky_bridge retail-sky
      "${NOGGIT_SOURCE}/noggit/client_data/ShadowlandsSkyDB2Bridge.cpp")
    target_include_directories(retail_sky_bridge PRIVATE "${NOGGIT_SOURCE}/external/blizzard-database-library/include")
    target_link_libraries(retail_sky_bridge PRIVATE Qt5::Core)
    noggit_method_test(sky_render sky-render
      "${NOGGIT_SOURCE}/noggit/Sky.cpp" "${NOGGIT_SOURCE}/noggit/rendering/ModelRender.cpp")
    target_sources(sky_render PRIVATE
      "${NOGGIT_SOURCE}/math/ray.cpp"
      "${NOGGIT_SOURCE}/math/trig.cpp"
      "${NOGGIT_SOURCE}/opengl/shader.cpp" "${NOGGIT_SOURCE}/opengl/context.cpp"
      "${NOGGIT_SOURCE}/opengl/texture.cpp" "${NOGGIT_SOURCE}/noggit/Log.cpp"
      "${NOGGIT_SOURCE}/noggit/Misc.cpp" "${NOGGIT_SOURCE}/math/bounding_box.cpp")
    target_link_libraries(sky_render PRIVATE Qt5::Widgets opengl32)
    set_tests_properties(sky_render PROPERTIES SKIP_RETURN_CODE 77)
    noggit_method_test(terrain_export_lifecycle terrain-export
      "${NOGGIT_SOURCE}/noggit/tools/MinimapTool.cpp" "${NOGGIT_SOURCE}/noggit/MapView.cpp")
    target_link_libraries(terrain_export_lifecycle PRIVATE Qt5::Widgets)
    set_tests_properties(terrain_export_lifecycle PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    noggit_method_test(terrain_lod_reference lod-reference
      "${NOGGIT_SOURCE}/noggit/formats/adt/ShadowlandsADTCodec.cpp"
      "${NOGGIT_SOURCE}/noggit/formats/adt/ShadowlandsADTCodec.hpp"
      "${CMAKE_CURRENT_LIST_DIR}/terrain_lod_updater.cpp")
    target_sources(terrain_lod_reference PRIVATE "${NOGGIT_SOURCE}/noggit/formats/adt/TerrainLodUpdater.cpp")
    target_include_directories(terrain_lod_reference PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
    target_link_libraries(terrain_lod_reference PRIVATE Qt5::Core)
  endif()
  # The existing OBJ1 fixture uses a separate main include.
  set(output "${CMAKE_CURRENT_BINARY_DIR}/obj1-regression.cpp")
  add_custom_command(OUTPUT "${output}"
    COMMAND powershell.exe -NoProfile -ExecutionPolicy Bypass -File
      "${CMAKE_CURRENT_LIST_DIR}/../tools/prepare-obj1-regression.ps1" -OutputPath "${output}"
    DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../tools/prepare-obj1-regression.ps1"
      "${NOGGIT_SOURCE}/noggit/formats/adt/ShadowlandsADTCodec.cpp"
      "${CMAKE_CURRENT_LIST_DIR}/obj1-regression-main.inc"
    VERBATIM)
  noggit_test(retail_obj1_writer "${output}" "${NOGGIT_SOURCE}/noggit/formats/adt/UidRepairGeometry.cpp")
endif()
