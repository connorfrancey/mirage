# Getting started: your first Mirage mod

A Mirage mod is a folder with a `mod.toml` and what it runs: a Lua file, C# files, a native DLL, or content (textures,
level additions, maps). This page takes one from nothing to running in the game. You need Mirror's Edge (PC) with
Mirage installed (`mirage install-game`, or the installer), and this repository with its `mirage` tool
(`uv run mirage ...`).

## 1. Make it

```
uv run mirage new my-mod --lang lua
```

`--lang` picks the template:

| | What it is | Build |
|---|---|---|
| `lua` | `src/main.lua`: no compiler, saved files reload in the game | none |
| `cs` | `src/main.cs`, a C# script: compiled by the game when the mod loads | none (no .NET SDK needed) |
| `native` | C++ with its own CMake project, against the mod API headers only | `mirage mod build` (MSVC or clang-cl, x86) |

The folder is a project:

```
my-mod/
  mod.toml          its id, version, the Mirage versions it is for, its settings
  README.md         what it is, and the commands below
  src/              its code: main.lua (more files with require("name")), .cs files, or the C++ sources
  content/          data the game uses: textures, meshes, property overrides (content/README.md)
  .gitignore
```

Its code makes one module: a switch in the menu's **Mods** category, with a setting from `mod.toml`, one made in code, and a
tick that reads the player. A mod made before this layout (main.lua or main.cs at the top of its folder) still loads.

## 2. Install it

```
uv run mirage mod install my-mod
```

It is checked the way the runtime reads it (`mirage mod check` on its own), built when it is native, and copied into
the game's `Binaries\mirage\mods\my-mod`. Settings the game saved there (`config.toml`) are kept across installs.

Start the game and press **Insert** to open Mirage. Select **Mods** in the sidebar and turn on your module, or press
**Ctrl+F** to find it by name. **Misc → Mod Manager** lists installed mods by name, including their version,
registered modules and log entries. Newly published modules appear in their declared category automatically.

Open **Misc → Object Inspector** to browse live game objects, test reversible property edits, and copy access code into a mod. [Object Inspector guide](object-inspector.md)

## 3. Change it

With `hot_reload = true` in `mod.toml` (the templates have it), a change reloads the mod while the game runs:

- Lua and C# scripts: edit the file in the installed folder, or edit yours and run `mirage mod install` again.
- Native: `mirage mod install` rebuilds it; the runtime runs a copy of the DLL, so the new one replaces it.

The mod's log lines are in `Binaries\mirage\logs\mirage.log`, prefixed with `[mod my-mod]`.

## Check a mod offline

Use `uv run mirage check my-mod` for manifest, loader compatibility, Lua, settings, and content diagnostics. Use `--all` to discover mods below the current directory and `--json` for editor or CI output. Lua SDK warnings cover accesses with a known receiver. Dynamic names may need a live check. The regular Mirage build provides the Lua 5.4 parser and version-range checker. `mirage mod install` runs the checks before building or copying the mod. `--no-check` skips the extended preflight.

## Try changes in the live console

With a level loaded, open **Insert → Misc → Console** or the **Console** tab in Mod Manager. Enter `mirage.world().WorldGravityZ` to read gravity. Use **Ctrl+Enter** to add a line and **Run** to submit the chunk. The console shows the result, `print` and `mirage.log` output, and Lua errors.

The console has its own Lua state and persists across mod reloads. Primitive writes to supported live properties are grouped into one transaction per command. A failed command rolls back its own writes. Use `:revert` for the latest write command or `:revert all` for the session. Closing Console reverts its edits. The console exposes live object selectors and properties through its own restricted `mirage` table.

To use the terminal client on Windows, enable **Allow local REPL** in Console’s module settings, open Console, then run `uv run mirage repl`. Use `--pid` when more than one game is running. The pipe accepts local connections from the game’s Windows account, and the setting starts disabled. Use `:paste` and `:end` for a multi-line command or `--eval` for one command.

## 4. Share it

```
uv run mirage mod package my-mod
```

makes `dist/mods/my-mod-<version>.zip`: the mod as it is installed. Unzipped into another player's `Binaries\mirage\mods`,
it works the same.

## What a mod can do

- **The API**: [api-reference.md](api-reference.md), generated from `loader/include/mirage/api.h` (`mirage docs api`).
  Lua has it as `mirage.*`, C++ as the `mirage::` wrappers (`mirage/mirage.hpp`), C# as `Mod`, `Module` and
  `GameObject`.
- **The game's classes**: the generated SDK (`sdk/`) with the decompiled UnrealScript next to each class header: the
  reference for property paths (`pawn.Location.Z`) and the functions a mod can hook or call.
- **Examples**: `examples/mods/` (hello in each language, a script patch, a retexture, a bounce pad written in
  UnrealScript) and the self-test's own mods in `tests/mods/` (hooks, world access, classes, level additions).
- **Input actions and moves**: `[actions.<name>] key = "Q"` in `mod.toml` gives the mod an `action` event when the
  game gets that key (a TAS's replayed input too); `move_register` (Lua `mirage.move`) adds a move of the mod's own
  that the game runs like its own ones (`tests/mods/double-jump` is a double jump in a page of Lua).
- **More**: [csharp-mods.md](csharp-mods.md) (C# in depth), [mod-classes.md](mod-classes.md) (new UnrealScript classes).

## When it goes wrong

- A crash in your mod's code stops your mod, names it in the log and the mod manager, and it isn't loaded at the next
  start until you allow it again there. A crash of the game shows the crash window: what happened, where, the likely
  cause, both call stacks; "Copy the report" gives it all.
- `mirage mod check` says what the runtime would refuse in `mod.toml` before you start the game.
- **Safe mode**: a start that crashes before the main menu is up (in a way no mod's crash record explains)
  makes the next start load no mods, and the mod manager says why; holding Shift as the game starts does the same on
  purpose. The start after that is a normal one.
- **Conflicts**: before any mod loads, the runtime reads what each one touches (the properties `defaults.toml` writes,
  the textures it replaces, the Kismet ops it sets, the functions its Lua and C# patch, hook or inject into, its
  action keys) and lists where two overlap, in the log and at the top of the mod manager.
