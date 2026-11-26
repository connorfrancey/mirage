include(${CMAKE_CURRENT_LIST_DIR}/Versions.cmake)   # Pinned versions (fmt, spdlog, UnrealLib, ...)

# =================================================================================================
# Core: threads, ImGui, staged-build switches
# =================================================================================================

include(cmake/dependencies/Core.cmake)

# =================================================================================================
# Logging: fmt, spdlog, zstd
# =================================================================================================

include(cmake/dependencies/Logging.cmake)

# =================================================================================================
# MirageHook
# =================================================================================================

# Mirage's own x86 hooking library (inline, mid-function, vtable, IAT hooks, transactions, SIMD signature scanning);
# every hook goes through it (loader/src/core/hooking.h). Added after fmt/spdlog so it builds on the same copies; its
# other pins (magic_enum, fast_float, unordered_dense) match Versions.cmake, and CPM keeps one copy of each.
# Stages without logging compile its logging out. A local checkout can stand in with
# -D CPM_MirageHook_SOURCE=<path>.
if(_need_spdlog)
    set(_miragehook_logging ON)
else()
    set(_miragehook_logging OFF)
endif()
CPMAddPackage(
        NAME MirageHook
        GITHUB_REPOSITORY connorfrancey/miragehook
        GIT_TAG ${MIRAGEHOOK_GIT_COMMIT}
        OPTIONS
            "MIRAGEHOOK_BUILD_TESTS OFF"
            "MIRAGEHOOK_BUILD_EXAMPLES OFF"
            "MIRAGEHOOK_BUILD_BENCHMARKS OFF"
            "MIRAGEHOOK_BUILD_DOCS OFF"
            "MIRAGEHOOK_LOGGING ${_miragehook_logging}"
)

# =================================================================================================
# Themes: toml11
# =================================================================================================

if(_need_themes)
    # toml11: the theme files (theme.cpp); the full build's runtime uses it too. Header only.
    CPMAddPackage(
            NAME toml11
            GITHUB_REPOSITORY ToruNiina/toml11
            GIT_TAG ${TOML11_VERSION}
            OPTIONS
                "TOML11_INSTALL OFF"
                "TOML11_BUILD_EXAMPLES OFF"
                "TOML11_BUILD_TESTS OFF"
    )
endif()

# =================================================================================================
# Staged build (stages 0-2): link what was added and stop here
# =================================================================================================

if(MIRAGE_BARE)
    target_link_libraries(${PROJECT_NAME} PRIVATE imgui MirageHook::MirageHook d3d9)
    if(_need_spdlog)
        target_link_libraries(${PROJECT_NAME} PRIVATE spdlog::spdlog zstd_compress)
    endif()
    if(_need_themes)
        target_link_libraries(${PROJECT_NAME} PRIVATE toml11::toml11 shell32)
    endif()
    return()
endif()

# =================================================================================================
# Full build: core utilities
# =================================================================================================

# EnTT
CPMAddPackage(
        NAME EnTT
        VERSION 4.0.0
        GITHUB_REPOSITORY skypjack/entt
        # EnTT's CMakeLists screws with configuration options
        DOWNLOAD_ONLY True
)

if (EnTT_ADDED)
    add_library(EnTT INTERFACE)
    target_include_directories(EnTT INTERFACE ${EnTT_SOURCE_DIR}/src)
    add_library(EnTT::EnTT ALIAS EnTT)
endif()

# imgui-filebrowser: the TAS module's Open / Save file browser, drawn with ImGui inside the menu (Windows' own dialog
# opened behind the fullscreen game and took the cursor). Header only; the repo has no tags, so a commit is pinned.
if("tas" IN_LIST MIRAGE_ENABLED_FEATURES)
    CPMAddPackage(
            NAME imgui_filebrowser
            GITHUB_REPOSITORY AirGuanZ/imgui-filebrowser
            GIT_TAG ${IMGUIFILEBROWSER_GIT_COMMIT}
            DOWNLOAD_ONLY YES
    )
    if(imgui_filebrowser_ADDED)
        add_library(imgui_filebrowser INTERFACE)
        target_include_directories(imgui_filebrowser SYSTEM INTERFACE ${imgui_filebrowser_SOURCE_DIR})
        target_link_libraries(imgui_filebrowser INTERFACE imgui)
    endif()
    target_link_libraries(${PROJECT_NAME} PRIVATE imgui_filebrowser)
endif()

# Tracy: profiler client, only with MIRAGE_TRACY (loader/src/core/profile.h). Set up for a DLL injected into the game:
#   TRACY_DELAYED_INIT, TRACY_MANUAL_LIFETIME  started and stopped by the menu (prof::Start/Stop), not by static
#                                              constructors: those run in DllMain under the loader lock, and the
#                                              profiler's threads must be gone before the DLL unloads
#   TRACY_ON_DEMAND                            nothing is collected until the profiler connects
#   TRACY_ONLY_LOCALHOST                       the game doesn't listen on the network
#   TRACY_NO_CRASH_HANDLER                     the menu's own crash logger (diag.cpp) stays the one in charge
#   TRACY_NO_SYSTEM_TRACING                    no ETW (needs admin, and traces the whole system)
#   TRACY_NO_SAMPLING                          no call stack sampling (needs admin, 64-bit only)
if(MIRAGE_TRACY)
    CPMAddPackage(
            NAME tracy
            GITHUB_REPOSITORY wolfpld/tracy
            GIT_TAG ${TRACY_VERSION}
            SYSTEM YES
            OPTIONS
                "TRACY_ENABLE ON"
                "TRACY_DELAYED_INIT ON"
                "TRACY_MANUAL_LIFETIME ON"
                "TRACY_ON_DEMAND ON"
                "TRACY_ONLY_LOCALHOST ON"
                "TRACY_NO_CRASH_HANDLER ON"
                "TRACY_NO_SYSTEM_TRACING ON"
                "TRACY_NO_SAMPLING ON"
                "TRACY_STATIC ON"
    )
    target_link_libraries(${PROJECT_NAME} PRIVATE Tracy::TracyClient)
endif()

# Direct3D 9 comes from the Windows SDK (d3d9.h / d3d9.lib). Nothing uses D3DX, so the legacy DirectX SDK
# (June 2010) is not needed, and players don't need the d3dx9_43.dll runtime either.

# =================================================================================================
# Game layer: SDK, UnrealLib, toml11, Lua, stb
# =================================================================================================

# Mirage SDK (sdk/): the game's classes, structs and functions, generated by mirage_sdkgen (tools/sdkgen, `mirage sdk`)
# from the game's packages and the engine's own layouts. Every member offset and size is a static_assert, so a wrong
# layout fails the build. Target mirage_sdk (alias mirage::sdk), header "sdk/SDK.hpp". Only the game layer uses it.
if(MIRAGE_GAME AND NOT TARGET mirage_sdk)
    add_subdirectory(${CMAKE_SOURCE_DIR}/sdk ${CMAKE_BINARY_DIR}/sdk)
endif()

# The old SDK (the connorfrancey/mmultiplayer fork's Client/sdk), downloaded only for the SDK generator's report of
# what it had wrong (build/sdk-reference/old-sdk-report.md); nothing builds it.
if(MIRAGE_BUILD_SDKGEN)
    CPMAddPackage(
            NAME mmultiplayer
            GITHUB_REPOSITORY connorfrancey/mmultiplayer
            GIT_TAG ${MMULTIPLAYER_GIT_TAG}
            DOWNLOAD_ONLY YES
    )
endif()

# UnrealLib: reads Unreal Engine 3 packages (.u/.upk/.me1), a C++ port of EliotVU/Unreal-Library. The Mirage runtime
# (loader/src/runtime/) reads the game's script packages with it inside the game, so every build with the game layer
# links it; MIRAGE_UNREALLIB adds its tests and status tool. Reuses the fmt/spdlog above and adds zlib.
if(MIRAGE_UNREALLIB OR MIRAGE_GAME OR MIRAGE_BUILD_SDKGEN)
    CPMAddPackage(
            NAME UnrealLib
            GITHUB_REPOSITORY connorfrancey/UnrealLib
            GIT_TAG ${UNREALLIB_GIT_TAG}
            OPTIONS
                "UNREALLIB_BUILD_TESTS OFF"
                "UNREALLIB_BUILD_TOOLS OFF"
                "UNREALLIB_BUILD_EXAMPLES OFF"
    )
endif()

# toml11 (https://github.com/ToruNiina/toml11): TOML for Mirage's own files: mod manifests (mod.toml, read by the
# runtime and the unit tests) and the SDK generator's configuration (tools/sdkgen/sdkgen.toml). Header only.
if(MIRAGE_GAME OR MIRAGE_BUILD_SDKGEN OR MIRAGE_BUILD_TESTS)
    CPMAddPackage(
            NAME toml11
            GITHUB_REPOSITORY ToruNiina/toml11
            GIT_TAG ${TOML11_VERSION}
            OPTIONS
                "TOML11_INSTALL OFF"
                "TOML11_BUILD_EXAMPLES OFF"
                "TOML11_BUILD_TESTS OFF"
    )
endif()

if(MIRAGE_GAME)
    # Lua 5.4: the language of Mirage mods (loader/src/runtime/lua/lua_vm.cpp). Built from the sources as a static library,
    # compiled as C++: a Lua error is then a C++ exception, so it unwinds the C++ frames between the error and the
    # pcall (destructors run) instead of longjmp-ing over them. Without the standalone interpreter/compiler and the
    # amalgamation/test files.
    # TODO: REPLACE WITH SOL2
    CPMAddPackage(
            NAME lua
            GITHUB_REPOSITORY lua/lua
            GIT_TAG ${LUA_VERSION}
            DOWNLOAD_ONLY YES
    )
    if(lua_ADDED)
        file(GLOB _lua_sources CONFIGURE_DEPENDS ${lua_SOURCE_DIR}/*.c)
        list(FILTER _lua_sources EXCLUDE REGEX "/(lua|luac|onelua|ltests)[.]c$")
        set_source_files_properties(${_lua_sources} PROPERTIES LANGUAGE CXX)
        add_library(lua_static STATIC ${_lua_sources})
        target_include_directories(lua_static SYSTEM PUBLIC ${lua_SOURCE_DIR})
        if(MSVC)
            target_compile_options(lua_static PRIVATE /TP /W0)   # C sources as C++; Lua's own code, not ours to warn about
        endif()
        add_library(lua::lua ALIAS lua_static)
    endif()
    add_executable(mirage_lua_check ${CMAKE_SOURCE_DIR}/tools/lua_check.cpp
            ${CMAKE_SOURCE_DIR}/loader/src/runtime/mods/semver.cpp)
    target_include_directories(mirage_lua_check PRIVATE ${CMAKE_SOURCE_DIR}/loader/src)
    target_link_libraries(mirage_lua_check PRIVATE lua::lua)

    # stb: stb_image (PNG / TGA / BMP / JPEG decoding) and stb_dxt (DXT1/5 blocks) for a mod's replacement textures
    # (loader/src/runtime/content/texture_files.cpp; the implementations are compiled once in loader/src/runtime/content/stb_impl.cpp).
    # Header only.
    CPMAddPackage(
            NAME stb
            GITHUB_REPOSITORY nothings/stb
            GIT_TAG ${STB_GIT_COMMIT}
            DOWNLOAD_ONLY YES
    )
    if(stb_ADDED AND NOT TARGET stb_headers)
        add_library(stb_headers INTERFACE)
        target_include_directories(stb_headers SYSTEM INTERFACE ${stb_SOURCE_DIR})
    endif()
endif()

# =================================================================================================
# Tests, benchmarks, dev tools
# =================================================================================================

# GoogleTest (unit tests only)
if(MIRAGE_BUILD_TESTS)
    CPMAddPackage(
            NAME googletest
            GITHUB_REPOSITORY google/googletest
            GIT_TAG ${GOOGLETEST_VERSION}
            OPTIONS
                "INSTALL_GTEST OFF"
                "BUILD_GMOCK OFF"
                "gtest_force_shared_crt OFF"   # Static CRT, like the rest of the project (CMAKE_MSVC_RUNTIME_LIBRARY)
    )
endif()

# Google Benchmark (benchmarks only: bench/, mirage bench)
if(MIRAGE_BUILD_BENCHMARKS)
    CPMAddPackage(
            NAME benchmark
            GITHUB_REPOSITORY google/benchmark
            GIT_TAG ${GOOGLEBENCH_VERSION}
            OPTIONS
                "BENCHMARK_ENABLE_TESTING OFF"
                "BENCHMARK_ENABLE_GTEST_TESTS OFF"
                "BENCHMARK_ENABLE_INSTALL OFF"
                "BENCHMARK_INSTALL_DOCS OFF"
                "BENCHMARK_ENABLE_WERROR OFF"
                "BENCHMARK_ENABLE_LIBPFM OFF"
    )
endif()

if(MIRAGE_DEV_TOOLS)
    # CPM Licenses
    CPMAddPackage(
            NAME CPMLicenses.cmake
            GITHUB_REPOSITORY cpm-cmake/CPMLicenses.cmake
            VERSION ${CPM_LICENSES_VERSION}
    )

    # Format.cmake (https://github.com/TheLartians/Format.cmake)
    CPMAddPackage(
            NAME Format.cmake
            VERSION ${FORMATDOTCMAKE_VERSION}
            GITHUB_REPOSITORY TheLartians/Format.cmake
            OPTIONS
                "FORMAT_SKIP_CMAKE NO"   # YES skips cmake formatting
                "FORMAT_SKIP_CLANG NO"   # YES skips clang formatting
                "CMAKE_FORMAT_EXCLUDE cmake/CPM.cmake"   # path to exclude (optional, supports regular expressions)
    )
endif()

# =================================================================================================
# Full build: utility and ImGui libraries
# =================================================================================================

include(cmake/dependencies/Util.cmake)

# rapidjson
CPMAddPackage(
        NAME rapidjson
        GITHUB_REPOSITORY Tencent/rapidjson
        GIT_TAG v1.1.0
        DOWNLOAD_ONLY YES
)

if (rapidjson_ADDED)
    add_library(RapidJSON INTERFACE)

    target_include_directories(RapidJSON
            INTERFACE
            ${rapidjson_SOURCE_DIR}/include
    )

    add_library(RapidJSON::RapidJSON ALIAS RapidJSON)
endif()

# LZ4: fast lossless compression (the MUMS envelope uses it)
CPMAddPackage(
        NAME lz4
        GITHUB_REPOSITORY lz4/lz4
        GIT_TAG v1.10.0   # Latest stable v1.x release
        DOWNLOAD_ONLY YES
)

if(lz4_ADDED)
    # LZ4 provides both compressor and decompressor in the same library
    add_library(lz4_lib STATIC
            ${lz4_SOURCE_DIR}/lib/lz4.c
            ${lz4_SOURCE_DIR}/lib/lz4frame.c
            ${lz4_SOURCE_DIR}/lib/lz4hc.c
            ${lz4_SOURCE_DIR}/lib/xxhash.c
    )
    target_include_directories(lz4_lib SYSTEM PUBLIC ${lz4_SOURCE_DIR}/lib)
    target_compile_definitions(lz4_lib PRIVATE LZ4_LIB_API=)
endif()

# minilzo (optional: legacy compression alternative)
CPMAddPackage(
        NAME minilzo
        URL https://www.oberhumer.com/opensource/lzo/download/lzo-2.10.tar.gz
        DOWNLOAD_ONLY YES
)

if (minilzo_ADDED)
    add_library(minilzo STATIC
            ${minilzo_SOURCE_DIR}/minilzo/minilzo.c
    )

    target_include_directories(minilzo
            PUBLIC
            ${minilzo_SOURCE_DIR}/minilzo
            ${minilzo_SOURCE_DIR}/include/lzo   # lzoconf.h, lzodefs.h
    )
endif()

# DirectXMath: SIMD vector and matrix math (D3D's conventions). Header only.
CPMAddPackage(
        NAME DirectXMath
        GITHUB_REPOSITORY microsoft/DirectXMath
        GIT_TAG ${DIRECTXMATH_VERSION}
        DOWNLOAD_ONLY YES
)
if(NOT TARGET directxmath)
    add_library(directxmath INTERFACE)
    target_include_directories(directxmath SYSTEM INTERFACE ${DirectXMath_SOURCE_DIR}/Inc)
endif()



# =================================================================================================
# ImGui
# =================================================================================================

include(cmake/dependencies/ImGui.cmake)
include(cmake/dependencies/LevelEditor.cmake)   # ImGuizmo (MIRAGE_LEVEL_EDITOR)

# =================================================================================================
# Linking
# =================================================================================================

target_link_libraries(${PROJECT_NAME} PRIVATE
        imgui MirageHook::MirageHook d3d9 shell32 spdlog::spdlog zstd_compress lz4_lib
        winmm Threads::Threads
        readerwriterqueue taskflow simdutf::simdutf uv_a directxmath span_lite
        imgui_color_text_edit imgui_markdown imgui_flame_graph imgui_club icon_font_headers imreflect
        glaze::glaze EnTT::EnTT platform_folders
)
if(TARGET imguizmo)
    target_link_libraries(${PROJECT_NAME} PRIVATE imguizmo)   # The level editor's gizmos
endif()

# MEMID (the Mirror's Edge Mod Identifier): native mods' embedded identities, read before their DLL loads
# (runtime/mod_identity). Its own repository; until it has a remote, the local checkout next to this one is used
# (-D MIRAGE_MEMID_SOURCE=<path> to point elsewhere). Only its static library is built here.
if(MIRAGE_GAME)
    set(MIRAGE_MEMID_SOURCE "${CMAKE_SOURCE_DIR}/../lib/MEMID" CACHE PATH "MEMID's source tree")
    if(NOT EXISTS "${MIRAGE_MEMID_SOURCE}/CMakeLists.txt")
        message(FATAL_ERROR "MEMID not found at ${MIRAGE_MEMID_SOURCE}: set MIRAGE_MEMID_SOURCE to its checkout")
    endif()
    CPMAddPackage(
            NAME MEMID
            SOURCE_DIR ${MIRAGE_MEMID_SOURCE}
            OPTIONS
                "MEMID_BUILD_SHARED OFF"
                "MEMID_BUILD_TOOLS OFF"
                "MEMID_BUILD_TESTS OFF"
                "MEMID_BUILD_EXAMPLES OFF"
                "MEMID_ENABLE_INSTALL OFF"
    )
    target_link_libraries(${PROJECT_NAME} PRIVATE memid::memid)
endif()
if(TARGET visual_node_system)
    target_link_libraries(${PROJECT_NAME} PRIVATE visual_node_system)   # The Kismet editor's node graph
endif()
if(MIRAGE_GAME)
    target_link_libraries(${PROJECT_NAME} PRIVATE
            mirage::sdk
            UnrealLib::Linker UnrealLib::Assets UnrealLib::Writer UnrealLib::Compiler UnrealLib::Decompiler
            lua::lua toml11::toml11 stb_headers platform_folders
            Zydis dbghelp   # Zydis (built for MirageHook) and dbghelp: the crash handler's disassembly and symbols
    )
    target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_SOURCE_DIR}/loader/include)   # mirage/api.h: the mod ABI
endif()
