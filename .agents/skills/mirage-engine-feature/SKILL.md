---
name: mirage-engine-feature
description: Find, research and implement a capability that Unreal Engine 3 has but Mirage doesn't expose yet - after proving Mirror's Edge's modified UE3 (build 3716, licensee 43) really contains and runs it. Use whenever the user asks what engine features Mirage is missing, wants mods to do something "the engine can do" (vehicles, cloth, fractured meshes, scene captures, matinee, splines, constraints, emitters, new actor types), says "find the next big feature", "what else is in UE3", "unlock X from the engine", or picks a deferred plan step like player-drivable vehicles. Prefers features that make new kinds of mods possible over small conveniences.
---

# New engine feature for Mirage

Mirror's Edge runs a licensee-modified UE3: `GEngineVersion` 3716, package version 536, licensee 43, cooked for shipping. The 3717 reference source is the closest public UE3, but DICE removed, stubbed and changed things. A feature only counts as present when the shipped game has the classes, the native code runs, and it works at runtime. Read `.memory/unreal-engine.md` and `.memory/INDEX.md` first.

The goal is a capability mods could not have before: a new kind of mod, not a nicer wrapper around something already reachable. Before committing to a feature, answer "what mod becomes possible that is impossible today?" If the answer is "the same mod, slightly easier", pick something else.

## 1. Find candidates

1. Run the gap scan. It lists engine class families in the shipped SDK that no Mirage code mentions:
   ```sh
   python .agents/skills/mirage-engine-feature/scripts/gap_scan.py --top 40
   python .agents/skills/mirage-engine-feature/scripts/gap_scan.py --package Engine --grep vehicle
   ```
   It matches names, so it's a starting list. Confirm a hit by reading Mirage's API (`loader/include/mirage/api.h`, the Lua bindings in `loader/src/runtime/lua/`) before calling it missing. `uv run mirage api coverage` answers a different question: how much of a known type the Lua bindings expose.
2. Check the plan, `docs/plan/mirage-plan.md` (including the Deferred table, such as 50, player-drivable vehicles) and `.memory/roadmap.md`. A feature already planned, or deferred behind prerequisites, should be built in that order or the user should know it isn't.
3. Rank candidates by what they unlock. Weigh the new kinds of mods, the shipped content that already uses it (cheaper and proven), and the risk.

Present the user with three to five ranked candidates and a recommendation before deep research. Each needs one line on the new mod kind and one on the evidence it is in the game.

## 2. Prove Mirror's Edge has it

Treat every layer as a separate fact. A feature can pass one layer and fail the next.

| Layer | How to check | What a fail looks like |
| --- | --- | --- |
| Classes and layout | `sdk/include/sdk/*.hpp` (generated from the game), `uv run mirage sdk-browse <Class>` | Class absent, so DICE cut it |
| Script logic | Decompile with UnrealLib: `UnrealScriptDecompiler.exe "<CookedPC>\Engine.u" -s <CookedPC> -c <Class> --stdout` (see the decompiled-script memory for paths) | Functions empty or returning early, Td overrides that disable it |
| Native code | Ghidra MCP on `MirrorsEdge.exe`. Find `int<Class>exec<Fn>` strings, then the native table and the function body. REIA names (`reia kb export <Name>`, in `C:\ai\mirage-re`). Compare with the 3717 source in `C:\ai\mirage-re\reference` | Native is a stub (`return 0`), missing from the table, or PhysX path compiled out |
| Content | `python tools/pkg_query.py find --class <Class> --unique`, `python tools/pkg_query.py object <Path> --tree` (`build/packages.sqlite`, no game install read needed) | No shipped asset uses it. Not fatal, but no reference setup to copy, and an untested engine path |
| Runtime | Spawn or find one in game through the Lua REPL or Console, read its properties in the Object Inspector, watch it tick | Spawns but doesn't simulate, render, or respond |

Use the 3717 source to understand how a feature works. Verify each claim against the binary. Never copy engine source into Mirage. Package versions 531 to 536 are DICE's own, so serialization of anything new may differ.

Write the findings in a note before implementing: what exists, what is stubbed, which natives were confirmed and where, what the content uses, and what was only inferred. In-game checks need the user's permission and an announced launch.

## 3. Design the smallest end-to-end path

Pick the lowest layer that makes the capability real, and reuse what Mirage already has:

- **UnrealScript classes** (`loader/src/runtime/content/class_source.h`, `docs/mod-classes.md`). A mod's `.uc` can often subclass the engine class directly (`class MyCar extends SVehicle`). Then Mirage only needs the missing glue: assets, input, camera, a spawn path.
- **Content pipeline**: models (`mirage model --convert`, skeletal meshes as of step 31), textures, sounds, level layers.
- **Existing runtime APIs**: physics, actors, triggers, movers, animation, cameras, Kismet. Extend these before adding a new area.
- **New ABI surface**: only for what mods of every language need and can't reach otherwise. Follow the `mirage-abi-feature` skill.
- **Engine hooks** (`symbols.toml`, MirageHook): only when a native has to be fixed or observed. Confirm a symbol before hooking it, because one-literal REIA names are 0.6 confidence.

Keep the threading rules: UObjects and engine changes on the game thread, ImGui on the render thread. Everything a mod creates must be undone on disable and unload. Write the design up as a plan step in `docs/plan/mirage-plan.md` with acceptance criteria, and get the user's agreement before building a multi-week feature.

## 4. Build and prove it

1. Implement in layers. Build with `uv run mirage build` and run `uv run mirage test`.
2. Add a fixture mod in `tests/mods/` that does the new thing (use the `mirage-new-mod` skill), plus a self-test step whose assertions only pass if the engine feature is really working (use the `mirage-selftest` skill). For a vehicle, the test is that the car moves under input and its wheels touch the ground. Spawning one isn't enough.
3. Add an example in `examples/mods/`, and the authoring docs, so mod authors can find the feature.
4. Measure the cost if it runs every frame (use the `mirage-perf` skill). Milestones need a performance number.

## 5. Record

Update `.memory/unreal-engine.md` with the verified engine facts (addresses, stubs, licensee changes). Add a decision record in `.memory/decisions/` for the approach and its alternatives, and update the plan step's status. Report what is verified in game, what rests on data checks only, and what was inferred from the reference source. Commit scoped milestones only when asked, and never push.
