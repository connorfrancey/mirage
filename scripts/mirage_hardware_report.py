#!/usr/bin/env python3
"""
Hardware & toolchain report for the Mirage local-AI dev framework.

Collects what matters for deciding:
  * which local model size/quant fits next to Mirror's Edge on ONE machine,
  * how many parallel agent worktrees/builds the box can sustain,
  * whether the game lane (mirage game-test) can run here,
  * which required tools are missing.

Stdlib only. Windows is the target; other OSes get a reduced report.

Usage:
    python mirage_hardware_report.py
    python mirage_hardware_report.py --repo C:\\src\\mirage --game-dir "C:\\Program Files (x86)\\Origin Games\\Mirror's Edge"
    uv run mirage_hardware_report.py --out .mirage-dev/hardware

Outputs (in --out, default ./hardware-report):
    hardware-report.md    human-readable report (also printed to stdout)
    hardware-report.json  machine-readable, for the orchestrator's router
"""
from __future__ import annotations

import argparse
import ctypes
import datetime as dt
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import urllib.request
from pathlib import Path

IS_WIN = os.name == "nt"
CREATE_NO_WINDOW = 0x08000000 if IS_WIN else 0

# Rough planning constants. These are heuristics, not measurements.
GPU_RESERVE_GB = 1.5      # desktop compositor + DX9 game headroom
KV_CACHE_GB = 2.0         # context/KV allowance for ~16-32k tokens
Q4_GB_PER_B_PARAM = 0.6   # Q4_K_M is roughly 0.6 GB per billion params


# --------------------------------------------------------------------------- #
# helpers
# --------------------------------------------------------------------------- #
def safe(fn, default=None):
    """Run a probe; never let one failure kill the report."""
    try:
        return fn()
    except Exception as exc:  # noqa: BLE001
        return default if default is not None else {"error": f"{type(exc).__name__}: {exc}"}


def run(cmd, timeout=20):
    try:
        p = subprocess.run(
            cmd, capture_output=True, text=True, timeout=timeout,
            creationflags=CREATE_NO_WINDOW, errors="replace",
        )
        out = (p.stdout or "").strip()
        return out if out else (p.stderr or "").strip() or None
    except (OSError, subprocess.SubprocessError):
        return None


def ps(script, timeout=30):
    exe = shutil.which("powershell") or shutil.which("pwsh")
    if not exe:
        return None
    return run([exe, "-NoProfile", "-NonInteractive", "-Command", script], timeout)


def ps_json(script):
    out = ps(script + " | ConvertTo-Json -Compress -Depth 4")
    if not out:
        return []
    try:
        data = json.loads(out)
    except json.JSONDecodeError:
        return []
    return data if isinstance(data, list) else [data]


def gb(n_bytes):
    return round(n_bytes / (1024 ** 3), 1)


def first_line(text):
    return text.splitlines()[0].strip() if text else None


# --------------------------------------------------------------------------- #
# probes
# --------------------------------------------------------------------------- #
def probe_os():
    info = {
        "platform": platform.platform(),
        "machine": platform.machine(),
        "python": platform.python_version(),
        "is_windows": IS_WIN,
    }
    if IS_WIN:
        info["session_name"] = os.environ.get("SESSIONNAME")  # 'Console' vs 'RDP-Tcp#n'
        info["is_admin"] = bool(safe(lambda: ctypes.windll.shell32.IsUserAnAdmin(), 0))
        info["display"] = {
            "width": ctypes.windll.user32.GetSystemMetrics(0),
            "height": ctypes.windll.user32.GetSystemMetrics(1),
        }

        def long_paths():
            import winreg
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE,
                                r"SYSTEM\CurrentControlSet\Control\FileSystem") as k:
                return bool(winreg.QueryValueEx(k, "LongPathsEnabled")[0])
        try:
            info["long_paths_enabled"] = long_paths()
        except OSError:
            info["long_paths_enabled"] = None  # key missing: treat as unknown

        plan = run(["powercfg", "/getactivescheme"])
        info["power_plan"] = plan.split("(")[-1].rstrip(")") if plan and "(" in plan else plan
        battery = ps_json("Get-CimInstance Win32_Battery | Select-Object Name")
        info["has_battery"] = bool(battery)
    return info


def probe_cpu():
    if IS_WIN:
        rows = ps_json("Get-CimInstance Win32_Processor | Select-Object "
                       "Name,NumberOfCores,NumberOfLogicalProcessors,MaxClockSpeed")
        if rows:
            return {
                "name": " / ".join(r["Name"].strip() for r in rows),
                "sockets": len(rows),
                "physical_cores": sum(int(r["NumberOfCores"]) for r in rows),
                "logical_cores": sum(int(r["NumberOfLogicalProcessors"]) for r in rows),
                "max_mhz": max(int(r["MaxClockSpeed"]) for r in rows),
            }
    return {"name": platform.processor() or "unknown",
            "physical_cores": None, "logical_cores": os.cpu_count()}


def probe_ram():
    total = avail = None
    if IS_WIN:
        class MEMSTAT(ctypes.Structure):
            _fields_ = [("dwLength", ctypes.c_ulong), ("dwMemoryLoad", ctypes.c_ulong),
                        ("ullTotalPhys", ctypes.c_ulonglong), ("ullAvailPhys", ctypes.c_ulonglong),
                        ("ullTotalPageFile", ctypes.c_ulonglong), ("ullAvailPageFile", ctypes.c_ulonglong),
                        ("ullTotalVirtual", ctypes.c_ulonglong), ("ullAvailVirtual", ctypes.c_ulonglong),
                        ("sullAvailExtendedVirtual", ctypes.c_ulonglong)]
        m = MEMSTAT()
        m.dwLength = ctypes.sizeof(MEMSTAT)
        ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m))
        total, avail = m.ullTotalPhys, m.ullAvailPhys
    else:
        total = os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES")
        avail = os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_AVPHYS_PAGES")
    info = {"total_gb": gb(total), "available_gb": gb(avail)}
    if IS_WIN:
        sticks = ps_json("Get-CimInstance Win32_PhysicalMemory | Select-Object "
                         "Capacity,Speed,ConfiguredClockSpeed")
        if sticks:
            info["sticks"] = len(sticks)
            info["stick_gb"] = [gb(int(s["Capacity"])) for s in sticks]
            info["speed_mts"] = max(int(s.get("ConfiguredClockSpeed") or s.get("Speed") or 0)
                                    for s in sticks) or None
    return info


def _registry_vram():
    """Dedicated VRAM by adapter name. WMI's AdapterRAM caps at 4 GB, so read the registry."""
    import winreg
    base = r"SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}"
    result = {}
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, base) as root:
        for i in range(winreg.QueryInfoKey(root)[0]):
            name = winreg.EnumKey(root, i)
            if not name.isdigit():
                continue
            try:
                with winreg.OpenKey(root, name) as sub:
                    desc = winreg.QueryValueEx(sub, "DriverDesc")[0]
                    mem = winreg.QueryValueEx(sub, "HardwareInformation.qwMemorySize")[0]
            except OSError:
                continue
            if isinstance(mem, (bytes, bytearray)):
                mem = int.from_bytes(mem, "little")
            result[desc] = int(mem)
    return result


def _nvidia_smi():
    exe = shutil.which("nvidia-smi")
    if not exe and IS_WIN:
        for cand in (r"C:\Windows\System32\nvidia-smi.exe",
                     r"C:\Program Files\NVIDIA Corporation\NVSMI\nvidia-smi.exe"):
            if Path(cand).exists():
                exe = cand
                break
    if not exe:
        return []
    out = run([exe, "--query-gpu=name,memory.total,memory.used,driver_version,"
                    "pcie.link.gen.current,pcie.link.width.current,power.limit",
               "--format=csv,noheader,nounits"])
    gpus = []
    for line in (out or "").splitlines():
        p = [x.strip() for x in line.split(",")]
        if len(p) >= 7 and p[1].replace(".", "").isdigit():
            gpus.append({"name": p[0], "vram_total_mb": int(float(p[1])),
                         "vram_used_mb": int(float(p[2])), "driver": p[3],
                         "pcie_gen": p[4], "pcie_width": p[5], "power_limit_w": p[6]})
    return gpus


def probe_gpu():
    smi = _nvidia_smi()
    reg = safe(_registry_vram, {}) if IS_WIN else {}
    reg = reg if "error" not in reg else {}
    controllers = ps_json("Get-CimInstance Win32_VideoController | Select-Object "
                          "Name,DriverVersion,CurrentHorizontalResolution,"
                          "CurrentVerticalResolution,CurrentRefreshRate") if IS_WIN else []
    gpus = []
    for c in controllers:
        name = c.get("Name", "unknown")
        entry = {"name": name, "driver": c.get("DriverVersion"),
                 "vram_mb": None, "vram_source": None, "vendor": "other"}
        low = name.lower()
        entry["vendor"] = ("nvidia" if "nvidia" in low else "amd" if ("amd" in low or "radeon" in low)
                           else "intel" if "intel" in low else "other")
        match = next((s for s in smi if s["name"].lower() in low or low in s["name"].lower()), None)
        if match:
            entry.update(vram_mb=match["vram_total_mb"], vram_source="nvidia-smi",
                         vram_used_mb=match["vram_used_mb"], pcie=f"Gen{match['pcie_gen']} x{match['pcie_width']}",
                         power_limit_w=match["power_limit_w"])
        elif name in reg:
            entry.update(vram_mb=reg[name] // (1024 * 1024), vram_source="registry")
        gpus.append(entry)
    if not gpus and smi:  # non-Windows or WMI failure
        gpus = [{"name": s["name"], "vendor": "nvidia", "vram_mb": s["vram_total_mb"],
                 "vram_source": "nvidia-smi", "driver": s["driver"]} for s in smi]
    return gpus


def probe_disks(paths):
    physical = ps_json("Get-PhysicalDisk | Select-Object FriendlyName,MediaType,BusType,Size") if IS_WIN else []
    out = {"physical": [{"name": d.get("FriendlyName"), "media": d.get("MediaType"),
                         "bus": d.get("BusType"), "size_gb": gb(int(d["Size"])) if d.get("Size") else None}
                        for d in physical],
           "paths": {}}
    for label, p in paths.items():
        if not p:
            continue
        p = Path(p)
        try:
            usage = shutil.disk_usage(p if p.exists() else p.anchor)
        except OSError:
            continue
        entry = {"path": str(p), "free_gb": gb(usage.free), "total_gb": gb(usage.total)}
        if IS_WIN and p.drive:
            letter = p.drive.rstrip(":")
            rows = ps_json(f"Get-Partition -DriveLetter {letter} | Get-Disk | Get-PhysicalDisk | "
                           "Select-Object FriendlyName,MediaType,BusType")
            if rows:
                entry["media"] = rows[0].get("MediaType")
                entry["bus"] = rows[0].get("BusType")
        out["paths"][label] = entry
    return out


GAME_REL_EXES = (r"Binaries\MirrorsEdge.exe", "MirrorsEdge.exe")


def _game_candidates():
    cands = []
    pf = [os.environ.get("ProgramFiles(x86)"), os.environ.get("ProgramFiles")]
    subs = [r"Origin Games\Mirror's Edge", r"EA Games\Mirror's Edge", r"EA Games\Mirrors Edge",
            r"Steam\steamapps\common\mirrors edge", r"Steam\steamapps\common\Mirror's Edge",
            r"Steam\steamapps\common\Mirrors Edge"]
    for base in pf:
        if base:
            cands += [Path(base) / s for s in subs]
    if IS_WIN:
        for letter in "CDEFGH":
            root = Path(f"{letter}:\\")
            for lib in ("SteamLibrary", "Games", r"Program Files (x86)\Steam", r"Origin Games"):
                for g in ("mirrors edge", "Mirror's Edge", "Mirrors Edge"):
                    cands.append(root / lib / "steamapps" / "common" / g)
                    cands.append(root / lib / g)
        import winreg
        for hive, key, val in (
            (winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\WOW6432Node\EA Games\Mirror's Edge", "Install Dir"),
            (winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\EA Games\Mirror's Edge", "Install Dir"),
        ):
            try:
                with winreg.OpenKey(hive, key) as k:
                    cands.insert(0, Path(winreg.QueryValueEx(k, val)[0]))
            except OSError:
                pass
    return cands


def probe_game(explicit):
    cands = [Path(explicit)] if explicit else _game_candidates()
    for c in cands:
        for rel in GAME_REL_EXES:
            exe = c / rel
            if exe.exists():
                return {"found": True, "dir": str(c), "exe": str(exe),
                        "dir_writable_without_elevation": os.access(c, os.W_OK),
                        "mirage_installed": (exe.parent / "dinput8.dll").exists()
                                            or (c / "mirage").exists()}
    return {"found": False, "searched": len(cands),
            "hint": "pass --game-dir <folder containing MirrorsEdge.exe or Binaries\\MirrorsEdge.exe>"}


TOOLS = {
    "git": ["git", "--version"], "uv": ["uv", "--version"], "cmake": ["cmake", "--version"],
    "ninja": ["ninja", "--version"], "node": ["node", "--version"], "gh": ["gh", "--version"],
    "clang-format": ["clang-format", "--version"], "claude": ["claude", "--version"],
    "codex": ["codex", "--version"], "ollama": ["ollama", "--version"],
    "llama-server": None, "lms (LM Studio CLI)": None,
}


def probe_tools():
    res = {}
    for name, cmd in TOOLS.items():
        exe = shutil.which(cmd[0] if cmd else name.split()[0])
        entry = {"found": bool(exe), "path": exe}
        if exe and cmd:
            entry["version"] = first_line(run([exe] + cmd[1:], timeout=10))
        res[name] = entry

    dotnet = shutil.which("dotnet")
    sdks = (run([dotnet, "--list-sdks"]) or "").splitlines() if dotnet else []
    res["dotnet"] = {"found": bool(dotnet), "sdks": [s.split()[0] for s in sdks],
                     "has_net10": any(s.startswith("10.") for s in sdks)}

    # Visual Studio with the C++ x86/x64 toolset (Mirage is 32-bit)
    vswhere = None
    if IS_WIN:
        pf86 = os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")
        cand = Path(pf86) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
        vswhere = str(cand) if cand.exists() else None
    vs = {"found": False}
    if vswhere:
        out = run([vswhere, "-latest", "-products", "*", "-requires",
                   "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                   "-property", "installationPath"])
        name = run([vswhere, "-latest", "-products", "*", "-property", "displayName"])
        vs = {"found": bool(out), "path": out, "name": name}
    res["visual_studio_cpp"] = vs
    return res


def _http_json(url, timeout=2):
    with urllib.request.urlopen(url, timeout=timeout) as r:  # noqa: S310 (localhost only)
        return json.loads(r.read().decode("utf-8", "replace"))


def probe_local_ai(no_network):
    info = {"ollama": {"running": False}, "lm_studio": {"running": False}}
    if no_network:
        return info
    try:
        data = _http_json("http://127.0.0.1:11434/api/tags")
        info["ollama"] = {"running": True, "models": [
            {"name": m["name"], "size_gb": gb(m.get("size", 0))} for m in data.get("models", [])]}
    except Exception:  # noqa: BLE001
        pass
    try:
        data = _http_json("http://127.0.0.1:1234/v1/models")
        info["lm_studio"] = {"running": True, "models": [m["id"] for m in data.get("data", [])]}
    except Exception:  # noqa: BLE001
        pass
    for env in ("OLLAMA_MODELS",):
        info[env] = os.environ.get(env)
    return info


def dir_size_gb(path, limit_files=200_000):
    total = n = 0
    for root, _dirs, files in os.walk(path):
        for f in files:
            try:
                total += os.path.getsize(os.path.join(root, f))
            except OSError:
                pass
            n += 1
            if n >= limit_files:
                return gb(total), True
    return gb(total), False


def probe_repo(repo):
    if not repo:
        return {"found": False}
    repo = Path(repo)
    info = {"found": repo.exists(), "path": str(repo),
            "looks_like_mirage": (repo / "CMakePresets.json").exists() and (repo / "loader").exists()}
    build = repo / "build"
    if build.exists():
        size, truncated = dir_size_gb(build)
        info["build_dir_gb"] = size
        info["build_dir_size_truncated"] = truncated
    if IS_WIN:
        excl = ps("(Get-MpPreference).ExclusionPath | ConvertTo-Json -Compress")
        try:
            parsed = json.loads(excl) if excl else None
        except json.JSONDecodeError:
            parsed = None
        if isinstance(parsed, str):
            parsed = [parsed]
        if not parsed or any("N/A" in str(x) for x in parsed):
            info["defender_excluded"] = "unknown (run elevated to check)"
        else:
            rp = str(repo).lower()
            info["defender_excluded"] = any(rp.startswith(str(x).lower()) for x in parsed)
    return info


# --------------------------------------------------------------------------- #
# analysis
# --------------------------------------------------------------------------- #
PARAM_CLASSES = [3, 4, 7, 8, 9, 12, 14, 20, 24, 27, 32, 34, 70]


def recommend(report):
    gpus = [g for g in report["gpu"] if g.get("vram_mb")]
    best = max(gpus, key=lambda g: g["vram_mb"]) if gpus else None
    ram = report["ram"]["total_gb"]
    cpu = report["cpu"]
    logical = cpu.get("logical_cores") or os.cpu_count() or 4
    rec = {"warnings": [], "notes": []}

    if best:
        vram = best["vram_mb"] / 1024
        weights_budget = max(0.0, vram - GPU_RESERVE_GB - KV_CACHE_GB)
        max_b = weights_budget / Q4_GB_PER_B_PARAM
        fit = max([c for c in PARAM_CLASSES if c <= max_b], default=None)
        rec["gpu"] = {"name": best["name"], "vram_gb": round(vram, 1),
                      "weights_budget_gb": round(weights_budget, 1),
                      "max_dense_q4_params_b": round(max_b, 1), "largest_class_b": fit}
        if best["vendor"] == "intel" or (best.get("vram_source") == "registry" and vram < 2):
            rec["warnings"].append("Best adapter looks integrated/shared-memory; "
                                   "treat VRAM numbers as unreliable and test real throughput.")
        if fit is None:
            tier, roles = "none", "No useful GPU inference. Skip the local tier or run <=4B on CPU for triage only."
        elif fit < 7:
            tier, roles = "tiny", "Log triage, commit/changelog drafts. Too weak for review."
        elif fit < 14:
            tier, roles = "small", "Adds docs fixes, memory-staleness checks, simple Lua mods. Critic is unreliable."
        elif fit < 27:
            tier, roles = "medium", "Adds first-pass critic and routine Lua/content mods."
        else:
            tier, roles = "large", "Adds routine C++ fixes. Still escalate loader/hook work to Claude."
        rec["local_model"] = {"tier": tier, "suggested_roles": roles}
        if ram >= 32 and vram >= 8:
            rec["notes"].append("RAM >= 32 GB and VRAM >= 8 GB: a ~30B-class MoE model with expert "
                                "offload to system RAM may be viable (depends on runtime support; benchmark it).")
        if vram <= 16:
            rec["notes"].append("Same-machine VRAM contention: have the game lane evict the model "
                                "(e.g. Ollama keep_alive=0) before `mirage game-test`, and reload after.")
        else:
            rec["notes"].append("Enough VRAM to likely keep the model resident during game-test; "
                                "verify with nvidia-smi while the game runs.")
    else:
        rec["warnings"].append("No GPU VRAM detected. Local inference would be CPU-only (slow).")
        rec["local_model"] = {"tier": "none", "suggested_roles": "Use cloud models; local tier optional."}

    cores_limit = logical // 4
    ram_limit = int(ram // 8)
    parallel = max(1, min(cores_limit, ram_limit, 4))
    rec["parallel_worktrees"] = parallel
    rec["notes"].append(f"Suggested parallel agent worktrees/builds: {parallel} "
                        f"(heuristic: min(logical_cores/4, RAM_GB/8), capped at 4). The game lane is always 1.")
    if ram < 16:
        rec["warnings"].append("Under 16 GB RAM: MSVC builds, the game and a local model will fight for memory.")

    # path / environment checks
    os_i = report["os"]
    if IS_WIN:
        if os_i.get("session_name") and os_i["session_name"] != "Console":
            rec["warnings"].append(f"Session is '{os_i['session_name']}' (not Console). "
                                   "RDP sessions can break game launches when disconnected.")
        if not os_i.get("is_admin"):
            rec["notes"].append("Not elevated. Installer and Program Files writes need admin; "
                                "keep T3 tasks human-driven.")
        if os_i.get("long_paths_enabled") is False:
            rec["warnings"].append("Long paths are disabled; deep worktree/build paths may fail. "
                                   "Enable LongPathsEnabled or keep worktrees near the drive root.")
        plan = (os_i.get("power_plan") or "").lower()
        if plan and "high" not in plan and "ultimate" not in plan and not os_i.get("has_battery"):
            rec["notes"].append(f"Power plan is '{os_i['power_plan']}'. High performance helps build and inference times.")
        if os_i.get("has_battery"):
            rec["notes"].append("Battery detected (laptop): expect thermal throttling in long agent runs.")

    for label, d in report["disks"]["paths"].items():
        if d["free_gb"] < 50:
            rec["warnings"].append(f"Low free space on {label} ({d['free_gb']} GB). "
                                   "Worktree build dirs and model files add up.")
        if str(d.get("media", "")).upper() == "HDD":
            rec["warnings"].append(f"{label} is on an HDD; builds and game loads will be slow.")

    repo = report["repo"]
    if repo.get("build_dir_gb"):
        free = report["disks"]["paths"].get("repo", {}).get("free_gb")
        rec["notes"].append(f"Your build/ is {repo['build_dir_gb']} GB; each extra worktree needs about that much"
                            + (f" ({free} GB free on the repo drive)." if free else "."))
    if repo.get("defender_excluded") is False:
        rec["warnings"].append("Repo path is not excluded from Defender real-time scanning; "
                               "builds and many-small-file worktrees are noticeably slower.")

    tools = report["tools"]
    required = ["git", "uv", "cmake", "ninja"]
    for t in required:
        if not tools[t]["found"]:
            rec["warnings"].append(f"Missing required tool: {t}.")
    if IS_WIN and not tools["visual_studio_cpp"]["found"]:
        rec["warnings"].append("Visual Studio C++ x86/x64 build tools not found (Mirage builds 32-bit).")
    if tools["dotnet"]["found"] and not tools["dotnet"]["has_net10"]:
        rec["warnings"].append(".NET SDK 10 not found (needed for C# mods / managed/Mirage).")
    for t in ("claude", "codex"):
        if not tools[t]["found"]:
            rec["notes"].append(f"{t} CLI not on PATH (needed for that agent role).")
    if not (tools["ollama"]["found"] or tools["llama-server"]["found"] or tools["lms (LM Studio CLI)"]["found"]):
        rec["notes"].append("No local inference runtime found (Ollama, llama.cpp server, LM Studio).")

    game = report["game"]
    if not game["found"]:
        rec["warnings"].append("Mirror's Edge install not found; game lane cannot be configured until it is.")
    elif not game.get("dir_writable_without_elevation"):
        rec["notes"].append("Game dir is not writable without elevation. Consider a dedicated test copy "
                            "for the agent game lane so installs never touch your main install.")
    return rec


# --------------------------------------------------------------------------- #
# rendering
# --------------------------------------------------------------------------- #
def md_report(r):
    L = []
    a = L.append
    a(f"# Mirage dev machine hardware report\n\nGenerated {r['generated']}\n")

    o, c, m = r["os"], r["cpu"], r["ram"]
    a("## System\n")
    a(f"- OS: {o['platform']}")
    a(f"- CPU: {c['name']} ({c.get('physical_cores')} cores / {c.get('logical_cores')} threads"
      + (f", up to {c['max_mhz']} MHz" if c.get("max_mhz") else "") + ")")
    ram_extra = ""
    if m.get("sticks"):
        ram_extra = f", {m['sticks']} stick(s) {m['stick_gb']} GB" + (f" @ {m['speed_mts']} MT/s" if m.get("speed_mts") else "")
    a(f"- RAM: {m['total_gb']} GB total, {m['available_gb']} GB available{ram_extra}")
    if IS_WIN:
        a(f"- Session: {o.get('session_name')}, elevated: {o.get('is_admin')}, "
          f"display: {o.get('display', {}).get('width')}x{o.get('display', {}).get('height')}")
        a(f"- Power plan: {o.get('power_plan')}, battery: {o.get('has_battery')}, "
          f"long paths: {o.get('long_paths_enabled')}")

    a("\n## GPU\n")
    if r["gpu"]:
        a("| Adapter | VRAM | Source | Driver | PCIe |")
        a("|---|---|---|---|---|")
        for g in r["gpu"]:
            v = f"{round(g['vram_mb'] / 1024, 1)} GB" if g.get("vram_mb") else "unknown"
            a(f"| {g['name']} | {v} | {g.get('vram_source') or '-'} | {g.get('driver') or '-'} | {g.get('pcie') or '-'} |")
    else:
        a("No adapters detected.")

    a("\n## Storage\n")
    for d in r["disks"]["physical"]:
        a(f"- Disk: {d['name']} ({d['media']}, {d['bus']}, {d['size_gb']} GB)")
    for label, d in r["disks"]["paths"].items():
        a(f"- {label}: {d['path']} - {d['free_gb']} GB free of {d['total_gb']} GB"
          + (f" ({d.get('media')}/{d.get('bus')})" if d.get("media") else ""))

    a("\n## Game and repo\n")
    g = r["game"]
    if g["found"]:
        a(f"- Mirror's Edge: {g['exe']}")
        a(f"- Writable without elevation: {g['dir_writable_without_elevation']}, Mirage installed: {g['mirage_installed']}")
    else:
        a(f"- Mirror's Edge: NOT FOUND ({g.get('hint')})")
    rp = r["repo"]
    if rp.get("found"):
        a(f"- Repo: {rp['path']} (looks like Mirage: {rp['looks_like_mirage']})")
        if "build_dir_gb" in rp:
            a(f"- build/: {rp['build_dir_gb']} GB" + (" (truncated scan)" if rp.get("build_dir_size_truncated") else ""))
        if "defender_excluded" in rp:
            a(f"- Defender exclusion for repo: {rp['defender_excluded']}")
    else:
        a("- Repo: not specified (use --repo)")

    a("\n## Toolchain\n")
    a("| Tool | Status |")
    a("|---|---|")
    for name, t in r["tools"].items():
        if name == "dotnet":
            status = f"SDKs: {', '.join(t['sdks']) or 'none'} (net10: {t['has_net10']})" if t["found"] else "missing"
        elif name == "visual_studio_cpp":
            status = f"{t.get('name')} at {t.get('path')}" if t["found"] else "missing (C++ x86/x64 tools)"
        else:
            status = (t.get("version") or t["path"]) if t["found"] else "missing"
        a(f"| {name} | {status} |")

    ai = r["local_ai"]
    a("\n## Local inference runtimes\n")
    a(f"- Ollama running: {ai['ollama']['running']}"
      + (f", models: {', '.join(m['name'] + ' (' + str(m['size_gb']) + ' GB)' for m in ai['ollama'].get('models', [])) or 'none'}"
         if ai["ollama"]["running"] else ""))
    a(f"- LM Studio server running: {ai['lm_studio']['running']}"
      + (f", models: {', '.join(ai['lm_studio'].get('models', [])) or 'none'}" if ai["lm_studio"]["running"] else ""))

    rec = r["recommendations"]
    a("\n## Sizing recommendations (heuristics, not benchmarks)\n")
    if "gpu" in rec:
        gp = rec["gpu"]
        a(f"- Best GPU: {gp['name']} with {gp['vram_gb']} GB VRAM")
        a(f"- After {GPU_RESERVE_GB} GB reserve for desktop/game and {KV_CACHE_GB} GB for context, "
          f"about {gp['weights_budget_gb']} GB is left for weights")
        a(f"- That fits a dense Q4 model of up to roughly {gp['max_dense_q4_params_b']}B params "
          f"(largest standard class: {gp['largest_class_b']}B)")
    lm = rec["local_model"]
    a(f"- Local tier: **{lm['tier']}**. {lm['suggested_roles']}")
    a(f"- Parallel agent worktrees: **{rec['parallel_worktrees']}** (game lane: 1)")

    if rec["warnings"]:
        a("\n## Warnings\n")
        L.extend(f"- WARN: {w}" for w in rec["warnings"])
    if rec["notes"]:
        a("\n## Notes\n")
        L.extend(f"- {n}" for n in rec["notes"])
    a("")
    return "\n".join(L)


# --------------------------------------------------------------------------- #
def main():
    ap = argparse.ArgumentParser(description="Hardware report for the Mirage local-AI dev framework")
    ap.add_argument("--repo", help="path to your mirage checkout (auto-detected from cwd if possible)")
    ap.add_argument("--game-dir", help="Mirror's Edge install folder (skips auto-detect)")
    ap.add_argument("--out", default="hardware-report", help="output directory")
    ap.add_argument("--no-network", action="store_true", help="skip localhost Ollama/LM Studio probes")
    ap.add_argument("--quiet", action="store_true", help="do not print the report to stdout")
    args = ap.parse_args()

    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except Exception:  # noqa: BLE001
            pass

    repo = args.repo
    if not repo and (Path.cwd() / "CMakePresets.json").exists() and (Path.cwd() / "loader").exists():
        repo = str(Path.cwd())

    print("Collecting hardware info (this takes a few seconds)...", file=sys.stderr)
    report = {
        "generated": dt.datetime.now().isoformat(timespec="seconds"),
        "os": safe(probe_os, {}),
        "cpu": safe(probe_cpu, {"name": "unknown"}),
        "ram": safe(probe_ram, {"total_gb": 0, "available_gb": 0}),
        "gpu": safe(probe_gpu, []),
        "game": safe(lambda: probe_game(args.game_dir), {"found": False}),
        "repo": safe(lambda: probe_repo(repo), {"found": False}),
        "tools": safe(probe_tools, {}),
        "local_ai": safe(lambda: probe_local_ai(args.no_network), {}),
    }
    if isinstance(report["gpu"], dict):  # error dict from safe()
        report["gpu"] = []

    model_dir = os.environ.get("OLLAMA_MODELS") or str(Path.home() / ".ollama")
    report["disks"] = safe(lambda: probe_disks({
        "repo": repo,
        "game": report["game"].get("dir") if report["game"].get("found") else None,
        "models": model_dir,
        "home": str(Path.home()),
    }), {"physical": [], "paths": {}})

    # make sure analysis never sees error dicts in expected-list slots
    report["recommendations"] = safe(lambda: recommend(report),
                                     {"warnings": ["recommendation step failed"], "notes": [],
                                      "local_model": {"tier": "unknown", "suggested_roles": ""},
                                      "parallel_worktrees": 1})

    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    md = md_report(report)
    (out / "hardware-report.md").write_text(md, encoding="utf-8")
    (out / "hardware-report.json").write_text(json.dumps(report, indent=2, default=str), encoding="utf-8")
    if not args.quiet:
        print(md)
    print(f"\nWrote {out / 'hardware-report.md'} and {out / 'hardware-report.json'}", file=sys.stderr)


if __name__ == "__main__":
    main()
