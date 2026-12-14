"""The serialized game lane: one real-game run at a time, with VRAM management and a safety snapshot.

Flow for `lane test`:
  refuse if MirrorsEdge.exe is already running (you may be playing)
  -> announce (and ask, in attended mode)
  -> take the lease (single slot, stale-safe)
  -> snapshot <game>/mirage + dinput8.dll
  -> unload heavy Ollama models
  -> `uv run mirage game-test` (N runs, with timeout + watchdog)
  -> reload models, optionally restore the snapshot
"""
from __future__ import annotations

import ctypes
import json
import os
import shutil
import subprocess
import sys
import time
import uuid
from pathlib import Path

from . import config, ollama
from .verify import build_env

GAME_PROC = "MirrorsEdge.exe"


def pid_alive(pid: int) -> bool:
    if os.name == "nt":
        # Never use os.kill(pid, 0) on Windows: it terminates the process.
        k = ctypes.windll.kernel32
        h = k.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
        if not h:
            return False
        code = ctypes.c_ulong()
        ok = k.GetExitCodeProcess(h, ctypes.byref(code))
        k.CloseHandle(h)
        return bool(ok) and code.value == 259  # STILL_ACTIVE
    try:
        os.kill(pid, 0)
        return True
    except OSError:
        return False


def game_running() -> bool:
    if os.name != "nt":
        return False
    out = subprocess.run(["tasklist", "/FI", f"IMAGENAME eq {GAME_PROC}", "/NH"],
                         capture_output=True, text=True, errors="replace").stdout
    return GAME_PROC.lower() in out.lower()


def kill_game() -> None:
    if os.name == "nt":
        subprocess.run(["taskkill", "/F", "/T", "/IM", GAME_PROC], capture_output=True)


class Lease:
    """Single-slot lease in <state>/game.lease. Stale if the owner pid is gone or it's too old."""

    def __init__(self, cfg: dict, task: str):
        self.path = config.state_dir(cfg) / "game.lease"
        self.task = task
        self.timeout = cfg["game_lane"]["lease_timeout_s"]
        self.wait = cfg["game_lane"]["wait_for_lease_s"]

    def _stale(self) -> bool:
        try:
            info = json.loads(self.path.read_text())
        except (OSError, json.JSONDecodeError):
            return True
        return (time.time() - info.get("t", 0) > self.timeout) or not pid_alive(info.get("pid", -1))

    def __enter__(self):
        deadline = time.time() + self.wait
        while True:
            try:
                fd = os.open(self.path, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
                with os.fdopen(fd, "w") as f:
                    json.dump({"pid": os.getpid(), "task": self.task, "t": time.time()}, f)
                return self
            except FileExistsError:
                if self._stale():
                    self.path.unlink(missing_ok=True)
                    continue
                if time.time() > deadline:
                    raise TimeoutError("game lane busy; gave up waiting for the lease")
                time.sleep(5)

    def __exit__(self, *exc):
        self.path.unlink(missing_ok=True)


def _dir_gb(p: Path) -> float:
    total = 0
    for root, _d, files in os.walk(p):
        for f in files:
            try:
                total += os.path.getsize(os.path.join(root, f))
            except OSError:
                pass
    return total / 1e9


def snapshot(cfg: dict) -> Path | None:
    game = Path(cfg["game"]["dir"])
    src_dir, dll = game / "mirage", game / "dinput8.dll"
    # `game-test` installs into the game folder, so keep a copy of what was there.
    dest = config.state_dir(cfg) / "snapshots" / (time.strftime("%Y%m%d-%H%M%S-") + uuid.uuid4().hex[:6])
    if src_dir.exists() and _dir_gb(src_dir) > cfg["game_lane"]["snapshot_max_gb"]:
        print(f"[lane] mirage folder exceeds {cfg['game_lane']['snapshot_max_gb']} GB; skipping snapshot", file=sys.stderr)
        return None
    dest.mkdir(parents=True)
    if src_dir.exists():
        shutil.copytree(src_dir, dest / "mirage")
    if dll.exists():
        shutil.copy2(dll, dest / "dinput8.dll")
    keep = int(cfg["game_lane"].get("snapshot_keep", 5))
    old = sorted(p for p in dest.parent.iterdir() if p.is_dir())[:-keep]
    for p in old:  # only ever deletes our own snapshot folders under .mirage-dev/snapshots
        shutil.rmtree(p, ignore_errors=True)
    return dest


def restore_snapshot(cfg: dict, snap: Path) -> None:
    game = Path(cfg["game"]["dir"])
    if (snap / "mirage").exists():
        shutil.rmtree(game / "mirage", ignore_errors=True)
        shutil.copytree(snap / "mirage", game / "mirage")
    if (snap / "dinput8.dll").exists():
        shutil.copy2(snap / "dinput8.dll", game / "dinput8.dll")


def _confirm(msg: str) -> bool:
    sys.stderr.write(f"{msg} [y/N] ")
    sys.stderr.flush()
    return sys.stdin.readline().strip().lower() in ("y", "yes")


def _run_cmd(cmd, cwd, env, timeout, log: Path) -> dict:
    t0 = time.time()
    try:
        p = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, errors="replace", timeout=timeout)
        log.write_text(p.stdout + "\n--- stderr ---\n" + p.stderr, encoding="utf-8")
        return {"ok": p.returncode == 0, "exit": p.returncode, "seconds": round(time.time() - t0, 1), "log": str(log)}
    except subprocess.TimeoutExpired:
        kill_game()  # watchdog: only reached after we started the run ourselves
        log.write_text(f"TIMEOUT after {timeout}s; game killed", encoding="utf-8")
        return {"ok": False, "exit": "timeout", "seconds": round(time.time() - t0, 1), "log": str(log)}


def lane(cfg: dict, action: str, cwd: Path, task: str, runs: int, assume_yes: bool, extra: list[str] | None = None) -> dict:
    mode = cfg["game_lane"]["mode"]
    gdir = cfg["game"].get("dir")
    if not gdir or not Path(gdir).is_dir():
        return {"ok": False, "error": f"[game].dir is not set or doesn't exist: {gdir!r}. Fix mirage-dev.toml."}
    if game_running():
        return {"ok": False, "error": f"{GAME_PROC} is already running; close it first (not killing a game you may be playing)"}

    cmd = ["uv", "run", "mirage", "game-test" if action == "test" else "install-game", *(extra or [])]
    print(f"[lane] about to LAUNCH/modify the real game: {' '.join(cmd)}  (task={task}, runs={runs})", file=sys.stderr)
    # CLAUDE.md: announce launches; get permission for installation changes.
    needs_prompt = (action == "install") or (mode == "attended")
    if needs_prompt and not assume_yes and not _confirm("Proceed?"):
        return {"ok": False, "error": "declined"}

    rundir = config.state_dir(cfg) / "runs" / f"lane-{time.strftime('%Y%m%d-%H%M%S')}-{uuid.uuid4().hex[:4]}-{task}"
    rundir.mkdir(parents=True, exist_ok=True)
    env = build_env(cfg)
    results, evicted, snap = [], [], None
    with Lease(cfg, task):
        try:
            if cfg["game_lane"]["snapshot_before"]:
                try:
                    snap = snapshot(cfg)
                except OSError as exc:
                    return {"ok": False, "error": f"snapshot failed, game not launched: {exc}"}
            evicted = ollama.evict_heavy(cfg)
            if evicted:
                print(f"[lane] unloaded heavy models: {evicted}", file=sys.stderr)
            for i in range(1, runs + 1):
                r = _run_cmd(cmd, cwd, env, cfg["game_lane"]["test_timeout_s"], rundir / f"run{i}.log")
                results.append(r)
                if not r["ok"]:
                    break  # don't burn more launches after a failure
        finally:
            ollama.restore(cfg, evicted)
            if snap and cfg["game_lane"]["restore_after"]:
                restore_snapshot(cfg, snap)
    ok = bool(results) and all(r["ok"] for r in results)
    out = {"ok": ok, "action": action, "runs": results, "snapshot": str(snap) if snap else None,
           "models_evicted": evicted, "dir": str(rundir)}
    (rundir / "lane.json").write_text(json.dumps(out, indent=2), encoding="utf-8")
    return out
