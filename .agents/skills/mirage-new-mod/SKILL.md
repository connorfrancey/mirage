---
name: mirage-new-mod
description: Create a new Mirror's Edge mod for Mirage - Lua, C# script, native C++ or content-only - from idea to a checked, built, installed and verified mod. Use whenever the user wants a new mod, a gameplay tweak, a HUD, a replaced texture/sound/mesh/animation, a new first-party mod under mods/, an example under examples/mods, or a fixture under tests/mods, even if they just say "make Faith jump higher" or "I want a mod that ...". Also use when copying or forking an existing mod under a new id.
---

# New Mirage mod

A Mirage mod is a folder with a `mod.toml` plus Lua, C#, a native x86 DLL, or game content. The authoring guide `docs/mod-authoring-ai.md` is the authority: read it before writing, and `.memory/mod-system.md` for lifecycle. Verify API names against source, not memory: the bindings change every milestone.

## 1. Decide where the mod lives

Ask if it isn't obvious. The location changes the rules.

| Location | What it is | Extra rules |
| --- | --- | --- |
| `mods/<id>/` | First-party: embedded in the menu DLL (`cmake/EmbedMods.cmake`), written out at startup | Public API only (the embed step fails on internal headers). Native ones need `CMakeLists.txt` with `mirage_native_mod(...)` (`cmake/FirstPartyMods.cmake`). Ships to every player. |
| `examples/mods/<id>/` | Teaching example | Small, commented, one idea each. |
| `tests/mods/<id>/` | Self-test fixture | Header comment in `mod.toml` names the step that uses it; see the `mirage-selftest` skill. |
| Anywhere else | The user's own mod | Nothing extra. |

## 2. Pick the smallest mechanism

Content files beat code. Lua beats C#. C# or native only when an existing project or a required interface needs it.

- **Content** (`content/`): class-default overrides, texture/sound/mesh/animation replacement, level additions. No code runs, so nothing to clean up. Model: `examples/mods/high-steps`, `examples/mods/retexture`.
- **Lua**: input, callbacks, UI, dynamic behavior; saved files hot-reload. Model: `examples/mods/hello-lua`, and `examples/mods/tech-demo` for a multi-system mod with cleanup and tests.
- **C#** (`main.cs`, compiled in game) or **native** (own CMake project, x86, against `loader/include/mirage`): only when needed.

Before calling an API, confirm it exists: Lua surface in `loader/src/runtime/mods/mod_lua.cpp` and `loader/src/runtime/lua/lua_*.cpp`; C ABI in `loader/include/mirage/api.h` (`docs/api-reference.md`); game classes with `uv run mirage sdk-browse <Class>` or the SDK headers. If the mod needs something the API lacks, stop and use the `mirage-abi-feature` skill instead of reaching into internals.

## 3. Scaffold

```sh
uv run mirage new <id> --lang lua|cs|native|content --dir <parent> --name "<Name>" --description "<one line>"
```

The id is lowercase and hyphenated, unique across installed mods. Keep `version` semver and `mirage = "^0.1"` (or whatever the templates currently use). Replace the template's example code; keep its layout (`src/`, `content/`, README).

## 4. Write it

- Declare rebindable keys as `[actions.*]` and player options as settings in `mod.toml` rather than hard-coding them (see "Declare actions and settings" in the authoring guide).
- Read engine state only in game-thread callbacks; draw only in `on_render`. Don't keep player or actor proxies across ticks.
- Everything the mod creates - hooks, subscriptions, spawned actors, property changes - must be undone on disable and unload. Use the binding's reversible change/transaction where one exists (`mirage.revert`). A mod that leaves the game changed after being turned off is broken even if it "works".
- Put pure logic in testable functions and register `mirage.test(...)` for it.
- Generated assets keep their generator script beside them (for example `make_content.py`). Never commit files copied from the game install.

## 5. Verify

```sh
uv run mirage mod check <folder>
uv run mirage mod build <folder>
uv run mirage mod install <folder>    # changes the game install: ask first
uv run mirage mod test <folder>       # launches the game: announce it first
```

`mod install` and `mod test` touch the real game, so get the user's go-ahead and tell them before the window opens. Then ask them to check in game what tests can't: visible behavior, disable and re-enable, hot reload, a checkpoint restart, a level change. For a first-party mod also run `uv run mirage build` (it re-embeds `mods/`) and the self-test via the `mirage-selftest` skill.

## 6. Hand off

Report the folder, mod kind, how to enable and remove it, what it changes (files, properties, classes), each check you ran with its result, and anything still waiting on an in-game look. Update `examples/mods/README.md` or the docs if you added an example. Commit only when asked; never push.
