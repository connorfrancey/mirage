
# ==============================================================================
# Mirage - Third-Party Dependency Versions
# ==============================================================================
#
# Centralized dependency versions, tags, and commit hashes.
# Referenced by CPMAddPackage() declarations throughout the project.
#
# ==============================================================================


# ==============================================================================
# Core Dependencies
# ==============================================================================

# YAML

# Serialization
set(GLAZE_VERSION v9.1.0)

# Formatting
set(FMT_VERSION 12.2.0)

# Logging
set(SPDLOG_VERSION v1.17.0)

# JSON

# TOML
set(TOML11_VERSION v4.4.0)

# Compression
set(ZSTD_VERSION v1.5.7)

# Parsing
set(FASTFLOAT_VERSION v8.3.3)

# ==============================================================================
# Unreal Engine / Scripting
# ==============================================================================

# UnrealLib
# Branch: m4-m5-properties-reflection-bytecode
# Includes the UnrealScript compiler and package writers.
set(UNREALLIB_GIT_TAG 8f1c5e9a10b3e8782a0d83a59ac1e389ae638d84)

# Lua scripting runtime
set(LUA_VERSION v5.4.8)

# ==============================================================================
# Mirage Framework
# ==============================================================================

# MirageHook - Mirage's native x86 hooking library
# All game hooks are routed through this library.
set(MIRAGEHOOK_GIT_COMMIT 64d8d303375fede272210cd1db24b5dd9a9ac499)

# MEMID - native mods' embedded identities (fetched when no local checkout is beside this one)
set(MEMID_GIT_COMMIT 166b4e95cb8afe3b960c92d4d2761711395d1637)

# MirageMath - Mirage's core math library

# mmultiplayer (legacy)
set(MMULTIPLAYER_GIT_TAG  7b1eb25ddc0fc1ce498d024e7b2f9d1980b9eca3)

# ==============================================================================
# ImGui
# ==============================================================================

# Core
set(IMGUI_VERSION v1.92.9b-docking)

# File browser

# File dialog

# Code editor
set(IMGUICOLORTEXTINPUT_GIT_COMMIT a07eb7fa4d1c097e202950d75a41e583f5a28d2b)   # goossens' fork, 2026-11-04

# Icons: IconFontCppHeaders names the codepoints of Font Awesome 6, whose solid font is embedded (cmake/Fonts.cmake)
set(ICONFONTCPPHEADERS_GIT_COMMIT 210b5a399a64270674560d633638952d1e8d804d)
set(FONTAWESOME_VERSION 6.7.2)
set(FONTAWESOME_SOLID_SHA256 af19d135d3a935b3ebfbd80320716ffe1202052c5f68dc2c5f1abc57005ac605)

# Models: assimp, in the offline model tool only (tools/model: `mirage model`), never in Mirage.dll
set(ASSIMP_VERSION v6.0.5)      # https://github.com/assimp/assimp

# Reflection: ImGui inputs drawn for a struct (Sven-vh/ImReflect: no releases, a commit)
set(IMREFLECT_GIT_COMMIT  c4a07dba3badc78285a5cfdf324ab3f8412c3d50) #

# Animation: easing, tweens and springs for ImGui values (soufianekhiat/ImAnim, MIT; a commit, needs ImGui 1.92+)
set(IMANIM_GIT_COMMIT 1ea19a55a28d54acb7f7f22a617f969aec2a073e)   # https://github.com/soufianekhiat/ImAnim (2026-09-04)

# Node editor
set(VISUAL_NODE_SYSTEM_GIT_COMMIT 5a98e11ef1839cb6d3b1b1355b4e871f1391c5c3)   # https://github.com/Azzinoth/VisualNodeSystem (v0.4.0, 2026-11-25)

# Gizmos
set(IMGUIZMO_VERSION 1.10)              # https://github.com/CedricGuillemet/ImGuizmo
# Plotting
set(IMPLOT_VERSION v1.1)

# Flame graph
set(IMGUI_FLAMEGRAPH_GIT_COMMIT aae0bd9665d1379c511d0b8a64d3752301a327a2)

# ==============================================================================
# Containers / Data Structures
# ==============================================================================

set(UNORDERED_DENSE_VERSION v5.3.3)
set(ATOMICQUEUE_VERSION     v1.9.4)

# ==============================================================================
# Reflection / Type Utilities
# ==============================================================================

set(MAGICENUM_VERSION v0.9.8)

# ==============================================================================
# Memory Management
# ==============================================================================

set(MIMALLOC_VERSION v3.6.1)

# ==============================================================================
# Concurrency
# ==============================================================================

set(ENKITS_VERSION v1.12)   # https://github.com/dougbinks/enkiTS

# MirageHook's pinned copy; share this dependency where possible.

# Taskflow: task graphs (dependencies, conditions, subflows) on a work-stealing executor. Header only.

# ==============================================================================
# System / Platform Utilities
# ==============================================================================


# ==============================================================================
# Unicode / Text Processing
# ==============================================================================

set(SIMDUTF_VERSION v9.3.3)

# ==============================================================================
# Graphics / Mathematics
# ==============================================================================


# ==============================================================================
# Diagnostics / Profiling
# ==============================================================================

# Tracy client and profiler must use matching versions.
set(TRACY_VERSION v0.14.1)

# Hardware information (CPU, RAM modules, disks, mainboard, GPU, battery): no release tags, a commit.
set(HWINFO_GIT_COMMIT 1a77a8088919b98b417ab3ffd0ac5d0eb3a6ba96)   # https://github.com/lfreist/hwinfo (2026-11-20)

# ==============================================================================
# Testing / Benchmarking
# ==============================================================================

set(GOOGLETEST_VERSION v1.17.0)
set(GOOGLEBENCH_VERSION v1.10.0)

# ==============================================================================
# Build Tools
# ==============================================================================

set(FORMATDOTCMAKE_VERSION 1.8.2)
set(CPM_LICENSES_VERSION 0.0.7)

# ==============================================================================
# Single-Header / Vendored Dependencies
# ==============================================================================

# stb (stb_image, stb_dxt)
set(STB_GIT_COMMIT 4e9b368bfc071e97206ea5c6adba68dd0cbf8897)

# OpenCV (MIRAGE_OPENCV: core, imgproc, imgcodecs only)
set(OPENCV_VERSION 4.12.0)

# ==============================================================================
# Dependency Notes
# ==============================================================================

# fmt:
#   UnrealLib's pinned version. spdlog should use this copy through
#   SPDLOG_FMT_EXTERNAL.

# Tracy:
#   The Tracy profiler GUI must match the client version.

# ReaderWriterQueue:
#   MirageHook already pins this dependency. Avoid duplicate copies.
