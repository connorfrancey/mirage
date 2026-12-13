"""Offline diagnostics for Mirage mod projects."""
from __future__ import annotations

import difflib
import math
import os
import re
import struct
import subprocess
import tomllib
import zlib
from dataclasses import dataclass
from functools import cache
from pathlib import Path

from .build import build_dir
from .game import project_version
from .toolchain import ROOT


@dataclass(frozen=True)
class Diagnostic:
    file: str
    line: int
    severity: str
    rule: str
    message: str


SKIP_DIRS = {"build", "bin", "obj", "dist", "node_modules", "sdk", "__pycache__"}
LUA_TOKEN = re.compile(r"--\[(=*)\[.*?\]\1\]|--[^\r\n]*|\[(=*)\[.*?\]\2\]|\"(?:\\.|[^\"\\])*\"|'(?:\\.|[^'\\])*'|[A-Za-z_]\w*|[^\s]", re.S)
SETTING = re.compile(r'\b(?:mirage::Get(?:<[^>]+>)?|(?:mod|Mod|this)\.Setting|Setting)\s*\(\s*["\']([\w.-]+)["\']')
GLOBALS = {"pawn": "TdPlayerPawn", "controller": "TdPlayerController", "world": "WorldInfo"}


@cache
def _loader_version() -> str:
    try:
        header = (ROOT / "loader/src/runtime/mods/mods.h").read_text(encoding="utf-8")
    except OSError:
        return project_version()
    match = re.search(r'\bkRuntimeVersion\s*=\s*"([^"]+)"', header)
    return match[1] if match else project_version()


def walk(folder: Path):
    for directory, dirs, files in os.walk(folder):
        dirs[:] = sorted(d for d in dirs if not d.startswith((".", "cmake-build-")) and d not in SKIP_DIRS)
        for name in sorted(files):
            yield Path(directory) / name


def projects(folder: Path):
    return [path.parent for path in walk(folder) if path.name == "mod.toml"]


def _checker() -> Path | None:
    filename = "mirage_lua_check.exe" if os.name == "nt" else "mirage_lua_check"
    for config in ("debug", "release"):
        path = build_dir(config) / filename
        if path.is_file():
            return path
    return None


def _run(checker: Path, args: list[str], source: str = "") -> tuple[int, str]:
    try:
        result = subprocess.run([str(checker), *args], input=source, encoding="utf-8", errors="replace",
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=4)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return 2, str(exc)
    return result.returncode, (result.stdout or result.stderr).strip()


@cache
def _class_compiler() -> tuple[Path, Path] | str:
    """mirage_assets (it compiles a class like the runtime does) and the game's CookedPC, or why classes can't be checked."""
    filename = "mirage_assets.exe" if os.name == "nt" else "mirage_assets"
    tool = next((p for c in ("debug", "release") if (p := build_dir(c) / "bin" / filename).is_file()), None)
    if tool is None:
        return "build mirage_assets to compile classes here (uv run mirage build --with sdkgen -t mirage_assets)"
    from .gametest import find_game_dir
    game = find_game_dir()
    cooked = game.parent / "TdGame" / "CookedPC" if game else None
    if not cooked or not cooked.is_dir():
        return "Mirror's Edge wasn't found: classes compile against its script packages"
    return tool, cooked


def _class_issues(path: Path) -> list[tuple[int, str, str]] | str:
    """The compiler's errors and warnings for an UnrealScript class: (line, severity, message), or why it wasn't checked."""
    found = _class_compiler()
    if isinstance(found, str):
        return found
    tool, cooked = found
    try:
        result = subprocess.run([str(tool), "compile", str(cooked), str(path)], encoding="utf-8", errors="replace",
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return f"the class couldn't be compiled: {exc}"
    issues = []
    for line in result.stdout.splitlines():
        if m := re.match(rf"{re.escape(path.name)}: (error|warning): (?:line (\d+): )?(.*)", line):
            issues.append((int(m[2] or 1), m[1], m[3]))
        elif result.returncode not in (0, 1) and line.strip():
            issues.append((1, "error", line.strip()))
    if result.returncode == 1 and not issues:
        issues.append((1, "error", "it didn't build"))
    return issues


def _line(text: str, key: str) -> int:
    short = key.split(".")[-1]
    match = re.search(rf"(?m)^[ \t]*(?:{re.escape(short)}[ \t]*=|\[[ \t]*{re.escape(key)}[ \t]*\])", text)
    return text.count("\n", 0, match.start()) + 1 if match else 1


def _lua_tokens(source: str) -> list[tuple[str, int]]:
    tokens = []
    offset, line = 0, 1
    for match in LUA_TOKEN.finditer(source):
        line += source.count("\n", offset, match.start())
        token = match[0]
        if not token.startswith("--"):
            tokens.append((token, line))
        line += token.count("\n")
        offset = match.end()
    return tokens


@cache
def _sdk_members() -> dict[str, set[str]]:
    from .sdkbrowse import function_name, load

    types = load()
    by_cpp = {t.cpp: t for t in types}
    out = {}
    for name in set(GLOBALS.values()):
        matches = [t for t in types if t.kind == "Class" and t.name == name]
        if len(matches) != 1:
            continue
        t = matches[0]
        members = set()
        seen = set()
        while t is not None and t.cpp not in seen:
            seen.add(t.cpp)
            members.update(f.name.split("[", 1)[0] for f in t.fields)
            members.update(function_name(fn).removeprefix("STATIC_") for fn in t.functions)
            t = by_cpp.get(t.super)
        out[name] = members
    return out


def _asset_error(path: Path) -> str:
    if path.suffix.lower() == ".png":
        with path.open("rb") as stream:
            if stream.read(8) != b"\x89PNG\r\n\x1a\n":
                return "Invalid PNG signature"
            saw_data = False
            first = True
            while header := stream.read(8):
                if len(header) != 8:
                    break
                size, kind = struct.unpack(">I4s", header)
                if first and (size != 13 or kind != b"IHDR"):
                    return "Missing PNG image header"
                crc = zlib.crc32(kind)
                while size:
                    chunk = stream.read(min(size, 65536))
                    if not chunk:
                        return "Truncated PNG chunk"
                    size -= len(chunk)
                    crc = zlib.crc32(chunk, crc)
                if stream.read(4) != struct.pack(">I", crc):
                    return "PNG chunk checksum mismatch"
                first = False
                saw_data |= kind == b"IDAT"
                if kind == b"IEND":
                    return "" if saw_data else "PNG has no image data"
        return "PNG is missing its end chunk"
    with path.open("rb") as stream:
        header = stream.read(12)
    if len(header) < 12 or header[:4] not in (b"\xc1\x83\x2a\x9e", b"\x9e\x2a\x83\xc1"):
        return "Invalid or truncated Unreal package header"
    return ""


def validate(folder: Path):
    from .modtools import _relative_path, _section, inspect

    manifest_path = folder / "mod.toml"
    issues = []

    def report(path, line, rule, message, severity="error"):
        issues.append(Diagnostic(str(path), line, severity, rule, message))

    info, existing = inspect(folder)
    try:
        text = manifest_path.read_text(encoding="utf-8")
    except (OSError, UnicodeError):
        text = ""
    for problem in existing:
        key = re.match(r"[\w.-]+", problem)
        where = re.search(r"\bline (\d+)", problem) if key and key[0] == "mod.toml" else None
        report(manifest_path, int(where[1]) if where else _line(text, key[0]) if key else 1, "manifest.schema", problem)
    if info is None:
        return info, issues
    manifest = info.manifest
    checker = _checker()
    version, needed = manifest.get("version"), manifest.get("mirage")
    if checker and isinstance(version, str) and isinstance(needed, str) and "\0" not in version + needed:
        status, message = _run(checker, ["--manifest", version, needed, _loader_version()])
        if status == 1:
            key, _, message = message.partition("\t")
            report(manifest_path, _line(text, key), f"manifest.{key}", message)
        elif status:
            report(manifest_path, 1, "checker.unavailable", message, "warning")
    elif not checker and isinstance(needed, str):
        # Typical authoring ranges work from an unbuilt checkout, too.
        caret = re.fullmatch(r"\^\s*(0|[1-9]\d*)\.(0|[1-9]\d*)(?:\.(0|[1-9]\d*))?", needed)
        if caret:
            major, minor, patch = (int(value or 0) for value in caret.groups())
            current = re.match(r"^(\d+)\.(\d+)\.(\d+)(-)?", _loader_version())
            if current:
                actual = tuple(map(int, current.groups()[:3]))
                start = major, minor, patch
                end = (major + 1, 0, 0) if major else (0, minor + 1, 0) if minor or not caret[3] else (0, 0, patch + 1)
                if actual < start or actual > end or actual in (start, end) and bool(current[4]) == (actual == start):
                    report(manifest_path, _line(text, "mirage"), "manifest.mirage", f"Requires {needed}, loader is {_loader_version()}")
        elif needed.strip() != "*":
            report(manifest_path, _line(text, "mirage"), "checker.unavailable", "Build Mirage to validate this version range", "warning")

    for key in ("name", "description", "author", "phase"):
        if key in manifest and not isinstance(manifest[key], str):
            report(manifest_path, _line(text, key), "manifest.type", f"{key} must be a string")
    if "hot_reload" in manifest and type(manifest["hot_reload"]) is not bool:
        report(manifest_path, _line(text, "hot_reload"), "manifest.type", "hot_reload must be a boolean")

    declaration = manifest.get("settings", {})
    settings = _section(folder, "settings", declaration, [])
    settings_path = folder / _relative_path(declaration) if isinstance(declaration, str) and _relative_path(declaration) and settings else manifest_path
    try:
        settings_text = text if settings_path == manifest_path else settings_path.read_text(encoding="utf-8")
    except (OSError, UnicodeError) as exc:
        report(settings_path, 1, "settings.read", str(exc))
        settings_text = ""
    for name, spec in settings.items():
        if not isinstance(spec, dict):
            continue
        value, kind = spec.get("default"), spec.get("type")
        number = lambda x: type(x) in (int, float) and (type(x) is int or math.isfinite(x))
        matches = {"bool": type(value) is bool, "int": type(value) is int, "float": number(value),
                   "string": isinstance(value, str), "key": isinstance(value, (str, int)) and type(value) is not bool,
                   "keybind": isinstance(value, (str, int)) and type(value) is not bool,
                   "color": isinstance(value, str) and bool(re.fullmatch(r"#[A-Fa-f0-9]{6}(?:[A-Fa-f0-9]{2})?", value))}
        line = _line(settings_text, f"settings.{name}" if settings_path == manifest_path else name)
        if "default" not in spec or (isinstance(kind, str) and kind in matches and not matches[kind]):
            report(settings_path, line, "settings.default", f"{name}: default must match the setting type")
        if kind in ("int", "float") or kind is None and number(value):
            valid = (lambda x: type(x) is int) if kind == "int" or (kind is None and type(value) is int) else number
            lo, hi = spec.get("min"), spec.get("max")
            if "range" in spec:
                bounds = spec["range"]
                if not isinstance(bounds, list) or len(bounds) != 2 or "min" in spec or "max" in spec:
                    report(settings_path, line, "settings.bounds", f"{name}: range needs two bounds and replaces min/max")
                    continue
                lo, hi = bounds
            elif (lo is None) != (hi is None):
                report(settings_path, line, "settings.bounds", f"{name}: specify min and max together")
            if (lo is not None and not valid(lo) or hi is not None and not valid(hi) or
                    valid(lo) and valid(hi) and lo >= hi or valid(value) and
                    (valid(lo) and value < lo or valid(hi) and value > hi)):
                report(settings_path, line, "settings.bounds", f"{name}: min, max and default must form a valid range")

    files = list(walk(folder))
    code_files = [path for path in files if path.suffix.lower() in {".lua", ".cs", ".cpp", ".h", ".hpp"}]
    used, dynamic = set(), False
    if not checker and any(path.suffix.lower() == ".lua" for path in code_files):
        report(manifest_path, 1, "checker.unavailable", "Build Mirage to enable the offline Lua 5.4 syntax check", "warning")
    for path in code_files:
        try:
            source = path.read_text(encoding="utf-8")
        except (OSError, UnicodeError) as exc:
            report(path, 1, "source.read", str(exc))
            continue
        if path.suffix.lower() != ".lua":
            for match in SETTING.finditer(source):
                name = match[1]
                used.add(name)
                if name not in settings:
                    report(path, source.count("\n", 0, match.start()) + 1, "settings.undeclared",
                           f"No declaration for setting {name!r}; verify that it is created in code", "warning")
            continue
        if checker:
            status, message = _run(checker, [], source)
            if status:
                location = re.match(r"source:(\d+):\s*(.*)", message)
                report(path, int(location[1]) if location else 1, "lua.syntax" if status == 1 else "checker.unavailable",
                       location[2] if location else message, "error" if status == 1 else "warning")
        tokens = _lua_tokens(source)
        words = [token for token, _ in tokens]

        def check_member(root, member, line):
            members = _sdk_members().get(root, set())
            if members and re.fullmatch(r"[A-Za-z_]\w*", member) and member not in members:
                near = difflib.get_close_matches(member, sorted(members), n=1, cutoff=0.55)
                hint = f" (did you mean {near[0]}?)" if near else ""
                report(path, line, "lua.sdk-member", f"{root}.{member} is absent from the generated SDK{hint}", "warning")

        aliases = {}
        for i, (token, line) in enumerate(tokens):
            # Track straightforward local aliases. Drop them at lexical-scope boundaries or reassignment.
            if token in {"function", "do", "then", "else", "elseif", "end", "repeat", "until", "for"}:
                aliases.clear()
            if token == "local" and i + 1 < len(words):
                name = words[i + 1]
                aliases.pop(name, None)
                if words[i + 2:i + 5] == ["=", "mirage", "."] and i + 7 < len(words):
                    known = GLOBALS.get(words[i + 5])
                    if known and words[i + 6:i + 8] == ["(", ")"] and (
                        i + 8 == len(words) or words[i + 8] == ";" or
                        tokens[i + 8][1] > tokens[i + 7][1] and words[i + 8] not in {".", ":", "[", "(", "+", "-", "*", "/", "and", "or"}
                    ):
                        aliases[name] = known
            if token in aliases and i + 1 < len(words):
                if words[i + 1] == "=" and words[i - 1:i] != ["local"]:
                    aliases.pop(token)
                elif words[i + 1] in {".", ":"} and i + 2 < len(words) and words[i - 1:i] not in (["."], [":"]):
                    check_member(aliases[token], words[i + 2], line)
            if words[i:i + 4] == ["mirage", ".", "setting", "("] and i + 4 < len(words):
                token = words[i + 4]
                if re.fullmatch(r"[\"'][\w.-]+[\"']", token) and words[i + 5:i + 6] == [")"]:
                    name = token[1:-1]
                    used.add(name)
                    if name not in settings:
                        report(path, line, "settings.undeclared", f"mirage.setting references undeclared setting {name!r}")
                else:
                    dynamic = True
                    report(path, line, "settings.dynamic", "Setting name is resolved at runtime", "warning")
            if words[i:i + 2] != ["mirage", "."] or i + 6 >= len(words):
                continue
            root = GLOBALS.get(words[i + 2])
            if root and words[i + 3:i + 6] in (["(", ")", "."], ["(", ")", ":"]):
                check_member(root, words[i + 6], line)
            if words[i + 2:i + 6] == ["call", "(", "mirage", "."] and i + 10 < len(words):
                receiver = GLOBALS.get(words[i + 6])
                name = words[i + 10]
                if receiver and words[i + 7:i + 10] == ["(", ")", ","] and re.fullmatch(r"[\"'][A-Za-z_]\w*[\"']", name):
                    check_member(receiver, name[1:-1], line)
            if words[i + 2:i + 4] == ["call", "("] and words[i + 5] == ",":
                receiver = aliases.get(words[i + 4])
                name = words[i + 6]
                if receiver and re.fullmatch(r"[\"'][A-Za-z_]\w*[\"']", name):
                    check_member(receiver, name[1:-1], line)
    if code_files and not dynamic:
        for name in sorted(settings.keys() - used):
            report(settings_path, _line(settings_text, f"settings.{name}" if settings_path == manifest_path else name),
                   "settings.unused", f"No literal use of setting {name!r} found", "warning")

    unchecked_classes = None
    for path in files:
        relative = path.relative_to(folder)
        suffix = path.suffix.lower()
        if suffix == ".uc":
            found = _class_issues(path)
            if isinstance(found, str):
                unchecked_classes = unchecked_classes or (path, found)
            else:
                for line, severity, message in found:
                    report(path, line, "class.compile", message, severity)
        try:
            if suffix == ".toml" and "levels" in relative.parts[:-1]:
                with path.open("rb") as stream:
                    tomllib.load(stream)
            if suffix == ".png" and "textures" in relative.parts[:-1] or suffix == ".me1" and "maps" in relative.parts[:-1]:
                if error := _asset_error(path):
                    report(path, 1, "content.asset", error)
        except (OSError, ValueError) as exc:
            report(path, getattr(exc, "lineno", None) or 1, "content.parse", str(exc))
    if unchecked_classes:
        report(unchecked_classes[0], 1, "class.unchecked", f"UnrealScript classes not compiled: {unchecked_classes[1]}",
               "warning")
    return info, sorted(issues, key=lambda issue: (issue.file, issue.line, issue.rule))
