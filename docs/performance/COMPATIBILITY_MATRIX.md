# MIRAGE Performance & Compatibility Matrix

Tracks compatibility, reversibility, and risk across `MirrorsEdge.exe` builds, rendering backends, TAS determinism, and mods.

## 1. Target Executable Baseline

| Property | Value |
| --- | --- |
| Binary | `MirrorsEdge.exe` (Steam build, `TdGame-ShippingPC.exe`) |
| Architecture | 32-bit x86 (`PE32`, timestamp `2009-01-08`) |
| Engine Version | UE3 `GEngineVersion` 3716, `GBuiltFromChangeList` 208239, `GPackageFileVersion` 536, licensee 43 |
| Address Space | 2 GB default / 4 GB with Large Address Aware (LAA) patch (requires user authorization to patch) |

## 2. Feature & Telemetry Compatibility

| Component | Default State | Mutates Engine? | TAS Determinism Safe? | Reversible at Runtime? | D3D9 / DXVK Compatible? |
| --- | --- | --- | --- | --- | --- |
| `core/profiler/recorder` (P1) | Off (~1.3 ns) | No (read-only) | Yes (uses TSC, never QPC) | Yes (`Start`/`Stop`) | Yes |
| `runtime/engine/gc_monitor` (P3) | Hooked (low-freq) | No (read-only) | Yes (TSC timing only) | Read-only timing | Yes |
| `runtime/mem/engine_malloc` (P2) | Unhooked until enabled | No (read-only observer) | Yes (TSC 1/1024 sampling) | Yes (`SetActive(false)`) | Yes |
| `render/d3d9_stats` (P4) | Unhooked until enabled | No (read-only + D3D9 queries) | Yes (render thread only) | Yes (`SetActive(false)`) | Yes (hooks live `IDirect3DDevice9` vtable) |
| `features/debug/perf_telemetry` | Off (Debug module) | No | Yes (render-thread UI + worker export) | Yes (module toggle) | Yes |
| `reflect.cpp` (`unordered_dense`) | Always on | No (MIRAGE-only cache) | Yes | N/A | Yes |
| `core/tasks.h` (`enkiTS`) | Active on workers | No (MIRAGE-only tasks) | Yes (isolated from game thread) | N/A | Yes |
