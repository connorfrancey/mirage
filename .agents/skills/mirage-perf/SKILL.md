---
name: mirage-perf
description: Analyze Mirage's performance (frame time, hitches, CPU cost of hooks/modules/mods, memory and x86 address space) and suggest or make measured fixes. Use whenever the user mentions lag, stutter, hitches, FPS drops, slow loading, high memory, "out of address space", a slow mod, profiling, Tracy, benchmarks, or asks to "make X faster", "find the bottleneck", "why is it slow", or for the milestone's performance system. Measure first, fix second, measure again.
---

# Mirage performance analysis

Mirror's Edge is a 32-bit UE3 game capped at 62 fps; Mirage runs inside it on the game thread, the render thread (D3D9 EndScene) and its own workers. Most problems are one of: work on the game/render thread every frame that should be incremental, a hitch from a synchronous load or build, or address-space pressure (x86, ~2-4 GB, fragmentation matters as much as bytes).

Read `.memory/performance.md` and `.memory/memory-management.md` first. A performance claim without a number from this checkout is a guess; say which it is.

## 1. Pin down the symptom

Get from the user (or the log): what they did, map and checkpoint, which mods were on, build config and feature flags, and what "slow" means - lower steady fps, a hitch of N ms at a moment, slow load, or memory growth. Release and debug timings differ hugely; never measure debug and call it real.

## 2. Measure with the tool that fits

| Question | Tool |
| --- | --- |
| Which mod or module costs the most per frame | Mod Manager's per-mod callback cost (`loader/src/runtime/mods/mod_profile.h`); scheduler tick/render timings (`loader/src/core/scheduler.h`) |
| Where a frame's time goes, or what a hitch is | Tracy: `uv run mirage build -c release --tracy`, run the game, connect the Tracy profiler of the version in `cmake/Versions.cmake`. Zones are `PROF_ZONE("name")` from `loader/src/core/profile.h` (compile to nothing without `--tracy`) |
| A self-contained algorithm (hashing, textures, rendering math, replays) | `uv run mirage bench [group]` (Google Benchmark, release by default; `--benchmark_repetitions=5` for variance). Add cases in `bench/` |
| Memory / address space | Memory manager and cache stats (`loader/src/core/cache/cache.h`, self-test "Memory manager"); the log's address-space warnings |
| UnrealScript cost | the game's script profiler (`ueScriptProfiler`) |
| A crash or stall that looks like a hang | the hang monitor and `diag` output in `Binaries/mirage/logs/mirage.log` |

If the hot path has no zone, add `PROF_ZONE` around it rather than guessing - zones are free in normal builds. Running the game needs the user's go-ahead; announce the launch.

Record every measurement with its conditions: commit, config, flags, map, checkpoint, mods, fps cap, and the statistic (median, p99, worst frame, hitch ms, MB). Repeat to see the noise before believing a difference.

## 3. Find the cause

Read the code under the hottest zone. Typical Mirage causes:

- Per-frame scans: iterating all objects/actors (`GObjects`) or all mods every tick instead of keeping a set updated on change (`loader/src/game/object_query.h` exists for scoped queries).
- Work on the wrong thread: heavy work on the game or render thread that can run in a worker and be swapped in on a tick (the skeletal-mesh copy does this).
- Rebuilding what didn't change: UI, meshes, shaders, strings formatted every frame; no cache, or a cache without an owner or eviction.
- Allocation churn and logging in hot paths (spdlog formatting per frame).
- Synchronous loads or builds at a gameplay moment: move to load time or a background build with a pending state.
- Address space: whole packages duplicated where one object would do (the arms copy holds ~10 MB per swap).

Rule out the game itself: compare with Mirage's modules off, then with only the suspected mod.

## 4. Suggest fixes

For each candidate give: the cause with evidence (zone, numbers, file:line), the fix, the expected gain, and the risk. Rank by measured gain over complexity. Prefer removing work over caching it, and caching with a clear owner and eviction over "faster" code. Keep threading rules: UObjects and engine changes on the game thread, ImGui on the render thread. Don't add an option nobody turns on to "fix" performance - it doesn't count.

If the plan has a performance system for the current milestone (`docs/plan/mirage-plan.md`, "Performance, a system every milestone"), check whether this work is it.

## 5. If asked to fix, prove it

1. Change the code, then build release with `uv run mirage build -c release` (and `--tracy` if comparing zones).
2. Unit tests: `uv run mirage test`.
3. Measure again under the same conditions; report before -> after with the noise you saw. A self-test step that records the number (via the `mirage-selftest` skill) keeps it from regressing; milestone performance systems need one.
4. Record lasting tradeoffs (a cache's budget, a moved thread boundary) in `.memory/performance.md` or `.memory/decisions/`.

Report what was measured and how, the cause, what changed, the before/after numbers, and anything that was only reasoned about rather than measured.
