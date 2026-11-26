# Mirror's Edge Tweaks and other tools in the game folder

[Mirror's Edge Tweaks](https://github.com/softsoundd/MirrorsEdgeTweaks) is a separate program that changes the game's
files before the game starts. Mirage and Tweaks can share an install. Mirage doesn't talk to Tweaks; it notices what Tweaks
left in the game folder and keeps out of its way.

## How the two overlap

| What | Tweaks | Mirage |
| --- | --- | --- |
| `MirrorsEdge.exe` | Patches code (jumps into a code cave, flag and constant changes) and adds a `.cave` section that records the game version | The installer sets the Large Address Aware flag and keeps `MirrorsEdge.exe.mirage-backup`; at run time it scans the exe for patterns |
| Cooked packages | Edits `Engine.u` and `TdGame.u`, installs `MirrorsEdgeTweaksScripts.u` and exec scripts | Never writes the game's packages; redirects the game's opens to copies built from whatever is on disk |
| Direct3D 9 | Can install DXVK or RTX Remix as `Binaries\d3d9.dll` | Hooks the game's device (EndScene, Reset) for its menu and overlays, whichever `d3d9.dll` made it |
| `dinput8.dll` | Not used | The loader |
| Audio | Can install an OpenAL Soft proxy (`OpenAL32.dll`, `soft_oal.dll`) | Not used |

Nothing in this table is a file both of them write. The one place their changes can meet is the exe's code, so that is
where the layer does something.

## What Mirage does

1. **Looks and logs.** At start-up `mirage.log` gets a `Compat:` block: whether `MirrorsEdge.exe` has Tweaks' cave (and the
   game version recorded in it), whether Tweaks Scripts are installed, which `d3d9.dll` is in `Binaries`, and whether the
   HRTF proxy is there. A report that something doesn't work next to Tweaks should include that block.
2. **Skips the code cave when scanning.** The cave is executable and holds copies of instructions Tweaks moved out of the
   game's code. A pattern that matches such a copy is not the game's function, so symbol lookup and `game::FindPattern`
   ignore matches inside it. A symbol that is only found in the cave is reported as such instead of being hooked.
3. **Lets a mod name the tools.** Ids that start with `external.` in a mod's `[dependencies]`, `[optional]` or
   `[incompatible]` table refer to tools found in the game folder:

   | Id | There when |
      | --- | --- |
   | `external.tweaks` | The exe has Tweaks' cave, or Tweaks Scripts are installed |
   | `external.tweaks-exe` | The exe has Tweaks' cave |
   | `external.tweaks-scripts` | `TdGame\CookedPC\MirrorsEdgeTweaksScripts.u` exists |
   | `external.d3d9-wrapper` | There is a `Binaries\d3d9.dll` of any kind |
   | `external.dxvk`, `external.rtx-remix` | That runtime is the `d3d9.dll` |
   | `external.openal-hrtf` | `Binaries\soft_oal.dll` exists |

   They behave like mods without a load order: a missing required tool leaves the mod out with the reason shown in the
   mod manager, an incompatible one that is present does the same, and an optional one never does. Versions are always
   `1.0.0` (the ids say that something is installed, and Tweaks' own version isn't recorded in the game folder), so use `*`.
   No mod can have one of these ids.

```toml
id = "my-hud"
version = "1.0.0"

[incompatible]
"external.tweaks-scripts" = "*"      # replaces the HUD class this mod patches

[optional]
"external.rtx-remix" = "*"
```

## Limits

- **The tools are found by their files.** The cave by its section name (or, in an exe with no room for a section header, by
  the version tag Tweaks writes at the end of `.text`), the scripts by the package, the runtimes by markers in
  `d3d9.dll` and by `.trex` / `NvRemixBridge.exe`. A DXVK build without any of the option names Mirage looks for counts as
  another wrapper. `d3d9.dll`, `soft_oal.dll` and the cave's section name can belong to something else.
- **Hook sites are not compared.** Tweaks patches a few places in the renderer, the log and the file serializer. If a
  Mirage symbol's pattern overlaps one of them it fails to match; the log then names the symbol (`Symbols: <name>: not found`)
  and, together with the `Compat:` block, says what to report. Nothing maps the two sets of addresses to each other.
- **Scripts that replace classes.** Tweaks Scripts set `HUDType` and `PlayerControllerClass` to subclasses. A script patch
  or hook on a base-class function does not run for a subclass that overrides it without calling the parent. Declare
  `external.tweaks-scripts` as `[incompatible]` (or `[optional]` and test) for mods that depend on those classes.
- **Uninstalling Mirage** puts the exe back only if it is still exactly the backup with the 4 GB flag; an exe Tweaks has
  patched since is left as it is (with the flag), and the backup is removed.
- **The overlay.** Mirage draws its menu through the game's device, so with RTX Remix it goes through Remix. The log says
  so; Mirage does not switch the menu off.

The code is in `loader/src/compat/` (`tweaks.*` reads the folder and is tested without the game, `compat.*` runs it in the
game); the tests are `tests/test_compat.cpp` and the `ResolveExternal` cases in `tests/test_resolve.cpp`.