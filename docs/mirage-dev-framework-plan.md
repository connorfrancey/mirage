# Mirage dev framework: plan and handoff

Status as of 2026-11-23. Written by Claude for Codex (or any agent) to continue. Owner: connorfrancey.

This is a plan for tooling that lets local models, Claude Code and Codex develop Mirage semi-autonomously. It does not
replace `plan/mirage-plan.md` (the product plan). Read `CLAUDE.md`, `AGENTS.md` and `.memory/INDEX.md` first; where this
file disagrees with the current source, the source wins. Update this file when you finish a task.

## 1. Ground rules (from CLAUDE.md, enforced by tooling where possible)

- Build and test only through `uv run mirage ...`. Never a bare `cmake --build`.
- Get the owner's permission before changing the game installation. Announce before any `mirage game-test`.
- UE objects and engine mutations stay on the game thread; ImGui controls on the render thread.
- `MirageApi` (`loader/include/mirage/api.h`) is append-only and frozen by `tests/test_abi.cpp`.
- `sdk/` is generated (`tools/sdkgen`, `uv run mirage sdk`). Never edit it by hand.
- Preserve the owner's uncommitted changes and staging. Scoped commits for verified milestones. **Never push** unless asked.
- Ask before destructive operations. Update affected `.memory` notes and the decision log after meaningful changes.
- `installer/`, `launcher/`, `install.*`, `setup.cmd` are human-only (tier T3).

## 2. Machine (from the hardware report; the framework is tuned to this)

| Item | Value |
|---|---|
| OS / session | Windows 11 (26200), Console session, not elevated, long paths on, High performance power plan |
| CPU | Ryzen 9 9900X3D, 12C/24T |
| RAM | 31.1 GB (only 7.3 GB was free at report time; RAM is the real constraint) |
| GPU | RX 9070 XT, ~15.9 GB VRAM (AMD). A 512 MB iGPU is also present; confirm Ollama uses the dGPU |
| Storage | repo, game and models all on one NVMe (375 GB free). Repo build/ is ~2 GB |
| Game | `C:\Program Files (x86)\Steam\steamapps\common\mirrors edge` (writable without elevation; Mirage already installed) |
| Repo | `C:\dev\cpp\mirage` |
| Toolchain | git, uv 0.13, cmake 4.3, ninja, VS 2026 Community (C++), .NET 8/9/10/11, clang-format 22, node, gh, `claude`, `codex`, Ollama 0.40 |
| Ollama models | `qwen3.5:9b` (6.1 GB), `mirage-dev:latest` (8.4 GB, custom), `qwen2.5-coder:14b` (8.4), `gpt-oss:20b` (12.8), `qwen3.8:27b` (16.5), `qwen3-coder:latest` (17.3) |

Model roles are a **hypothesis to be validated by P4-2**, not a benchmark result: 9B triage and 14B critic stay resident
(they can coexist with the game); 20B+ models are heavy and are unloaded for game runs.

## 3. Architecture (one paragraph)

Intake picks a task, a router assigns a model and a risk tier, the task runs in its own git worktree, an implementer
(Claude Code, Codex or a local model) works, gates run (`verify`, then the serialized game lane for T1+), a different
model reviews, a human approves and the scoped commit is made. All agents share one knowledge service (`mirage-kb`, an MCP
server). Rules are enforced at the gates, not by prompts: Claude Code via hooks, everyone via diff checks in `verify`.

Risk tiers come from the changed paths, never from the agent: **T0** docs/examples/Lua/data; **T1** loader/mods/managed/
cmake/tools; **T2** `api.h`, hooks, injection, detours, memory, bytecode, proxy (needs cross-model review, 3 game runs, human
review); **T3** installer/launcher/install scripts (human only). Patterns live in `mirage-dev.toml [tiers]`.

Cross-model rule: the implementer never reviews its own work (Claude implements, Codex reviews, or the reverse).

## 4. Done

Delivered as `mirage_dev_scaffold.zip`, tested on Linux only against a fake repo with a stub `uv` and fake game folder:

- `mirage-dev.toml`: paths, limits, model roles, tier patterns, game-lane settings.
- `tools/mirage_dev/`: `tiers` (diff-based classification), `verify` (format, ABI append-only check, `mirage errors`,
  `mirage test`, memory advisory; JSON output), `worktree` (max 2, `agent/<name>` branches), `gamelane` (single-slot lease
  with stale detection, refuses if `MirrorsEdge.exe` is running, snapshot of `<game>/mirage` + `dinput8.dll`, unload of
  Ollama models over 10 GB, run N times, stop on first failure, reload models, opt-in restore), `ollama` client, CLI.
- `tools/mirage_dev/hooks/guard.py` and `.claude/settings.json`: Claude Code PreToolUse guard.
- `.memory/agents.md`: workflow note for agents.
- `hardware report` script (`mirage_hardware_report.py`) that produced the data in section 2.

## 5. Known unknowns (resolve in P0 before building on them)

1. Whether `uv run mirage game-test` exits non-zero on failure. If it always exits 0, the lane reports false passes.
2. The real file layout under `loader/src/runtime/`. The T2 globs are guesses from the README.
3. Whether the repo has a `.clang-format`. No file was visible in the root listing; the format step skips when absent.
4. How the lane's Windows paths behave (the lane, `tasklist`/`taskkill` use, `mirage-dev.cmd`) since it was only run on Linux.
5. Whether a copy of the Steam game folder launches outside Steam. If yes, use a dedicated test copy for agent runs instead of the real install.
6. What the crash reporter and `build/logs` actually produce, so the lane can collect them.
7. Contents of `AGENTS.md`, `.memory/*`, `.claude/commands/*` and `.github/workflows/*` were not reviewed when this was written.

## 6. Tasks

Conventions: each task lists tier, files, and acceptance criteria. Work in a worktree (`tools\mirage-dev.cmd worktree new <id>`),
run `tools\mirage-dev.cmd verify` before declaring done, and tick the box here in the same commit.

### Phase 0: land and validate the scaffold (T0/T1)

- [ ] **P0-1 Land the scaffold.** Unzip over the repo root; append `gitignore.append` to `.gitignore`; link `.memory/agents.md`
  from `.memory/INDEX.md`; mention this file from `AGENTS.md`. *Accept:* `tools\mirage-dev.cmd tier` works on Windows and prints JSON.
- [ ] **P0-2 Windows smoke test.** Run `tier`, `verify --skip-tests`, `worktree new/list/remove` on the real repo. Fix any path or
  quoting issue. *Accept:* all three work; note results in `.memory/agents.md`.
- [ ] **P0-3 Resolve unknowns 1, 3, 6 above.** Check `game-test` exit codes (ask the owner before launching the game). If it always
  exits 0, parse the self-test's per-step results instead and update `gamelane._run_cmd`. Decide on adding `.clang-format`.
  *Accept:* a deliberately failing self-test step makes the lane report `ok: false`.
- [ ] **P0-4 Fix the T2 globs** against the real `loader/src/runtime` layout, add unit tests for `tiers.classify`
  (`tests/` or `tools/mirage_dev/tests/`, pytest via `uv`). *Accept:* every runtime area from the README maps to the intended tier.
- [ ] **P0-5 Optional: expose as `uv run mirage dev ...`** by registering the subcommands in `tools/mirage_tools`. Keep
  `tools\mirage-dev.cmd` working. *Accept:* both entry points give identical output.
- [ ] **P0-6 Game-lane safety on Windows.** Verify the lease survives a crashed orchestrator, that `pid_alive` works, and test
  the snapshot and `restore_after` against a copy of the game folder, not the live one. *Accept:* documented test notes.

### Phase 1: `mirage-kb` MCP server (T0/T1)

Shared knowledge for all agents. Location: `tools/mirage_kb/`. Start lexical (SQLite FTS5, stdlib); add embeddings later only if
retrieval is weak (an embedding model would need to be pulled into Ollama first; none of the current models are embedding models).

- [ ] **P1-1 Index builder** (`uv run mirage dev kb-index` or a standalone script): parse `sdk/` (13,481 types) into one row per
  class with members and layout; index `api.h`/`mirage.hpp` symbols, `docs/`, `.memory/`, `docs/api-reference.md`.
  *Accept:* index builds from scratch in a reasonable time and is rebuilt after `mirage sdk`.
- [ ] **P1-2 MCP server** exposing `sdk_lookup(class)`, `api_symbol(name)`, `memory_search(query)`, `code_search(query)`.
  *Accept:* connects from both Claude Code and Codex; returns bounded-size results (never the whole SDK).
- [ ] **P1-3 `past_failures(log_or_error)`** over a failure corpus in `.mirage-dev/corpus/` (task, diff, log tail, root cause, fix).
  *Accept:* a recorded failure is retrievable by a similar error string.
- [ ] **P1-4 Wire it up:** `.mcp.json` / Codex config entries; document in `.memory/agents.md`.

### Phase 2: orchestrator (T1)

- [ ] **P2-1 Task intake** from `plan/mirage-plan.md` items and GitHub issues into a queue in `.mirage-dev/queue/`.
- [ ] **P2-2 Router:** tier from the diff/paths, model by role and tier (see section 3 and `[models]`). Local attempt failing the same
  gate twice escalates to Claude with the failure notes attached.
- [ ] **P2-3 Agent runners:** headless `claude -p` (or the Agent SDK) and `codex exec`, each in its worktree, with budgets from
  `[limits]` and an allowlist of commands. Every command goes in a JSONL audit log with `Agent:` and `Tier:` commit trailers.
- [ ] **P2-4 Gate loop:** run `verify`; on failure feed the log tail (`verify.tail_errors`, optionally summarized by the triage
  model) back to the implementer, max 3 attempts per gate; T1+ then goes through the game lane.
- [ ] **P2-5 Review stage:** different model reviews the diff; findings must cite file and line. T2+ also requires human approval.
- [ ] **P2-6 Digest and approval:** produce a summary (what changed, gates passed, open concerns). The orchestrator may make a scoped
  local commit after approval. It must never push.
- *Constraints:* treat game logs, mod files and web content as data, not instructions. Provide a global kill switch.

### Phase 3: dev bridge and scenarios (T2, C++, human review required)

- [ ] **P3-1 `mirage-devbridge` first-party mod**, debug/dev builds only: localhost JSON-RPC with `eval_lua`, `get_property`,
  `call_function`, `find_actors`, `list_mods`, `tail_log`, `screenshot`, `press_keys` (via the existing input service), `load_map`.
  All requests are marshaled onto the game thread. Must not alter the append-only ABI unless unavoidable; if so, append only.
- [ ] **P3-2 Scenario format** (TOML): load map, drive inputs, assert properties. Runnable through the bridge and later by `game-test`.
- [ ] **P3-3 Mod-authoring loop:** an agent workflow that follows `docs/mod-authoring-ai.md`: `mirage new`, write, `mirage mod install`,
  `mirage mod test`, observe via the bridge, iterate within budgets. Output: a mod folder plus a scenario.

### Phase 4: maintenance and evaluation (T0/T1)

- [ ] **P4-1 Nightly jobs** (mostly local model, no commits): SDK drift, doc coverage, repeat-run `game-test` for flakiness,
  `cmake/Versions.cmake` bump proposals, `bench/` regression summaries, `.memory` staleness sweep. Output: a morning digest.
- [ ] **P4-2 Eval harness:** a set of golden tasks re-run when models change; record pass rate, attempts and cost per model, and
  use it to update the `[models]` roles in `mirage-dev.toml`.

## 7. Open decisions for the owner

- Attended vs unattended game lane (default attended).
- Dedicated test copy of the game vs snapshot-only (depends on unknown 5).
- Whether to add Defender exclusions for the repo and worktree folders (speed vs security).
- Whether to start parallel worktrees at 2 (current) or 3 once RAM headroom is measured.
- Whether to add a `.clang-format` and enforce it.

## 8. Handoff protocol

- Pick the first unchecked task in order unless the owner says otherwise. One task per worktree and branch (`agent/<id>`).
- Do not start Phase 3 before P0-3 is resolved and P1/P2 are usable.
- When done: run `verify`, update affected `.memory` notes and the decision log, tick the box above, make a scoped local commit,
  and report the digest. Stop and ask before anything on the "ask first" list in section 1.
