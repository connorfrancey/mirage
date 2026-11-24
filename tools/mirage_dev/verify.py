"""`mirage-dev verify`: the single gate command every agent uses. Prints JSON, exits 0/1.

Steps: format (changed C++ only), errors (full build), test (unit), abi_check, memory_check.
The game lane (G3) is separate on purpose: it needs the lease and the model-eviction dance.
"""
from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import sys
import time
import uuid
from pathlib import Path

from . import config, tiers

CPP_EXT = (".cpp", ".cc", ".cxx", ".h", ".hpp", ".hxx")


def build_env(cfg: dict) -> dict:
    env = os.environ.copy()
    cache = cfg["paths"].get("cpm_cache")
    if cache:
        env.setdefault("CPM_SOURCE_CACHE", cache)  # share downloads across worktrees
    return env


def run_step(name: str, cmd: list[str], cwd: Path, log: Path, env: dict, timeout: int) -> dict:
    t0 = time.time()
    try:
        p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, errors="replace",
                           env=env, timeout=timeout)
        log.write_text(f"$ {' '.join(cmd)}\n\n{p.stdout}\n--- stderr ---\n{p.stderr}", encoding="utf-8")
        ok, code = p.returncode == 0, p.returncode
    except subprocess.TimeoutExpired:
        log.write_text(f"$ {' '.join(cmd)}\nTIMEOUT after {timeout}s", encoding="utf-8")
        ok, code = False, "timeout"
    except FileNotFoundError as exc:
        log.write_text(f"tool not found: {exc}", encoding="utf-8")
        ok, code = False, "missing-tool"
    return {"name": name, "ok": ok, "exit": code, "seconds": round(time.time() - t0, 1), "log": str(log)}


def step_format(root: Path, files: list[str], log: Path, env: dict) -> dict:
    targets = [f for f in files if f.lower().endswith(CPP_EXT)
               and not f.lower().startswith("sdk/") and (root / f).exists()]
    if not targets:
        return {"name": "format", "ok": True, "skipped": "no changed C++ files"}
    if not ((root / ".clang-format").exists() or (root / "_clang-format").exists()):
        # Without a config, --style=file falls back to LLVM style and flags everything.
        return {"name": "format", "ok": True, "skipped": "no .clang-format in repo root"}
    exe = shutil.which("clang-format")
    if not exe:
        return {"name": "format", "ok": False, "exit": "missing-tool", "log": None}
    return run_step("format", [exe, "--dry-run", "-Werror", "--style=file", *targets], root, log, env, 120)


def step_abi(root: Path, files: list[str], base: str) -> dict:
    """api.h is append-only: any removed non-blank line is a violation (a human can override)."""
    if "loader/include/mirage/api.h" not in files:
        return {"name": "abi_check", "ok": True, "skipped": "api.h unchanged"}
    mb = tiers.merge_base(root, base)
    diff = tiers.git(root, "diff", "-U0", mb, "--", "loader/include/mirage/api.h")
    removed = [l[1:].rstrip() for l in diff.splitlines()
               if l.startswith("-") and not l.startswith("---") and l[1:].strip()]
    return {"name": "abi_check", "ok": not removed, "removed_lines": removed[:20],
            "note": "append-only ABI; removals/edits need explicit human sign-off" if removed else ""}


def step_memory(files: list[str]) -> dict:
    """CLAUDE.md asks for .memory updates after meaningful changes. Advisory, not blocking."""
    code = [f for f in files if f.startswith(("loader/", "tools/", "managed/", "mods/"))]
    notes = [f for f in files if f.startswith(".memory/")]
    warn = bool(code) and not notes
    return {"name": "memory_check", "ok": True,
            "warning": "code changed but no .memory/ note was touched" if warn else None}


def verify(root: Path, cfg: dict, base: str | None, skip_tests=False, skip_build=False) -> dict:
    base = base or cfg["git"]["base"]
    run_id = time.strftime("%Y%m%d-%H%M%S-") + uuid.uuid4().hex[:6]
    rundir = config.state_dir(cfg) / "runs" / run_id
    rundir.mkdir(parents=True)
    env = build_env(cfg)
    files = tiers.changed_files(root, base)
    cls = tiers.classify(files, cfg)

    steps = [step_format(root, files, rundir / "format.log", env), step_abi(root, files, base)]
    if not skip_build:
        steps.append(run_step("errors", ["uv", "run", "mirage", "errors"], root, rundir / "errors.log", env, 3600))
    if not skip_tests and (skip_build or steps[-1]["ok"]):
        steps.append(run_step("test", ["uv", "run", "mirage", "test"], root, rundir / "test.log", env, 1800))
    steps.append(step_memory(files))

    ok = all(s["ok"] for s in steps)
    result = {"run_id": run_id, "ok": ok, "base": base, "tier": cls["tier"],
              "changed_files": len(files), "flags": cls["flags"], "next": cls["next"],
              "steps": steps, "dir": str(rundir)}
    (rundir / "verify.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    return result


def tail_errors(log_path: str, n: int = 40) -> str:
    """Handy for the orchestrator: the last lines of a failing log to feed a triage model."""
    try:
        lines = Path(log_path).read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return ""
    keep = [l for l in lines if re.search(r"error|fatal|FAILED|failed", l, re.I)]
    return "\n".join((keep or lines)[-n:])
