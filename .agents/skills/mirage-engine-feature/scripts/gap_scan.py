#!/usr/bin/env python3
"""Lists engine class families in Mirror's Edge's SDK that Mirage's own code never mentions: candidates for an engine
feature mods can't reach yet.

    python .agents/skills/mirage-engine-feature/scripts/gap_scan.py [--top 40] [--package Engine] [--grep vehicle]

Reads the generated SDK (sdk/include/sdk/*.hpp, so only classes the shipped game really has) and searches Mirage's
sources (loader, managed, mods, examples, tests/mods, tools/mirage_tools). A class counts as used when its C++ name
(ASVehicle) appears anywhere, or its bare name (SVehicle) appears in a string, Lua, UnrealScript or TOML file. A
"family" is an unused class whose parent is used: the edge of what Mirage touches. Families are ranked by how many
classes and functions sit under them. Name matching is a heuristic: a family listed here still needs checking.
`mirage api coverage` answers a different question (how much of a type the Lua bindings expose).
"""
from __future__ import annotations

import argparse
import re
import sys
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
SDK = ROOT / "sdk" / "include" / "sdk"
SOURCES = ["loader/src", "loader/include", "managed", "mods", "examples/mods", "tests/mods", "tools/mirage_tools"]
CODE_EXT = {".cpp", ".h", ".hpp", ".cs", ".py"}
TEXT_EXT = {".lua", ".uc", ".toml", ".md"}
HEADER = re.compile(r"^\s*// Class (\w+)\.(\w+) \(0x[0-9A-Fa-f]+ bytes\)")
DECL = re.compile(r"^\s*class (\w+) : public (\w+)")
METHOD = re.compile(r"^\s+[\w:<>*&, ]+\s+\*?\s*\w+\(.*\);")
STRING = re.compile(r'"([^"\\\n]*)"')
WORD = re.compile(r"\w+")


def parse_sdk():
    classes = {}  # C++ name -> dict(package, name, parent, methods)
    current = None
    for hpp in sorted(SDK.glob("*.hpp")):
        pending = None
        for line in hpp.read_text(encoding="utf-8", errors="replace").splitlines():
            if m := HEADER.match(line):
                pending = (m.group(1), m.group(2))
                continue
            if pending and (m := DECL.match(line)):
                current = m.group(1)
                classes[current] = {"package": pending[0], "name": pending[1], "parent": m.group(2), "methods": 0}
                pending = None
                continue
            if current and METHOD.match(line):
                classes[current]["methods"] += 1
    return classes


def mirage_words():
    code, text = set(), set()
    for rel in SOURCES:
        base = ROOT / rel
        if not base.exists():
            continue
        for f in base.rglob("*"):
            if not f.is_file() or "__pycache__" in f.parts or f.suffix not in CODE_EXT | TEXT_EXT:
                continue
            body = f.read_text(encoding="utf-8", errors="replace")
            code.update(WORD.findall(body))
            if f.suffix in TEXT_EXT:
                text.update(WORD.findall(body))
            else:
                for s in STRING.findall(body):
                    text.update(WORD.findall(s))
    return code, text


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--top", type=int, default=40)
    ap.add_argument("--package", help="only families from this package (Engine, GameFramework, TdGame, ...)")
    ap.add_argument("--grep", help="only families whose name or a member class contains this (case-insensitive)")
    a = ap.parse_args()
    if not SDK.is_dir():
        print(f"no SDK at {SDK}: run `uv run mirage sdk` first", file=sys.stderr)
        return 1
    classes = parse_sdk()
    code, text = mirage_words()
    used = {c for c, info in classes.items() if c in code or info["name"] in text}
    children = defaultdict(list)
    for c, info in classes.items():
        children[info["parent"]].append(c)

    def subtree(c):
        out, stack = [], [c]
        while stack:
            x = stack.pop()
            out.append(x)
            stack.extend(children.get(x, []))
        return out

    families = []
    for c, info in classes.items():
        if c in used or info["parent"] not in used and info["parent"] in classes:
            continue
        members = [m for m in subtree(c) if m not in used]
        if a.package and info["package"] != a.package:
            continue
        if a.grep and not any(a.grep.lower() in classes[m]["name"].lower() for m in members):
            continue
        methods = sum(classes[m]["methods"] for m in members)
        families.append((len(members) * 3 + methods, c, members, methods))
    families.sort(reverse=True)
    print(f"{len(classes)} SDK classes, {len(used)} mentioned by Mirage, {len(families)} untouched families\n")
    for _score, c, members, methods in families[:a.top]:
        info = classes[c]
        sample = ", ".join(classes[m]["name"] for m in members[1:6])
        print(f"{info['package']}.{info['name']} (extends {classes.get(info['parent'], {}).get('name', info['parent'])}): "
              f"{len(members)} classes, {methods} functions" + (f"  [{sample}{', ...' if len(members) > 6 else ''}]"
                                                                 if sample else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
