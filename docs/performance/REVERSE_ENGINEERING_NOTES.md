# MIRAGE Reverse Engineering Notes

Target binary: `MirrorsEdge.exe` (Steam build, 32-bit x86, PE timestamp `2009-01-08`, `GEngineVersion` 3716, `GBuiltFromChangeList` 208239, `GPackageFileVersion` 536, licensee 43).
Tooling: Ghidra 12.1.4 (`Mirrors Edge` project via `gq.py`) + REIA KB (`C:\ai\mirage-re\.reia\kb.sqlite`, 2,991 symbols).

---

## 1. Engine Memory Allocator (`GMalloc` / `FMallocThreadSafeProxy` / `FMallocWindows`)

| Item | VA (`MirrorsEdge.exe`) | Confidence | Evidence |
| --- | --- | --- | --- |
| `GMalloc` (`FMalloc*`) | `0x02018708` | **Confirmed** | Checked & lazily initialized in `0x0040b490` (`FMallocProxySimpleTag::Exec`) and `0x00404320` |
| `GCreateMalloc()` | `0x00404320` | **Confirmed** | Decompiled in Ghidra: allocates `0x202b0` bytes, calls `0x00408d50`, checks `vtable+0x18`, wraps in `0x24`-byte proxy |
| `FMallocThreadSafeProxy` vtable | `0x01a95bc4` | **Confirmed** | Assigned in `0x00404320`: `[0]=Exec(0x409fb0)`, `[1]=Malloc(0x409bb0)`, `[2]=Realloc(0x409c30)`, `[3]=Free(0x409cb0)`, `[6]=IsInternallyThreadSafe(0x408cc0)`, `[7]=DumpAllocs(0x409e30)`, `[10]=GetAllocationInfo(0x40a030)` |
| `FMallocThreadSafeProxy` layout (`0x24` B) | — | **Confirmed** | `+0x00`: vtable (`0x01a95bc4`), `+0x04`: `UsedMalloc` (`FMallocWindows*`), `+0x08`: `FCriticalSection` vtable (`0x01a95954`), `+0x0C`: `CRITICAL_SECTION` (spin count `4000`) |
| `FMallocWindows` ctor | `0x00408d50` | **Confirmed** | Decompiled in Ghidra: sets vtable `0x01a95a3c`, initializes 42 pool tables (`8, 12, 16, 32, 48` + 37 geometric pools up to `32,768` B) and `MemSizeToPoolTable[0x8001]` at `+0x288` |
| `FMallocWindows` vtable | `0x01a95a3c` | **Confirmed** | `[0]=Exec(0x40b490)`, `[1]=Malloc(0x40a0b0)`, `[2]=Realloc(0x408ff0)`, `[3]=Free(0x409110)`, `[7]=DumpAllocs(0x4091d0)`, `[10]=GetAllocationInfo(0x408d40)` |
| `FMallocWindows` internal counters | `+0x2028C..+0x202AC` | **Confirmed** | Zeroed in `0x00408d50` (`param_1[0x80a3..0x80ab]`), `dwPageSize` stored at `+0x202AC` (`param_1[0x80ab]`) |

### Key Performance Observation (Confirmed)
`FMallocThreadSafeProxy::Malloc` (`0x00409bb0`), `Realloc` (`0x00409c30`), and `Free` (`0x00409cb0`) ALL:
1. Acquire a **single global `CRITICAL_SECTION`** at `GMalloc + 0x0C` (spin count 4000) via `TryEnterCriticalSection` → `EnterCriticalSection`, serializing every engine allocation across the Game, Render, Audio, and Async Loading threads.
2. Set up and tear down an x86 SEH frame (`*FS:[0]`) on every single call.

## 2. Garbage Collection & D3D9 RHI Anchors (REIA KB + Ghidra)

| Item | VA (`MirrorsEdge.exe`) | Confidence | Evidence |
| --- | --- | --- | --- |
| `UObject::CollectGarbage` | `0x011317a0` | **Confirmed** | Decompiled in Ghidra (`__cdecl(EObjectFlags KeepFlags, UBOOL bPerformFullPurge)`); called from `0x008d6e00` with `(0x4000000, 1)`; sets `GIsGarbageCollecting` (`0x02020768`), calls `0x01130fc0` (`FRealtimeGC::PerformReachabilityAnalysis`), loops `GObjFirstGCIndex` (`0x0204a310`)..`GObjObjects.Num` (`0x0204a348`) checking `RF_Unreachable` (`obj+0x0C & 2`), sets `GObjPurgeIsRequired` (`0x0204a308`), calls `0x0112f9d0` |
| `UObject::IncrementalPurgeGarbage` | `0x0112f9d0` | **Confirmed** | Decompiled in Ghidra (`__cdecl(UBOOL bUseTimeLimit, FLOAT TimeLimit)`); checks `GObjPurgeIsRequired` (`0x0204a308`), walks `GObjCurrentPurgeObjectIndex` (`0x0204a30c`), calls `IsReadyForFinishDestroy` (`vtable+0x30`) and `ConditionalFinishDestroy` (`0x01102140`), checks QPC time limit every 10 objects |
| `FRealtimeGC::PerformReachabilityAnalysis` | `0x01130fc0` | **Confirmed** | Called directly inside `0x011317a0` on non-editor path (`GIsEditor == 0`) |
| `AWorldInfo::execForceGarbageCollection` | `0x00ae6940` | **Strong** | REIA `native-table` (0.95) |
| GC crash message string (`UnObjGC.cpp`) | `0x01ccefd8` | **Confirmed** | `"Crashed during garbage collection. Please undefine CATCH_GC_CRASHES in UnObjGC.cpp..."` |
| `FD3D9DynamicRHI` | `0x018b0ff0` | **Strong** | REIA `source-strings` (0.90, 4 literals) |
| `FD3D9DynamicRHI::UpdateD3DDeviceFromViewports` | `0x018aef20` | **Strong** | REIA `source-strings` (0.90, 3 literals) |
| `D3D9CompileShader` | `0x018b3120` | **Strong** | REIA `source-strings` (0.90, 7 literals) |
| `FD3D9DynamicRHI::BeginDrawingViewport` | `0x018b9b30` | **Tentative** | REIA `source-strings` (0.60, 1 literal) |
