"""Developer workflow commands for a Mirage checkout.

  tier                         classify the current diff (T0..T3) and list next gates
  verify [--skip-tests]        format + build + unit tests + ABI/memory checks -> JSON
  worktree new|list|remove     per-task worktrees
  lane test|install            serialized real-game run (lease, VRAM eviction, snapshot)
  models ps|evict|restore      inspect / unload / reload Ollama models by hand
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

from . import config, gamelane, ollama, tiers, verify, worktree


def emit(obj) -> None:
    print(json.dumps(obj, indent=2))


def main(argv=None, *, prog: str = "mirage-dev") -> int:
    ap = argparse.ArgumentParser(prog=prog, description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    t = sub.add_parser("tier")
    t.add_argument("--base")

    v = sub.add_parser("verify")
    v.add_argument("--base")
    v.add_argument("--skip-tests", action="store_true")
    v.add_argument("--skip-build", action="store_true")

    w = sub.add_parser("worktree")
    w.add_argument("action", choices=["new", "list", "remove"])
    w.add_argument("name", nargs="?")

    l = sub.add_parser("lane")
    l.add_argument("action", choices=["test", "install"])
    l.add_argument("--cwd", help="worktree to run from (default: current repo)")
    l.add_argument("--task", default="manual")
    l.add_argument("--runs", type=int, help="override runs (default from tier table)")
    l.add_argument("--tier", choices=["T1", "T2"], default="T1")
    l.add_argument("--yes", action="store_true", help="skip the attended-mode prompt (never skips for install)")
    l.add_argument("--game-arg", action="append", default=[], metavar="ARG",
                   help="extra argument for `mirage game-test` (repeatable), e.g. --game-arg=--only --game-arg='Mirage vehicles'")

    m = sub.add_parser("models")
    m.add_argument("action", choices=["ps", "evict", "restore"])
    m.add_argument("names", nargs="*")

    a = ap.parse_args(argv)
    root = config.repo_root(Path(a.cwd) if getattr(a, "cwd", None) else None)
    cfg = config.load(root)

    if a.cmd == "tier":
        emit(tiers.classify(tiers.changed_files(root, a.base or cfg["git"]["base"]), cfg))
    elif a.cmd == "verify":
        res = verify.verify(root, cfg, a.base, a.skip_tests, a.skip_build)
        emit(res)
        return 0 if res["ok"] else 1
    elif a.cmd == "worktree":
        if a.action == "list":
            emit(worktree.list_(root, cfg))
        elif not a.name:
            ap.error("worktree new/remove needs a name")
        else:
            emit(worktree.new(root, cfg, a.name) if a.action == "new" else worktree.remove(root, cfg, a.name))
    elif a.cmd == "lane":
        runs = a.runs or cfg["game_lane"]["runs_for_tier"].get(a.tier, 1)
        res = gamelane.lane(cfg, a.action, root, a.task, runs, a.yes, a.game_arg)
        emit(res)
        return 0 if res.get("ok") else 1
    elif a.cmd == "models":
        if a.action == "ps":
            emit(ollama.loaded(cfg))
        elif a.action == "evict":
            emit({"evicted": ollama.evict_heavy(cfg)})
        else:
            ollama.restore(cfg, a.names)
            emit({"restored": a.names})
    return 0


if __name__ == "__main__":
    sys.exit(main())
