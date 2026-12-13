---
name: mirage-mod-tools
description: Plan and build new developer tools that make writing Mirage mods for Mirror's Edge easier - CLI commands, in-game editors and inspectors, checks that catch mistakes before the game starts, templates, editor integration, faster iteration loops. Use whenever the user wants better mod tooling, says modding is slow, tedious or error-prone, asks "what tool would help mod authors", "make it easier to debug/test/write mods", "add a command that...", "an in-game tool for...", or picks up plan step 35 (tooling and docs for mod authors). Finds real friction first, lets the user choose, then builds the tool in the layer that owns it.
---

# New tools for Mirage mod authors

The goal is less time and fewer mistakes between "I want a mod that does X" and a working, shareable mod. A good tool removes a step, catches a mistake earlier (offline instead of in game, at save time instead of at runtime), or shows something an author would otherwise guess at. Read `.memory/INDEX.md`, `.memory/tooling.md`, `docs/mod-authoring-ai.md` and `docs/getting-started.md` first, and the plan's step 35 (`docs/plan/mirage-plan.md`).

## 1. Know what exists

Don't build a second version of a tool. Check:

- **CLI** (`uv run mirage --help`, `tools/mirage_tools/`): `new`, `mod check|build|install|test|package`, `check`, `sdk-browse`, `index`, `assets`, `model`, `api`, `docs`, `repl`, `inspect-diff`, `dev-test`.
- **In-game** (`loader/src/features/`): Mod Manager (with per-mod profiling), Object Inspector, Console and REPL (`repl_pipe` for an external terminal), Kismet editor, script editor, level editor, animation browser, memory profiler, crash reporter, self-test window. Mods hot-reload on save.
- **Generated**: the API reference (`mirage docs api`), and LuaLS definitions and bindings from `mirage api generate`.
- **The companion process** (`companion/`, `.memory/decisions/0010-companion-process-ipc.md`): x64, for heavy data and background work outside the game's 32-bit address space.

## 2. Find the friction, with evidence

Walk the author's path and note where it hurts: idea, scaffold, finding the API or class, writing, running, seeing what happened, debugging, changing and reloading, testing, packaging and sharing. Evidence beats opinion:

- **Do a real task.** Build a small mod end to end (the `mirage-new-mod` skill) and count the steps, the waits, the game launches, and the places you had to read engine source or guess.
- **Repeated code.** The same helpers re-written across `mods/`, `examples/mods/` and `tests/mods/` (vector math, game-thread queueing, cleanup bookkeeping) mean a missing library or binding.
- **Mistakes found late.** An error that only appears after launching the game (a `.uc` that doesn't compile, a wrong class path, a missing asset, a threading mistake) is a candidate for an offline check. Example: today a mod's UnrealScript class compiles only inside the game, although UnrealLib's compiler could check it offline.
- **History.** Past sessions (claude-mem search, deja recall, `.memory/sessions/`), plan step 35's leftovers, and support questions the docs don't answer.

## 3. Propose and let the user choose

For three to five candidates, give the friction it removes (with the evidence), what the author does before and after (steps, time, launches), where it would live (step 4), and a rough cost. Rank by time saved times how often it happens, plus whole classes of mistakes prevented. Recommend one or two, then ask with `ask_question` which to build. Don't start before the user chooses.

## 4. Put it in the layer that owns it

| Kind of tool | Lives in | Notes |
| --- | --- | --- |
| Offline check, generator, converter, packaging | The `mirage` CLI: a module in `tools/mirage_tools/`, registered in `cli.py` | Works without the game. Reuse UnrealLib, the SDK, the content index and `modcheck`. Exit codes CI can use. Unit tests in `tools/mirage_tools/tests` |
| Seeing and changing live game state | An in-game feature in `loader/src/features/<category>/`, with an option in `cmake/Features.cmake` | ImGui on the render thread only. Read and write UObjects on the game thread and copy results across. Undo edits through the change log |
| Something mods call | The runtime API | Follow the `mirage-abi-feature` skill: append-only ABI, Lua and C# bindings |
| Heavy data or long background work | The companion process | Append-only `companion_protocol.h`; nothing on the game's 32-bit heap |
| A better start or better guidance | `tools/mirage_tools/templates/`, the authoring docs, generated LuaLS definitions | Often the cheapest fix |

Prefer extending a tool that exists to adding a new one. A new option in `mirage mod check` beats a new command, and a new panel in the Object Inspector beats a new window. Keep the tool working for every mod kind it applies to (Lua, C#, native, content), and say so if it doesn't.

## 5. Build and prove it

1. Implement following `.memory/conventions.md`. Build with `uv run mirage build`. Run the Python tests (`uv run python -m unittest discover -s tools/mirage_tools/tests`) and the unit tests (`uv run mirage test`).
2. An in-game tool gets a self-test step (use the `mirage-selftest` skill). Game launches need the user's go-ahead.
3. **Prove the value.** Redo the task from step 2 with the new tool and report before and after: steps, waits, launches, and mistakes caught. If it doesn't beat the old way, say so instead of shipping it.
4. Document it where authors look: `docs/getting-started.md` or `docs/mod-authoring-ai.md`, the command's `--help`, and the plan's step 35 status. Update `.memory/tooling.md` if the tooling map changed.

Report what was built, where it lives, the before and after, and anything not verified. Commit scoped milestones only when the user asks; never push.
