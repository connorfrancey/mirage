# Mirage diagnostics and profiling framework

This folder specifies how Mirage records, analyzes, and shows performance and diagnostic data from inside Mirror's Edge (2008, Windows x86, Unreal Engine 3 build 3716, Direct3D 9). The specification is written for a coding agent or contributor who will implement the framework in stages. It is not an implementation.

## Purpose

Mirage already has several separate measuring tools. Each has its own clock, its own history buffer, and its own window, or none. The framework joins them under one recorder and one set of views. It also adds what is missing: frame and GPU timing, D3D9 statistics, engine and script timing, traces that can be saved and compared, and automatic warnings. It must:

- answer "why did this frame take 40 ms?" in the game, without an external tool;
- show which mod, module, script function, or engine phase costs the time;
- record traces and compare them, so that every performance milestone in [the plan](../plan/mirage-plan.md#performance-a-system-every-milestone) is measured the same way;
- cost almost nothing while it is off, and stay inside a known budget while it is on.

## Documents

| Document | Contents |
| --- | --- |
| [01 Architecture](01_ARCHITECTURE.md) | Goals, the inventory of existing tools, the core recorder, collector interface, instrumentation macros, threading, data ownership, platform layer, public mod API, UE3 integration, overhead budgets. |
| [02 Profiling systems](02_PROFILING_SYSTEMS.md) | Every collector (CPU, frame, memory, GPU, D3D9, UE3, objects, physics, UnrealScript, streaming, threads), the analysis passes (bottlenecks, anomalies, regressions), trace files, and CSV, JSON, and binary export. |
| [03 ImGui interface](03_IMGUI_INTERFACE.md) | The in-game workspace: docking, dashboard, one section per window, styling, persistence. |
| [04 Implementation and testing](04_IMPLEMENTATION_TESTING.md) | Phases with dependencies and exit criteria, unit, concurrency, and overhead tests, game self-tests, acceptance criteria, deliverables. |

Each fact has one home. Architecture defines the types and rules. Systems define what each collector records and how. The interface defines only presentation. The implementation doc defines order and proof. The documents link to each other instead of repeating material.

Related existing docs: [memory guide](../memory.md) (memory monitor, thresholds, memory profiler), [infrastructure](../infrastructure.md) (logging, crash reporter, hang detector), [.memory/performance.md](../../.memory/performance.md).

## Implementation order

Phase numbers come from [04](04_IMPLEMENTATION_TESTING.md#phases).

```mermaid
flowchart LR
  P0[P0 Investigation and fixes] --> P1[P1 Core recorder]
  P1 --> P2[P2 CPU and frame collectors]
  P2 --> P3[P3 Dashboard and frame UI]
  P2 --> P4[P4 GPU and D3D9]
  P2 --> P5[P5 Engine and script collectors]
  P3 --> P6[P6 Timeline, flame graph, inspectors]
  P4 --> P6
  P5 --> P6
  P6 --> P7[P7 Traces and export]
  P7 --> P8[P8 Analysis and comparison]
  P8 --> P9[P9 Docs and acceptance]
```

P1 and P2 deliver the "frame-time capture" performance system planned for milestone 31: median, 99th percentile, and worst frame over a fixed window, recorded by self-tests.

## Core architectural principles

1. **One instrumentation front end, several sinks.** The `PROF_*` macros in `loader/src/core/profile.h` remain the only way to mark code. They feed the in-game recorder and, in `MIRAGE_TRACY` builds, Tracy. No second macro family is added. See [01 §5](01_ARCHITECTURE.md#5-instrumentation).
2. **The backend knows nothing about ImGui, D3D9, or UE objects.** `core/profiler/` depends only on the standard library, Win32, and `core/clock.h`. Collectors adapt engine and device data into its generic records. The UI reads immutable snapshots. See [01 §2](01_ARCHITECTURE.md#2-system-architecture).
3. **Reuse before adding.** The scheduler statistics, `mods::profile`, `mem::MemoryProfiler`, the heap sampler, the hang detector, `events::Bus` statistics, `tasks::Snapshot`, and `kismet_trace` become collectors or data sources. They are not rewritten. See [01 §1.2](01_ARCHITECTURE.md#12-what-already-exists).
4. **Off means free.** A disabled zone costs one relaxed atomic load and a predicted branch. A disabled collector installs no hook.
5. **Ownership by thread.** UE objects are read on the game thread, D3D9 on the render thread, and ImGui runs on the render thread. Record buffers are per thread, and only the aggregator merges them. See [01 §6](01_ARCHITECTURE.md#6-threading-model).
6. **Measured claims only.** Each feature that depends on engine internals is marked **Verified** (in Mirage's code or self-tests), **Reference** (seen in the 3717 reference source and not yet checked in the binary), or **RE required**.

## Engineering constraints

- **32-bit process.** Address space, not RAM, runs out first ([memory management](../../.memory/memory-management.md)). Recorder memory is reserved once, bounded (16 MB by default), and released when profiling stops.
- **Clock.** Use `clk::Now()` (TSC). Do not use `QueryPerformanceCounter` on the game thread: during a TAS session it returns a virtual clock ([clock.h](../../loader/src/core/clock.h)).
- **Determinism.** Profiling never changes game state, input, or timing. A TAS run must be identical with and without profiling.
- **ABI.** `MirageApi` is append-only. New entries go at the end of the struct, carry `size` fields, and get Lua and C# bindings in the same change ([conventions](../../.memory/conventions.md)).
- **Dependencies.** Already linked: `imgui_flame_graph` and hwinfo (with `MIRAGE_PROFILING`), Tracy (optional), Google Test, Google Benchmark. ImPlot is pinned in `cmake/Versions.cmake` and not fetched. Decide whether to add it in [04 P3](04_IMPLEMENTATION_TESTING.md#p3-dashboard-and-frame-ui), from the plotting needs found there.
- **Never copy reference engine source.** The 3717 drop in `mirage-re/reference` is a layout and behavior reference only.
- **Mods are attributed by id.** A mod loads today from an installed folder (`mod.toml`). `.miragemod` packages (MPAF payload) are not yet installed by the runtime ([package format](../../.memory/package-format.md)). Profiling data is keyed by mod id, never by file path, so it does not change when packaged installation lands.

## Instructions for Claude Code and contributors

- Read [.memory/INDEX.md](../../.memory/INDEX.md) and [01](01_ARCHITECTURE.md) before you change code. Check every API this spec names against the current source. The spec was written on 2026-11-26 against an uncommitted worktree.
- Build and test only through `uv run mirage`. Never run a bare `cmake --build`. Announce a game launch before running `uv run mirage game-test`, and get permission for any change to the game installation.
- Do one phase per branch or commit series. A phase is finished when its exit criteria in [04](04_IMPLEMENTATION_TESTING.md) pass. Record lasting trade-offs in [.memory/decisions](../../.memory/decisions/README.md).
- When reverse engineering resolves an "RE required" item, update its marker here and record the symbol in `loader/src/runtime/engine/symbols.toml`, with a pattern that matches exactly once.
- Update [.memory/performance.md](../../.memory/performance.md) when a collector or window lands.
