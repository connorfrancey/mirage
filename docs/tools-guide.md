# Mirage tools guide

This guide maps the tools in the Mirage checkout to the jobs you use them for. Run commands from the repository root. Prefix each command with `uv run mirage`. This uses the checkout's Python environment and avoids relying on a separately installed Mirage CLI.

## Find the command you need

Ask the CLI for current command and option names with `uv run mirage --help`, or ask a command with `uv run mirage <command> --help`.

| Goal | Command |
| --- | --- |
| See checkout, toolchain, and build information | `uv run mirage info` |
| Configure the loader build | `uv run mirage configure` |
| Build the loader | `uv run mirage build` |
| Run the native test suite | `uv run mirage test` |
| Create a mod project | `uv run mirage new <id> --lang lua` |
| Check a mod offline | `uv run mirage mod check <folder>` |
| Build, install, package, or test a mod | `uv run mirage mod <build|install|package|test> <folder>` |
| Find engine types and property names | `uv run mirage sdk-browse <query>` |
| Search the generated engine index | `uv run mirage index --help` |
| Search game assets | `uv run mirage assets <query>` |
| Connect to the opt-in in-game Lua console | `uv run mirage repl --help` |
| Build a model inspection or conversion tool | `uv run mirage model --help` |
| Run developer workflows | `uv run mirage --developer --help` |

The tools serve two related workflows. Most mod authors use `new`, `mod`, `check`, `sdk-browse`, `assets`, and `repl`. Contributors changing Mirage itself use `configure`, `build`, `test`, and the developer CLI. The sections below walk through both.

## Author a mod

### Create a project

```powershell
uv run mirage new first-steps --lang lua --name "First Steps"
```

The ID is the stable folder and log name. The display name appears in the game menu. Templates include Lua (`lua`), C# scripts (`cs`), and native C++ (`native`). Lua is a good first choice because it does not require a separate build step. The template creates `mod.toml`, source files, a README, and a content directory.

### Check and install

```powershell
uv run mirage mod check first-steps
uv run mirage mod install first-steps
```

The offline check validates the manifest and referenced project files. Install repeats the check, builds native or C# projects when needed, and copies the result under the game's `Binaries\\mirage\\mods` directory. If the game install is not detected, pass `--dir` with its `Binaries` folder. Installing modifies the game directory.

Open the game, load a level, press **Insert**, and enable the module in **Mods**. Use **Misc → Mod Manager** to inspect installed mods, modules, and log entries. For a live change, save a script with `hot_reload = true` and reinstall it. See [First mod tutorial](getting-started.md) for a complete example.

### Use the authoring tools

- `uv run mirage check first-steps` runs the broader offline diagnostics for the manifest, loader compatibility, Lua, settings, and content. `--all` discovers projects below the current directory. `--json` emits machine-readable diagnostics.
- `uv run mirage sdk-browse TdPawn` searches engine SDK classes. Add `-i` to include inherited members, `-f` to search functions, or `-m <member>` to look up a member. Add `--gui` for the desktop browser.
- `uv run mirage index --help` shows class, pattern, and SQL queries against the generated index. Use `sdk-browse` when you want class/member browsing.
- `uv run mirage assets <query>` searches the asset catalog. `--rebuild` refreshes it from the installed game data.
- The in-game **Object Inspector** lets you inspect live objects and copy property access into a mod. The **Console** evaluates Lua expressions in its separate session. Enable **Allow local REPL** in Console settings before connecting `uv run mirage repl` from a terminal.
- `uv run mirage mod test first-steps` installs the mod and launches the game to run its registered mod tests. Close the game first. This command starts and closes the game automatically.

### Package and share

```powershell
uv run mirage mod package first-steps
```

The default output is a ZIP under `dist/mods`. Update the manifest version and description before sharing. The package is laid out for extraction into `Binaries\\mirage\\mods`.

## Build and test Mirage

Use these commands when changing Mirage itself. Build and test through the CLI so the configured toolchain, feature set, and diagnostics are applied consistently.

```powershell
uv run mirage info
uv run mirage configure
uv run mirage build -j 6
uv run mirage test
```

Use `uv run mirage features` to inspect build features, `uv run mirage errors` to summarize compiler diagnostics, and `uv run mirage build --help` for build targets and options. `uv run mirage minimal` and `uv run mirage verbose-build` support staged and diagnostic builds. `uv run mirage clean` removes build output, so inspect its options before using it.

For development workflow tools, put the flag before the command, for example `uv run mirage --developer verify`. The `tools\\mirage-dev.cmd` wrapper is also available. Read [Agent workflow](../.memory/agents.md) before using worktrees, verification lanes, or game lanes.

## More references

- [First mod tutorial](getting-started.md)
- [Mod authoring recipes](mod-authoring-ai.md)
- [API reference](api-reference.md)
- [Tooling overview](../.memory/tooling.md)
- [Developer workflow](../.memory/agents.md)
