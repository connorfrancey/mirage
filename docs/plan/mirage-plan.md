# Mirage plan

Mirage is an in-process mod loader for Mirror's Edge (2008, UE3, Windows x86): a stable C ABI, a generated engine SDK,
Lua, C# and native mods, and runtime access to the engine's own systems. The gameplay core (world access, the change
log, movement, Kismet, physics, pieces, custom moves, animation, missions) is done. **The next work is the engine's
rendering systems: materials, shaders, the frame, post process, lights, particles and the game's UI scenes** (steps
31 and 51–57). Ecosystem features wait until those exist.

Rewritten 2026-11-24 to cut history and bloat; the earlier text, with every step's full investigation notes, is in git
(`git log -- docs/mirage-plan.md`). Engine findings belong in `../../.memory` and `docs/`, not here.

## How to read this plan

- **Step numbers never change and are never reused.** Commits and code comments cite them ("Step 31"). A new step
  takes the next free number. Deferred steps keep their numbers in [Deferred](#deferred).
- A step's state is its bold `**Status (date): ...**` sentence: starting with "done" means done, any other text means
  in progress, no sentence means not started. `../../tools/plan_steps.py` (`/steps`) and `/stage` read it, so keep that form.
- A step is done when its milestone passes as an in-game self-test (`mirage game-test`).
- Claims are **verified** (code or self-test), **measured** (a number, with where it was measured), **target** (not
  measured yet) or **to investigate** (expected of the engine, unchecked). Work on a to-investigate claim starts with
  the investigation.

## Rules

- **The engine decides.** UE3 (2008) materials, shader caches, `PostProcessChain`, light components and `UIScene`s are
  what exist. Survey the SDK, the decompiled script and the executable before designing an API over a system.
- **Threads:** UObjects and engine mutations only on the game thread; D3D9 and ImGui only on the render thread; no work
  under the loader lock.
- **The ABI is append-only** (`../../loader/include/mirage/api.h`, frozen by `tests/test_abi.cpp`). Each new capability
  ships C, C++, Lua and C# together in the same step, plus a test mod and a self-test.
- **Everything a mod changes is revertible** through the change log (`runtime/changes`). Off means nothing of the mod is
  left.
- **Name the cost.** The game is a 32-bit process: frame time, load time and address space are measured in the
  self-test for every step. A feature that is off costs nothing per frame. Render targets, textures and packages count
  in the mod's memory budget (`runtime/mem`).

## Where things stand (2026-11-24)

| Area | What exists (verified) | Where |
|---|---|---|
| ABI, mods, lifecycle | `MirageApi` C table, `mirage.hpp`, `mod.toml`, resolver, hot reload, crash isolation, safe mode, conflict report | `../../loader/include/mirage`, `runtime/mods`, `runtime/touch` |
| Engine model, SDK | Live layouts of 13,481 types match the engine; `../../sdk` generated; `mirage::call` | `runtime/reflect`, `call`, `live_layout`, `../../tools/sdkgen` |
| Hooks | Script function hooks, native detours by symbol (`symbols.toml`), mid-function hooks, injection, mod natives | `runtime/fhooks`, `detours`, `symbols`, `inject`, `natives` |
| Script, classes | Byte-identical bytecode encoder, live patching, `.uc` compiled in the game | `runtime/script_patch`, `classes`, `class_source` |
| Content | Default overrides, texture replacement, static and skeletal mesh replacement through rewritten package copies | `runtime/content`, `texture_files`, `texture_overlays`, `models` |
| Models | glTF/FBX/OBJ converted by the CLI to `.mmesh` (v5: diffuse, normal, specular maps, skinning), built into a cooked-layout package at runtime, with a convex rigid body | `../../tools/model`, `runtime/model_files`, `mesh_file.h` |
| Levels, gameplay | Layers, mod maps, routes, Kismet read/edit/layers/trace, physics, triggers, pieces, movers, custom moves, input actions, animation playback, missions, AI spawning | `runtime/layers`, `kismet*`, `physics`, `triggers`, `pieces`, `movers`, `moves`, `actions`, `anim` |
| Rendering | Full-screen HLSL effects (ps_3_0, `postfx_*`) drawn at EndScene after the HUD; per-mod 3D lines (`world_draw_*`); debug renderer; `camera_get`; scene capture through `PortalTeleporter` and a `MaterialInstanceConstant` with a `TextureRenderTarget2D` (in `../../mods/mirage-portals`, from script) | `render/postfx`, `render/debug_renderer`, `runtime/mod_world` |
| Game UI | A "Mod settings" page in the pause menu's Options with mods' sliders (`menu_slider`, `menu_slider_value`) | `runtime/options_menu` |
| Tools | Mod manager, Object Inspector, level editor (layer actors, translate gizmo, picking), Lua REPL, per-mod profiler | `features/misc/`, `runtime/lua/repl.h`, `mod_profile` |

Engine facts for the rendering work (verified, 2026-11-24):

- The SDK has `MaterialInstanceConstant` (`SetScalarParameterValue`, `SetVectorParameterValue`,
  `SetTextureParameterValue`), `MaterialInstanceTimeVarying`, `MeshComponent.SetMaterial`,
  `CreateAndSetMaterialInstanceConstant`, `PostProcessChain`, `MaterialEffect`, `UberPostProcessEffect`,
  `PointLightMovable` / `SpotLightMovable` / `*Toggleable`, `LightComponent.SetLightProperties`, `Emitter`,
  `EmitterSpawnable`, `EmitterPool.SpawnEmitter`, `DecalComponent`, `SceneCapture2DComponent`,
  `SceneCaptureCubeMapComponent`, `TextureRenderTarget2D` and `LensFlare`.
- Cooked shaders are in `TdGame/CookedPC/RefShaderCache-PC-D3D-SM2.upk`, `-SM3.upk` and `-SM4.upk`. The install also
  ships the shader sources `Engine/Shaders/*.usf`.
- `Engine_MI_Shaders`' master materials are used by no map, so their shaders may not be cooked. Mod model sections use
  `CH_Materials.M_Generic_Diff_Spec_Norm` (lit, cooked) as the parent for that reason.

Known open problems:

- Two intermittent game crashes, each seen about twice in ~50 launches, with no Mirage frame on the stack:
  `MirrorsEdge.exe+0x14B7C18` (render thread, `FD3D9DynamicRHI::CreateTexture2D` reading a null `Direct3DDevice`) and
  `+0x74D433` at level load (a worker task freeing a garbage pointer). On 2026-11-23 a `+0x74D433` was followed by a
  fault in `spdlog::logger::log_it_` (`Mirage.dll+0xC0363C`). No minidump was kept.
- The arms swap duplicates Faith's whole arms package (~10 MB) and the self-test warns that the largest free block of
  the address space shrinks.

## Any finished steps are removed and moved to 

One line each; the details are in git history, `../../.memory` and the code.

### 1. Groundwork: C++20, UnrealLib in the process, runtime split
**Status (2026-11-09): done, except the source tree split (replaced by step 9's mods).**

### 2. A live engine model built on UnrealLib
**Status (2026-11-09): done.** Every type's layout checked live against the engine.

### 3. The SDK generator
**Status (2026-11-10): done.** `../../sdk`, `mirage sdk`, decompiled script and LuaLS stubs.

### 4. Mod format and ABI v1
**Status (2026-11-11): done.** `api.h`, `mirage.hpp`, `mod.toml`.

### 5. Loader and mod lifecycle
**Status (2026-11-11): done, except attributing a crash on a mod's own thread (implemented, not tested).**

### 6. Hooks and events
**Status (2026-11-11): done.** Unhooked script function 0.7–0.8 ns.

### 7. Content mods through UnrealLib
**Status (2026-11-18): done for defaults, textures and meshes; sounds (step 30) and T3D map edits not done.**

### 14. Live world access: handles, actors and lifecycle (P0)
**Status (2026-11-13): done for handles, queries and lifecycle events; three parts left.**

### 15. Reversible changes: the change log (P0)
**Status (2026-11-13): done for property writes and Kismet edits; the other kinds of change keep their own undo.**

### 16. Editor core, Object Inspector and World Explorer (P1)
**Status (2026-11-13): done, without docking.**

### 17. The player and movement: inspection and tuning (P0)
**Status (2026-11-15): done for tuning, inspection and transitions; constants in bytecode and native code left.**

### 26. Missions, objectives and checkpoints (P1)
**Status (2026-11-18): done, except feeding objectives to the speedrun timer.**

## Engine systems (steps 31, 51–57, 29, 30)

The focus. Each step starts with the survey its to-investigate items need. Each one also ends with a self-test that
probes the drawn frame (`postfx::Probe` reads a back-buffer pixel) as well as engine state.

### 31. Models, post process and the options menu (P1)

**Status (2026-11-20): both halves of the milestone work (a post-process slider on the game's options menu; Faith's
arms swapped for a mod mesh); the fps check is not recorded, and the arms copy duplicates a ~10 MB package.** Native
render hooks moved to step 53 and material shaders to step 52. Left: measure the milestone at the 62 fps cap, and load
only the arms mesh's objects instead of the whole package copy. Self-tests: "Mirage models", "Mirage mesh replacement",
"Mirage arms", "Mirage options menu".

**Milestone:** a mod's post-process pass with a slider in the options menu, and another mod's arms swap, both on and
off at runtime, never below the 62 fps cap.

### 51. Materials and textures at runtime (P1)

**Depends on:** 14, 15, 31. **Cost targets:** a parameter write under 5 µs; nothing per frame while idle.

- **Read:** a mesh component's materials by element, and a material instance's parent chain and parameters (scalar,
  vector, texture) with their current values.
- **Instances:** create a `MaterialInstanceConstant` of any loaded material, set its parameters, and assign it to a
  component's element (`SetMaterial`). Every write and assignment goes in the change log, so revert puts back the
  original material object.
- **Textures:** a `Texture2D` from a mod image at runtime (the model path already builds DXT1 textures); a texture a mod
  updates over time (to investigate: the safe way to upload from the render thread); render targets a mod owns, counted
  in its budget.
- **Data:** `materials/<map>.toml` assigns materials and parameters to a level's actors by name, the way Kismet layers
  do.

**Milestone:** self-test "Mirage materials". A mod gives a Prologue mesh its own instance with a mod texture and
animates a colour parameter from Lua; the probed pixel follows the colour. Revert restores the original material
object.

### 52. Material shaders: new materials from mods (P1)

**Depends on:** 51; 32 for engine symbols. **Cost targets:** no hitch over 50 ms when a mod material first draws;
compiled shaders cached on disk.

**To investigate first** (decides the approach):

1. Does `MirrorsEdge.exe` compile a material's shaders when its shader map is missing from `RefShaderCache-*`? The
   shipped `.usf` sources suggest the PC build can. If so, how long does it take, which compiler does it use, and where
   are the results cached?
2. Can a mod package carry its own shader map (UnrealLib writing a material with its compiled shaders), so nothing
   compiles in the game?
3. Can `Engine_MI_Shaders`' masters draw outside the maps that cooked them?

**Approaches, in order of preference:**

- (a) Materials the engine compiles: authored in the UE3 editor, or built by UnrealLib from a node description in the
  mod.
- (b) Shader maps compiled offline by the CLI and shipped in the mod's package.
- (c) Fallback: replace the pixel shader of a stock material at the D3D9 level with mod HLSL (identify the material's
  draw, then substitute in `SetPixelShader`), reusing `postfx`'s compile path.

**Milestone:** self-test "Mirage material shader". A mod model draws with a material of its own (a scrolling emissive
pattern), and the probed pixel changes over time. The second load hits the cache, and turning the mod off leaves no
material of it.

### 53. The frame: render hooks, depth and render targets (P1)

**Depends on:** 32 (symbols for the scene renderer), 51. **Cost targets:** a full-screen pass under 0.5 ms at 1080p.

- **Points in the frame:** after the opaque world, after translucency, before the HUD, after everything. Today
  `postfx` draws at EndScene, so effects also tint the HUD. Effects choose their point.
- **Depth:** scene depth given to effects (to investigate: whether UE3 keeps it in scene colour's alpha on SM3, or a
  readable depth surface exists on D3D9).
- **Native mods:** the D3D9 device and a saved state block at each point.
- **Scene captures from the API:** `SceneCapture2DComponent` / cube map into a mod's render target, with a budget.
  Today only `mirage-portals` does this, from script.
- **Device lifetime:** reset and lost-device handling for every mod resource; investigate the `+0x14B7C18` null-device
  crash here.

**Milestone:** self-test "Mirage render points". A depth fog effect drawn before the HUD changes a world pixel but not
a HUD pixel. A native test mod draws a quad after the world, and a scene capture shows on a mod model. A device reset
during the test loses nothing.

### 54. The engine's post process (P1)

**Depends on:** 51; 52 for mod materials in effects. The engine-native alternative to `postfx`, and correct under the
HUD.

- Read and change `WorldInfo`'s default post-process settings and `PostProcessVolume`s (bloom, depth of field, scene
  tint and desaturation), through the change log.
- Add `MaterialEffect`s to the active `PostProcessChain`, using stock materials or step 52's mod materials, with
  parameters through step 51.
- Survey first: which chain the game uses per level, and what Mirror's Edge's own effects are.

**Milestone:** self-test "Mirage engine post process". A mod raises bloom and adds a `MaterialEffect` tint; the probed
world pixel changes and the HUD pixel does not. Revert restores the level's settings exactly.

### 55. Lights (P1)

**Depends on:** 14, 15. **Cost targets:** stated per light, shadows on and off.

- Spawn `PointLightMovable` and `SpotLightMovable` from code and level layers; set colour, brightness, radius and cone
  (`SetLightProperties`); attach them to actors.
- Toggle and recolour the level's own toggleable lights, through the change log.
- To investigate: what the baked lighting lets dynamic lights reach (lightmapped static geometry versus dynamic
  primitives and their light environments), and what shadows cost.

**Milestone:** self-test "Mirage lights". A mod's moving spotlight lights a mod prop and the floor (probed pixels
brighter), a level light is toggled, and revert restores both.

### 56. Particles and decals (P2)

**Depends on:** 14, 15, 20 (traces).

- Spawn the game's particle systems (`EmitterSpawnable`, `EmitterPool.SpawnEmitter`) at a location or attached to an
  actor, with parameters; place decals (`DecalComponent`) at a trace hit.
- Mod-authored particle systems come from UE3-editor packages first. Building them from data waits for a user.

**Milestone:** self-test "Mirage particles". A mod spawns a game effect and a decal where a trace hits, and both are
gone after revert.

### 57. The game's UI scenes (P2)

**Depends on:** 31 (options menu), 12.

- A mod's own `UIScene`: from a package in the mod (authored in the UE3 editor), or built from stock widgets in code.
- A button inserted into a stock scene (the pattern `runtime/options_menu` uses) that opens the mod's scene.
- `UIAction_ConsoleCommand` routed to mod commands; HUD widgets from mods.
- Lift the options page's shortcuts: more than three sliders, more than one page, values saved.

**Milestone:** self-test "Mirage UI scene". A mod button in the main menu opens the mod's own scene, whose button runs
a mod command. Unloading the mod leaves the stock menu.

### 29. Cameras (P1)

**Depends on:** 14. A mod takes the camera (position, rotation, FOV, post process) with a priority and gives it back;
a crashed camera mod releases it. `camera_get` exists.

**Milestone:** self-test "Mirage camera". A third-person follow camera from a mod; the game's camera returns when the
mod lets go or unloads.

### 30. Audio and controllers (P1)

**Depends on:** 7, 22. Play WAV/OGG from a mod at a location or on the HUD through the game's audio device; replace a
`SoundCue` by path; read XInput and bind it to actions. **Cost targets:** decoding off the game thread; under 10 MB per
mod's loaded sounds.

**Milestone:** self-test "Mirage audio". A mod's sound plays at the game's volume, a replaced `SoundCue` plays the
mod's file, and a gamepad button triggers a mod action.

## Open gameplay and tooling work

### 27. Script environment: editor, REPL, debugger and profiler (P1)

**Status (2026-11-18): the profiler per mod, the Lua REPL, the Kismet node editor, the script editor and the level
editor's first feature are done; the Lua debugger, C# in the REPL, completion and native hot reload are not started.**

### 28. AI and enemies (P1)

**Status (2026-11-18): spawning from level layers and `actor_spawn` work, and behaviours hook `TdAIController.Tick`;
navigation is open, and the API and TAS sides are not started.** The engine's path builder runs in the game
(`runtime/navigation`), but only 168 of 369 points get reach specs, so the "Mirage path building" walk test is opt-in
until that is fixed.

### 50. Player-drivable vehicles (P1)

**Status (2026-11-26): milestone 1 built and checked offline, not yet run in the game.** Mirror's Edge ships UE3's
vehicle physics intact: `SVehicle` with PhysX wheel shapes (its natives and per-tick simulation are real code, not
stubs), DICE's `TdVehicle` and `TdVehicleSimCar` (UT3's car simulation), the `PlayerDriving` controller state, and a
rigged police car with a physics asset (`CookedPC/Vehicles/VH_NYC_PoliceVehicles.upk`) that the game only uses in a
cutscene. No new ABI is needed: a mod's UnrealScript class extends `TdVehicle`, and Lua spawns it and calls
`TryToDrive`/`DriverLeave`. [ADR 0011](../../.memory/decisions/0011-vehicles-engine-svehicle.md)

1. **A car drives** (`tests/mods/vehicle-test`, self-test "Mirage vehicles"). `MirageCar.uc` on the police car rig,
   a chase camera (DICE's needs a camera socket the mesh lacks) and exit positions beside the doors. The test passes
   only if all four wheels touch the ground, the real drive key puts the controller in `PlayerDriving`, 2 s of the real
   forward key move the car more than 200 units along its nose, forward plus right turns it more than 10 degrees, the
   key again leaves Faith walking within 800 units, and switching the module off removes the car. Done offline: mod
   classes may now name content in CookedPC's subfolders (the class compiler searched only its top level), and
   `mirage mod check` compiles `.uc` classes. Left: the run, tuning, a frame-time number for one car.
2. **More bodies.** A physics asset generated for a rig without one: one box on `root` sized from the mesh's bounds,
   built like the skeletal mesh copies. First target: the police van (`VH_PoliceVan_01`, same bones as the car, no
   physics asset). Then a mod's own rigged glTF car (`root`, a body bone and four wheel bones). Needs `RB_BodySetup`
   and `PhysicsAsset` authoring (`unreallib-gaps`).
3. **Around the car.** Engine and tyre sounds (`EngineSound`, `SquealSound`, after 30), the driver seen in the seat
   (`CharacterSeatSocket`, an animation), passenger seats (`TdVehicleSeatPawn`), an example mod and its docs page.

### 32. Engine-level hooks: functions in the executable (P2)

**Status (2026-11-14): done in minimal form** (`symbols.toml`, `detour_symbol`, mid-function hooks). Steps 52 and 53
add the renderer's symbols.

### 35. Tooling and docs for mod authors (P2)

**Status (2026-11-22): in progress.** `mirage new` (Lua, C#, native, content), `mirage mod check|build|package|install
|test` and the generated API reference work. Left: the gameplay walkthrough, the determinism lint, and a docs page per
engine step as it lands.

### 36. Memory and budgets for many mods (P2)

Each subsystem's peak and steady address space is attributed (`runtime/mem`) and reacts to `MEMORY_PRESSURE`. Render
targets, model packages and textures from steps 51–56 are included as they land.

### 37. Safe mode, bisection, conflicts and permissions (P2)

**Status (2026-11-15): done for safe mode and conflicts; bisection and permissions are not started.**

### The level editor, a feature every stage

Every stage from 27 on also finishes one level-editor feature, with a self-test that drives it like a user.

1. Layer actors: done.
2. Gizmo and picking: done for translation. Left: rotate and scale handles, and snapping to surfaces.
3. Properties: live editing through reflection.
4. Class browser and pieces.
5. Undo and redo through the change log; multi-select; copy and paste.
6. Kismet on the selected actor.
7. The play-test loop: checkpoints, objectives and routes placed visually.
8. Sublevels and new maps.
9. Editor camera: done. The game's own view, taken over (`level_editor/camera.h`): right mouse to look, WASD and Q/E to fly, F frames the selection.

During the engine steps: material assignment (51), lights (55) and particles (56) placed from the editor.

### Performance, a system every milestone

Every milestone from 31 on also lands at least one major performance system, beside its level-editor feature. A system
counts when it removes work or memory the game or Mirage pays today, and its self-test records the number before and
after (frame time at the 62 fps cap, milliseconds of a hitch, or megabytes), on the same map and preset. A cache or an
option nobody turns on does not count.

1. **31, frame-time capture and mesh-only copies.** Self-tests record frame time (median, 99th percentile and the worst
   frame) over a fixed window, so every later system is measured the same way. A swapped skeletal mesh loads alone
   (`models::BuildSkeletalPackage`), its materials and sockets imports of the original package, instead of a copy of
   the whole package (~10 MB of address space each).
2. **51, material parameter batching.** Parameter writes collect in a dirty set and reach the render thread once a frame;
   instances a mod creates come from a pool and go back to it, so animating a colour costs no allocation.
3. **54, post-process pass skipping.** A mod pass with nothing to do (strength 0, its owner paused, its effect hidden)
   is left out of the chain, and passes that sample only the scene colour can run at half resolution.
4. **53, render-target pool.** Render targets are reused by size and format across mods and frames, counted in the
   owners' budgets, and freed when a level unloads; render-thread commands from one frame go in one batch.
5. **52, shader cache.** Compiled mod shaders are kept on disk by the hash of their source and the game's shader
   version and compiled ahead in the background, so a material never hitches the frame it first draws.
6. **55, light culling.** Mod lights out of view or beyond their radius are turned off, and shadow-casting lights are
   capped by distance, so a level with many mod lights pays for the ones that matter.
7. **56, emitter pooling.** Emitters and decals a mod spawns repeatedly come from a pool, with LOD by distance.
8. **57, UI scenes built once.** A mod's UIScene is built on first open and kept, not rebuilt on every open.

### A weak feature, refactored and improved every milestone

Every milestone from 31 on also takes one existing feature that is lacking, refactors its code (behaviour kept, its
self-test green before the improvement starts, as `../refactor-plan.md` asks: the refactor and the improvement in
separate commits), then improves it. The feature is chosen on evidence: a failing or flaky self-test, a `shortcut:`
comment, a file `docs/refactor-plan.md` names, or a gap a mod author hit. The improvement gets a self-test step or a
new check in an existing one. Chosen so far:

1. **31, the options menu.** It shows the first three sliders of all mods on one borrowed audio page, and hides the
   description label (`shortcut:` in `runtime/options_menu.cpp`). Refactor: page building apart from the hooks.
   Improve: a page per mod, any number of sliders, the mod's own description of the focused slider.
2. **51, custom animation.** Self-test "Mirage custom animation" fails: the installed copy doesn't play back what was
   baked. Refactor the bake and install path into one function of files in, files out with a unit test, then fix it.
3. **54, the self-test.** `selftest.cpp` is 11,211 lines (`../refactor-plan.md` phase 2): one file per area under
   `selftest/`; then "Mirage blink" (fails in full runs, passes alone) waits on state instead of time.
4. **53, one source for each API entry** (`../refactor-plan.md` phase 3): adding a mod function stops touching six
   places by hand.

Later milestones choose theirs at the start of the stage, from the same evidence.

## Deferred

Not planned until the engine systems land. Their numbers stay reserved.

| Step | Was | Why deferred |
|---|---|---|
| 10 | Tooling, docs, distribution | Split into 35 and 40 |
| 19 | Kismet editor and debugger | The node editor exists (27); the debugger waits for a user |
| 24 | Mod state under the TAS | The TAS lives in Mirror's Edge Menu; Mirage keeps `STATE_RESTORED` |
| 25 | Gameplay workspace and a course | Mirror's Edge Menu's |
| 33 | Services between mods | `share_set/get` covers today's needs |
| 34 | C# parity | A rule: every step ships C#, not a step |
| 38 | Save games and mod data | No user yet |
| 39 | Localization | No user yet |
| 40–49 | Distribution, profiles, game builds, multiplayer, external control, leaderboards, offline testing, reports, photo mode, ABI v2 | Ecosystem, after the framework |

## Order

```
31 (finish) ─► 51 ─► 54
52's investigation ─► 52 ◄─ 51
32 (renderer symbols) ─► 53 ─► 52 (c)
14, 15 ─► 55 ─► 56
31 ─► 57          14 ─► 29          7, 22 ─► 30
```

**Sequence:** finish 31 → run 52's investigation (cheap, and it decides 52's scope) → 51 → 54 → 53 → 52 → 55 → 56 →
57. Cameras (29) and audio (30) come in when a step needs them. Platform steps (35–37) grow alongside.

## Testing

- **Unit tests** (`../../tests`, `uv run mirage test`): everything that runs without the game.
- **In-game self-tests** (`../../loader/src/selftest.cpp`, `uv run mirage game-test`): the only proof that an engine feature
  works. They check state that only the feature can cause, and for rendering also probed pixels. They wait on state,
  not tick counts.
- **Test mods** (`../../tests/mods`): one per capability. Game packages they need are copied from the install, never
  committed.
- **Benchmarks** (`../../bench`, `mirage bench`): costs measurable without the game.

## Measured costs

| What | Cost | Where |
|---|---|---|
| Unhooked script function | 0.7–0.8 ns | Step 6 |
| Call through ProcessEvent | 0.18 µs | Step 6 |
| Native hook / Lua hook | +0.28 µs / +1.12 µs | Step 6 |
| Lua module tick | 20–30 µs (release) | Step 9 |
| Symbol scan at start | 26 ms (release) | Step 32 |
| Kismet read, Prologue | 7.8 ms (release) | Step 18 |
| 500 line traces | 0.70 ms (release) | Step 20 |
| Model build (Suzanne) | 0.35 s, on a worker | Step 31 |
| Texture encode, 1024² DXT5 chain | 8.0 ms (threaded) | `../../bench/bench_textures.cpp` |
| .NET runtime | ~89 MB address space when a C# mod exists | Step 34's notes |

## Risks

| Risk | Severity | Mitigation |
|---|---|---|
| 32-bit address space: packages, render targets, textures, .NET | H | Budgets per subsystem; nothing allocated while off; load only what a mod uses (the arms copy is the counter-example) |
| The game cannot compile material shaders at runtime | H for 52 | Investigate first; offline shader maps (b) or D3D9 shader replacement (c) |
| Shader compile hitches on first draw | M | Compile off the game thread or ahead of time; cache on disk |
| Render-thread work touches UObjects, or game-thread work touches D3D | H | Snapshots handed between threads, as `debug_renderer` does |
| D3D9 device reset loses mod resources | M | Lost-device and reset hooks for every resource (as `postfx`) |
| Intermittent engine crashes (`+0x14B7C18`, `+0x74D433`) | M | Keep minidumps; investigate `+0x14B7C18` in step 53 |
| Dynamic lights do not reach lightmapped geometry | M for 55 | Survey first; scope the milestone to what the engine lights |
| A mod's change cannot be reverted | H | Only API writers, all through the change log |

## Decisions

- Lua 5.4 compiled as C++ (2026-11-09). `mod.toml` with settings declared in it (2026-11-10, 11-11). C# on .NET 10 x86
  through hostfxr (2026-11-11).
- Kismet is the game's own: Mirage edits UE3 sequences and adds no parallel graph system (2026-11-13).
- Every change a mod makes goes through one change log (2026-11-13).
- Model conversion (assimp) stays in the CLI, out of `Mirage.dll` (2026-11-18).
- Rendering work uses the engine's own systems (material instances, `PostProcessChain`, light components, `UIScene`s)
  first, and the D3D9 level only where the engine has no hook (2026-11-24).
- The plan focuses on engine systems; ecosystem steps are deferred and keep their numbers (2026-11-24).

## Open questions

- Does the shipping executable compile material shaders, and can a mod package carry shader maps? (Step 52.)
- Where is scene depth on SM3, and is it readable from an effect? (Step 53.)
- Which renderer functions mark the frame points, and are they stable symbols? (Steps 32, 53.)
- Which `PostProcessChain` does each level use? (Step 54.)
- What can dynamic lights affect in lightmapped levels? (Step 55.)
- Why do only 168 of 369 navigation points get reach specs? (Step 28.)
