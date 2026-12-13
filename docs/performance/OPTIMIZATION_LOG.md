# MIRAGE Performance Optimization & Instrumentation Log

Every entry follows **Measure first → Understand second → Optimize third → Replace only when justified**.

| Date | Phase | Component | Change | Evidence / Verification | Status |
| --- | --- | --- | --- | --- | --- |
| 2026-11-27 | P1 | `core/profiler/recorder.{h,cpp}`, `core/profile.h`, `dllmain.cpp` | Added lock-free TSC-based in-process frame/zone recorder (`PROF_ZONE` / `PROF_FRAME`) and wired 16 `mirage::*::Tick()` zones | `ProfilerRecorder` (3/3 pass); `BM_ProfZone_Disabled` 1.31 ns, `BM_ProfZone_Enabled` 14.8 ns | **Verified (Offline)** |
| 2026-11-27 | P2 | `runtime/mem/heap.cpp`, `runtime/mem/engine_malloc.{h,cpp}` | Fixed `heap.cpp::NowNs()` to prefer unhooked TSC over TAS-virtualized QPC; added opt-in read-only `GMalloc` vtable observer | `EngineMalloc` (1/1 pass); Ghidra confirmed `FMallocThreadSafeProxy` global `CRITICAL_SECTION` + per-call SEH | **Verified (Offline)** |
| 2026-11-27 | P3 | `runtime/engine/reflect.cpp`, `runtime/engine/gc_monitor.{h,cpp}`, `symbols.toml` | Switched reflection member cache to `ankerl::unordered_dense::map`; added read-only `UObject::CollectGarbage` / `IncrementalPurgeGarbage` monitor | `GcMonitor` (1/1 pass); Ghidra confirmed VAs `0x011317a0` and `0x0112f9d0` | **Verified (Offline)** |
| 2026-11-27 | P4 | `render/d3d9_stats.{h,cpp}`, `hooks.cpp` | Added opt-in read-only D3D9 draw-call, redundant-state, and 3-frame `D3DQUERYTYPE_TIMESTAMP` GPU timing collector | `D3D9Stats` (1/1 pass); Ghidra confirmed `FD3D9DynamicRHI` layout | **Verified (Offline)** |
| 2026-11-28 | P1–P4 | `dllmain.cpp`, `d3d9_stats.cpp`, `features/debug/perf_telemetry.cpp`, `cmake/Features.cmake`, `bench/CMakeLists.txt` | Wired `gc::Install()` at startup, lazy render-thread `d3d9_stats::Install()`, lazy game-thread `engine_malloc::Install()`, unified **Performance Telemetry** Debug window + async report export; fixed `mirage_bench` release link (`glm::glm-header-only`, `model_files.cpp`) | `mirage_bench` Release builds cleanly; all P1–P4 unit tests pass | **Verified (Build/Unit)** |
