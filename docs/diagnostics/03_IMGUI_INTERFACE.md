# 03 ImGui interface

[README](README.md) · [01 Architecture](01_ARCHITECTURE.md) · [02 Profiling systems](02_PROFILING_SYSTEMS.md) · **03 ImGui interface** · [04 Implementation and testing](04_IMPLEMENTATION_TESTING.md)

This document defines presentation only. Data comes from snapshots ([01 §6.3](01_ARCHITECTURE.md#63-thread-rules-restated-for-this-framework)). Collector behavior is in [02](02_PROFILING_SYSTEMS.md).

Visual direction: a dark, dense, flat editor look in the style of Unity's Profiler (grey panels, a thin colored accent, compact rows, stacked frame chart at the top). The workflow follows Unreal Insights: a timeline of threads with zoom, frames selectable from a frame strip, and timing tables and callers or callees for a selection.

## 1. Dear ImGui integration

**Verified** host facts: ImGui `v1.92.9b-docking`, Win32 and DX9 backends, `ImGuiConfigFlags_DockingEnable` set in `hooks.cpp` `InitImGui`, layout saved in `Mirage.ini`, and no multi-viewport (one swap chain, the game's). Fonts: the menu font and the mono font loaded in `hooks.cpp`. Theme: TOML files through `theme.h`.

Rules:

- Every window is drawn from one `Module`, `ProfilerWorkspace` (tab "Debug", developer mode only, `Hidden()` when developer mode is off). Its `OnRender` draws all open profiler windows. One module instead of 20 keeps the menu list short. Each window has a visibility flag saved in the workspace state (§23).
- Feature wiring: `mirage_feature(profiler debug GAME STAGE <n> FILES features/debug/profiler/*.cpp)` in `cmake/Features.cmake`, gated by `MIRAGE_PROFILING`.
- Files: `features/debug/profiler/workspace.cpp` (module, dockspace, menu bar), plus one file per window (`window_frames.cpp`, `window_timeline.cpp`, ...), and `widgets.cpp` (shared drawing: frame strip, time ruler, zone bars).
- Each window takes the snapshot once at the top of the frame (`auto s = prof::Manager::Get().Frames(n);`) and draws only from it.
- The UI is excluded from its own numbers: the workspace draw runs inside the zone `Profiler UI` (category Mirage), so its cost is visible and can be subtracted.
- While the workspace has focus, game input stays blocked through the existing `game::SetInputBlocked` path the menu uses.

## 2. Docking architecture

The workspace hosts one dockspace window, "Mirage Profiler", that the user can dock into the main menu's dock area or float.

```cpp
void ProfilerWorkspace::OnRender()
{
    PROF_ZONE("Profiler UI");
    ImGui::SetNextWindowSize({1280, 720}, ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Mirage Profiler", &open_, ImGuiWindowFlags_MenuBar)) { ImGui::End(); return; }
    DrawMenuBar();                                   // File, View, Capture, Layout
    const ImGuiID dock = ImGui::GetID("ProfilerDock");
    if (layoutReset_) BuildDefaultLayout(dock);      // DockBuilder, see below
    ImGui::DockSpace(dock, {0, 0}, ImGuiDockNodeFlags_PassthruCentralNode);
    ImGui::End();
    for (auto& w : windows_) if (w->open) w->Draw(snapshots_);
}
```

Default layout, built with `ImGui::DockBuilder*`:

```text
+--------------------------------------------------------------------------+
| Menu: File  View  Capture  Layout        [● Rec] [Mode: Summary ▾] 16.1ms |
+--------------------------------------------------------------------------+
| Frame strip (stacked bars, 300 frames, selection)                 [top]  |
+---------------------------------------------+----------------------------+
| Timeline (threads)   / Flame graph (tabs)   | Dashboard / Warnings (tabs)|
|                                             |                            |
+---------------------------------------------+----------------------------+
| Timing table / CPU / GPU / Memory / Script (tabbed)              [bottom]|
+--------------------------------------------------------------------------+
```

Layout presets in the Layout menu: "Overview" (above), "Frame analysis" (strip, timeline, timing table), "Memory" (memory timeline and the existing Memory Profiler window), "Engine" (UE inspector, actors, streaming), "Minimal overlay" (only the corner HUD of §3.2). Presets are stored as ini fragments in `profiler_layouts/*.ini`, loaded with `ImGui::LoadIniSettingsFromMemory`.

Docking cannot be relied on in every state: if the main menu is closed, the workspace windows are still drawn while the workspace module is enabled, because module `OnRender` runs whenever the module is enabled (`core/module.h`).

## 3. Main dashboard

### 3.1 Dashboard window

| Area | Contents |
| --- | --- |
| Header row | FPS, frame ms (current, median, p99 over 5 s), a bound indicator from [02 §13](02_PROFILING_SYSTEMS.md#13-bottleneck-detection) ("GPU-bound", "Game thread"), mode, recording state |
| Tiles | Game ms, Render ms, GPU ms, Present wait, Mirage ms, Draw calls, Memory committed / largest free, Objects. Each tile has a sparkline of 300 frames and turns amber or red against its threshold. |
| Breakdown | Horizontal stacked bar of the median frame: game, render, GPU, wait, Mirage |
| Top costs | Top 5 zones by exclusive time, top 3 mods by cost, each clickable (selects it in the timing table) |
| Collector status | One row per collector: on or off, `Verified` / `Reference` / `RE required` badge, error reason |

### 3.2 Overlay HUD

A small, non-interactive, always-on-top corner panel (`ImGuiWindowFlags_NoDecoration | NoInputs`) that shows FPS, frame ms, a 120-frame graph, and the bound indicator. It can be enabled without opening the workspace, and costs ≤ 0.05 ms. Corner and opacity are settings.

### 3.3 Styling

- Colors per `Category`, with a fixed palette that stays the same in every window and export: Engine grey-blue, Module teal, Mod purple, Script amber, Render green, GPU lime, Physics orange, Streaming cyan, Memory pink, Io brown, Wait dark grey, Mirage the theme accent.
- The palette is defined in `profiler.toml` and checked for contrast against the theme background (WCAG 3:1 for bars, 4.5:1 for text).
- Numbers are right-aligned in the mono font, ms with 2 decimals, and thousands separated in counts.
- Every color has a text or pattern alternative: bars show their name when wide enough, and warnings carry an icon and a word, not only color.

## 4. CPU profiler window

- **Timing table** (`ImGui::BeginTable`, sortable, resizable): zone, owner, category, calls, inclusive ms, exclusive ms, max, % of frame. Columns show either the selected frame or the median over a selected range.
- Filter box (substring) and owner and category filters.
- Grouping: flat, by owner, by thread.
- Selecting a row highlights its instances in the timeline and flame graph, and shows callers and callees in a split pane underneath, built from the zone tree.
- Context menu: "Show in timeline", "Copy name", "Plot this zone" (adds a counter graph of its per-frame time).

## 5. Frame profiler window

- **Frame strip**: one stacked bar per frame (game, render, GPU, wait), with horizontal lines at 16.1 ms (62 fps cap) and 33 ms. Loading frames are hatched, and hitches have a red top. Click selects a frame. Drag selects a range. The mouse wheel scrolls. Hover shows a tooltip with the `FrameRecord`.
- **Statistics panel**: `FrameStats` for the selected range ([02 §2](02_PROFILING_SYSTEMS.md#2-frame-profiler)), plus the histogram.
- **Window capture** button: "Capture 10 s" runs `prof::CaptureWindow` and shows its stats with the metadata, so a result can be copied into a report.

The strip is drawn with `ImDrawList::AddRectFilled` per visible frame, and is clipped to the visible range (at most about 600 rects).

## 6. Memory profiler window

- A memory timeline: committed, reserved, largest free block, and Mirage heap, drawn as line plots over frames. Markers show level loads and pressure changes.
- Tag table: live bytes per heap tag and allocations per frame.
- "Open Memory Profiler" button: opens the existing detailed window (`MemoryProfilerWindow`) on the same time point. The existing window is not changed.
- "Leak check over selection" runs the sampler report for the selected frame range ([02 §3](02_PROFILING_SYSTEMS.md#3-memory-profiler)).

## 7. GPU profiler window

- GPU ms per frame, game vs Mirage split, and the Mirage passes (postfx per effect, UI).
- If P4b is done, a per-render-target table: target size and format, draws, GPU ms.
- If the collector is unavailable, the window shows the reason ("Timestamp queries not supported by this driver") instead of empty plots.

## 8. Rendering diagnostics

From the D3D9 collector ([02 §5](02_PROFILING_SYSTEMS.md#5-directx-9-diagnostics)):

- Counters per frame: draws, primitives, UP draws, RT switches, texture binds, shader switches, constant uploads, clears, resource creations. A sparkline per counter.
- Device panel: resolution, format, vsync, MSAA, available texture memory, resets.
- "Creations during gameplay" list: timestamp, type, size, and the frame (resource creation in a frame is a likely hitch cause).

## 9. Thread profiler

- Table of threads: name, id, start module, CPU ms per frame, CPU %, events, lost events.
- A per-thread CPU-usage lane chart for the selected range.
- Task workers: busy and queued per priority, longest task.
- Liveness: game and render beat age from the hang detector, red past 1 s.

## 10. Event timeline

The central Insights-style view.

- One lane per thread that recorded zones, with collapsible lanes. Lane order: game, render, GPU (from timestamps), workers, others. Each lane's zones are stacked by depth.
- Above the lanes: a time ruler with frame boundaries as vertical lines labeled with the frame index and ms.
- Counters: optional lanes with a line chart (any counter can be added).
- Markers: level loads, GC, hitches, mod markers, drawn as flags on the ruler, with a tooltip.
- Interaction: wheel zoom on the mouse position, drag to pan, double-click a zone to zoom to it, Shift+drag to measure a time span, click to select (drives the timing table), and Ctrl+F to find a zone by name, then step through instances.
- Rendering: only zones wider than 1 px are drawn as bars. Narrower runs are merged into a grey "many small zones" bar with a count. Text is drawn only when the bar is wider than the text. Visible-range culling uses a per-lane index sorted by begin time. Target: ≤ 2 ms to draw 10 k visible zones.
- Available in Capture mode, and on loaded traces. In Summary mode the window explains that events are not recorded and offers "Switch to Capture".

## 11. Flame graph

- `imgui_flame_graph` widget fed with the aggregated zone tree of the selection. Width is inclusive time and depth is nesting.
- Toggle: "Merged over range" (all frames merged by call path) or "Selected frame".
- Inverted (icicle) view and a "Callers of X" view.
- Wrapped behind a small `DrawFlameGraph(const ZoneTree&)` function, so that the widget can be replaced without touching callers. The flat value-getter callback interface of the library fits this.

## 12. Unreal Engine inspector, Actor inspector, UObject inspector

**Unreal Engine inspector:** engine tick ms, world time, dilation, pause state, map, streaming levels and their states, blocking loads, last GC (inferred or hooked), Kismet ops active this tick, and status badges for each engine integration point from [01 §10](01_ARCHITECTURE.md#10-unreal-engine-3-integration-architecture).

**Actor inspector:** actor counts by class and level (sortable), change since the last sample, and a ticking or dormant split where known. Clicking a class lists its instances, paginated at 200 per page, from a game-thread query. Clicking an instance opens it in the existing Object Inspector (`object_inspector.h`). It is not reimplemented. A "Highlight in world" button uses the existing selection outline path.

**UObject inspector:** object counts by class and package, and the total object table usage. It reuses the Object Inspector for detail.

All three request data through `game::RunOnGameThread` and show "Updating…" until the result arrives. They never read objects on the render thread.

## 13. Physics profiler

- Awake bodies, Mirage traces per frame, engine line checks (when hooked), physics step ms (when RE is done).
- Each unavailable item shows its status badge and a one-line reason.

## 14. Streaming profiler

- Streaming events table: time, type (level load, sublevel state, sync load, blocking flush, file read), name, duration, and the frame.
- Sublevel state board: one row per streaming level with colored state cells.
- "Loading frames" filter: shows frames with `Loading` or `BlockingLoad`, and the events inside each.

## 15. Script profiler

Not listed among the requested windows, but needed for [02 §9](02_PROFILING_SYSTEMS.md#9-unrealscript-diagnostics):

- Sortable table: function, class, package, calls per frame, inclusive and exclusive ms, max.
- An overhead warning banner while it is on.
- Kismet panel: ops with activations, from `kismet_trace`.
- Mod rows: mod gate times from the Cpu collector, merged with `mods::profile` totals.

## 16. Mods window

The existing Mod Manager keeps its per-mod numbers. The profiler adds a per-mod row: median and p99 ms per frame, budget bar, slowest callbacks, zones the mod registered, and the note that native detours are not counted ([02 §1](02_PROFILING_SYSTEMS.md#1-cpu-profiler)).

## 17. Warnings

- A list of findings from bottleneck rules, anomaly hitch reports, and collector failures: severity icon, time and frame, rule, message, and "Show" (jumps to the frame in the strip and timeline).
- Each finding type can be muted per session.
- New warnings of severity Warning or above also go to the menu's notification area through `core/notify.h` (rate limited, at most one per 10 s per rule).

## 18. Diagnostic console

A command line inside the workspace that runs profiler commands and shows their output. It reuses the existing Console module's input handling (`features/misc/console.cpp`) and registers these commands with it:

| Command | Effect |
| --- | --- |
| `prof mode off|summary|capture` | set mode |
| `prof record <seconds> [name]` | record a trace |
| `prof capture <seconds>` | capture `FrameStats` and print them |
| `prof export csv|json|chrome` | export the current selection |
| `prof collector <name> on|off` | toggle a collector |
| `prof stats` | print the current `FrameStats` |
| `prof mark <text>` | add a marker |
| `prof engine <stat command>` | run `game::ConsoleCommand` and print its output (for probing engine stats) |

## 19. Trace viewer

- "Open trace…" (a list of the files in the profiles folder, drawn with ImGui: no file dialog library is linked) loads a `.mprof` on a worker, with a progress bar.
- A loaded trace opens as a capture tab. Every window shows a source selector at the top: "Live" or the trace name.
- Metadata panel: build, map, mods, collectors, lost events, and gaps.

## 20. Capture comparison

- Choose two sources (live range, or traces): A and B.
- Side-by-side `FrameStats` with differences in ms and %, colored with the regression rule ([02 §15](02_PROFILING_SYSTEMS.md#15-performance-regression-analysis)).
- Overlaid frame-time histograms.
- Zone diff table: zone, A median, B median, difference, sorted by absolute difference. New and missing zones are listed separately.
- A metadata mismatch banner when build, map, preset, or resolution differ.

## 21. Settings

Stored in `profiler.toml` ([02 §17](02_PROFILING_SYSTEMS.md#17-csv-json-and-binary-exporting)) and edited in a Settings window:

- Mode at start, ring size, frame history, flight recorder.
- Collectors on by default, and the object scan interval.
- Thresholds: hitch, budgets, the bottleneck rules.
- Overlay HUD: on, corner, opacity.
- Category colors.
- Export folder, and the count of traces to keep.

Changes that need memory (ring size) apply at the next `Stop`/`Start`, which the window offers as a button.

## 22. Keyboard shortcuts

Bound through the existing keybind system (`core/input/keybinds.h`), so they can be changed and do not collide with module keys:

| Default | Action |
| --- | --- |
| Ctrl+Shift+P | toggle workspace |
| Ctrl+Shift+O | toggle overlay HUD |
| Ctrl+Shift+R | start or stop recording |
| Ctrl+Shift+H | capture the last 2 s as a trace (from the ring) |

## 23. UI persistence and customization

- Window positions and docking are saved by ImGui in `Mirage.ini`, as for every Mirage window.
- Workspace state (which windows are open, selected tabs, table column order and sort, timeline lane order and collapsed state, filters) is saved in `profiler_ui.toml` when the workspace closes and on DLL unload.
- Custom layouts: Layout → "Save layout as…" writes `profiler_layouts/<name>.ini` with `ImGui::SaveIniSettingsToMemory` (only the profiler windows' sections).
- Corrupt or missing state files fall back to defaults without an error popup, and are logged once.
