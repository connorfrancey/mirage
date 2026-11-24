"""Per-task git worktrees. Each gets its own branch and its own build/ dir."""
from __future__ import annotations

import re
from pathlib import Path

from . import tiers


def _wt_root(root: Path, cfg: dict) -> Path:
    custom = cfg["paths"].get("worktree_root")
    return Path(custom) if custom else root.parent / (root.name + "-wt")


def _check_name(name: str) -> str:
    if not re.fullmatch(r"[a-z0-9][a-z0-9._-]{0,40}", name):
        raise SystemExit("worktree name must be lowercase letters/digits/._- (max 41 chars)")
    return name


def new(root: Path, cfg: dict, name: str) -> dict:
    name = _check_name(name)
    existing = [w for w in list_(root, cfg) if w["branch"].startswith(cfg["git"]["branch_prefix"])]
    limit = cfg["limits"]["parallel_worktrees"]
    if len(existing) >= limit:
        raise SystemExit(f"already {len(existing)} agent worktrees (limit {limit}); remove one first")
    path = _wt_root(root, cfg) / name
    branch = cfg["git"]["branch_prefix"] + name
    path.parent.mkdir(parents=True, exist_ok=True)
    tiers.git(root, "worktree", "add", "-b", branch, str(path), cfg["git"]["base"])
    return {"path": str(path), "branch": branch}


def list_(root: Path, cfg: dict) -> list[dict]:
    out, cur = [], {}
    for line in tiers.git(root, "worktree", "list", "--porcelain").splitlines() + [""]:
        if not line:
            if cur:
                out.append({"path": cur.get("worktree"), "branch": cur.get("branch", "").replace("refs/heads/", "")})
            cur = {}
        elif " " in line:
            k, v = line.split(" ", 1)
            cur[k] = v
    return out


def remove(root: Path, cfg: dict, name: str) -> dict:
    path = _wt_root(root, cfg) / _check_name(name)
    # No --force: git refuses if the worktree is dirty, which is the safe default.
    tiers.git(root, "worktree", "remove", str(path))
    return {"removed": str(path), "note": "branch kept; delete it yourself when merged"}
