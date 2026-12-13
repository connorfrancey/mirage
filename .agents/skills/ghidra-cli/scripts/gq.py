#!/usr/bin/env python3
"""Compact Ghidra queries for Mirror's Edge reverse engineering: the calls an agent makes most, in one line of shell
and a few lines of output instead of a tool call that returns pages of JSON.

    python gq.py status                       which server answers (GUI 8080 or headless 8090), program, version
    python gq.py funcs <filter> [-n 50]       functions whose name contains <filter>: address  name
    python gq.py strings <filter> [-n 50]     defined strings containing <filter>: address  "value"
    python gq.py decomp <addr|name> [--grep RE [-C 3]] [--max 120] [--locals]
                                              pseudocode without the local-variable block (often 100 lines), trimmed
    python gq.py dis <addr> [-n 40]           a function's instructions: address  instruction
    python gq.py func <addr>                  name, signature, body range of the function containing <addr>
    python gq.py xrefs <addr> [-n 50]         references to <addr>: from  type  function
    python gq.py xfrom <addr> [-n 50]         references from <addr>
    python gq.py callers <addr|name> [-n 50]  functions calling it (one line each, deduplicated)
    python gq.py native <Class> [<Fn>]        native exec functions from REIA's names (ASVehicle::execHasWheelsOnGround)
    python gq.py mem <addr> [-l 64]           bytes at <addr> as hex
    python gq.py batch <file|->               one command per line, one process (lines starting with # are skipped)

Addresses take 0x00fb6360, 00fb6360 or 16474976 (decimal: REIA's kb stores them so). --json prints the server's
answer unchanged. The server: $GHIDRA_URL, else the GUI's GhidraMCP (127.0.0.1:8080), else the headless one
`ghidra_serve.py start` runs (127.0.0.1:8090). Read-only: nothing here renames or saves.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shlex
import sqlite3
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

SERVERS = [os.environ["GHIDRA_URL"]] if os.environ.get("GHIDRA_URL") else ["http://127.0.0.1:8080/",
                                                                           "http://127.0.0.1:8090/"]
REIA_KB = Path(os.environ.get("REIA_KB", r"C:\ai\mirage-re\.reia\kb.sqlite"))
DECLARATION = re.compile(r"^\s+[A-Za-z_][\w\s\*]*?[\s\*]\*?[A-Za-z_]\w*(\s*\[[^\]]*\])*\s*;\s*$")
_base: str | None = None


class GhidraError(RuntimeError):
    pass


def _open(url: str, timeout: int):
    p = urllib.parse.urlparse(url)
    headers = {}
    if p.hostname not in (None, "127.0.0.1", "localhost"):
        headers["Host"] = f"127.0.0.1:{p.port or 8080}"
    return urllib.request.urlopen(urllib.request.Request(url, headers=headers), timeout=timeout)


def base() -> str:
    global _base
    if _base:
        return _base
    for url in SERVERS:
        try:
            with _open(urllib.parse.urljoin(url, "health"), timeout=2) as r:
                if json.load(r).get("success"):
                    _base = url
                    return url
        except (OSError, ValueError):
            continue
    raise GhidraError("no Ghidra server: open the project in the Ghidra GUI (GhidraMCP plugin on 8080), or run "
                      "`python ghidra_serve.py start` for a headless one (8090)")


def get(endpoint: str, **params):
    query = urllib.parse.urlencode({k: v for k, v in params.items() if v is not None})
    url = urllib.parse.urljoin(base(), endpoint) + ("?" + query if query else "")
    try:
        with _open(url, timeout=120) as r:
            answer = json.load(r)
    except urllib.error.HTTPError as e:
        try:
            answer = json.load(e)
        except ValueError:
            raise GhidraError(f"{endpoint}: HTTP {e.code}") from e
    if not answer.get("success", False):
        err = answer.get("error") or answer
        raise GhidraError(f"{endpoint}: {err.get('message', err) if isinstance(err, dict) else err}")
    return answer.get("data")


def addr(text: str) -> str:
    t = text.strip().lower()
    if t.startswith("0x"):
        return f"{int(t, 16):08x}"
    if t.isdigit() and len(t) > 8:          # REIA kb addresses are decimal
        return f"{int(t):08x}"
    return t.zfill(8) if re.fullmatch(r"[0-9a-f]+", t) else t


def is_addr(text: str) -> bool:
    return bool(re.fullmatch(r"(0x)?[0-9a-fA-F]{6,10}", text.strip()))


def items(data) -> list:
    return data.get("items", []) if isinstance(data, dict) else (data or [])


def more(data, shown: int) -> str:
    total = data.get("total") if isinstance(data, dict) else None
    return f"... {total - shown} more (raise -n)" if total and total > shown else ""


def out(lines, raw=None, as_json=False):
    if as_json:
        print(json.dumps(raw, indent=1))
        return
    for line in lines:
        if line:
            print(line)


# ---- Commands -------------------------------------------------------------------------------------------------------

def cmd_status(a):
    h = get("health")
    p = h.get("program", {})
    out([f"{base()}  mode={h.get('mode')}  ghidra={h.get('ghidra_version')}  program={p.get('name')} "
         f"({p.get('language_id')})"], h, a.json)


def cmd_funcs(a):
    d = get("functions", filter=a.filter, limit=a.n)
    rows = items(d)
    out([f"{f['address']}  {f['name']}" for f in rows] + [more(d, len(rows))], d, a.json)


def cmd_strings(a):
    d = get("strings", filter=a.filter, limit=a.n)
    rows = items(d)
    out([f"{s['address']}  {json.dumps(s.get('value', ''))}" for s in rows] + [more(d, len(rows))], d, a.json)


def resolve(target: str) -> str:
    """An address for `target`: itself, or the function whose name matches."""
    if is_addr(target):
        return addr(target)
    rows = items(get("functions", filter=target, limit=20))
    exact = [f for f in rows if f["name"] == target or f["name"].endswith("::" + target)]
    pick = exact or rows
    if not pick:
        raise GhidraError(f"no function named like {target!r}")
    if len(pick) > 1 and not exact:
        names = ", ".join(f"{f['name']}@{f['address']}" for f in pick[:5])
        raise GhidraError(f"{target!r} is ambiguous: {names}")
    return pick[0]["address"]


def compact_code(code: str, keep_locals: bool) -> list[str]:
    """The pseudocode without the local-variable declarations at the top of the body, blank runs collapsed."""
    result, in_head, dropped = [], False, 0
    for line in code.replace("\r", "").split("\n"):
        line = line.rstrip()
        if not line.strip() or "WARNING: Globals starting with" in line:
            if result and result[-1] != "":
                result.append("")
            continue
        if line == "{" and not in_head and not dropped:
            in_head = True
            result.append(line)
            continue
        if in_head and not keep_locals and DECLARATION.match(line):
            dropped += 1
            continue
        if in_head and dropped:
            result.append(f"  /* {dropped} local declarations hidden (--locals shows them) */")
        in_head = False
        result.append(line)
    while result and result[-1] == "":
        result.pop()
    return result


def cmd_decomp(a):
    at = resolve(a.target)
    d = get("decompile_function", address=at)
    if a.json:
        out([], d, True)
        return
    name = d.get("function", {}).get("name", at) if isinstance(d, dict) else at
    code = compact_code(d.get("code", "") if isinstance(d, dict) else str(d), a.locals)
    if a.grep:
        rx = re.compile(a.grep)
        keep = set()
        for i, line in enumerate(code):
            if rx.search(line):
                keep.update(range(max(0, i - a.C), min(len(code), i + a.C + 1)))
        lines, last = [], -2
        for i in sorted(keep):
            if i != last + 1:
                lines.append("  ...")
            lines.append(f"{i + 1:4}: {code[i]}")
            last = i
        code = lines or [f"(no line matches {a.grep!r})"]
    elif len(code) > a.max:
        code = code[:a.max] + [f"... {len(code) - a.max} more lines (--max {len(code)}, or --grep RE)"]
    out([f"// {name} @ {at}"] + code)


def cmd_dis(a):
    d = get("disassemble_function", address=addr(a.addr), limit=a.n)
    rows = items(d)
    out([f"{i['address']}  {i['instruction']}" + (f"   ; {i['comment']}" if i.get("comment") else "")
         for i in rows] + [more(d, len(rows))], d, a.json)


def cmd_func(a):
    f = get("function", address=addr(a.addr))
    out([f"{f.get('address')}  {f.get('name')}  [{f.get('body_start')}..{f.get('body_end')}, {f.get('body_size')} B]",
         f"  {f.get('signature')}"], f, a.json)


def xref_lines(d):
    return [f"{x.get('from') or x.get('to')}  {x.get('type', ''):<16} "
            f"{x.get('from_function') or x.get('to_function') or ''}" for x in items(d)]


def cmd_xrefs(a):
    d = get("xrefs_to", address=addr(a.addr), limit=a.n)
    out(xref_lines(d) + [more(d, len(items(d)))], d, a.json)


def cmd_xfrom(a):
    d = get("xrefs_from", address=addr(a.addr), limit=a.n)
    out(xref_lines(d) + [more(d, len(items(d)))], d, a.json)


def cmd_callers(a):
    d = get("xrefs_to", address=resolve(a.target), limit=a.n)
    seen = {}
    for x in items(d):
        fn = x.get("from_function") or f"(no function) {x.get('from')}"
        seen.setdefault(fn, x.get("from"))
    out([f"{at}  {fn}" for fn, at in seen.items()] + [more(d, len(items(d)))], d, a.json)


def cmd_native(a):
    pattern = f"%{a.cls}%exec{a.native or ''}%"
    rows = []
    if REIA_KB.exists():
        with sqlite3.connect(f"file:{REIA_KB}?mode=ro", uri=True) as db:
            rows = db.execute("select address, name, confidence from symbols where name like ? order by name",
                              (pattern,)).fetchall()
    if rows:
        out([f"{int(at):08x}  {name}  ({conf})" for at, name, conf in rows])
        return
    d = get("functions", filter=f"exec{a.native or ''}", limit=200)     # Ghidra's own names otherwise
    hits = [f for f in items(d) if a.cls.lower() in f["name"].lower()]
    out([f"{f['address']}  {f['name']}" for f in hits] or [f"no native matches {pattern} (REIA kb: {REIA_KB})"])


def cmd_mem(a):
    d = get("read_memory", address=addr(a.addr), length=a.l)
    shown = (d.get("bytes") or d.get("hex") or d) if isinstance(d, dict) else d
    out([str(shown)], d, a.json)


def cmd_batch(a):
    src = sys.stdin if a.file == "-" else open(a.file, encoding="utf-8")
    for line in src:
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        print(f"$ {line}")
        try:
            run(shlex.split(line))
        except (GhidraError, SystemExit) as e:
            print(f"error: {e}")


def parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(prog="gq", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--json", action="store_true", help="the server's answer unchanged")
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("status").set_defaults(fn=cmd_status)
    for name, fn in (("funcs", cmd_funcs), ("strings", cmd_strings)):
        s = sub.add_parser(name)
        s.add_argument("filter")
        s.add_argument("-n", type=int, default=50)
        s.set_defaults(fn=fn)
    s = sub.add_parser("decomp")
    s.add_argument("target")
    s.add_argument("--grep")
    s.add_argument("-C", type=int, default=3)
    s.add_argument("--max", type=int, default=120)
    s.add_argument("--locals", action="store_true")
    s.set_defaults(fn=cmd_decomp)
    for name, fn, n in (("dis", cmd_dis, 40), ("xrefs", cmd_xrefs, 50), ("xfrom", cmd_xfrom, 50)):
        s = sub.add_parser(name)
        s.add_argument("addr")
        s.add_argument("-n", type=int, default=n)
        s.set_defaults(fn=fn)
    s = sub.add_parser("func")
    s.add_argument("addr")
    s.set_defaults(fn=cmd_func)
    s = sub.add_parser("callers")
    s.add_argument("target")
    s.add_argument("-n", type=int, default=50)
    s.set_defaults(fn=cmd_callers)
    s = sub.add_parser("native")
    s.add_argument("cls")
    s.add_argument("native", nargs="?")
    s.set_defaults(fn=cmd_native)
    s = sub.add_parser("mem")
    s.add_argument("addr")
    s.add_argument("-l", type=int, default=64)
    s.set_defaults(fn=cmd_mem)
    s = sub.add_parser("batch")
    s.add_argument("file")
    s.set_defaults(fn=cmd_batch)
    return p


def run(argv: list[str]) -> None:
    a = parser().parse_args(argv)
    a.fn(a)


def main() -> int:
    try:
        run(sys.argv[1:])
    except GhidraError as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
