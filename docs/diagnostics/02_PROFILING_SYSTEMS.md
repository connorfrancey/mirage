# 02 Profiling systems

[README](README.md) · [01 Architecture](01_ARCHITECTURE.md) · **02 Profiling systems** · [03 ImGui interface](03_IMGUI_INTERFACE.md) · [04 Implementation and testing](04_IMPLEMENTATION_TESTING.md)

Each section names its collector (the `CollectorId` from [01 §4](01_ARCHITECTURE.md#4-collector-interfaces)), the data source, what is recorded, the cost, and the evidence status (**Verified**, **Reference**, **RE required**). The windows that show the data are in [03](03_IMGUI_INTERFACE.md).

## 1. CPU profiler

**Collector:** `Cpu` (event). **Status:** Verified (all sources are Mirage code).

Sources: `PROF_ZONE*` sites ([01 §5.2](01_ARCHITECTURE.md#52-where-zones-go)), the two mod gates, the scheduler, task workers, the event bus, and the mod API.

Recorded:

- Hierarchical zones per thread: begin and end ticks, depth, `ZoneId`, owner.
- Per-zone aggregates per frame, kept in all modes except Off: calls, inclusive time, exclusive time, max.
- Thread CPU time per frame from `QueryThreadCycleTime`, converted with the calibrated TSC frequency. It separates "running" from "preempted or waiting".

Aggregation (aggregator thread):

```cpp
struct ZoneStats
{
    ZoneId id;
    std::uint32_t calls;
    float inclusiveMs, exclusiveMs, maxMs;
};
// Exclusive = inclusive - sum(children inclusive), computed with a per-thread stack while replaying events.
```

Attribution rules:

- Time inside a mod gate is owned by the mod. This includes engine functions the mod calls. The UI can split "mod code" from "engine code called by mod" when script or engine zones are nested inside.
- Time in game-thread hooks that is not inside any Mirage zone is "Engine (unattributed)".
- Native mods' own detours bypass the gates (see `mod_profile.h`). They appear as engine time unless the mod uses `profile_begin`. The Mods window says so.

Relation to `mods::profile`: the existing per-second sums stay, because the Mod Manager and the budget warning use them. The Cpu collector reads the same gate timings and does not add a second clock read: the gate calls `prof::detail::Begin`/`End` using the ticks it already took.

## 2. Frame profiler

**Collector:** `Frame` (event and poll). **Status:** game boundary Verified; `Present` hook to add (D3D9 vtable index 17, standard d3d9.h order; check against the header when implementing).

Boundaries:

- **Game frame:** begin and end of the `Tick` hook.
- **Render frame:** from `Present` to the next `Present`. `EndScene` runs more than once per frame when the engine renders scene captures. `hooks.cpp` already detects the back-buffer `EndScene` for the menu, so reuse that test for a fallback boundary if `Present` cannot be hooked.
- **Present wait:** time inside the original `Present`. A large value means the GPU or vsync is the limit.

Per frame, a `FrameRecord` is written ([01 §3](01_ARCHITECTURE.md#3-data-model)). Flags:

| Flag | Set when |
| --- | --- |
| `Loading` | `game::IsLoading()` or inside `LevelLoad` |
| `Hitch` | frame > max(2 × rolling median, median + 16.7 ms) |
| `Stalled` | `hooks::StalledFrames()` advanced (TAS stall) |
| `TasPaused` | TAS session paused |
| `BlockingLoad` | `game::BlockingLoad()` was true during the frame |
| `Dropped` | the recorder lost events this frame |

Statistics over a window (used by the dashboard, self-tests, the API, and regressions):

```cpp
struct FrameStats
{
    std::uint32_t frames;             // Excludes Loading and Stalled unless asked
    float meanMs, medianMs, p90Ms, p95Ms, p99Ms, worstMs, stddevMs;
    float fpsMean, fps1PercentLow;    // 1% low = 1000 / mean of the worst 1% frames
    std::uint32_t hitches;
    float gameMedianMs, renderMedianMs, gpuMedianMs, presentWaitMedianMs;
};
FrameStats ComputeFrameStats(std::span<const FrameRecord> frames, StatsOptions options);  // Pure; unit tested
```

Percentiles use nth_element on a copy, which costs O(n) and runs on a worker for windows above 2000 frames. This is the milestone-31 "frame-time capture" system: self-tests call `prof::CaptureWindow(seconds)` and log `FrameStats` in a fixed line format that `tools/mirage_tools/gametest.py` parses ([04 §3.4](04_IMPLEMENTATION_TESTING.md#34-game-self-tests)).

The plan measures at "the 62 fps cap" ([plan](../plan/mirage-plan.md#performance-a-system-every-milestone)). The default hitch threshold is therefore at least 33 ms.

## 3. Memory profiler

**Collector:** `Memory` (poll). **Status:** Verified; the source is existing.

It does not duplicate `runtime/mem`. Per frame it copies:

- From `mem::Profiler().Latest()` (when it changes): committed, reserved, free, largest free block, pressure level.
- From heap counters (`runtime/mem/heap.h`): live bytes per tag, allocations and frees this frame, failures.
- From the sampler: the generation number, so a capture range can open the existing leak report (`Report(gen)`) for exactly that range.

Counters written: `mem.committed`, `mem.largest_free`, `mem.menu_heap`, `mem.allocs_per_frame`, `mem.tag.<name>` (up to 32), and `mem.lua.<mod>`.

Per-frame allocation count is the signal for "this frame allocated 5000 times" hitches. Mirage's operator new already counts, so reading it costs one atomic load per tag.

The game's own allocations (GMalloc) are not visible to Mirage's heap. Engine allocator statistics are **RE required** ([01 §10](01_ARCHITECTURE.md#10-unreal-engine-3-integration-architecture)). Until then, process commit is the only engine-side memory signal.

The existing Memory Profiler window stays. The new framework adds a docked memory timeline and links the two ([03 §6](03_IMGUI_INTERFACE.md#6-memory-profiler-window)).

## 4. GPU profiler

**Collector:** `Gpu` (render thread). **Status:** D3D9 timestamp queries are a documented API. Hardware support must be checked at run time.

Method:

1. At `Enable`, call `CreateQuery(D3DQUERYTYPE_TIMESTAMP, nullptr)`. If it returns `D3DERR_NOTAVAILABLE`, report `Unavailable`.
2. Keep a pool of 4 frames × 32 query sets: `TIMESTAMPDISJOINT`, `TIMESTAMPFREQ`, and begin and end `TIMESTAMP` pairs.
3. Issue `D3DISSUE_END` timestamps at: frame start (first `BeginScene` after `Present`), before and after Mirage's postfx, before and after the ImGui draw, and at `Present`.
4. Read results with `GetData(..., 0)` (no `D3DGETDATA_FLUSH`) three frames later. If a result is not ready, skip it, never wait.
5. Drop the frame if `disjoint` is true.

Resulting values: `gpuMs` (whole frame), `gpu.mirage_postfx`, `gpu.mirage_ui`, and "game GPU" = whole − Mirage.

Finer engine GPU passes (depth pre-pass, base pass, lighting, post) would need markers at engine render pass boundaries. That is **RE required**: the D3D9 render functions in `D3D9Drv` (reference: `FD3D9DynamicRHI`). An alternative with no RE is to place timestamps at `SetRenderTarget` changes. It gives per-render-target GPU time, and render targets map loosely to passes. That is phase P4b, optional.

Device loss: the query pool is `D3DPOOL_DEFAULT`-like. Release it in `hooks::OnBeforeReset` and re-create it at the next frame.

## 5. DirectX 9 diagnostics

**Collector:** `D3D9` (render thread). **Status:** API Verified. Hooking draw calls is new.

Hooks, vtable indices in d3d9.h order, installed only while the collector is on:

| Method | Index | Counted |
| --- | --- | --- |
| `DrawPrimitive` | 81 | draws, primitives |
| `DrawIndexedPrimitive` | 82 | draws, primitives |
| `DrawPrimitiveUP` / `DrawIndexedPrimitiveUP` | 83 / 84 | draws, primitives, UP draws (slow path) |
| `SetRenderTarget` | 37 | RT switches; also the pass boundary of §4 |
| `SetTexture` | 65 | texture binds |
| `SetVertexShader` / `SetPixelShader` | 92 / 107 | shader switches |
| `SetVertexShaderConstantF` / `SetPixelShaderConstantF` | 94 / 109 | constant uploads, float4 count |
| `Clear` | 43 | clears |
| `CreateTexture`, `CreateVertexBuffer`, `CreateIndexBuffer` | 23, 26, 27 | resource creation during gameplay (a hitch source) |

Verify every index against `d3d9.h` before hooking. `hooks.cpp` already uses 16 and 42 the same way.

The counters are thread-local plain integers on the render thread, with no atomics, and are folded into the `FrameRecord` at `Present`. The cost per hooked call is about 10 ns, so with 2000 draws it costs about 0.02 ms.

Also recorded:

- `GetAvailableTextureMem` once per second (managed pool estimate).
- Device caps and the present parameters at `Enable`, and after `Reset`: resolution, back-buffer format, multisampling, and presentation interval (vsync).
- Count of `Reset` calls and device-lost frames (`TestCooperativeLevel`).

D3D9 debug-runtime validation is out of scope: the retail game does not load it.

## 6. Unreal Engine 3 diagnostics

**Collector:** `Engine` (game thread). **Status:** per item, from [01 §10](01_ARCHITECTURE.md#10-unreal-engine-3-integration-architecture).

| Measurement | Source | Status |
| --- | --- | --- |
| Engine tick time | `Tick` hook | Verified |
| World time, time dilation, real vs game delta | `WorldInfo` via SDK | Verified (SDK fields) |
| Pause state | `WorldInfo.Pauser`, `TdPause` dilation (see [UE notes](../../.memory/unreal-engine.md)) | Verified |
| Level load duration and map name | `game::OnLevelLoad`, `game::MapName()` | Verified |
| Blocking-load hitches | `game::BlockingLoad()` | Verified |
| Synchronous object loads | `StaticLoadObject` detour | Verified symbol, hook new |
| Garbage collection runs and duration | `UObject::CollectGarbage` | Reference |
| Engine STATS groups | `stat` console commands | RE required ([01 §10](01_ARCHITECTURE.md#10-unreal-engine-3-integration-architecture)) |
| Kismet activity per tick | `kismet_trace::Get()` and its per-op entries | Verified |
| Event bus handler cost | `events::Bus::Snapshot()` | Verified |

GC detection without a hook: a large drop in `GObjects` count between two ticks is shown as a probable GC marker. The marker is labeled "inferred" until the hook exists.

## 7. UObject and Actor inspection

**Collector:** `Objects` (game thread, poll on an interval, default 1 s). **Status:** Verified (`GObjects`, `object_query`, `object_cache`, reflection).

Recorded:

- Object counts: total live entries in `GObjects`, by class (top 50) and by package, and the change since the last sample.
- Actor counts: by class, by level (persistent and streamed sublevels), and ticking vs dormant where the `bStatic` and `bTickIsDisabled`-style fields exist in the SDK.
- Per-actor tick cost: **RE required**. It needs a hook on `AActor::Tick` or `TickAllActors`, which is reachable from the `Tick` symbol (reference: `UWorld::Tick` → `TickActors`). Until then, script tick cost per class comes from the script profiler (§9).

The walk over `GObjects` (≈ 50k–100k entries) takes about 1–3 ms. It is therefore:

- off by default;
- spread over several ticks (a chunk of 8192 entries per tick), with the counts published when a full pass finishes;
- run only on the game thread, copying class name ids and counts into POD arrays.

The Actor and UObject windows ([03 §12](03_IMGUI_INTERFACE.md#12-unreal-engine-inspector-actor-inspector-uobject-inspector)) reuse the existing Object Inspector's model (`object_inspector_model.h`) for single-object detail. They do not reimplement property reads.

## 8. Physics diagnostics

**Collector:** `Physics` (game thread). **Status:** RE required for timing; Verified for counts that come from objects.

Mirror's Edge uses PhysX 2.x through UE3's `RB` layer (**Verified**: `runtime/world/physics.h` notes PhysX actors and `RB_BodySetup`).

Available without RE:

- Number of awake rigid bodies: walk `KActor` and `KActorSpawnable` actors and query their components (`RigidBodyIsAwake`) through script calls, on an interval.
- Trace (line check) count and time from Mirage's own `UWorld::SingleLineCheck` call sites. This counts only Mirage's traces.

Needs RE:

1. The physics step inside the world tick (reference: `UWorld::Tick` → `TickRBPhysics`, `FRBPhysScene`). Detour it for a zone.
2. Alternatively, the `NxScene` virtuals `simulate` and `fetchResults` from the scene pointer the engine keeps (reference `GWorld->RBPhysScene`). The PhysX 2.8 SDK headers define the vtable layout, but that layout must be checked against the shipped `PhysXCore.dll`.
3. Engine line-check totals: detour `UWorld::SingleLineCheck` (already a known symbol) with a counter. This is cheap and can be done in P5.

Item 3 is planned for P5. Items 1 and 2 are a separate RE task in P5 that can slip without blocking the phase.

## 9. UnrealScript diagnostics

**Collector:** `Script` (game thread). **Status:** Verified for script (non-native) functions via `ProcessInternal`. Native functions with an `iNative` index are not reachable this way, as `fhooks.h` documents.

Design: extend `fhooks`. Do not add a second detour.

- `fhooks` dispatch already hashes the frame's `UFunction` to look up hooks. When the script collector is on, the same hash indexes a fixed open-addressing table of 8192 `ScriptStats` slots: `{UFunction*, calls, inclusive ticks, max ticks}`.
- Each call costs two `clk::Now()` calls and a table update, about 30 ns. The collector is off by default and the UI warns about overhead ([01 §11](01_ARCHITECTURE.md#11-performance-and-reliability-requirements)).
- Capture mode can also emit timeline zones for script calls above a threshold (default 50 µs), so the timeline does not fill with tiny calls.
- Names resolve to "Package.Class.Function" on the game thread at snapshot time, using the existing name helpers.
- `ProcessEvent` calls (native to script) are counted separately, because they are the entry points from engine code.
- Table resets on level load, because `UFunction` pointers of level-script classes can be reused.

Exclusive time per function needs a call stack. `fhooks` runs before and after the original call, so a per-thread stack of 256 entries is enough. Recursion deeper than that is counted inclusively only.

Kismet: per-op activations come from `kismet_trace` and are shown with the script data.

## 10. Asset streaming diagnostics

**Collector:** `Streaming` (game thread). **Status:** mixed.

| Measurement | Source | Status |
| --- | --- | --- |
| Level load start, end, duration | `game::OnLevelLoad` | Verified |
| Blocking flushes | `game::BlockingLoad()` | Verified |
| Sync object loads (name, duration) | `StaticLoadObject` detour | Verified symbol |
| Streamed sublevel states (unloaded, loading, loaded, visible) | `WorldInfo.StreamingLevels` via SDK | Verified type, poll new |
| Async package loading time per frame | `ProcessAsyncLoading` | Reference |
| File opens (path, count) | `file_redirect` already hooks kernelbase `CreateFileW` (`runtime/content/file_redirect.cpp`) | Verified hook point; counting new. Share the hook, don't add a second one. |
| File reads (bytes, time) | `ReadFile` is not hooked today | New hook on kernelbase `ReadFile`, counting only handles opened through the `CreateFileW` hook |
| Texture streaming pool | UE3 texture streaming manager | RE required |

Each event is a marker on the timeline, with the package or level name. A "loading frames" view lists frames with the `Loading` or `BlockingLoad` flag together with the streaming events in them.

## 11. Thread profiler

**Collector:** `Threads` (poll, any thread). **Status:** Verified (Win32 and existing stats).

- Every thread that wrote an event: name, id, CPU time per frame (`QueryThreadCycleTime`), event count, and lost events.
- All process threads, once per second via `CreateToolhelp32Snapshot` on a worker: id, start module (`diag::DescribeAddress` on the start address), and CPU time (`GetThreadTimes`). This shows the game's worker threads (audio, streaming, PhysX) without hooks.
- Task workers: `tasks::Snapshot()` (busy, queued per priority, longest task).
- Liveness: `hang::GetStatus()` (seconds since the last game and render beat).

Thread names: Mirage threads use `PROF_THREAD`. Game threads are named by their start module plus offset, and an editable map in `profiler.toml` gives known offsets readable names.

## 12. Performance analysis

Analysis runs on a worker over a `FrameRange` and writes results into snapshots. It never runs on the game or render thread.

- **Frame breakdown:** per frame, a stacked split of game, render, GPU, present wait, and Mirage overhead.
- **Top N:** zones ranked by exclusive time per frame (median and p99) over the range, grouped by category or owner.
- **Owner budget:** per mod, median and p99 ms per frame against `mods::profile::kBudgetMs`.
- **Distribution:** a frame-time histogram with 0.5 ms buckets.
- **Correlation:** for each zone, the Pearson correlation of its per-frame time with frame time. A high coefficient on hitch frames points to the cause.

```cpp
struct AnalysisRequest { FrameRange range; std::uint32_t topN = 20; bool excludeLoading = true; };
struct AnalysisResult
{
    FrameStats stats;
    std::vector<ZoneRank> topExclusive;
    std::vector<OwnerCost> owners;
    std::array<std::uint32_t, 128> histogram;
    std::vector<Finding> findings;           // From §13 and §14
};
tasks::Task<AnalysisResult> Analyze(std::shared_ptr<const CaptureView> capture, AnalysisRequest request);
```

## 13. Bottleneck detection

Rules evaluated per analysis. Each produces a `Finding {severity, rule, text, evidence frames, zone or owner}`.

| Rule | Condition (median over range) | Message |
| --- | --- | --- |
| GPU bound | `presentWait` > 30% of frame, or `gpuMs` > max(gameMs, renderMs) | "GPU-bound: GPU X ms vs CPU Y ms" |
| Game-thread bound | gameMs > renderMs and gameMs > 80% of frame | name the top 3 game-thread zones |
| Render-thread bound | renderMs > gameMs and > 80% of frame | name the top render zones and draw count |
| Mirage overhead | mirageGame + mirageRender > 1 ms | name the top Mirage owners |
| Mod over budget | mod p50 > `kBudgetMs` | name the mod and its slowest callback |
| Draw-call heavy | draws > 3000 or UP draws > 200 | |
| Allocation churn | Mirage allocations > 2000 per frame | name the top tags |
| Script heavy | script inclusive > 4 ms | name the top functions |
| Address space | largest free block < 64 MB, or pressure ≥ High | link to memory |

Thresholds live in `profiler.toml` (§17) with these defaults.

## 14. Anomaly detection

Online, on the aggregator thread, per frame, cheap:

- Rolling median and MAD (median absolute deviation) over the last 240 frames, using a fixed two-heap structure. A frame is an anomaly when `(t − median) / (1.4826 × MAD) > 6` and `t − median > 8 ms`.
- For each anomaly frame, a worker later compares that frame's zone totals with the rolling median per zone and names the 3 zones with the largest excess. The result is a "Hitch report" shown in Warnings ([03 §17](03_IMGUI_INTERFACE.md#17-warnings)).
- Counter anomalies: a step change in `mem.committed` larger than 32 MB within 1 s, an object count jump larger than 20%, or a sudden draw-call doubling.
- Loading, stalled, and paused frames are excluded.

## 15. Performance regression analysis

Purpose: catch a change that makes a self-test slower.

1. **Baseline:** `uv run mirage game-test --profile-baseline` writes `tests/perf/baselines/<step>.json` per self-test step with a `FrameStats` window. The file includes the build id, feature flags, preset, map, and resolution, as [.memory/performance.md](../../.memory/performance.md) requires for every measurement.
2. **Run:** every `game-test` run with `--profile` writes the same JSON to its run directory.
3. **Compare:** `uv run mirage perf compare <baseline> <run>` (Python, `tools/mirage_tools/perf.py`):
   - Only compares records whose metadata match. A mismatch is reported, not compared.
   - A regression is median +5% and +0.3 ms, or p99 +10% and +1 ms. Both relative and absolute limits must be exceeded, so that noise on a 2 ms number does not fail the run.
   - Each statistic needs at least 600 frames. Fewer is reported as "insufficient data".
4. **In game:** Capture comparison ([03 §20](03_IMGUI_INTERFACE.md#20-capture-comparison)) uses the same comparison code, `prof::CompareStats`, which is a pure, unit-tested function. The Python version reads the JSON and duplicates the 30-line rule. A unit test on both sides keeps the two in sync on a shared fixture file.

## 16. Trace recording and serialization

### 16.1 Recording

- Start and stop from the UI, the console (`mirage.profile record 10`), a hotkey, or the API.
- Options: duration or frame count, collectors, mode (Summary or Capture), and a trigger ("start when a hitch above X ms happens, keep 2 s before it", which uses the ring).
- A worker drains event-store chunks into the file as they fill, so the ring never overwrites unwritten data. If the worker falls behind, the recording marks the gap.

### 16.2 File format `.mprof` (binary, version 1)

Little-endian. Chunked so that a truncated file (from a crash) is still readable up to the last complete chunk.

```text
Header (64 bytes)
  0x00  8  magic "MIRPROF\0"
  0x08  2  major = 1, 2 minor = 0
  0x0C  4  flags (bit0: zstd chunks)
  0x10  8  TSC frequency (Hz)
  0x18  8  start ticks
  0x20  8  start UTC (FILETIME)
  0x28  4  build id length, then the id string at the end of the header area
  ...   reserved, zero
Chunks, repeated:
  u32 type, u32 compressed size, u32 raw size, u32 crc32
  payload
Chunk types:
  1 Metadata   JSON: build id, git hash, feature flags, map, resolution, preset, mods with versions, collector status
  2 Strings    (StringId, utf-8) pairs appended since the last strings chunk
  3 Zones      ZoneDesc records registered since the last chunk
  4 Threads    (ThreadSlot, os id, name StringId)
  5 Events     raw Event[] for one thread slot (u8 slot prefix)
  6 Frames     FrameRecord[]
  7 Counters   (CounterId, ticks, double)[]
  8 Snapshots  JSON tables: object counts, memory snapshot summary, script stats
  9 End        totals and lost-event counts
```

Chunks are 256 KB raw, compressed with zstd level 3. A reader that does not know a chunk type skips it, so the minor version can grow without breaking readers.

### 16.3 Loading

The in-game Trace viewer ([03 §19](03_IMGUI_INTERFACE.md#19-trace-viewer)) and the comparison view load `.mprof` files on a worker into a `CaptureView`, the same read-only type the live capture produces. Every view works on both.

Read limits: reject chunk sizes above 64 MB, check the CRC, and reject string ids out of range. Files may come from other users, so the reader treats them as untrusted input.

## 17. CSV, JSON, and binary exporting

| Export | Contents | Writer | Use |
| --- | --- | --- | --- |
| `.mprof` | everything (§16) | recorder | reload in game, compare |
| `frames.csv` | one `FrameRecord` per row with header | worker | spreadsheets |
| `zones.csv` | per zone per frame: frame, thread, zone, owner, calls, incl, excl | worker | spreadsheets |
| `stats.json` | `FrameStats`, top zones, owners, findings, metadata | Glaze | self-tests, `perf compare`, CI |
| `trace.json` | Chrome Trace Event Format (`"ph":"X"` complete events, `"C"` counters, `"i"` instants) | worker, streaming writer | open in Perfetto UI or `chrome://tracing` |

Rules:

- Exports run on a worker from a `CaptureView`, never from the live ring.
- Output goes to `Binaries/mirage/profiles/<timestamp>_<map>/`. The UI shows the path and an "Open folder" button that calls the existing shell helper (`core/shell.h`).
- CSV uses `.` as the decimal separator and quotes names. Timestamps are microseconds since capture start, as `double`.
- The Chrome trace writer streams, because a 10 s capture can produce more than 1 M events. Capture-mode exports larger than 512 MB are refused with a message.
- Profiler settings live in `Binaries/mirage/profiler.toml`, parsed with toml11 like other Mirage config. It holds thresholds, budgets, default collectors, thread name map, and export folder.
