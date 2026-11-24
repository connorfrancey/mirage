# Mirage Tools

Mirage's CLI and desktop utilities support mod authoring and loader development. Run commands from the repository root
with `uv run mirage`; use `uv run mirage --help` and `uv run mirage <command> --help` to see available commands and
options.

## Mod authoring

[First mod tutorial](../../docs/getting-started.md) walks through creating, checking, installing, testing, and packaging a
mod. [Tools guide](../../docs/tools-guide.md) maps the CLI, SDK browser, asset search, inspector, console, and developer
commands to their jobs.

```powershell
uv run mirage new my-mod --lang lua
uv run mirage mod check my-mod
uv run mirage mod install my-mod
uv run mirage mod package my-mod
```

Use `--lang cs` for a C# mod or `--lang native` for a C++ mod. Installation copies files into the game's Mirage mods
directory. `uv run mirage mod test my-mod` starts the game to run registered mod tests.

## Loader development

```powershell
uv run mirage info
uv run mirage configure
uv run mirage build
uv run mirage test
```

Build and test commands run through this CLI so they use Mirage's configured toolchain and build settings. For the
developer workflow commands, see [Agent workflow](../../.memory/agents.md).
