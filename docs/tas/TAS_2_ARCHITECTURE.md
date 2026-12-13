# Mirage TAS 2.0 — Architecture, Replay Format & Usage Guide

Mirage TAS 2.0 is a deterministic Tool-Assisted Speedrun (TAS), replay analysis, movement telemetry, and practice system for **Mirror's Edge (2008, UE3, x86, D3D9)**.

---

## 1. Architecture Overview

The TAS engine is split into pure-C++ core modules (unit-tested offline in `mirage_tests`) and thin game-thread/UI adapters, with strict thread ownership:

| Layer | Files | Thread Ownership | Responsibilities |
|---|---|---|---|
| **Engine Hooks** | `loader/src/tas/engine.{h,cpp}`, `input_monitor.{h,cpp}` | Game thread | `FrameTiming` (`g_delta`, `g_current`, `g_last`, `g_secondsPerCycle`), virtualized `QPC`/`QPF`/`GetTickCount`/`64`/`timeGetTime`, `UGameViewportClient::InputKey`/`InputAxis` filter + monitor + injection, `GetKeyState`, `msvcr80!srand`/`rand`. |
| **Replay Format (`.merp` v2)** | `loader/src/tas/replay.{h,cpp}`, `mtas_demo.{h,cpp}` | Any (pure C++) | Chunked `.merp` v1/v2 binary format, FNV-1a integrity checks, bounded allocation guards, Glaze JSON import/export, MTAS `.demo` v1/v2 bridge. |
| **History & Branching** | `loader/src/tas/history.{h,cpp}`, `branch.{h,cpp}` | Any (pure C++) | Grouped undo/redo stack, copy-on-write non-destructive branches, branch comparison. |
| **Frame Controller** | `loader/src/tas/frame_controller.{h,cpp}` | Pure C++ / Game thread | Deterministic state machine (`Idle`, `Armed`, `Recording`, `Playing`), pause/resume, exact 1/N-frame simulation stepping, speed pacing, max-speed seeking. |
| **Determinism & Sync** | `loader/src/tas/sync.{h,cpp}` | Pure C++ / Game thread | Deterministic `SyncFingerprint` hashing (excludes pointers/addresses), `CompareFingerprints()` mismatch classification & explanations, `SyncTracker` bounded mismatch ring. |
| **Movement Telemetry** | `loader/src/tas/telemetry.{h,cpp}` | Game thread write / Any read | Preallocated 18,000-frame zero-allocation ring buffer (position, velocity, acceleration, 3D/horizontal/vertical speed, pawn/view rotation, verified `EMovement`/`EPhysics` flags, airborne duration, transitions). |
| **Snapshots & Practice** | `loader/src/tas/snapshot_index.{h,cpp}`, `practice.{h,cpp}` | Game thread / Pure C++ | Zstd-compressed budgeted keyframe index, distance-aware eviction preserving base & pinned checkpoints, Tier 1 `player_state` rewind, ghost trajectory sampling, split & run comparison. |
| **Session Facade** | `loader/src/tas/tas.{h,cpp}` | Game thread (thread-safe API) | Orchestrates recording, deferred deterministic input capture, playback, autosaves, preflight, and bridges `MirageApi::tas_*` (`loader/src/runtime/mods/mod_tas.cpp`). |
| **Headless Video Render** | `loader/src/tas/render_capture.{h,cpp}` | Render + writer threads | D3D9 backbuffer capture piped to FFmpeg (`-DUSE_FFMPEG=ON`, `-DFFMPEG_PATH=...`, `mirage tas render`). |
| **TAS Studio UI** | `mods/mirage-tas/` | Render thread (ImGui) | First-party native mod communicating **strictly over `MirageApi`**: Timeline, Input Editor with Undo/Redo, Telemetry Graphs, Frame Inspector, Settings, and Live Input Overlay. |

---

## 2. `.merp` v2 Binary Replay Format

Little-endian chunked container with forward-compatible unknown-chunk skipping and a trailing FNV-1a checksum:

```text
[4 bytes]  "MERP" magic
[2 bytes]  version (1 or 2)
[2 bytes]  flags (0)
[chunks]*  u32 tag, u32 size, <size> payload bytes
[END ]     u64 FNV-1a checksum of every byte before the "END " tag
```

### Standard Chunks
- `HEAD` (48 B): `StartKind`, `fixedHz`, `seed`, `gameStamp`, `rerecords`, `created`, `frameCount`, `eventCount`, `syncValidUntil`.
- `META`: `command`, `map`, `checkpoint`, `author`, `description`, `botName`, `botVersion`.
- `NAME`: Key/axis name table (`u32 count` + UTF-8 strings).
- `TIME`: Per-frame `float dt` (omitted when all frames match `1 / fixedHz`).
- `EVNT`: Sparse `(u32 frame, Event[12])` entries in deterministic frame order.
- `CTRL` *(v2)*: Per-event `uint8_t controllerId` (omitted when all events are controller 0).
- `SYNC`: Compact 28-byte per-frame player state (`x, y, z, vx, vy, vz, EMovement, present`).
- `SYNX` *(v2)*: Extended 56-byte `SyncFingerprint` entries (rotation, `EPhysics`, move timer, RNG state, flags, FNV-32 hash).
- `CAMK`: Sorted 16-byte `CameraKey` entries (`frame`, unwrapped `yaw`/`pitch`, `Ease`).
- `MARK`: Sorted named bookmarks (`frame`, `name`).
- `NOTE` *(v2)*: Frame/range notes (`startFrame`, `endFrame`, `text`).
- `SPLT` *(v2)*: Speedrun splits (`frame`, `time`, `name`, `condition`).
- `MODS` *(v2)*: Active mod fingerprints (`id`, `version`, `hash`).
- `BRCH` *(v2)*: Branch lineage (`branchId`, `parentBranchId`, `branchFrame`, `revision`, `name`).
- `EXTN`: Free key/value metadata strings.

### Safety Limits (32-bit Process Protection)
Untrusted replay deserialization enforces hard bounds (`10,000,000` frames, `50,000,000` events, `65,535` names, `1 MiB` per string) and validates monotonic frame offsets and FNV-1a checksums before mutating in-memory state.

---

## 3. Public API & Mod Integration

All existing append-only `MirageApi` entries (`tas_session` at offset 364; `tas_available`..`tas_preflight` at offsets 456..496) are preserved without ABI layout changes.

C++ mods can use the inline wrappers in `loader/include/mirage/mirage.hpp`:
- `mirage::TasAvailable()`, `mirage::TasSession()`
- `mirage::TasStatusJson()`, `mirage::TasSetOptionsJson(json)`, `mirage::TasPreflightJson()`
- `mirage::TasCommand(MIRAGE_TAS_*, arg)`, `mirage::TasRecord(startKind, cmd, map, checkpoint)`
- `mirage::TasReplayRevision()`, `mirage::TasReplayBytes()`, `mirage::TasSetReplayBytes(bytes)`

---

## 4. Testing & Verification

### Offline Unit Tests (`mirage_tests`)
```powershell
uv run mirage build --with tests
ctest --test-dir cmake-build-x86-debug -R "Tas|MtasDemo" --output-on-failure
```
Covers:
- `TasReplay.*` — `.merp` v2 roundtrip, corruption/version guards, frame/event editing invariants, JSON & MTAS `.demo` bridge.
- `TasHistory.*` — Single & grouped undo/redo, bounded depth.
- `TasBranch.*` — Copy-on-write non-destructive branching & divergence comparison.
- `TasFrameController.*` — Idle/armed passthrough, pause + exact N-frame stepping, speed pacing, max-speed seek, `TakeOver`.
- `TasSync.*` — Deterministic fingerprint hashing, mismatch categorization, `SyncTracker` ring.
- `TasTelemetry.*` — Zero-allocation ring buffer kinematics, verified `EMovement`/`EPhysics` flags, wrap-around.
- `TasSnapshotIndex.*` — Zstd compression roundtrip, nearest lookup, budget eviction preserving base & pinned checkpoints.
- `TasPractice.*` — Ghost sampling, 3D trail extraction, split & run comparison.

### In-Game Self-Test
`Mirage TAS 2.0` (`TestTasEngine` in `loader/src/selftest/movement.cpp`) verifies `tas::Available()`, live recording under virtual clock, exact 3-frame stepping while paused, telemetry capture, Tier 1 snapshot capture, `.merp` v2 roundtrip, and clean stop.

---

## 5. Verified Capabilities vs. Known Limitations

### Verified
- Game-thread virtualized clocks (`QPC`/`QPF`/`GetTickCount`/`64`/`timeGetTime`) and `FrameTiming` override.
- Engine-level `InputKey`/`InputAxis` deferred deterministic recording & injection.
- `.merp` v2 serialization, JSON & MTAS `.demo` conversion, undo/redo, CoW branching, sync diagnostics, zero-alloc telemetry, and zstd-compressed Tier 1 `player_state` snapshots.
- Standalone `mods/mirage-tas` ImGui Studio & live Input Overlay over `MirageApi`.

### Known Limitations
- **Tier 1 vs. Tier 2 Snapshots:** Tier 1 snapshots restore `ATdPlayerPawn`, `ATdPlayerController`, all `TdMove` properties, virtual time, and RNG seed without requiring an early-boot `dinput8.dll` `MEM_WRITE_WATCH` proxy. World actors, Kismet state, and PhysX rigid bodies outside the player pawn are not rolled back by Tier 1; full-world rewind requires reloading from a level-start replay (`StartKind::Command` / `Checkpoint`) or a future Tier 2 write-watch loader.
- **PhysX / Async Streaming:** Non-deterministic PhysX cloth/ragdolls or unblocked streaming sublevels can still cause divergence on complex maps; keep `blockStreaming = true` and verify runs with `SyncTracker`.
