# Unit tests (GoogleTest) for the code that runs without the game: math, mesh building, TAS replays and macros, ...
# Run with `uv run mirage test` or `ctest --test-dir cmake-build-x86-debug --output-on-failure`.

add_executable(mirage_tests
        test_math.cpp
        test_load_progress.cpp
        test_level_editor_scene.cpp
        test_float_util.cpp
        test_cache_system.cpp
        test_mesh.cpp
        test_pe_laa.cpp
        test_geometry.cpp
        test_static_scene.cpp
        test_settings.cpp
        test_keys.cpp
        test_cache.cpp
        test_cache2.cpp
        test_shell.cpp
        test_semver.cpp
        test_manifest.cpp
        test_touch.cpp
        test_abi.cpp
        test_object_inspector.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/changes.cpp
        test_resolve.cpp
        test_mod_profile.cpp
        test_mod_watch.cpp
        test_text_editor.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/mods/mod_profile.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/mods/mod_watch.cpp
        test_detours.cpp
        test_crashhandler.cpp
        test_symbols.cpp
        test_memory.cpp
        # The memory manager's parts without the game (runtime/mem): the test exe keeps the CRT's own operator new
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/mem/analysis.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/mem/pool.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/mem/arena.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/mem/heap.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/mem/sampler.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/mem/process.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/mem/profiler.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/mem/allocators.cpp
        test_engine_malloc.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/mem/engine_malloc.cpp
        test_gc_monitor.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/engine/gc_monitor.cpp
        test_d3d9_stats.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/render/d3d9_stats.cpp
        test_caches_more.cpp
        test_infra.cpp
        test_companion_protocol.cpp
        test_mtas_demo.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/tas/mtas_demo.cpp
        test_tas_replay.cpp
        test_tas_frame_controller.cpp
        test_tas_sync_telemetry.cpp
        test_tas_snapshot_practice.cpp
        test_enkits.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/tas/replay.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/tas/history.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/tas/branch.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/tas/frame_controller.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/tas/sync.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/tas/telemetry.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/tas/snapshot_index.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/tas/practice.cpp
        test_profiler.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/profiler/recorder.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/events.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/tasks.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/cache/resource_cache.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/config_cache.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/engine/detours.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/engine/detour_guard.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/engine/symbols.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/hooking.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/crashhandler/analysis_text.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/crashhandler/memory_text.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/crashhandler/analyzer/builtin.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/engine/resolve.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/mods/semver.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/mods/manifest.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/world/touch.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/render/mesh.cpp
        ${CMAKE_SOURCE_DIR}/mods/mirage-collision/render/static_scene.cpp   # A native first-party mod's pure part
        test_input_layout.cpp
        ${CMAKE_SOURCE_DIR}/mods/mirage-input-overlay/input_layout.cpp
        # The settings framework and what it needs (test_settings.cpp): no game, no window
        ${CMAKE_SOURCE_DIR}/loader/src/core/setting.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/module.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/notify.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/input/keybinds.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/input/bindings.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/input/keys.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/scheduler.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/clock.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/cache/cache.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/cache/cache_evict.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/cache/cache_sched.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/cache/memory_cache.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/cache/signature_cache.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/compressed_file.cpp     # logs/.old and crashlogs/.old (test_infra.cpp)
        ${CMAKE_SOURCE_DIR}/loader/src/core/cache/address_cache.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/cache/string_cache.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/hardware.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/core/shell.cpp)
target_include_directories(mirage_tests PRIVATE ${CMAKE_SOURCE_DIR}/loader/src ${CMAKE_SOURCE_DIR}/loader/include ${CMAKE_SOURCE_DIR}/mods
        ${CMAKE_BINARY_DIR}/generated)   # symbols_toml.inc
target_compile_definitions(mirage_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX
        MIRAGE_EXAMPLES_DIR="${CMAKE_SOURCE_DIR}/examples"
        MIRAGE_TAS_DEMOS_DIR="${CMAKE_SOURCE_DIR}/mtas-demos")
target_link_libraries(mirage_tests PRIVATE GTest::gtest_main glm::glm-header-only zstd_compress imgui imgui_color_text_edit spdlog::spdlog toml11::toml11 MirageHook::MirageHook Zydis magic_enum::magic_enum unordered_dense::unordered_dense rapidhash::rapidhash FastFloat::fast_float enkiTS::enkiTS)
if(MSVC)
  # Keep frame pointers in optimized builds so sampler tests walk stacks like the loader does.
  target_compile_options(mirage_tests PRIVATE /W4 /permissive- /utf-8 $<$<NOT:$<CONFIG:Debug>>:/Oy->)
endif()

# glaze, ImReflect and ImAnim, used as Mirage uses them
target_sources(mirage_tests PRIVATE test_libraries.cpp)
target_link_libraries(mirage_tests PRIVATE glaze::glaze imreflect imanim)

# mirage.vec runs in a plain Lua state (Lua is built with the game layer)
if(TARGET lua::lua)
  target_sources(mirage_tests PRIVATE test_lua_vec.cpp test_repl_lua.cpp
          ${CMAKE_SOURCE_DIR}/loader/src/runtime/lua/lua_vec.cpp ${CMAKE_SOURCE_DIR}/loader/src/runtime/lua/lua_vm.cpp)
  target_link_libraries(mirage_tests PRIVATE lua::lua)
endif()

# One CTest test per TEST(); listed when ctest runs (not at build time, so a build never runs the exe)
include(GoogleTest)
gtest_discover_tests(mirage_tests DISCOVERY_MODE PRE_TEST)

# docs/api-reference.md is generated from loader/include/mirage/api.h (`mirage docs api`): out of date fails here
find_package(Python3 COMPONENTS Interpreter QUIET)
if(MIRAGE_BUILD_APIGEN)
  add_executable(mirage_apigen_tests test_apigen.cpp
      ${CMAKE_SOURCE_DIR}/loader/src/runtime/lua/lua_functions.cpp
      $<TARGET_OBJECTS:mirage_apigen_bindings>)
  target_include_directories(mirage_apigen_tests PRIVATE ${CMAKE_SOURCE_DIR}/loader/src ${CMAKE_SOURCE_DIR}/loader/include)
  target_link_libraries(mirage_apigen_tests PRIVATE lua::lua)
  add_test(NAME MirageAPIGen.Bindings COMMAND mirage_apigen_tests)
endif()
if(Python3_Interpreter_FOUND)
  add_test(NAME ApiReference.UpToDate COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/gen_api_docs.py --check)
endif()

# The installer's work on a game folder, on a fake one (tests/installer/test_install.cpp): stand-in DLLs embedded the
# way the real installer embeds the built ones, as RCDATA resources (written with absolute paths for the resource
# compiler).
set(MIRAGE_TEST_PAYLOAD_RC ${CMAKE_CURRENT_BINARY_DIR}/installer_payload.rc)
file(WRITE ${MIRAGE_TEST_PAYLOAD_RC}
"#include \"${CMAKE_SOURCE_DIR}/installer/src/resource.h\"
IDR_LOADER_DLL RCDATA \"${CMAKE_CURRENT_SOURCE_DIR}/installer/fake_loader.bin\"
IDR_MENU_DLL   RCDATA \"${CMAKE_CURRENT_SOURCE_DIR}/installer/fake_menu.bin\"
")
add_executable(installer_tests
        installer/test_install.cpp
        ${CMAKE_SOURCE_DIR}/installer/src/install.cpp
        ${CMAKE_SOURCE_DIR}/launcher/src/detect.cpp
        ${MIRAGE_TEST_PAYLOAD_RC})
target_include_directories(installer_tests PRIVATE ${CMAKE_SOURCE_DIR}/installer/src ${CMAKE_SOURCE_DIR}/launcher/src ${CMAKE_SOURCE_DIR}/loader/src)
target_compile_definitions(installer_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE MIRAGE_VERSION="test"
        MIRAGE_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/installer")
target_link_libraries(installer_tests PRIVATE GTest::gtest_main shell32 advapi32)
if(MSVC)
  target_compile_options(installer_tests PRIVATE /W4 /permissive- /utf-8)
endif()
gtest_discover_tests(installer_tests DISCOVERY_MODE PRE_TEST)

# UnrealLib (cmake/Libraries.cmake): its own exe because the library is C++20 and mirage_tests builds as C++17.
# Reading the game's packages uses the launcher's install detection (or UNREALLIB_MIRRORSEDGE_DIR); skipped without it.
if(MIRAGE_UNREALLIB)
  add_executable(unreallib_tests
          test_unreallib.cpp
          test_textures.cpp
          test_models.cpp
          test_resource_pack.cpp
          ${CMAKE_SOURCE_DIR}/loader/src/runtime/content/model_files.cpp
          ${CMAKE_SOURCE_DIR}/loader/src/runtime/content/texture_files.cpp
          ${CMAKE_SOURCE_DIR}/loader/src/runtime/content/resource_pack.cpp
          ${CMAKE_SOURCE_DIR}/loader/src/runtime/content/stb_impl.cpp
          ${CMAKE_SOURCE_DIR}/launcher/src/detect.cpp)
  target_include_directories(unreallib_tests PRIVATE ${CMAKE_SOURCE_DIR}/launcher/src ${CMAKE_SOURCE_DIR}/loader/src ${CMAKE_SOURCE_DIR}/tools/sdkgen)
  target_compile_definitions(unreallib_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
  target_link_libraries(unreallib_tests PRIVATE GTest::gtest_main UnrealLib::UnrealLib stb_headers glaze::glaze shell32 advapi32)
  if(MSVC)
    target_compile_options(unreallib_tests PRIVATE /W4 /permissive- /utf-8)
  endif()
  gtest_discover_tests(unreallib_tests DISCOVERY_MODE PRE_TEST)

  # Status check (`mirage unreallib`): one check per module against the game's packages, logged with spdlog
  add_executable(unreallib_status
          unreallib_status.cpp
          ${CMAKE_SOURCE_DIR}/launcher/src/detect.cpp)
  target_include_directories(unreallib_status PRIVATE ${CMAKE_SOURCE_DIR}/launcher/src)
  target_compile_definitions(unreallib_status PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
  target_link_libraries(unreallib_status PRIVATE UnrealLib::UnrealLib spdlog::spdlog shell32 advapi32)
  set_target_properties(unreallib_status PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})   # Where mirage looks
  if(MSVC)
    target_compile_options(unreallib_status PRIVATE /W4 /permissive- /utf-8)
  endif()
endif()
