# 01 Architecture

[README](README.md) · **01 Architecture** · [02 Profiling systems](02_PROFILING_SYSTEMS.md) · [03 ImGui interface](03_IMGUI_INTERFACE.md) · [04 Implementation and testing](04_IMPLEMENTATION_TESTING.md)

## 1. Objectives

### 1.1 Goals

| # | Goal | Measure |
| --- | --- | --- |
| G1 | Attribute every millisecond of a frame to the game thread, render thread, GPU, or waiting | A frame's attributed time is within 0.5 ms of its wall time, or the gap is shown as "unattributed" |
| G2 | Attribute Mirage's own cost to mods, modules, hooks, and tasks | Each zone carries an owner: Mirage, a module, or a mod id |
| G3 | Low overhead | Budgets in [§11](#11-performance-and-reliability-requirements) |
| G4 | Record, save, reload, and compare traces | The `.mprof` format in [02 §16](02_PROFILING_SYSTEMS.md#16-trace-recording-and-serialization) |
| G5 | Detect regressions automatically | Self-tests write frame statistics, and [02 §15](02_PROFILING_SYSTEMS.md#15-performance-regression-analysis) compares them with a baseline |
| G6 | Mods can measure themselves | Append-only C API, plus Lua and C# ([§9](#9-public-modding-api)) |

Out of scope: profiling a remote machine, kernel or ETW tracing (requires admin), replacing Tracy for deep sampling sessions, and instruction-level sampling of `MirrorsEdge.exe`.

### 1.2 What already exists

The framework is built on these sources. Each is **Verified** in the source as of 2026-11-26.

| Existing piece | Location | Role in the framework |
| --- | --- | --- |
| `PROF_ZONE`, `PROF_FRAME`, `PROF_PLOT`, `PROF_THREAD` macros, Tracy behind `MIRAGE_TRACY` | `loader/src/core/profile.h`, `cmake/Libraries.cmake` | Becomes the single front end, gaining a second sink ([§5](#5-instrumentation)) |
| `clk::Now()`: TSC, unhooked, about 5 ns | `loader/src/core/clock.h` | The only timestamp source |
| Scheduler: per-entry `avgUs/maxUs/lastUs`, render cost, 240-tick history | `loader/src/core/scheduler.h` | Module tick and render zones and a Scheduler collector |
| Per-mod profiler: 2 ms per tick budget, per-callback totals | `loader/src/runtime/mods/mod_profile.h` | Mod attribution, extended to emit zones |
| Memory monitor and profiler, heap tags, sampling allocator | `loader/src/runtime/mem/` | Memory collector ([02 §3](02_PROFILING_SYSTEMS.md#3-memory-profiler)) |
| Hang detector (`BeatGame`, `BeatRender`, stack sample) | `loader/src/runtime/hang.h` | Stall markers and thread liveness |
| Crash reporter and crash logger | `loader/src/runtime/crash_reporter.h`, `loader/src/diag.h` | Flight recorder flush on crash ([§7.3](#73-crash-and-hang-flight-recorder)) |
| `events::Bus::Snapshot()` per-channel handler milliseconds | `loader/src/core/events.h` | Event collector |
| `tasks::Snapshot()` worker statistics | `loader/src/core/tasks.h` | Thread collector |
| Kismet trace: per-op activations per tick | `loader/src/runtime/kismet/kismet_trace.h` | Kismet rows in the UE3 collector |
| Script hooks through the `ProcessInternal` detour | `loader/src/runtime/engine/fhooks.h` | UnrealScript profiler ([02 §9](02_PROFILING_SYSTEMS.md#9-unrealscript-diagnostics)) |
| `game::OnTick`, `OnLevelLoad`, `OnScriptEvent` (ProcessEvent), `BlockingLoad`, `ConsoleCommand` | `loader/src/game/game.h` | Game-thread anchors |
| D3D9 hooks: `EndScene` (vtable 42), `Reset` (16), `StretchRect` (34); `hooks.cpp` also defines `kSetVertexShaderConstantF = 94` | `loader/src/hooks.cpp` | Render-thread frame boundary and device access. Check what already hooks index 94 before the D3D9 collector hooks it ([02 §5](02_PROFILING_SYSTEMS.md#5-directx-9-diagnostics)). |
| `symbols.toml`: `Tick`, `ProcessEvent`, `LevelLoad`, `StaticLoadObject`, `GPackageFileCache`, `UWorld::SingleLineCheck`, `FrameTimingAnchor` | `loader/src/runtime/engine/symbols.toml` | Engine hook points |
| ImGui `v1.92.9b-docking` with `DockingEnable`, layout in `Mirage.ini`, no multi-viewport | `cmake/Versions.cmake`, `hooks.cpp` `InitImGui` | UI host ([03](03_IMGUI_INTERFACE.md)) |
| `imgui_flame_graph` linked into Mirage with `MIRAGE_PROFILING` | `cmake/dependencies/ImGui.cmake` | Flame graph widget |
| GoogleTest (`MIRAGE_BUILD_TESTS`), Google Benchmark (`MIRAGE_BUILD_BENCHMARKS`, `bench/`) | `tests/`, `bench/` | Test and overhead harness ([04](04_IMPLEMENTATION_TESTING.md)) |
| Game self-test steps (`FeatureList()`) | `loader/src/selftest.cpp` | In-game acceptance |

Missing today: a frame-time distribution, a `Present` hook, GPU timing, D3D9 call counts, an in-game timeline, trace files, export, and any profiling entry in `MirageApi`.

### 1.3 Build inconsistencies to resolve first

**Resolved 2026-11-26** ([decision 0009](../../.memory/decisions/0009-diagnostics-framework-build.md)): Tracy is set up only in `Diagnostics.cmake` (`MIRAGE_TRACY`, `v0.14.1`), `imgui_flame_graph` links only with `MIRAGE_PROFILING`, and `MIRAGE_PROFILING=0/1` reaches the code. hwinfo was added there as well, for hardware details. The original findings follow.

These were found while writing this spec. [04 P0](04_IMPLEMENTATION_TESTING.md#p0-repository-investigation-and-architecture-validation) resolves them before any feature code is written.

1. `cmake/dependencies/Diagnostics.cmake` declares Tracy `v0.15.0` behind `MIRAGE_WITH_TRACY`, but no file includes it. The live path is `cmake/Libraries.cmake` with `MIRAGE_TRACY` and `TRACY_VERSION v0.14.1`. Keep one path. The recommendation is the live one: move its block into `Diagnostics.cmake`, include that file, and delete the duplicate option.
2. `MIRAGE_PROFILING` (on by default) gates fetching `imgui_flame_graph` in `cmake/dependencies/ImGui.cmake:139`. `Libraries.cmake` links that library without the gate, so a build with the option off probably fails at configure time. Link it conditionally, and use `MIRAGE_PROFILING` as the master switch for this whole framework.
3. ImPlot `v1.1` is pinned but never fetched. See [§2.3](#23-dependency-decisions).

## 2. System architecture

```mermaid
flowchart TB
  subgraph Sources
    Z[PROF_* zones in Mirage code]
    H[Engine hooks: Tick, ProcessInternal, LevelLoad]
    D[D3D9 hooks: EndScene, Present, draw calls]
    X[Existing stats: sched, mods::profile, mem, tasks, events, hang]
    M[Mod API: profile_begin/end]
  end
  subgraph Core["core/profiler (no ImGui, no UE, no D3D)"]
    TB[Per-thread event buffers]
    AG[Aggregator thread]
    FS[Frame store and counters]
    RG[Registry: zones, counters, collectors]
  end
  subgraph Out
    SN[Immutable snapshots]
    TR[Trace writer .mprof]
    EX[CSV / JSON exporters]
    AN[Analysis passes]
    TY[Tracy sink]
  end
  Z --> TB
  M --> TB
  H --> C1[Collectors in runtime/diagnostics] --> TB
  D --> C2[Render collectors in render/diagnostics] --> TB
  X --> C3[Polling collectors] --> FS
  TB --> AG --> FS
  FS --> SN --> UI[features/debug/profiler ImGui windows]
  FS --> TR
  FS --> AN --> SN
  TR --> EX
  Z -. MIRAGE_TRACY .-> TY
```

### 2.1 Layers and directories

| Layer | Directory | May depend on | Must not depend on |
| --- | --- | --- | --- |
| Core recorder | `loader/src/core/profiler/` | std, Win32, `core/clock.h`, `core/tasks.h` | ImGui, D3D9, `game/`, `runtime/`, SDK |
| Engine collectors | `loader/src/runtime/diagnostics/` | core recorder, `game/`, `runtime/fhooks`, `runtime/mem`, symbols | ImGui |
| Render collectors | `loader/src/render/diagnostics/` | core recorder, D3D9, `hooks.h` | ImGui (except the GPU overlay draw that lives in the UI layer) |
| Analysis and I/O | `loader/src/core/profiler/analysis/`, `core/profiler/io/` | core recorder, Glaze (JSON), zstd | ImGui, UE |
| UI | `loader/src/features/debug/profiler/` | everything above, ImGui, `imgui_flame_graph` | writing engine state directly |
| Public API bridge | `loader/src/runtime/mods/mod_profile.cpp` (extended), `lua/`, `managed/` | core recorder | — |

The core and analysis layers build into the unit-test executable without the game, the same way `mod_profile` is tested in `tests/test_mod_profile.cpp`. Each UI window is a `Module` registered with `MEM_MODULE` and wired in `cmake/Features.cmake` as `mirage_feature(<name> debug GAME STAGE <n> FILES ...)`, following `memory_profiler`.

### 2.2 Core profiler manager

`prof::Manager` is a process singleton owned by `dllmain`'s startup and shutdown sequence. It is started after `clk::Init()` and `tasks::Start()`, and stopped before `tasks::Stop()` and before mods unload.

```cpp
// loader/src/core/profiler/manager.h
namespace prof
{
    enum class Mode : std::uint8_t
    {
        Off,        // Zones cost one atomic load. Collectors have no hooks installed.
        Summary,    // Zones aggregate into per-frame statistics only. No event stream. The default in developer mode.
        Capture,    // The full event stream goes into the ring. Timeline and flame graph available.
    };

    struct Config
    {
        Mode mode = Mode::Off;
        std::uint32_t ringBytes = 8u << 20;      // Event ring, all threads (bounded; see §7)
        std::uint32_t frameHistory = 1800;        // Frames kept in the frame store (30 s at 60 fps)
        std::uint32_t maxThreads = 32;
        bool flightRecorder = true;               // Keep the last N frames for crash and hang dumps
        std::uint32_t enabledCollectors = ~0u;    // Bitmask of CollectorId
    };

    class Manager
    {
    public:
        static Manager& Get();

        void Start(const Config& config);   // Reserves memory, starts the aggregator thread
        void Stop();                        // Joins, then releases everything
        void SetMode(Mode mode);            // Any thread. Takes effect at the next frame boundary.
        Mode CurrentMode() const;

        // Frame boundaries. Called by the frame collector only (02 §2).
        void BeginFrame(FrameKind kind, clk::Ticks now);
        void EndFrame(FrameKind kind, clk::Ticks now);

        // Collectors
        void Register(Collector& collector);
        void Unregister(Collector& collector);

        // Read side (any thread). Snapshots are immutable and shared.
        std::shared_ptr<const FrameWindow> Frames(std::uint32_t count) const;
        std::shared_ptr<const CounterTable> Counters() const;
        std::shared_ptr<const ZoneTree> Zones(FrameRange range) const;   // Capture mode only

        // Recording to disk (02 §16)
        RecordingId StartRecording(const RecordingOptions& options);
        void StopRecording(RecordingId id);
        RecordingStatus Recording() const;
    };
}
```

Rules:

- `SetMode` only stores the requested mode. The game-thread frame boundary applies it, so a frame is never half captured.
- Switching to `Off` keeps the frame store until `Stop`, so the UI can still show the last capture.
- Lifetime follows the `prof::Start()` and `prof::Stop()` rule in `profile.h`: never inside `DllMain`, because of the loader lock.

### 2.3 Dependency decisions

| Need | Decision | Reason |
| --- | --- | --- |
| Flame graph | `imgui_flame_graph`, already linked | Simple flat-array API. Wrap it so it can be replaced. |
| Memory hex view | Not needed by P1–P8. `imgui_club` (memory editor) was removed as unused on 2026-11-26; re-add it if a window needs a hex view. | — |
| Line and area plots | Start with `ImGui::PlotLines` plus custom `ImDrawList` code, as `memory_profiler.cpp` does. Add ImPlot (`v1.1`, already pinned) only if P3 shows plots need zoom, pan, or multiple series in more than two windows. | ImPlot adds about 300 KB of code and its own context. Measure before adding. |
| JSON export | Glaze, already linked | It is the project's JSON library in the active refactor |
| Compression | zstd, already linked for log archives | Trace chunks |
| External deep profiling | Tracy (`MIRAGE_TRACY`) | Kept as an optional second sink. It is not required. |

No new dependency is required for P1–P8.

## 3. Data model

All records use fixed-size types. Strings are interned once into a `StringId` (32-bit), so the hot path never stores a pointer that could dangle after a mod unloads.

```cpp
namespace prof
{
    using StringId = std::uint32_t;   // Index into the interned string table. 0 = none.
    using ZoneId   = std::uint32_t;   // Static zone descriptor: name, file, line, category, owner
    using ThreadSlot = std::uint8_t;  // 0..maxThreads-1, assigned on the thread's first event

    enum class Category : std::uint8_t
    {
        Mirage, Module, Mod, Script, Engine, Render, Gpu, Physics, Streaming, Memory, Io, Wait, User
    };

    struct ZoneDesc            // Immutable after registration
    {
        StringId name;
        StringId file;
        std::uint32_t line;
        Category category;
        StringId owner;        // Mod id or module name; 0 = Mirage
        std::uint32_t color;   // 0 = derived from the category (03 §2.3)
    };

    // 16 bytes, the unit written into a thread buffer
    struct Event
    {
        std::uint64_t ticks;   // clk::Now()
        std::uint32_t payload; // ZoneId, CounterId, or the second half of a marker
        std::uint8_t  type;    // EventType
        std::uint8_t  depth;   // Nesting depth on this thread (debug check only)
        std::uint16_t extra;   // Type-specific value: a dynamic name StringId's low bits, a GPU query slot, ...
    };

    enum class EventType : std::uint8_t
    {
        ZoneBegin, ZoneEnd, DynamicName, Counter, Marker, FrameBegin, FrameEnd, GpuBegin, GpuEnd, ThreadName, Lost
    };

    struct FrameRecord     // One row of the frame store
    {
        std::uint64_t index;
        clk::Ticks begin, end;            // Present to Present on the render thread
        float gameMs, renderMs, gpuMs;    // gpuMs < 0 when unknown
        float presentWaitMs;              // Time blocked in Present (vsync or GPU queue)
        float mirageGameMs, mirageRenderMs;
        std::uint32_t drawCalls, primitives, stateChanges;
        std::uint32_t flags;              // FrameFlags: Loading, Hitch, Stalled, TasPaused, BlockingLoad, Dropped (02 §2)
        std::uint64_t firstEvent;         // Index into the ring, for Capture-mode drill-down
    };
}
```

`FrameRecord` is the summary row that every mode records. It is the basis of the dashboard, the statistics, and the regression baseline.

## 4. Collector interfaces

A collector adapts one data source to the recorder. There are two kinds.

```cpp
namespace prof
{
    enum class CollectorId : std::uint8_t
    {
        Cpu, Frame, Memory, Gpu, D3D9, Engine, Objects, Physics, Script, Streaming, Threads, Scheduler, Mods, Events, Count
    };

    enum class ThreadAffinity : std::uint8_t { Game, Render, Worker, Any };

    class Collector
    {
    public:
        virtual ~Collector() = default;
        virtual CollectorId Id() const = 0;
        virtual const char* Name() const = 0;
        virtual ThreadAffinity Affinity() const = 0;

        // Called on the affinity thread. Install hooks and allocate here, never in the constructor.
        virtual bool Enable(Mode mode) = 0;
        virtual void Disable() = 0;           // Undo every hook. Also runs on unload.

        // Polling collectors: once per frame on their affinity thread, after EndFrame. Keep this under 20 µs.
        virtual void Poll(FrameContext& frame) {}

        // Optional: values copied into the frame snapshot (counters, tables).
        virtual void Snapshot(SnapshotBuilder& out) const {}

        // RE status shown in the UI and in exports (Verified / Reference / RE required)
        virtual Support SupportLevel() const = 0;
    };
}
```

- **Event collectors** write events from hooks into the thread buffer: CPU zones, script calls, draw calls, GPU queries.
- **Polling collectors** read an existing statistics source once per frame and write counters: scheduler, mods, memory, tasks, events.

A collector whose hook could not be installed reports `Support::Unavailable` with a reason, and the recorder keeps running. A failed collector never disables the others. This follows the MirageHook and `symbols::Resolve` failure handling already used in `game::Init`.

## 5. Instrumentation

### 5.1 Macro front end

`core/profile.h` keeps its names and gains the in-game sink. The macros expand to a call into `prof::detail` that checks the mode first:

```cpp
// core/profile.h (extended)
#define PROF_ZONE(name)                                                                       \
    static constexpr ::prof::StaticZone MIRAGE_PROF_CAT(mirage_zd_, __LINE__){name, __FILE__, __LINE__, \
                                                                              ::prof::Category::Mirage}; \
    ::prof::ScopedZone MIRAGE_PROF_VAR{MIRAGE_PROF_CAT(mirage_zd_, __LINE__)};                \
    MIRAGE_PROF_TRACY_ZONE(name)   /* Empty unless MIRAGE_TRACY */

#define PROF_ZONE_CAT(name, category)   /* Same, with an explicit Category */
#define PROF_ZONE_NAMED(str, len)       /* Runtime name: interned on first use per call site + string */
#define PROF_COUNTER(name, value)       /* Replaces PROF_PLOT; PROF_PLOT stays as an alias */
#define PROF_MARKER(name)               /* Instant event: "Level loaded", "GC" */
#define PROF_FRAME()                    /* Unchanged meaning; now also feeds the frame collector */
#define PROF_THREAD(name)               /* Unchanged */
```

```cpp
namespace prof
{
    struct StaticZone { const char* name; const char* file; std::uint32_t line; Category category; };

    class ScopedZone
    {
    public:
        explicit ScopedZone(const StaticZone& zone) noexcept
        {
            if (!detail::g_active.load(std::memory_order_relaxed)) return;   // The whole Off-mode cost
            id_ = detail::Intern(zone);          // Cached in a per-site static after the first call
            detail::Begin(id_);
        }
        ~ScopedZone() { if (id_) detail::End(id_); }
    private:
        ZoneId id_ = 0;
    };
}
```

Example: instrumenting a module tick, which the scheduler already times.

```cpp
// core/scheduler.cpp, inside the run loop
{
    PROF_ZONE_NAMED(entry.name.data(), entry.name.size());   // Already present for Tracy
    const clk::Ticks t0 = clk::Now();
    module->OnTick();
    entry.Record(clk::Now() - t0);
}
```

The scheduler's own timing stays as it is: it feeds adaptive scheduling, which must work with profiling off. The zone only adds timeline data.

### 5.2 Where zones go

| Site | Zone | Category |
| --- | --- | --- |
| `game` Tick hook, around the original call | `Engine Tick` | Engine |
| `modules::Tick` / `sched::Tick` per entry | module or task name | Module |
| `mods::detail::Enter` and `ModModule::Call` (the two gates `mod_profile` already uses) | `<mod>: <callback>` | Mod |
| `HookedEndScene` pieces: device callbacks, postfx, ImGui new frame, menu, render | fixed names | Render |
| `fhooks` dispatch | per-function zone, only while the script collector is in Capture mode | Script |
| `tasks` worker body | task name | Mirage |
| `events::Bus` publish | channel name | Mirage |

### 5.3 Hot-path rules

- No allocation, lock, or logging inside `Begin` or `End`. A thread's first event allocates its buffer outside any engine lock: buffers are pre-reserved in `Start`, and the first event only claims a slot.
- No exceptions may cross a hook boundary. Recorder functions are `noexcept`.
- A full thread buffer drops the event and increments `lost`. It never blocks.
- Unbalanced zones (an engine `longjmp`, or a SEH unwind out of a guarded mod call) are closed by the aggregator at the frame end and flagged.

## 6. Threading model

| Thread | Produces | Consumes | Notes |
| --- | --- | --- | --- |
| Game thread (engine `Tick`) | Engine, module, mod, script, physics, and streaming zones. Game frame begin and end. | — | Frame boundary from the `Tick` hook. UE object reads happen only here. |
| Render thread (`EndScene` and `Present`) | Render zones, D3D9 counters, GPU query issue and readback, render frame begin and end | Snapshots for the UI | ImGui runs here. GPU queries are issued and read here only. |
| Workers (`tasks`) | Task zones | Analysis jobs, export jobs, indexing | Below-normal priority |
| Memory monitor thread | Memory samples | — | Existing; publishes `MemoryProfileSnapshot` |
| Hang watchdog | Stall markers | Flight recorder dump | Existing |
| Aggregator (new, one thread) | — | All thread buffers | Below normal, wakes every 4 ms or on a frame end |

### 6.1 Buffers

Each producing thread owns a single-producer, single-consumer ring of `Event`s (64 KB by default, 4096 events). The aggregator is the only consumer. This needs one atomic store per event (the write index, release order). A fixed POD ring is simpler than a general queue library and allocation-free, so the recorder uses its own ring of about 60 lines and keeps its unit tests.

The aggregator moves events into the global chunked event store (the `ringBytes` budget). It builds `FrameRecord`s, closes stale zones, and publishes snapshots by swapping a `std::shared_ptr<const T>`. It uses the same `std::atomic<std::shared_ptr>` pattern as `mem::MemoryProfiler::latest_`.

### 6.2 Frame correlation

Mirage's architecture notes treat the game thread and the D3D9 render thread as separate threads, and `hooks::RenderThreadId()` and `game::GameThreadId()` exist to tell them apart. That they differ in this build is **assumed**, not yet confirmed from logs; [04 P0](04_IMPLEMENTATION_TESTING.md#p0-repository-investigation-and-architecture-validation) step 3 checks it. If they are separate, the render thread can be up to one frame behind. Correlation uses:

1. the game frame index, stored in an atomic when the game `Tick` begins;
2. on the render thread, the frame index read at `Present`. A render frame belongs to the most recent game frame whose `Tick` ended before the render frame began.

If the engine's render-command fence can be found, it gives exact pairing (**RE required**: `FRenderCommandFence` / `FlushRenderingCommands` in the 3717 reference). Until then, pairing is the heuristic above, and the UI labels it as approximate.

### 6.3 Thread rules restated for this framework

- Never touch a `UObject` from the aggregator, a worker, or the render thread. Object collectors copy what they need into POD records on the game thread.
- Never call D3D9 off the render thread. GPU query objects are created, issued, and read there.
- ImGui windows read snapshots only. A UI action that needs engine state (for example, "select this actor") is sent with `game::RunOnGameThread`.

## 7. Data ownership and lifecycle

### 7.1 Ownership

| Data | Owner | Lifetime |
| --- | --- | --- |
| Thread buffers | Recorder (pre-reserved block) | `Start` to `Stop` |
| String table | Recorder, append-only arena with 1 MB reserved | `Start` to `Stop`. A mod's strings stay after it unloads, so old traces still resolve. |
| Event store | Recorder, chunk list within `ringBytes` | Overwrites the oldest data. Recording copies chunks out before they are overwritten. |
| Frame store | Recorder, fixed array of `frameHistory` | Ring |
| Snapshots | `shared_ptr` held by readers | Until the last reader drops it |
| Collector state | Each collector | `Enable` to `Disable` |
| Recording files | User, under `Binaries/mirage/profiles/` | Persistent; rotated by count (default 20) |

### 7.2 Memory budget

The default total is 16 MB of reserved address space: 8 MB events, 2 MB thread buffers, 1 MB strings, about 1 MB frames, and the rest for snapshots and GPU query pools. The total registers as heap tag `"Profiler"` (`mem::RegisterTag`), so the memory profiler shows it. Under `MemoryPressure` level High, the recorder drops to Summary mode and releases the event store. At Critical it stops. This follows [memory management](../../.memory/memory-management.md).

### 7.3 Crash and hang flight recorder

With `flightRecorder` on, the last 300 frame records, and the last 2 s of events in Capture mode, are written next to the crash report. The write happens from the crash reporter's existing out-of-process path (`mirage_crashdump`). The in-process handler only marks the memory range, because after a fault the heap may be locked. The hang detector does the same when it publishes `events::HangDetected`.

### 7.4 Mod unload and level change

- Mod unload: the owner's zones stay in history. New events from that owner are refused after `mods::profile::Forget`. Hooks the mod installed are already removed by the mod lifecycle.
- Level load: a `Marker("Level load: <map>")` is written, and the frame is flagged `Loading`. Statistics windows exclude loading frames by default. The object collector drops its cached handles. This uses `game::OnLevelLoad`.
- TAS state restore: `game::OnStateRestored` drops object handles and adds a marker.

## 8. Platform abstraction

The recorder needs only these platform services. They live in `core/profiler/platform.h`, so tests can replace them.

| Service | Win32 implementation | Test double |
| --- | --- | --- |
| Timestamp | `clk::Now()`, `clk::Seconds()` | Manual clock |
| Thread id and name | `GetCurrentThreadId`, `SetThreadDescription` when present (Windows 10 1607+; look it up at run time and fall back to Mirage's own names) | Fake ids |
| Memory reserve and commit | `VirtualAlloc` with `MEM_RESERVE`, then commit in 64 KB steps | `std::vector` |
| CPU time per thread | `QueryThreadCycleTime` (not virtualized by the TAS) | Fixed values |
| Process counters | Existing `mem::process` sampler | Fake samples |
| File writes | `CreateFileW`, sequential, from a worker | In-memory sink |

x86 notes:

- 64-bit atomics on x86 compile to `lock cmpxchg8b`. Store ring indices as 32-bit values. Write 64-bit timestamps only from their owning thread, and read them after the index acquire.
- Alignment: `Event` is 16 bytes and naturally aligned. Use `alignas(64)` on per-thread write indices to avoid false sharing.
- Calling conventions: hooks of engine functions use `__thiscall` or `__fastcall` trampolines through MirageHook. Recorder entry points are plain `__cdecl` C++.
- The DLL builds with a static CRT (`cmake/project/Platform.cmake`). Do not share `std::` objects across the ABI boundary.

## 9. Public modding API

Append these entries to the end of `MirageApi` in one change, with the Lua and C# bindings and an `MIRAGE_API_HAS` example. Structs carry a `size` field, like `MirageMemoryStats`.

```c
/* ---- Profiling (diagnostics framework) ------------------------------------------------------------------------- */
/* A zone of this mod's own code, shown in the profiler under the mod's id. `name` is copied on first use per pointer.
 * Begin and end must pair on the same thread. While the profiler is off this costs one load. Any thread. */
uint32_t(MIRAGE_CALL* profile_zone_id)(MirageMod* mod, const char* name);    /* A reusable id for `name` */
void(MIRAGE_CALL* profile_begin)(MirageMod* mod, uint32_t zone_id);
void(MIRAGE_CALL* profile_end)(MirageMod* mod, uint32_t zone_id);
/* A value over time ("enemies alive"). Any thread. */
void(MIRAGE_CALL* profile_counter)(MirageMod* mod, const char* name, double value);
/* An instant event on the timeline ("wave started"). Any thread. */
void(MIRAGE_CALL* profile_marker)(MirageMod* mod, const char* text);
/* Frame statistics over the last `frames` frames (up to the history kept). 1, or 0 when the profiler isn't running. */
int32_t(MIRAGE_CALL* profile_frame_stats)(MirageMod* mod, uint32_t frames, MirageFrameStats* out);
```

```c
typedef struct MirageFrameStats {
    uint32_t size;               /* sizeof(MirageFrameStats): set it before the call */
    uint32_t frames;             /* Frames the numbers cover (loading frames excluded) */
    float median_ms, p95_ms, p99_ms, worst_ms;
    float game_ms, render_ms, gpu_ms;   /* Medians; gpu_ms < 0 when unknown */
    float mod_ms;                /* This mod's median cost per frame */
} MirageFrameStats;
```

C++ wrapper for native mods, header only, in `loader/include/mirage/profile.hpp`:

```cpp
namespace mirage
{
    class Zone
    {
    public:
        Zone(const MirageApi* api, MirageMod* mod, std::uint32_t id) : api_(api), mod_(mod), id_(id)
        { api_->profile_begin(mod_, id_); }
        ~Zone() { api_->profile_end(mod_, id_); }
    private:
        const MirageApi* api_; MirageMod* mod_; std::uint32_t id_;
    };
}
#define MIRAGE_ZONE(api, mod, name) \
    static const std::uint32_t mirage_zone_id_##__LINE__ = (api)->profile_zone_id((mod), (name)); \
    ::mirage::Zone mirage_zone_##__LINE__((api), (mod), mirage_zone_id_##__LINE__)
```

Lua (`mirage.profile`) and C# (`Mirage.Profile`):

```lua
local z = mirage.profile.zone("pathfind")       -- id, cached
mirage.profile.begin(z) ; Pathfind() ; mirage.profile.finish(z)
mirage.profile.scope("pathfind", function() Pathfind() end)
mirage.profile.counter("enemies", #enemies)
local s = mirage.profile.frame_stats(120)      -- table: median_ms, p99_ms, ...
```

```csharp
using (Profile.Zone("Pathfind")) { Pathfind(); }   // IDisposable struct, no allocation
Profile.Counter("Enemies", enemies.Count);
```

Lua zones go through one C function call each. That costs about 0.3 µs, so the Lua scope form is documented as unsuitable for code called more than about 1000 times per frame. Every mod zone is attributed to the mod id the runtime already knows from `MirageMod*`. A mod cannot write zones under another mod's id.

## 10. Unreal Engine 3 integration architecture

Each integration point is listed with its evidence status. Engine collectors live in `runtime/diagnostics/`. Every hook is resolved through `symbols.toml` and installed through `core/hooking.h`.

| Point | Purpose | Status | Mechanism |
| --- | --- | --- | --- |
| World `Tick` | Game frame boundary, engine tick zone | **Verified** (`symbols.toml [Tick]`, hooked by `game`) | Reuse `game`'s hook. Add begin and end calls around the original. |
| `ProcessInternal` | Every script function call | **Verified** (found by `fhooks`) | Extend the `fhooks` dispatch with an optional per-UFunction counter table ([02 §9](02_PROFILING_SYSTEMS.md#9-unrealscript-diagnostics)) |
| `ProcessEvent` | Native-to-script events | **Verified** (`symbols.toml [ProcessEvent]`) | Count and time while the collector is on |
| `LevelLoad` | Load markers and duration | **Verified** | `game::OnLevelLoad` |
| `StaticLoadObject` | Synchronous object loads | **Verified** symbol, not hooked for timing | Detour, zone per call with the object name |
| `GPackageFileCache` | Package lookup | **Verified** symbol | Read-only listing |
| `BlockingLoad` (`bRequestedBlockingLevelLoad`-style flush) | Hitch cause | **Verified** (`game::BlockingLoad`) | Polled each tick |
| Async package loading (`UObject::ProcessAsyncLoading`, `FAsyncPackage::Tick`) | Streaming time per frame | **Reference** | Find by the 3717 source's literals, then pattern |
| Level streaming (`UWorld::UpdateLevelStreaming`, `ULevelStreaming` state) | Sublevel state changes | **Reference**. `LevelStreaming` objects are readable through the SDK today. | Poll the `WorldInfo.StreamingLevels` array via the SDK on the game thread |
| Garbage collection (`UObject::CollectGarbage`) | GC hitches | **Reference** | Detour, with a marker and zone |
| Physics step (`UWorld::Tick` physics phase, `TickRBPhysics` or the `NxScene::simulate` and `fetchResults` virtuals) | Physics time | **RE required** | See [02 §8](02_PROFILING_SYSTEMS.md#8-physics-diagnostics) |
| Rendering thread commands (`FRenderCommandFence`) | Game-render pairing | **RE required** | Optional ([§6.2](#62-frame-correlation)) |
| Engine STATS system (`stat unit`, `stat fps`) | Engine's own counters | **RE required**. Shipping UE3 builds usually compile STATS out. `game::ConsoleCommand("stat fps")` exists, but its output in this exe is unverified. | Probe in P0. If present, read the stat groups as a polling collector. |
| `GMalloc` | Engine allocator statistics | **Verified** that the name is provided by the runtime (`selftest` checks `GMalloc`). Allocator type is unverified. | Read-only `GetAllocationInfo`-style query if the vtable matches the 3717 `FMalloc` interface. **RE required** before use. |
| Actor and object counts | Object inspection | **Verified** (`GObjects` and `object_query`) | Game-thread polling on an interval |

Evidence rule: an item is moved to **Verified** only when its pattern matches exactly once in the Steam exe (SHA-256 `61a2a40a…49b9`) and a game self-test exercises it.

## 11. Performance and reliability requirements

Measured on a release build at the 62 fps cap on `edge_p`, using the method in [04 §4](04_IMPLEMENTATION_TESTING.md#4-performance-overhead-benchmarks).

| Requirement | Budget |
| --- | --- |
| Disabled zone, micro-benchmark | ≤ 2 ns per zone (one relaxed load and a branch) |
| Enabled zone pair, Capture mode, micro-benchmark | ≤ 40 ns per begin and end pair |
| Summary mode, whole frame, game thread | ≤ 0.10 ms added to the median frame |
| Capture mode with all CPU collectors, whole frame | ≤ 0.50 ms added to the median frame. p99 not worse by more than 1 ms. |
| Script profiler on (every script call counted) | ≤ 15% of script time. Off by default; the UI warns about it. |
| GPU timing | ≤ 0.2 ms CPU per frame. No pipeline stall: results are read 3 frames later. |
| UI open with dashboard only | ≤ 0.5 ms render thread |
| Aggregator thread CPU | ≤ 3% of one core |
| Memory | ≤ 16 MB reserved by default. Hard cap configurable to 64 MB. |
| Reliability | No crash or hang may come from a collector that fails to install. Every hook removes itself on `Disable`. The profiler survives level loads, TAS restores, device `Reset`, mod hot reload, and DLL unload. |
| Determinism | A TAS replay gives the same final state with profiling Off and Capture (self-test). |
