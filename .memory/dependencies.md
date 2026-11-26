# Dependency boundaries

[CPM.cmake](../cmake/CPM.cmake) bootstraps dependency acquisition. [Versions.cmake](../cmake/Versions.cmake) holds pins and [Libraries.cmake](../cmake/Libraries.cmake) selects and links packages. Verify active options and target links before assuming a declared package is available in a minimal build.

| Area | Dependency and boundary |
| --- | --- |
| Engine | UnrealLib reads and rewrites UE3 packages, supplies bytecode and UnrealScript tooling, and supports SDK generation. MirageHook implements native detour mechanics. MEMID (own repo, `../lib/MEMID`, added by source path `MIRAGE_MEMID_SOURCE` until it has a remote) reads native mods' embedded identities before their DLL loads (`runtime/mod_identity`). |
| UI and platform | ImGui with Win32/DX9 backends and UI extensions (the Kismet editor's graph is VisualNodeSystem, built against our ImGui in `cmake/dependencies/ImGui.cmake`, gated by `MIRAGE_KISMET_EDITOR`; ImGuizmo is built the same way in `cmake/dependencies/LevelEditor.cmake`. imgui-hotbox was dropped on 2026-11-25: it is an application with ~12 GB of recursive submodules, not a library). MirageHook's `BytePattern::from_mask` refuses patterns that start with a wildcard, so `game::ScanRange` strips leading `?` bytes and steps back (the PostDeath pattern needs it), DirectXMath, Windows D3D9. First-party native mods have a public-API-only library allowlist. |
| Data and runtime | toml11 for manifests and mod data, Glaze for JSON paths in the active refactor, Lua for embedded scripts, stb for asset decoding. Taskflow (header only, linked, nothing uses it yet; `core/tasks.h` stays the worker the menu uses) for task graphs. Check call sites for current JSON types. |
| Diagnostics | spdlog/fmt, zstd for compressed log archives, optional Tracy (`MIRAGE_TRACY`). `cmake/dependencies/Diagnostics.cmake` owns Tracy and hwinfo (static, GPU vendor backends off, only with `MIRAGE_PROFILING`; query it on a worker). [Decision 0009](decisions/0009-diagnostics-framework-build.md) |
| Archive | xxHash for standardized XXH3-64 and simdutf for UTF-8 validation. Runtime hashing is a separate concern. |
| Development | GoogleTest/CTest and Google Benchmark. Python dependencies are in `pyproject.toml` and `uv.lock`. Managed mods use .NET 10 x86 through hostfxr. |

The active Glaze refactor selects C++23 for the loader. The standalone MPAF target asks for C++20. Preserve local CPM overrides and dependency pins. Benchmark and justify a new library before adding it. [Root build](../CMakeLists.txt), [archive build](../archive/CMakeLists.txt), [.NET provisioning](../cmake/DotNet.cmake)
