# MIRAGE Memory Architecture & `GMalloc` Audit (P2)

Grounded in `MirrorsEdge.exe` (32-bit x86, UE3 build 3716) and MIRAGE's `loader/src/runtime/mem/*` + `loader/src/runtime/world/maps.cpp`.

## 1. Two Strictly Separate Allocation Domains

| Domain | Allocator | Ownership Rule | Current Visibility |
| --- | --- | --- | --- |
| **UE3 Engine** | `*GMalloc` (`FMalloc*`, resolved dynamically in `maps.cpp`) | All engine-owned `UObject`s, `TArray`s, `FString`s, cooked package buffers, render/physics/audio data | **Now observable** via opt-in read-only `mirage::mem::engine_malloc` (`runtime/mem/engine_malloc.{h,cpp}`) |
| **MIRAGE Runtime** | Static CRT heap (`operator new` / `delete` in `runtime/memory.cpp`) + `Arena` / `FixedPool` / `ObjectPool` (`runtime/mem/*`) | All MIRAGE caches, Lua/C# runtime structs, ImGui, profiler rings, mod-side data | Tracked by `runtime/mem/heap.cpp`, `sampler.cpp`, `manager.cpp`, `profiler.cpp` |

> **CRITICAL ABI RULE**: Never free engine-owned allocations through MIRAGE's CRT/MMM allocators, and never free MIRAGE-owned allocations through `GMalloc`. Every cross-boundary engine buffer (`maps.cpp`, `anim_clip.cpp`, `kismet.cpp`, `pieces.cpp`) allocates explicitly via `GMalloc`.

## 2. Verified `MirrorsEdge.exe` `FMalloc` Interface

- **Resolution** (`loader/src/runtime/world/maps.cpp:327-345`, **Confirmed**):
  Found inside `InitializeListElementProviders` via pattern `8B 0D ?? ?? ?? ?? 3B CB 8B F0 75` (`mov ecx, [GMalloc]; cmp ecx, ebx; mov esi, eax; jnz ...`), registered as symbol `"GMalloc"`.
- **Vtable Layout** (**Confirmed**, validated by live `maps.cpp`, `kismet.cpp`, `anim_clip.cpp`, `pieces.cpp`, `crashhandler/symbols.cpp`):
  - `vtable[0]` (`+0x00`): destructor
  - `vtable[1]` (`+0x04`): `void* __thiscall Malloc(DWORD Size, DWORD Alignment)`
  - `vtable[2]` (`+0x08`): `void* __thiscall Realloc(void* Original, DWORD Count, DWORD Alignment)`
  - `vtable[3]` (`+0x0C`): `void __thiscall Free(void* Original)`
- **Underlying implementation** (**Confirmed in Ghidra 12.1.4** — see [REVERSE_ENGINEERING_NOTES.md](REVERSE_ENGINEERING_NOTES.md)):
  `GCreateMalloc()` (`0x00404320`) instantiates `FMallocWindows` (`0x00408d50`, size `0x202b0`, vtable `0x01a95a3c`) — 42 binned pools (`8, 12, 16, 32, 48` + 37 geometric pools up to `32,768` B via an O(1) `MemSizeToPoolTable[0x8001]` at `+0x288`, plus `OsTable` direct `VirtualAlloc` above 32 KB) — and wraps it in `FMallocThreadSafeProxy` (`0x24` B, vtable `0x01a95bc4`), which serializes **every** `Malloc`, `Realloc`, and `Free` across all engine threads behind a single global `CRITICAL_SECTION` (`GMalloc + 0x0C`, spin count `4000`) with an x86 SEH frame on every call.

## 3. Audit Findings in MIRAGE's Existing Memory Manager (`runtime/mem/*`)

MIRAGE already has a mature MMM foundation (`heap.h`, `sampler.h`, `arena.h`, `pool.h`, `process.h`, `analysis.h`, `manager.h`, `profiler.h`). The audit identified two concrete improvements:

1. **QPC Virtualization Hazard in `heap.cpp::NowNs()`** (**Confirmed**):
   - `loader/src/runtime/mem/heap.cpp:176-189` used `QueryPerformanceCounter` to time sampled `operator new`/`delete` calls. During TAS playback on the game thread, QPC is virtualized, causing distorted or 0 ns timings.
   - **Fix**: Prefer `clk::Now()` (unhooked TSC) once calibrated, falling back to QPC only during early static initialization before `clk::Init()`.
2. **Engine Allocator Blind Spot** (**Confirmed**):
   - `runtime/mem/manager.cpp` monitors OS virtual address space and MIRAGE's own `operator new`, but cannot attribute VA churn or fragmentation spikes to UE3's `GMalloc` size classes or large engine allocations.
   - **Fix**: Added opt-in, read-only `mirage::mem::engine_malloc` (`runtime/mem/engine_malloc.{h,cpp}`) that observes `GMalloc->Malloc/Realloc/Free` via `hooking::Install` only when explicitly enabled, with zero allocator replacement and a single relaxed atomic check when idle.
3. **Follow-up Candidate (Needs Benchmark First)**:
   - `loader/src/runtime/memory.cpp:30,43` calls `_msize(p)` on every `operator new` and `operator delete` (including sized `operator delete(void*, std::size_t)`). Measuring `_msize` contention under `mirage_bench` is recommended before changing `memory.cpp` accounting semantics.

## 4. 32-Bit x86 Address-Space Budget Policy

On 32-bit Windows (`MirrorsEdge.exe`, 2 GB default / 4 GB LAA), **largest contiguous free VA block** fails before total free RAM. All MIRAGE-owned profiling and memory-tracking structures remain fixed-cap and bounded:
- `sampler.cpp`: ~3 MB fixed `VirtualAlloc` table.
- `core/profiler/recorder.cpp`: ~96 KB per active thread ring + ~16 KB frame windows.
- `engine_malloc.cpp`: zero heap allocations (static atomic counters + 32-entry large-alloc ring).
