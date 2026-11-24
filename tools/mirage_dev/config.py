"""Config loading for mirage-dev. Stdlib only (tomllib needs Python 3.11+)."""
from __future__ import annotations

import copy
import tomllib
from pathlib import Path

DEFAULTS = {
    "paths": {"worktree_root": "", "state_dir": ".mirage-dev", "cpm_cache": ""},
    "game": {"dir": "", "exe": r"Binaries\MirrorsEdge.exe"},
    "limits": {"parallel_worktrees": 2, "max_task_minutes": 90},
    "models": {},
    "ollama": {"endpoint": "http://127.0.0.1:11434", "evict_above_gb": 10.0,
               "restore_keep_alive": "30m"},
    "game_lane": {"mode": "attended", "lease_timeout_s": 1800, "wait_for_lease_s": 3600,
                  "test_timeout_s": 900, "snapshot_before": True, "snapshot_max_gb": 4.0,
                  "restore_after": False, "runs_for_tier": {"T1": 1, "T2": 3}},
    "git": {"base": "main", "branch_prefix": "agent/"},
    "tiers": {"T3": [], "T2": [], "T1": [], "T0": []},
}


def repo_root(start: Path | None = None) -> Path:
    """Walk up from `start` to the folder that looks like the Mirage repo."""
    p = (start or Path.cwd()).resolve()
    for cand in [p, *p.parents]:
        if (cand / "CMakePresets.json").exists() and (cand / "loader").exists():
            return cand
    raise SystemExit("Not inside a Mirage checkout (no CMakePresets.json + loader/ found).")


def _merge(base: dict, over: dict) -> dict:
    out = copy.deepcopy(base)
    for k, v in over.items():
        if isinstance(v, dict) and isinstance(out.get(k), dict):
            out[k] = _merge(out[k], v)
        else:
            out[k] = v
    return out


def load(root: Path) -> dict:
    cfg = copy.deepcopy(DEFAULTS)
    f = root / "mirage-dev.toml"
    if f.exists():
        with f.open("rb") as fh:
            cfg = _merge(cfg, tomllib.load(fh))
    cfg["_root"] = str(root)
    return cfg


def state_dir(cfg: dict) -> Path:
    d = Path(cfg["_root"]) / cfg["paths"]["state_dir"]
    d.mkdir(parents=True, exist_ok=True)
    return d
