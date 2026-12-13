#!/usr/bin/env python3
"""Which kinds of native object data in Mirror's Edge's cooked packages UnrealLib can't read or write yet.

    python .agents/skills/unreallib-gaps/scripts/ul_gaps.py [--top 40] [--all]

Joins three sources:
  * the game's objects: Mirage's content index (build/content-index.sqlite, `uv run mirage index` builds it):
    class, count and serialized bytes of all 2.5 M exports;
  * which classes have native data: classes with their own `Serialize(FArchive&)` in the UE3 3717 reference source
    (C:\\ai\\mirage-re\\reference). Every other class is tagged properties only, which UnrealLib reads and writes
    byte-exactly. A class inherits its nearest ancestor's serializer (class tree from the generated SDK);
  * what UnrealLib supports: the reader/writer table in its docs/assets.md and the read_/write_ functions its headers
    declare.

Prints one row per native serializer that UnrealLib lacks a reader or a writer for, biggest share of the game first.
DICE's own Serialize overrides (Td* classes) aren't in the reference source: UnrealLib's exact-consumption checks are
what reveal those. This is evidence for a severity judgement, not the judgement.
"""
from __future__ import annotations

import argparse
import os
import re
import sqlite3
import sys
from collections import defaultdict
from pathlib import Path

MIRAGE = Path(__file__).resolve().parents[4]
_WIN = os.name == "nt"
UNREALLIB = Path(os.environ.get("UNREALLIB_DIR",
                                r"C:\dev\cpp\lib\UnrealLib-compiler" if _WIN else "/mnt/c/dev/cpp/lib/UnrealLib-compiler"))
REFERENCE = Path(os.environ.get("UE3_REFERENCE_SRC",
                                r"C:\ai\mirage-re\reference\Unreal Engine [v3.0] [03-00-2008]\UnrealEngine3\Development\Src"
                                if _WIN else
                                "/mnt/c/ai/mirage-re/reference/Unreal Engine [v3.0] [03-00-2008]/UnrealEngine3/Development/Src"))
INDEX = MIRAGE / "build" / "content-index.sqlite"
SDK = MIRAGE / "sdk" / "include" / "sdk"

# Serializers UnrealLib covers outside docs/assets.md: the object header and tagged properties (generic), and the
# reflection classes it reads and its compiler builds.
GENERIC = {"Object", "Actor", "Component", "ActorComponent", "PrimitiveComponent"}
REFLECTION = {"Field", "Struct", "State", "Class", "Function", "ScriptStruct", "Enum", "Const", "TextBuffer",
              "Property", "ByteProperty", "IntProperty", "BoolProperty", "FloatProperty", "ObjectProperty",
              "ClassProperty", "NameProperty", "StrProperty", "ArrayProperty", "StructProperty", "MapProperty",
              "DelegateProperty", "InterfaceProperty", "ComponentProperty"}
SERIALIZE = re.compile(r"\bvoid\s+([AU])([A-Za-z0-9_]+)::Serialize\s*\(\s*FArchive")
SDK_HEADER = re.compile(r"^\s*// Class \w+\.(\w+) \(0x[0-9A-Fa-f]+ bytes\)")
SDK_DECL = re.compile(r"^\s*class [AUF](\w+) : public [AUF](\w+)")


def native_serializers() -> dict[str, str]:
    out = {}
    for f in REFERENCE.rglob("*"):
        if f.suffix not in (".cpp", ".h", ".inl"):
            continue
        for m in SERIALIZE.finditer(f.read_text(encoding="latin-1", errors="replace")):
            out.setdefault(m.group(2), str(f.relative_to(REFERENCE)))
    return out


def class_parents() -> dict[str, str]:
    parents, pending = {}, None
    for hpp in SDK.glob("*.hpp"):
        for line in hpp.read_text(encoding="utf-8", errors="replace").splitlines():
            if m := SDK_HEADER.match(line):
                pending = m.group(1)
            elif pending and (m := SDK_DECL.match(line)):
                parents[pending] = m.group(2)
                pending = None
    return parents


def unreallib_support() -> dict[str, tuple[bool, bool, str]]:
    """class -> (read, write, how), from docs/assets.md's table and the declared write_ functions."""
    headers = " ".join(p.read_text(encoding="utf-8", errors="replace") for p in (UNREALLIB / "include").rglob("*.h*"))
    writers = set(re.findall(r"\bwrite_([a-z0-9_]+)\s*\(", headers))
    support = {}
    doc = (UNREALLIB / "docs" / "assets.md").read_text(encoding="utf-8")
    for row in doc.splitlines():
        cells = [c.strip() for c in row.strip().strip("|").split("|")]
        if len(cells) < 3 or not cells[1].startswith("`"):
            continue
        reads = re.findall(r"read_([a-z0-9_]+)", cells[1])
        write = "write_" in cells[1] or any(r in writers for r in reads)
        for cls in re.findall(r"[A-Z][A-Za-z0-9]+", cells[0]):
            support[cls] = (bool(reads), write, cells[1])
    for cls in REFLECTION:
        support[cls] = (True, True, "Reflection reader + Compiler")
    return support


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--top", type=int, default=40)
    ap.add_argument("--all", action="store_true", help="also list serializers UnrealLib fully supports")
    a = ap.parse_args()
    for path, how in ((INDEX, "uv run mirage index (builds it)"), (REFERENCE, "UE3_REFERENCE_SRC"),
                      (UNREALLIB, "UNREALLIB_DIR"), (SDK, "uv run mirage sdk")):
        if not path.exists():
            print(f"missing {path} ({how})", file=sys.stderr)
            return 1
    serializers, parents, support = native_serializers(), class_parents(), unreallib_support()

    def serializer_of(cls: str | None) -> str | None:
        seen = set()
        while cls and cls not in seen:
            if cls in support or cls in serializers:
                return cls
            seen.add(cls)
            cls = parents.get(cls)
        return None

    rows = defaultdict(lambda: {"objects": 0, "bytes": 0, "classes": set()})
    for cls, n, size in sqlite3.connect(INDEX).execute("select class, count(*), sum(size) from objects group by class"):
        s = serializer_of(cls)
        if s is None or s in GENERIC:
            continue
        r = rows[s]
        r["objects"] += n
        r["bytes"] += size or 0
        r["classes"].add(cls)

    out = []
    for s, r in rows.items():
        read, write, how = support.get(s, (False, False, ""))
        if read and write and not a.all:
            continue
        out.append((r["bytes"], s, r, read, write, how))
    out.sort(reverse=True)
    print(f"{'serializer':28} {'objects':>9} {'MB':>8}  read  write  classes / reference file")
    for size, s, r, read, write, how in out[:a.top]:
        classes = ", ".join(sorted(r["classes"])[:4]) + (", ..." if len(r["classes"]) > 4 else "")
        print(f"{s:28} {r['objects']:>9} {size / 1e6:>8.1f}  {'yes' if read else 'no':4}  {'yes' if write else 'no':5}  "
              f"{classes}  [{serializers.get(s, how)}]")
    return 0


if __name__ == "__main__":
    sys.exit(main())
