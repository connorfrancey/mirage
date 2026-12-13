---
name: ghidra-cli
description: >-
  Query Ghidra about MirrorsEdge.exe from the shell with compact output instead of the verbose Ghidra MCP tools, and run Ghidra headless when the GUI isn't open. Use whenever reverse engineering Mirror's Edge needs Ghidra - decompiling a function, finding a native (exec) function, strings, cross-references, callers, disassembly, reading memory - or when the Ghidra MCP backend is unreachable ("Cannot reach the GhidraMCP backend"), or the user wants Ghidra without the GUI. Prefer it over Ghidra MCP calls: it returns the same facts in a fraction of the context.
---

# Ghidra from the shell

`scripts/gq.py` speaks the GhidraMCP extension's HTTP API (the one the Ghidra MCP tools wrap) and prints only what an agent reads. Each row is one line, decompiled code comes without its block of local declarations, and `--grep` keeps just the lines that matter. Measured on this session's calls: a decompile is 15.5 KB as JSON and 5.2 KB here, or 0.2 KB with `--grep`. Cross-references, disassembly and strings are about a quarter of the JSON size. It is read-only: renames and comments stay with the GUI's MCP tools.

## Queries

```sh
G=.agents/skills/ghidra-cli/scripts/gq.py
python $G status                          # which server answers, program, Ghidra version
python $G native SVehicle [HasWheels]     # native exec functions by REIA's names, with confidence
python $G funcs physRigidBody             # address  name
python $G strings NxWheelShape            # address  "value"
python $G decomp 0xfb6360 --grep "0x150|Volume" -C 2   # only matching lines, numbered, with context
python $G decomp ASVehicle::physRigidBody --max 60     # first 60 lines, locals hidden (--locals shows them)
python $G dis 0xfb7380 -n 20              # address  instruction
python $G func 0xfb7380                   # containing function, signature, body range
python $G xrefs 0xfb6360                  # from  type  function
python $G callers 0xfb7380                # one line per calling function
python $G xfrom 0xfb73b4                  # references from an instruction
python $G mem 0x1f727a0 -l 32
printf "native TdVehicle\nxrefs 0xfb6360\n" | python $G batch -   # several queries, one process
```

Addresses can be `0x00fb6360`, `00fb6360`, or REIA's decimal `16474976`. `decomp` and `callers` also take a function name. When a name matches several functions, it lists them so you can pick one. `--json` (before the command) prints the server's raw answer for the rare case where a field is missing from the compact form.

Habits that save context: `--grep` for the offsets or calls you're tracing instead of reading a whole function; `native` before searching strings for `int<Class>exec<Fn>`; `batch` for a planned sequence; `-n` small first.

## Which Ghidra answers

`gq.py` tries `$GHIDRA_URL`, then the GUI (`127.0.0.1:8080`, the GhidraMCP plugin), then the headless server (`127.0.0.1:8090`). While the GUI is open it is the one to use. It holds the "Mirrors Edge" project, the analyzed program with REIA's 1,322 names.

## Headless

```sh
S=.agents/skills/ghidra-cli/scripts/ghidra_serve.py
python $S start                     # "Mirrors Edge" with C:\bin\ghidra (12.1.4); waits until ready
python $S status
python $S stop                      # nothing is saved
```

`start` runs PyGhidra in its own `uv` environment (Python 3.13 and the wheels the Ghidra install bundles), opens the project's program, and serves it through the GhidraMCP extension's `HeadlessBackend` on port 8090. The extension jar is taken from `--jar` or `$GHIDRA_MCP_EXTENSION_JAR`, otherwise extracted once from the GhidraMCP release zip in Downloads. State and log are in `%LOCALAPPDATA%\mirage-ghidra\`. Loading the program takes under a minute; queries are then as fast as the GUI's.

Things to know:

- **Locks.** A project open in the GUI is locked. Close the GUI first, or keep using it, since `gq.py` prefers it anyway. A crashed run can leave a stale `<project>.lock`. Remove it only when nothing has that project open.
- **Versions.** Ghidra can't open a project saved by a newer version ("data created with newer version"). "Mirrors Edge" matches 12.1.4 (`C:\bin\ghidra`). `ME-Decompiled` and `MirrorsEdgeMirage` were saved by 12.2, so pass `--ghidra C:\dev\mirage-development\tools\ghidra_12.2_PUBLIC`.
- **Analysis.** The server doesn't analyze, so it warns when the program has no functions. `ME-Decompiled` is an unanalyzed import; serve "Mirrors Edge" for real work.
- **Reverse-engineering hygiene.** Verify one-literal REIA names (0.6 confidence) in the code before relying on them. Write lasting findings to `.memory/unreal-engine.md`.

## Adding a command

When you keep making the same Ghidra query or chain of queries, add it to `gq.py` rather than repeating it. Use one function that calls `get(endpoint, **params)` and prints one line per fact. Register it in `parser()`, add it to the usage block at the top, and try it against a live server (GUI or headless) before relying on it. The endpoints are listed in the ghidra-mcp bridge's `server.py`: `functions`, `strings`, `decompile_function`, `disassemble_function`, `function`, `xrefs_to`, `xrefs_from`, `function_xrefs`, `read_memory`, `segments`, `imports`, `exports`, `data`, `classes`, `namespaces`, `program_info`. Keep `gq.py` read-only and stdlib-only, so it runs in any Python.
