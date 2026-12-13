# MIRAGE Engine Subsystems & Dependency Map

Verified against `MirrorsEdge.exe` (32-bit x86, Steam build, PE timestamp `2009-01-08`, `GEngineVersion` 3716, `GBuiltFromChangeList` 208239, `GPackageFileVersion` 536, licensee 43) and the current MIRAGE source tree.

## 1. Current MIRAGE Architecture

```mermaid
flowchart TD
    Proxy["dinput8.dll Proxy (loader/proxy)"] --> DllMain["Mirage.dll (loader/src/dllmain.cpp)"]
    DllMain --> Core["Core (clock, events, tasks, scheduler, caches, hooking, profile)"]
    DllMain --> Hooks["D3D9 / Win32 Hooks (loader/src/hooks.cpp)"]
    DllMain --> Game["Game Bridge (loader/src/game/*)"]
    DllMain --> Runtime["Runtime Services (loader/src/runtime/*)"]
    DllMain --> TAS["TAS / Input (loader/src/tas/*)"]

    Hooks --> RenderThread["D3D9 Render Thread: EndScene / Reset / StretchRect / ImGui / PostFX / DebugRenderer"]
    Game --> GameThread["UE3 Game Thread: Tick / LevelLoad / ProcessEvent / ObjectQuery / Reflection"]
    Core --> Workers["Worker Pool (tasks.h: 1-3 below-normal threads)"]
    Runtime --> Mem["Memory Manager (runtime/mem/*): Process & VA Monitor, Pressure Policies, Heap Sampler, Pools, Arenas"]
    Runtime --> Mods["Mod Runtime (runtime/mods/*): Native C++, Lua, C#/.NET, Content, Classes, Kismet, World"]
```

## 2. Verified Engine Integration Points (`loader/src/runtime/engine/symbols.toml`)

| Symbol / Hook | Kind | Thread | Confidence | Current MIRAGE Usage |
| --- | --- | --- | --- | --- |
| `GNames` | Data (`TArray<FNameEntry*>`) | Game | **Confirmed** | SDK `FName` lookup, `object_query.cpp` |
| `GObjects` | Data (`TArray<UObject*>`) | Game | **Confirmed** | Sliced class/name index (`object_query.cpp`), `object_cache.cpp` |
| `Tick` | Code | Game | **Confirmed** | Game-thread heartbeat (`game.cpp`), `sched::Tick()`, `mirage::*::Tick()`, `mirage::hang::BeatGame()` |
| `LevelLoad` | Code | Game | **Confirmed** | Invalidates caches, reloads World-phase mods, refreshes symbols/layers/content |
| `ProcessEvent` | Code | Game | **Confirmed** | Script event hooks, `mirage::call` (`runtime/engine/call.cpp`) |
| `StaticConstructObject` | Code | Game | **Confirmed** | Runtime object construction |
| `StaticLoadObject` | Code | Game | **Confirmed** | Dynamic package/class loading (`runtime/classes.cpp`, `content/packages.cpp`) |
| `GPackageFileCache` | Data | Game / I/O | **Confirmed** | Package path resolution and file redirection (`runtime/content/file_redirect.cpp`) |
| `FName::FName` | Code | Game | **Confirmed** | Registering new `FName` entries (`game::AddName`) |
| `UWorld::SingleLineCheck` | Code | Game | **Confirmed** | Mod raycasts/box traces (`runtime/world/physics.cpp`) |
| `PlayerStateHandler` | Code | Game | **Confirmed** | Move-state transitions (`game.cpp`) |
| `DeathAnchor` (`PreDeath`/`PostDeath`) | Code | Game | **Confirmed** | Player death callbacks |
| `FrameTimingAnchor` (`FrameTiming`) | Code | Game | **Confirmed** | Virtual clock & fixed-timestep frame control (`tas/engine.cpp`) |
| `InputKey` / `InputAxis` / `InputGlobal` | Code/Data | Game | **Confirmed** | Input filter, input monitor, TAS injection (`tas/engine.cpp`) |
| `IDirect3DDevice9` (`EndScene`, `Reset`, `StretchRect`, `SetVertexShaderConstantF`) | Vtable Hook | Render | **Confirmed** | ImGui menu, `postfx`, `debug_renderer`, headless TAS capture (`hooks.cpp`) |
| `GMalloc` / `GConfig` / `ProcessInternal` | Runtime-derived | Game | **Strong** | Derived dynamically at runtime (not yet instrumented for engine allocation profiling) |
| UE3 Garbage Collector (`CollectGarbage`, `UObject::ConditionalBeginDestroy`) | Code | Game | **Unknown / RE required** | Not yet hooked or timed |
| UE3 Async Loader (`FAsyncPackage`, `FAsyncIOSystem`) | Code | Async / Game | **Unknown / RE required** | Not yet instrumented |
| UE3 RHI / `FD3D9DynamicRHI` | Code | Render | **Unknown / RE required** | Not yet mapped beyond D3D9 device vtable |

## 3. Existing Profiling & Diagnostic Facilities

| Facility | Source | What It Measures Today | Gaps |
| --- | --- | --- | --- |
| Tracy instrumentation | `loader/src/core/profile.h` | `PROF_ZONE`, `PROF_FRAME`, `PROF_PLOT`, `PROF_THREAD` (zero-cost when `MIRAGE_TRACY=0`) | Requires external Tracy build + GUI; no built-in p50/p95/p99 recorder |
| TSC Clock | `loader/src/core/clock.h` | Monotonic real-time clock immune to TAS QPC virtualization | — |
| Tick Scheduler | `loader/src/core/scheduler.h` | Per-module `avgUs`/`maxUs`/`lastUs`, `renderAvgUs`, 240-tick history, adaptive pressure | Covers MIRAGE modules only, not engine phases or GPU |
| Mod Profiler | `loader/src/runtime/mods/mod_profile.h` | Per-mod callback ms/tick over 1 s window, >2 ms budget warnings | No percentile breakdown or flame-graph export |
| Memory Manager & Profiler | `loader/src/runtime/mem/*` | Process VA space, largest contiguous free block, fragmentation, MIRAGE `operator new` counters, sampled stacks, `LeakCheck`, `arena`/`pool` | Observes MIRAGE heap + OS VA only; does not instrument UE3 `GMalloc` |
| Object Query Stats | `loader/src/game/object_query.h` | Sliced `GObjects` index pass times, exact passes, `ULevel::Actors` hit status | Does not track UObject churn or GC pauses |
| Benchmarks | `bench/` (`mirage_bench`) | Google Benchmark microbenchmarks (hashing, textures, render math) | No engine-side frame/allocation regression suite yet |
| Unified Diagnostics Spec | `docs/diagnostics/README.md` | Full P0–P9 architecture for unified recorder, collectors, GPU/D3D9, UE3, traces | **Spec only — not yet implemented** |

## 4. Subsystem Dependency Map (Optimization Constraints)

```mermaid
flowchart LR
    Clock["clk::Now() (TSC)"] --> Recorder["Unified Profiler / Frame Recorder (P1-P2)"]
    Hooks["D3D9 Hooks (hooks.cpp)"] --> Recorder
    GameTick["UE3 Tick Hook (game.cpp)"] --> Recorder
    MemMon["mem::manager (runtime/mem)"] --> Recorder

    Recorder --> MemOpt["Memory / GMalloc RE & MMM"]
    Recorder --> ObjOpt["UObject / GC / Reflection Opts"]
    Recorder --> RenderOpt["D3D9 Draw/State Diagnostics & Opts"]
    Recorder --> IoOpt["Package I/O & Streaming Opts"]
    Recorder --> TaskOpt["MIRAGE Task Scheduler & Workers"]

    MemOpt --> ObjOpt
    ObjOpt --> IoOpt
    RenderOpt -.->|"Only if DX9 CPU-bound proven"| VulkanEval["Optional Vulkan Feasibility Study"]
```
