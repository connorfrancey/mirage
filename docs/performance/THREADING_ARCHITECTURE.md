# MIRAGE Threading Architecture & Scheduling

Grounded in `loader/src/core/tasks.{h,cpp}`, `loader/src/core/scheduler.{h,cpp}`, `loader/src/dllmain.cpp`, `loader/src/hooks.cpp`, and Ghidra analysis of `MirrorsEdge.exe` (x86 UE3 build 3716).

## 1. Thread Domains & Ownership Boundaries

| Thread Domain | Owner | Permitted Work | Cross-Thread Handoff |
| --- | --- | --- | --- |
| **Game Thread** | `MirrorsEdge.exe` (`Tick` hook in `game.cpp`) | All `UObject` reads/writes, UE3 reflection (`reflect.cpp`), `ProcessEvent`/`mirage::call`, `object_query`, `GC`, 16 `mirage::*::Tick()` services, `sched::Tick()`, mod gameplay callbacks | Inbound via `game::RunOnGameThread(...)` / `tasks::On::GameThread` |
| **Render Thread** | `MirrorsEdge.exe` D3D9 (`hooks.cpp`) | `IDirect3DDevice9` calls, `EndScene`/`Reset`/`StretchRect`, ImGui UI, `postfx`, `debug_renderer`, `d3d9_stats` GPU timestamp queries | Inbound via `hooks::RunOnRenderThread(...)` / `tasks::On::RenderThread`; consumes immutable snapshots |
| **MIRAGE Worker Pool** | `core/tasks.cpp` (1–3 below-normal threads) | File I/O, UnrealLib package parsing, asset/preview decoding, region indexing, report export, hashing | `tasks::Run(...).Then(..., tasks::On::GameThread | RenderThread | Worker)` |
| **enkiTS Work-Stealing Pool** | `core/tasks.cpp` (`tasks::ParallelFor`) | Data-parallel MIRAGE-owned workloads (never touches UE3 `UObject`s or D3D9) | Synchronous `ParallelFor(count, minRange, fn)` (falls back inline if `tasks::Start()` not called) |
| **UE3 Async I/O & Audio Threads** | `MirrorsEdge.exe` | Package streaming (`FAsyncIOSystem`), OpenAL/XAudio playback | **Unknown / Not yet RE'd** — never mutated by MIRAGE |

## 2. Verified Synchronization & Contention Points

1. **UE3 `GMalloc` Global Lock (Confirmed in Ghidra)**:
   - `FMallocThreadSafeProxy` (`0x01a95bc4`) wraps `FMallocWindows` behind a single `CRITICAL_SECTION` at `GMalloc + 0x0C` (spin count `4000`) plus an x86 SEH frame on every `Malloc`, `Realloc`, and `Free`.
   - Every engine thread (Game, Render, Async I/O, Audio) contends on this lock. Measuring its real latency via `runtime/mem/engine_malloc` is a P2 priority.
2. **Adaptive Game-Thread Tick Scheduler (`core/scheduler.h`)**:
   - Topological order by `after` dependencies → `Priority` (`Critical`, `High`, `Normal`, `Low`, `Background`) → name.
   - `Critical`/`High`/`Normal` entries never defer (preserving TAS determinism).
   - `Low`/`Background` entries defer when tick work exceeds the per-tick budget (default `1.5 ms`), stretching intervals up to `8x`/`64x` with a `250 ms` anti-starvation cap.
3. **Lock-Free Telemetry Hot Paths**:
   - `core/profiler/recorder.cpp` uses fixed-size thread-local ring buffers (zero hot-path locks, zero heap allocations, ~1.3 ns disabled / ~14.8 ns enabled).
   - `runtime/mem/engine_malloc.cpp` uses relaxed atomics + 1-in-1024 per-thread TSC timing sampling.

## 3. Hard Thread-Safety Rules

- Never access or mutate UE3 `UObject`s, `GObjects`, `GNames`, or `FPackageFileCache` from worker threads or the render thread.
- Never issue `IDirect3DDevice9` or ImGui calls off the render thread.
- Never use `QueryPerformanceCounter` or `GetTickCount64` for cross-thread or profiling timestamps — TAS virtualizes QPC on the game thread. Use `clk::Now()` (TSC) or `mirage::mem::RealTimeMs()` (`KUSER_SHARED_DATA`).
