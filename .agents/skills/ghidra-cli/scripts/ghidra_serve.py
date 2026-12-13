#!/usr/bin/env python3
"""Headless Ghidra for gq.py: opens a project's program with PyGhidra (no GUI) and serves it through the GhidraMCP
extension's own HTTP backend on a fixed port, so `gq.py` (and anything speaking that API) works without the GUI.

    python ghidra_serve.py start [--project "Mirrors Edge"] [--port 8090]   starts it in the background, waits until ready
    python ghidra_serve.py status                                           pid, port, program, health
    python ghidra_serve.py stop                                             stops it (nothing is saved)

The server never saves, so names and comments made through it are dropped: make lasting renames in the GUI. A project
the GUI has open is locked: close it there first (and while the GUI is open, gq.py uses the GUI's server anyway).

Defaults, each overridable by flag or environment variable:
    Ghidra install      --ghidra    $GHIDRA_INSTALL_DIR or C:\\bin\\ghidra
    projects folder     --projects  $GHIDRA_PROJECTS or ~/Ghidra/Projects
    project, program    --project "Mirrors Edge"   --program /MirrorsEdge.exe
    GhidraMCP.jar       --jar       $GHIDRA_MCP_EXTENSION_JAR, else extracted from ~/Downloads/GhidraMCP-release-*.zip
State and log: %LOCALAPPDATA%\\mirage-ghidra\\ (state.json, serve.log, GhidraMCP.jar).

`start` runs this file again as `run` under `uv run --python 3.13` with the PyGhidra and JPype wheels the Ghidra
install bundles (Ghidra/Features/PyGhidra/pypkg/dist), so nothing is installed into another Python.
"""
from __future__ import annotations

import argparse
import io
import json
import os
import signal
import subprocess
import sys
import time
import urllib.request
import zipfile
from pathlib import Path

STATE_DIR = Path(os.environ.get("LOCALAPPDATA", Path.home())) / "mirage-ghidra"
STATE = STATE_DIR / "state.json"
LOG = STATE_DIR / "serve.log"
STOP = STATE_DIR / "stop"
PYTHON = "3.13"   # The newest Python the bundled JPype wheel is built for


def defaults(a: argparse.Namespace) -> argparse.Namespace:
    a.ghidra = Path(a.ghidra or os.environ.get("GHIDRA_INSTALL_DIR") or r"C:\bin\ghidra")
    a.projects = Path(a.projects or os.environ.get("GHIDRA_PROJECTS") or Path.home() / "Ghidra" / "Projects")
    return a


def health(port: int) -> dict | None:
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/health", timeout=2) as r:
            answer = json.load(r)
            return answer.get("data") if answer.get("success") else None
    except (OSError, ValueError):
        return None


def read_state() -> dict | None:
    try:
        return json.loads(STATE.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


def pid_alive(pid: int) -> bool:
    out = subprocess.run(["tasklist", "/FI", f"PID eq {pid}", "/NH"], capture_output=True, text=True).stdout
    return str(pid) in out


def find_jar(a: argparse.Namespace) -> Path:
    explicit = a.jar or os.environ.get("GHIDRA_MCP_EXTENSION_JAR")
    if explicit:
        return Path(explicit)
    cached = STATE_DIR / "GhidraMCP.jar"
    if cached.is_file():
        return cached
    version = ""
    props = a.ghidra / "Ghidra" / "application.properties"
    if props.is_file():
        for line in props.read_text(encoding="utf-8").splitlines():
            if line.startswith("application.version="):
                version = line.split("=", 1)[1].strip()
    for release in sorted((Path.home() / "Downloads").glob("GhidraMCP-release-*.zip"), reverse=True):
        with zipfile.ZipFile(release) as outer:
            inner = [n for n in outer.namelist() if n.endswith("_GhidraMCP.zip") and (not version or version in n)]
            if not inner:
                continue
            with zipfile.ZipFile(io.BytesIO(outer.read(inner[0]))) as ext:
                STATE_DIR.mkdir(parents=True, exist_ok=True)
                cached.write_bytes(ext.read("GhidraMCP/lib/GhidraMCP.jar"))
                return cached
    raise SystemExit("GhidraMCP.jar not found: pass --jar, set GHIDRA_MCP_EXTENSION_JAR, or put the GhidraMCP release "
                     "zip in ~/Downloads")


def wheels(a: argparse.Namespace) -> list[str]:
    dist = a.ghidra / "Ghidra" / "Features" / "PyGhidra" / "pypkg" / "dist"
    tag = "cp" + PYTHON.replace(".", "")
    pyghidra = sorted(dist.glob("pyghidra-*.whl"))
    jpype = sorted(dist.glob(f"jpype1-*-{tag}-{tag}-win_amd64.whl"))
    if not pyghidra or not jpype:
        raise SystemExit(f"PyGhidra or JPype ({tag}) wheel missing in {dist}")
    return [str(pyghidra[-1]), str(jpype[-1])]


# ---- start / status / stop (any Python) ------------------------------------------------------------------------------

def cmd_start(a: argparse.Namespace) -> int:
    s = read_state()
    if s and pid_alive(s["pid"]) and health(s["port"]):
        print(f"already serving {s['program']} from '{s['project']}' on {s['port']} (pid {s['pid']})")
        return 0
    if health(a.port):
        raise SystemExit(f"port {a.port} is taken by another server")
    lock = a.projects / f"{a.project}.lock"
    if lock.exists():
        print(f"warning: '{a.project}' has a lock file ({lock}): if the GUI has it open, the open will fail; "
              "close it there (gq.py uses the GUI's server while it runs)")
    jar = find_jar(a)
    STATE_DIR.mkdir(parents=True, exist_ok=True)
    STOP.unlink(missing_ok=True)
    cmd = ["uv", "run", "--no-project", "--python", PYTHON]
    for w in wheels(a):
        cmd += ["--with", w]
    cmd += ["python", str(Path(__file__).resolve()), "run", "--ghidra", str(a.ghidra), "--projects", str(a.projects),
            "--project", a.project, "--program", a.program, "--port", str(a.port), "--jar", str(jar)]
    log = open(LOG, "w", encoding="utf-8")
    flags = subprocess.DETACHED_PROCESS | subprocess.CREATE_NEW_PROCESS_GROUP if os.name == "nt" else 0
    proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, creationflags=flags)
    print(f"starting headless Ghidra (pid {proc.pid}, log {LOG}) ...")
    deadline = time.monotonic() + a.timeout
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            tail = LOG.read_text(encoding="utf-8", errors="replace").splitlines()[-15:]
            print("it exited:\n  " + "\n  ".join(tail))
            return 1
        if h := health(a.port):
            print(f"serving {h.get('program', {}).get('name')} on http://127.0.0.1:{a.port}/ "
                  f"(set GHIDRA_URL to use it while the GUI also runs)")
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{a.port}/functions?limit=1", timeout=30) as r:
                    if not json.load(r).get("data", {}).get("total"):
                        print(f"warning: '{a.project}' has no functions: it was never analyzed (this server doesn't "
                              "analyze); serve the analyzed project ('Mirrors Edge') instead")
            except (OSError, ValueError):
                pass
            return 0
        time.sleep(2)
    print(f"not ready after {a.timeout:.0f} s; still starting? `status`, or see {LOG}")
    return 1


def cmd_status(a: argparse.Namespace) -> int:
    s = read_state()
    if not s or not pid_alive(s["pid"]):
        print("not running")
        return 1
    h = health(s["port"])
    print(f"pid {s['pid']}  port {s['port']}  project '{s['project']}'  program {s['program']}  "
          f"{'ready' if h else 'not answering (loading?)'}")
    return 0 if h else 1


def cmd_stop(a: argparse.Namespace) -> int:
    s = read_state()
    if not s or not pid_alive(s["pid"]):
        print("not running")
        STATE.unlink(missing_ok=True)
        return 0
    STOP.write_text("stop", encoding="utf-8")
    for _ in range(30):
        if not pid_alive(s["pid"]):
            break
        time.sleep(1)
    else:
        subprocess.run(["taskkill", "/PID", str(s["pid"]), "/T", "/F"], capture_output=True)
    STATE.unlink(missing_ok=True)
    print("stopped")
    return 0


# ---- run (inside the uv environment with PyGhidra) -------------------------------------------------------------------

def cmd_run(a: argparse.Namespace) -> int:
    from pyghidra.launcher import HeadlessPyGhidraLauncher

    launcher = HeadlessPyGhidraLauncher(install_dir=a.ghidra)
    # An installed GhidraMCP would otherwise shadow the requested jar (same reason as ghidra-mcp's headless mode)
    launcher.add_vmargs("-Dghidra.extensions.classpath.restricted=true")
    launcher.add_class_files(str(a.jar))
    launcher.start()

    import jpype
    import pyghidra

    # Project APIs hang when first used off the thread that started the JVM: everything stays on this thread.
    project = pyghidra.open_project(str(a.projects), a.project, create=False)
    try:
        program, consumer = pyghidra.consume_program(project, a.program)
    except Exception:
        project.close()     # Else its lock file stays behind
        raise
    server = jpype.JClass("com.lauriewired.ghidramcp.headless.HeadlessBackend").start(program, a.port)
    STATE.write_text(json.dumps({"pid": os.getpid(), "port": int(server.getPort()), "project": a.project,
                                 "program": a.program}), encoding="utf-8")
    print(f"serving {program.getName()} on {server.getPort()}", flush=True)
    stopping = []
    signal.signal(signal.SIGINT, lambda *_: stopping.append(1))
    signal.signal(signal.SIGTERM, lambda *_: stopping.append(1))
    try:
        while not stopping and not STOP.exists():
            time.sleep(0.5)
    finally:
        server.stop()
        if program.isChanged():
            print("discarding unsaved changes", flush=True)
        program.release(consumer)
        project.close()
        STOP.unlink(missing_ok=True)
    return 0


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    for name in ("start", "run"):
        s = sub.add_parser(name)
        s.add_argument("--ghidra")
        s.add_argument("--projects")
        s.add_argument("--project", default="Mirrors Edge")
        s.add_argument("--program", default="/MirrorsEdge.exe")
        s.add_argument("--port", type=int, default=8090)
        s.add_argument("--jar")
        s.add_argument("--timeout", type=float, default=300.0, help="start: seconds to wait for the server")
    sub.add_parser("status")
    sub.add_parser("stop")
    a = p.parse_args()
    if a.cmd in ("start", "run"):
        defaults(a)
    return {"start": cmd_start, "run": cmd_run, "status": cmd_status, "stop": cmd_stop}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
