# Agent workflow (mirage-dev)

Read this after `.memory/INDEX.md` when working as an automated agent. Verify claims against current source.

## Rules the tooling enforces
- Claude Code hooks (`.claude/settings.json` -> `tools/mirage_dev/hooks/guard.py`) block: bare `cmake --build`, `git push`,
  destructive git/delete commands, direct `mirage game-test` / `install-game`, and hand edits to `sdk/`.
- `tools\mirage-dev.cmd verify` re-checks the same rules on the finished diff, so Codex and local models are covered too.
- Risk tier (T0..T3) comes from the diff, not from the agent. See `[tiers]` in `mirage-dev.toml`.

## Workflow
1. `tools\mirage-dev.cmd worktree new <task>` (max 2 parallel; own branch, own build/).
2. Implement in the worktree. Build/test only via `uv run mirage ...`.
3. `tools\mirage-dev.cmd verify` -> JSON. Fix failures using the logs it names.
4. T1+: `tools\mirage-dev.cmd lane test --cwd <worktree> --task <task>` (T2: `--tier T2`, three runs).
5. T2+: a different model reviews the diff. T3 is human-only.
6. Update affected `.memory` notes and the decision log, then make a scoped commit. Never push unless asked.

## Game lane
- One real-game run at a time (lease in `.mirage-dev/game.lease`).
- Heavy Ollama models (> `evict_above_gb`) are unloaded before the run and reloaded after.
- `<game>/mirage` and `dinput8.dll` are snapshotted to `.mirage-dev/snapshots/` before each run.
- The lane refuses to start if `MirrorsEdge.exe` is already running.
