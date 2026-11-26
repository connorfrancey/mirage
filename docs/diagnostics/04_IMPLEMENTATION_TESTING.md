# 04 Implementation and testing

[README](README.md) · [01 Architecture](01_ARCHITECTURE.md) · [02 Profiling systems](02_PROFILING_SYSTEMS.md) · [03 ImGui interface](03_IMGUI_INTERFACE.md) · **04 Implementation and testing**

## Phases

Each phase lists its dependencies, its work, and its exit criteria. A phase is done only when every exit criterion has been run and its output reviewed. Build and test only through `uv run mirage` ([build notes](../../.memory/build.md)).

```mermaid
gantt
  dateFormat X
  axisFormat %s
  section Foundation
  P0 Investigation and fixes      :p0, 0, 1
  P1 Core recorder                :p1, after p0, 3
  P2 CPU and frame collectors     :p2, after p1, 2
  section Collectors and UI
  P3 Dashboard and frame UI       :p3, after p2, 2
  P4 GPU and D3D9                 :p4, after p2, 2
  P5 Engine and script collectors :p5, after p2, 3
  P6 Timeline, flame, inspectors  :p6, after p5, 3
  section Data
  P7 Traces and export            :p7, after p6, 2
  P8 Analysis and comparison      :p8, after p7, 2
  P9 Docs and acceptance          :p9, after p8, 1
```

Durations are relative weights, not days.

### P0 Repository investigation and architecture validation

Depends on: nothing.

**Progress (2026-11-26):** items 2 and 7 are done ([decision 0009](../../.memory/decisions/0009-diagnostics-framework-build.md)). The default, `--tracy` and `MIRAGE_PROFILING=OFF` builds succeed, and 253 of 253 unit tests pass. hwinfo was added for system information. Items 1, 3, 4, 5 and 6 are open. Items 3, 4 and 6 need a game run.

Work:

1. Re-verify every **Verified** item in [01 §1.2](01_ARCHITECTURE.md#12-what-already-exists) and [01 §10](01_ARCHITECTURE.md#10-unreal-engine-3-integration-architecture) against current source. Record differences in this document.
2. Fix the build inconsistencies in [01 §1.3](01_ARCHITECTURE.md#13-build-inconsistencies-to-resolve-first): one Tracy path and version, a conditional `imgui_flame_graph` link, and `MIRAGE_PROFILING` as the master switch. Configure with `MIRAGE_PROFILING=OFF` once to prove it builds.
3. Confirm that the game thread and render thread are different threads in a game run, from the ids that `game::GameThreadId()` and `hooks::RenderThreadId()` log. If they are the same thread, simplify [01 §6.2](01_ARCHITECTURE.md#62-frame-correlation) and record that in the decision log.
4. Probe engine stats: run `game::ConsoleCommand("stat unit", &out)` and `stat fps` in a self-test step and log the output. Mark the STATS item Verified or Unavailable.
5. Check `D3DQUERYTYPE_TIMESTAMP` support on the development machine through `mirage_testhost`.
6. Measure the baseline: run a self-test with the current build that logs frame time from `PROF_FRAME` points. This number is the "before" for overhead tests.
7. Decision record `.memory/decisions/<date>-diagnostics-framework.md`: one front end, own ring vs `readerwriterqueue`, ImPlot deferred, `.mprof` format.

Exit criteria:

- Default and `MIRAGE_PROFILING=OFF` configurations both build with `uv run mirage build`.
- `uv run mirage test` passes with no new failures.
- P0 findings are written into this document and the decision record.

### P1 Core recorder

Depends on: P0.

Work (all in `loader/src/core/profiler/`, no game dependency):

- `platform.h` services and test doubles ([01 §8](01_ARCHITECTURE.md#8-platform-abstraction)).
- String interning, zone registry, per-thread SPSC ring, aggregator thread, frame store, counters, snapshots, modes, and the memory budget with the `"Profiler"` heap tag.
- Extend `core/profile.h` macros to feed the recorder, keeping Tracy as the second sink ([01 §5.1](01_ARCHITECTURE.md#51-macro-front-end)).
- `ComputeFrameStats` (pure).
- Start and stop in `dllmain` at the points given in [01 §2.2](01_ARCHITECTURE.md#22-core-profiler-manager).

Exit criteria:

- Unit tests of §3.1 and the concurrency tests of §3.2 pass.
- The micro-benchmarks of §4 meet the disabled and enabled zone budgets.
- `mirage_tests` links the recorder without ImGui, D3D9, or SDK (proved by the test target's link list).

### P2 CPU and frame collectors

Depends on: P1.

Work:

- `Cpu` collector: zones at the sites of [01 §5.2](01_ARCHITECTURE.md#52-where-zones-go), mod gates reuse their existing ticks, thread CPU time.
- `Frame` collector: `Tick` hook boundaries through `game`, a new `Present` hook in `hooks.cpp` (installed with the others and removed in `Uninstall`), `FrameRecord`, flags.
- Polling collectors for scheduler, mods, events, and tasks.
- `prof::CaptureWindow(seconds)` and the fixed log line for self-tests (§3.4). This lands the milestone-31 frame-time capture system.

Exit criteria:

- Game self-test "Mirage profiler frames": captures 10 s on the test map, then checks frame count > 300, median between 5 and 100 ms, and every frame with `gameMs` and `renderMs` > 0.
- Game self-test "Mirage profiler attribution": enables a test module whose `OnTick` spins for a known 2 ms (measured with `clk`, not a sleep), then checks that the module's zone median is within 2 ± 0.3 ms.
- The overhead test of §4.2 for Summary mode is within budget.

### P3 Dashboard and frame UI

Depends on: P2.

Work: `ProfilerWorkspace` module, dockspace, default layout, dashboard, overlay HUD, frame window, CPU timing table, settings window, and persistence ([03 §1–§5](03_IMGUI_INTERFACE.md#1-dear-imgui-integration), [§21–§23](03_IMGUI_INTERFACE.md#21-settings)). Decide on ImPlot from the plotting needs found here, and record the decision.

Exit criteria:

- Game self-test "Mirage profiler UI": opens the workspace, checks `hooks::MenuDrawLists()` contains the dashboard and frame strip draw lists, closes and reopens it, then checks the saved layout restores.
- Render-thread cost of the dashboard ≤ 0.5 ms (read from the `Profiler UI` zone).

### P4 GPU and D3D9 collectors

Depends on: P2. Can run in parallel with P3 and P5.

Work: `Gpu` collector ([02 §4](02_PROFILING_SYSTEMS.md#4-gpu-profiler)), `D3D9` collector ([02 §5](02_PROFILING_SYSTEMS.md#5-directx-9-diagnostics)), device-reset handling, GPU and rendering windows. P4b (per render-target timing) is optional.

Exit criteria:

- `mirage_testhost` test: a scene with a known draw count (for example 100 draws) reports exactly that count, and `gpuMs` > 0 when queries are supported.
- Game self-test "Mirage profiler gpu": after toggling fullscreen or resolution (a device `Reset`), GPU timing resumes within 10 frames, and no D3D9 error is logged.
- D3D9 hooks are removed when the collector is turned off: the vtable entries match their original values.

### P5 Engine and script collectors

Depends on: P2.

Work: `Engine`, `Objects`, `Physics` (Verified parts and line-check counter), `Script` (extend `fhooks`), `Streaming`, `Threads` collectors ([02 §6–§11](02_PROFILING_SYSTEMS.md#6-unreal-engine-3-diagnostics)). RE tasks for GC, async loading, the physics step, and actor tick are separate tickets. Each one that succeeds adds its symbol to `symbols.toml` and changes its status marker.

Exit criteria:

- Game self-test "Mirage profiler script": hooks a known script function, calls it N times from a test mod, and checks the script collector reports N calls.
- Game self-test "Mirage profiler streaming": loads a level and checks that level-load start and end markers appear with a duration > 0.
- Game self-test "Mirage profiler objects": the object count is within 1% of a direct `GObjects` count.
- With script profiling on, the overhead is within the [01 §11](01_ARCHITECTURE.md#11-performance-and-reliability-requirements) budget.
- A TAS replay ends in the same state with the profiler Off and in Capture mode (determinism check, §3.4).

### P6 Timeline, flame graph, inspectors

Depends on: P3, P4, P5.

Work: event timeline, flame graph, thread, memory, UE, actor, UObject, physics, streaming, script, mods, and warnings windows, and the diagnostic console commands ([03 §6–§18](03_IMGUI_INTERFACE.md#6-memory-profiler-window)).

Exit criteria:

- The timeline draws 10 k visible zones in ≤ 2 ms (a synthetic capture loaded in the UI test of §3.3).
- Clicking an actor in the Actor inspector opens it in the Object Inspector, checked by a self-test through the inspector's selection state.
- Each `prof` console command runs in a self-test step and gives the expected output.

### P7 Trace recording and export

Depends on: P6 (viewer), P1 (format).

Work: recording worker, `.mprof` writer and reader, hitch-triggered capture, flight recorder hookup to the crash reporter, CSV, JSON, and Chrome trace exporters, and the trace viewer ([02 §16–§17](02_PROFILING_SYSTEMS.md#16-trace-recording-and-serialization), [03 §19](03_IMGUI_INTERFACE.md#19-trace-viewer)).

Exit criteria:

- Round-trip unit test: a synthetic capture written and read back is equal.
- Truncation test: a file cut at random offsets loads up to its last full chunk and never crashes (fuzz, §3.1).
- A Chrome trace export of a 10 s capture opens in Perfetto (manual check, recorded with a screenshot in the PR).
- A crash forced by the self-test's expected-fault helper leaves a flight-recorder file next to the crash report.

### P8 Analysis and comparison

Depends on: P7.

Work: analysis passes, bottleneck rules, anomaly detector, capture comparison window, `--profile-baseline` and `--profile` options of `game-test`, and `mirage perf compare` ([02 §12–§15](02_PROFILING_SYSTEMS.md#12-performance-analysis)).

Exit criteria:

- Synthetic captures (§3.3) trigger each bottleneck rule and no false rule.
- The anomaly detector finds 100% of injected hitches with fewer than 1 false positive per 10 000 frames on the synthetic noise trace.
- `mirage perf compare` flags an injected 10% median slowdown and does not flag a run of the same build.

### P9 Documentation and acceptance

Depends on: P8.

Work: update these documents to the as-built state, add [docs/mod-authoring-ai.md](../mod-authoring-ai.md) and the generated API reference entries for the profiling API, add a section to [docs/infrastructure.md](../infrastructure.md), update `.memory/performance.md`, and run the acceptance criteria (§5).

## 1. Repository investigation checklist

Use it at the start of every phase, not only P0:

- `git status` and the worktree: profiling-related files may have uncommitted user changes (the CMake files did on 2026-11-26). Preserve them.
- `cmake/Features.cmake` and `cmake/project/Options.cmake` for the current gates.
- `loader/src/core/profile.h`, `scheduler.h`, `runtime/mods/mod_profile.h`, `runtime/mem/profiler.h` for drift from [01 §1.2](01_ARCHITECTURE.md#12-what-already-exists).
- `loader/include/mirage/api.h`: the current last entry of `MirageApi`. New entries go after it.
- `loader/src/selftest.cpp` `FeatureList()` for step names. If the planned split into `selftest/` ([plan](../plan/mirage-plan.md)) has landed, add steps in the new layout.

## 2. Core, collector, ImGui, and UE implementation notes

These notes cover points that are easy to get wrong. The design itself is in [01](01_ARCHITECTURE.md) and [02](02_PROFILING_SYSTEMS.md).

- **Hook install order:** install the `Present` hook together with `EndScene` in `hooks::Install`, and remove it in `Uninstall`. Collector-specific D3D9 hooks (draw calls) are installed and removed at run time, so they go through MirageHook transactions on the render thread.
- **Engine hooks:** add new engine symbols to `symbols.toml`. The self-test that checks that every symbol resolves exactly once will then cover them.
- **Thread-local storage:** use `thread_local` for the thread slot pointer. The DLL is loaded with `LoadLibrary`, so implicit TLS works on Windows Vista and later. Mirror's Edge needs Windows XP or later, and Mirage already uses `thread_local` (`profile.h`, `hooks.cpp`).
- **Mod API:** add the entries to `api.h`, the runtime table in `runtime/mods/mods.cpp`, the Lua bindings (find where an existing entry such as `memory_stats` is exposed to Lua and follow it; the location was not confirmed when this spec was written), and `managed/Mirage/Native/Api.g.cs` plus a `Profile` class, and update `tests/test_abi.cpp` offsets. Follow the API generator if [refactor plan phase 3](../refactor-plan.md) has landed by then.
- **UE reads:** all object scans go through `game::RunOnGameThread` or the collector's game-thread `Poll`. Use `object_query` helpers and `game::ObjectId` for identity across ticks.

## 3. Testing

### 3.1 GoogleTest unit tests

New files under `tests/`, added to `tests/CMakeLists.txt` like `test_mod_profile.cpp`:

| File | Covers |
| --- | --- |
| `test_prof_ring.cpp` | SPSC ring wrap, full ring drops and counts, index ordering |
| `test_prof_strings.cpp` | interning: same string gives the same id, ids stable, table full |
| `test_prof_zones.cpp` | begin and end pairing, exclusive time, unbalanced zones closed and flagged, depth limit |
| `test_prof_frames.cpp` | `ComputeFrameStats` on fixed inputs: percentiles, 1% low, hitch flags, loading exclusion |
| `test_prof_mode.cpp` | mode switch applies at frame boundary, Off records nothing |
| `test_prof_analysis.cpp` | bottleneck rules, anomaly detector, `CompareStats` |
| `test_prof_format.cpp` | `.mprof` round trip, unknown chunk skip, CRC failure, truncation, oversize chunk rejected |
| `test_prof_export.cpp` | CSV header and escaping, JSON schema keys, Chrome trace event shapes |

Example:

```cpp
TEST(ProfFrames, PercentilesAndOnePercentLow)
{
    std::vector<prof::FrameRecord> frames(1000);
    for (std::size_t i = 0; i < frames.size(); ++i)
        frames[i] = MakeFrame(i, i < 990 ? 16.0f : 50.0f);   // 1% of frames are hitches
    const auto s = prof::ComputeFrameStats(frames, {});
    EXPECT_FLOAT_EQ(s.medianMs, 16.0f);
    EXPECT_FLOAT_EQ(s.worstMs, 50.0f);
    EXPECT_NEAR(s.fps1PercentLow, 20.0f, 0.01f);
    EXPECT_EQ(s.hitches, 10u);
}
```

The format reader also gets a fuzz-style test: 10 000 random mutations of a valid file must not crash and must return an error or a valid prefix. A libFuzzer target is optional when clang-cl is used.

### 3.2 Concurrency testing

- 8 producer threads × 1 M zones each against the aggregator. Check that no event is lost while the ring is large enough, that `lost` equals the exact drop count when it is not, and that per-thread order is kept.
- Mode switching from a third thread every 1 ms during production. No torn frame: every frame is fully in one mode.
- Snapshot readers on 4 threads while the aggregator publishes. Run under the MSVC address sanitizer (`/fsanitize=address`, x86 supported) in a dedicated CI configuration. ThreadSanitizer is not available on MSVC x86, so races are checked by the stress test plus review.
- Collector enable and disable while hooks fire: a hook firing during `Disable` must finish with the state it started with. This matches the rule in `fhooks.h`.
- Start and stop 1000 times. Check that memory (reserved address space) returns to the starting value.

### 3.3 Synthetic testing

`tests/prof_synthetic.h` generates captures without the game:

- steady 16 ms frames with Gaussian noise;
- GPU-bound frames (high present wait);
- game-thread-bound frames with one dominant zone;
- injected hitches at known frames with a known cause zone;
- a 10 k-zone frame for UI draw tests (loaded into `mirage_testhost` for the timeline draw budget).

The same generator writes `tests/fixtures/prof/*.mprof` and `stats.json` fixtures. Both the C++ comparison code and the Python `mirage perf compare` read them (§P8).

### 3.4 Game self-tests

Add steps to `FeatureList()`, named "Mirage profiler …" as listed in each phase. Rules from [testing notes](../../.memory/testing.md): wait for state with `WaitFor` and `WaitPlayerReady`. Never assert on time alone. Run them with:

```sh
uv run mirage build
uv run mirage game-test --no-build --only "Mirage profiler frames,Mirage profiler attribution"
```

Announce the game launch before running it.

The frame-time line format that self-tests log and `gametest.py` parses:

```text
[perf] step="<step>" map=<map> frames=<n> median=<ms> p95=<ms> p99=<ms> worst=<ms> game=<ms> render=<ms> gpu=<ms> build=<id>
```

Determinism check: a self-test plays a short TAS replay twice, once with profiling Off and once in Capture with all collectors, and compares the final pawn location and velocity exactly.

### 3.5 Google Benchmark

New file `bench/bench_profiler.cpp` in the `mirage_bench` target (`MIRAGE_BUILD_BENCHMARKS`, run with `uv run mirage bench` on a release build):

```cpp
static void BM_ZoneDisabled(benchmark::State& state)
{
    prof::test::SetMode(prof::Mode::Off);
    for (auto _ : state) { PROF_ZONE("bench"); benchmark::ClobberMemory(); }
}
BENCHMARK(BM_ZoneDisabled);

static void BM_ZoneCapture(benchmark::State& state)
{
    prof::test::StartForBench(prof::Mode::Capture);
    for (auto _ : state) { PROF_ZONE("bench"); benchmark::ClobberMemory(); }
    prof::test::Stop();
}
BENCHMARK(BM_ZoneCapture)->Threads(1)->Threads(4);
```

Also benchmark: `ComputeFrameStats` on 10 k frames, interning a new and an existing string, aggregator throughput (events per second), `.mprof` write per MB, and Chrome trace export per 100 k events.

## 4. Performance overhead benchmarks

### 4.1 Micro

The Google Benchmark results of §3.5 must meet the per-zone budgets in [01 §11](01_ARCHITECTURE.md#11-performance-and-reliability-requirements). Store results as JSON (`--benchmark_out`) in the PR, with the CPU model.

### 4.2 Macro (in game)

1. Same build, map (`edge_p`), spawn point, preset, and resolution. The game is at the 62 fps cap, so overhead is visible in the `gameMs` and `renderMs` values rather than in frame time. Compare those, and also test once with the frame-rate cap off if the game allows it (**RE required** for an uncapped mode; otherwise compare thread times only).
2. Runs: Off, Summary, Capture with CPU collectors, Capture with all collectors, Capture plus script profiler, and Off with the UI open. Each run is 60 s after a 10 s warm-up, 3 repeats.
3. Report median and p99 of game ms, render ms, and frame ms, with the change vs Off. The result must meet [01 §11](01_ARCHITECTURE.md#11-performance-and-reliability-requirements).
4. Record stage, flags, preset, game state, and command with the numbers, as [.memory/performance.md](../../.memory/performance.md) requires.

## 5. Acceptance criteria

The framework is accepted when all of these hold on a release build:

1. Every exit criterion of P0–P9 has passed, and its evidence (test output, benchmark JSON, self-test log lines) is linked in the final PR.
2. The overhead budgets of [01 §11](01_ARCHITECTURE.md#11-performance-and-reliability-requirements) are met in §4.
3. The whole self-test suite passes with the profiler in Summary mode, and the profiler steps pass in a full run, not only alone.
4. The TAS determinism self-test passes.
5. `MIRAGE_PROFILING=OFF` builds, and the DLL then contains no profiler module (checked by the absence of the workspace's module name in the module list).
6. The profiling API appears in C, Lua, and C# with ABI offset tests, and an example mod (`examples/mods/profile-demo`) uses all three zone forms.
7. Every collector shows a correct status badge, and every "RE required" item still open is listed in [01 §10](01_ARCHITECTURE.md#10-unreal-engine-3-integration-architecture) with its reason.
8. A user with no prior context can find a planted 5 ms hitch in a test mod using only the in-game UI within 2 minutes (manual usability check by the maintainer).

## 6. Final deliverables

| Deliverable | Location |
| --- | --- |
| Core recorder, analysis, I/O | `loader/src/core/profiler/` |
| Engine collectors | `loader/src/runtime/diagnostics/` |
| Render collectors | `loader/src/render/diagnostics/` |
| UI | `loader/src/features/debug/profiler/` |
| Public API | `loader/include/mirage/api.h` (appended), `loader/include/mirage/profile.hpp`, Lua `mirage.profile`, C# `Mirage.Profile` |
| Tests | `tests/test_prof_*.cpp`, `tests/prof_synthetic.h`, `tests/fixtures/prof/`, self-test steps |
| Benchmarks | `bench/bench_profiler.cpp` |
| Tooling | `tools/mirage_tools/perf.py`, `game-test --profile` and `--profile-baseline` options, `tests/perf/baselines/` |
| Example mod | `examples/mods/profile-demo` |
| Documentation | this folder (as-built), `docs/infrastructure.md` section, mod authoring guide, `.memory/performance.md`, decision record |
