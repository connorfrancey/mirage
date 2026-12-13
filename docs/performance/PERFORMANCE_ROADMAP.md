# MIRAGE Engine Performance Investigation Roadmap

Grounded in the existing MIRAGE codebase (`MirrorsEdge.exe` x86 UE3 build 3716, D3D9) and [.memory/performance.md](../../.memory/performance.md).
Every phase follows: **Measure first → Understand second → Optimize third → Replace only when justified.**

## Prioritized Investigation Roadmap

| Priority | Subsystem | Why It Matters on 32-bit Mirror's Edge | Current Baseline / Evidence | Risk |
| --- | --- | --- | --- | --- |
| **P1 (First)** | **Unified Frame-Time & Diagnostics Recorder** (`docs/diagnostics/` P1–P2) | Without an in-process p50/p95/p99 frame, tick, and D3D9/render-thread breakdown, we cannot distinguish engine CPU, MIRAGE overhead, GC hitches, I/O stalls, or GPU bottlenecks. | Spec already written in `docs/diagnostics/`; `PROF_*` macros currently compile out unless `MIRAGE_TRACY=1`. | **Low** (zero-cost when disabled, read-only instrumentation, no engine mutation) |
| **P2 (Second)** | **Memory, Address Space & `GMalloc` Investigation** | 32-bit x86 VA exhaustion & fragmentation is the #1 stability and hitch risk (largest contiguous free block drops before total free bytes). MIRAGE already has `runtime/mem/*` (MMM foundation), but UE3's `GMalloc` allocation profile is still opaque. | `runtime/mem/*` tracks MIRAGE `operator new` + OS VA regions; `GMalloc` is resolved dynamically but not yet audited/instrumented. | **Low–Medium** (read-only RE & sampling first; never cross allocator ownership boundaries) |
| **P3 (Third)** | **UObject, Reflection, FName & GC Hitches** | Level loads, mod queries, and UE3 `CollectGarbage` spikes cause worst-case p99 frame hitches. MIRAGE has sliced `object_query.h` and `reflect.h`, but GC timing and per-tick `mirage::*::Tick()` UObject scans are unmeasured. | `object_query.h` + `reflect.h` exist; `CollectGarbage` not yet hooked/timed; 16+ `mirage::*::Tick()` hooks run sequentially every engine tick in `dllmain.cpp`. | **Low–Medium** (caching, incremental dirty sets, GC telemetry first) |
| **P4** | **D3D9 Rendering Pipeline & State/Draw Telemetry** | Measure actual draw calls, state changes, `EndScene`/`Present` CPU time, GPU query time (`D3DQUERYTYPE_TIMESTAMP`), and `debug_renderer` / `postfx` / ImGui render cost before considering any RHI changes or Vulkan feasibility. | `hooks.cpp` hooks `EndScene`, `Reset`, `StretchRect`, `SetVertexShaderConstantF`; no D3D9 draw-call or GPU timing counters yet. | **Low** (diagnostics) / **High** (backend changes) |
| **P5** | **Asset Loading, File I/O & Package Streaming** | Synchronous package reads and `GPackageFileCache` / `StaticLoadObject` stalls during level transitions and streaming volumes. | `file_redirect.cpp` and `packages.cpp` hook package opens; async streaming latency unmeasured. | **Medium** |
| **P6** | **Multithreading & MIRAGE Task Scheduler** | `core/tasks.h` has a 1–3 thread FIFO priority pool; evaluate work-stealing, dependency DAGs, and offloading more MIRAGE-owned work (mod reloads, preview builds, collision mesh prep) off game/render threads. | `tasks.h` + `scheduler.h` exist and are unit tested. | **Low–Medium** |
| **P7** | **Physics, Animation, Audio & Engine Timing** | Measure `UWorld::SingleLineCheck` call frequency, skeletal mesh update costs, and frame pacing (62 fps cap vs uncapped micro-stutter) before optimizing. | `physics.cpp` calls `UWorld::SingleLineCheck`; `tas/engine.cpp` already hooks `FrameTiming`. | **Medium** (must preserve exact Mirror's Edge movement/physics parity) |

## First Three Subsystems to Investigate

1. **Unified Profiling & Frame-Time Capture (P1)** — Implement the lightweight `core/profiler/` recorder (aligned with `docs/diagnostics/01_ARCHITECTURE.md` P1–P2) feeding off the existing `PROF_ZONE` / `PROF_FRAME` macros and `clk::Now()` (TSC), capturing game-thread tick time, render-thread `EndScene` time, p50/p95/p99 frame times, and hitch spikes (>20 ms) with <1% overhead when enabled and a single relaxed atomic load when disabled, plus a self-test step to record baselines.
2. **Memory & `GMalloc` Architecture Audit (P2)** — Reverse-engineer `MirrorsEdge.exe`'s `FMalloc` implementation (vtable layout, `Malloc`/`Realloc`/`Free` calling conventions, thread safety, pool sizes) using Ghidra/REIA and verify against the binary, while auditing MIRAGE's own `runtime/mem/*` (MMM) allocators (`heap`, `arena`, `pool`, `sampler`) for fragmentation and hot-path churn.
3. **Game-Thread Tick & UObject/GC Hitch Audit (P3)** — Instrument the 16 sequential `mirage::*::Tick()` callbacks in `dllmain.cpp`, verify `object_query.h` / `reflect.h` cache hit rates in a real level, and locate/time UE3's `CollectGarbage` to separate engine GC spikes from MIRAGE work.

## Proposed First Implementation (Awaiting Approval)

**Scope**: **P1 — Core Frame-Time & Zone Recorder (`loader/src/core/profiler/`)** behind a runtime toggle (zero cost when off):
- Wire `PROF_ZONE` / `PROF_FRAME` in `loader/src/core/profile.h` to optionally feed a bounded, lock-free thread-local ring buffer (using `clk::Now()`, never QPC) alongside Tracy.
- Compute rolling **avg / p50 / p95 / p99 / max** for game tick time, render frame time, and top zones.
- Expose a lightweight report command (`perf` / JSON snapshot) and GoogleTest + Google Benchmark coverage (`tests/test_profiler.cpp`, `bench/`) so every subsequent optimization (P2–P7) has an objective before/after baseline.
