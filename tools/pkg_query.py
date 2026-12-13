#!/usr/bin/env python3
"""Query and search Mirror's Edge's offline package database (build/packages.sqlite) without touching the game install.

    python tools/pkg_query.py status
    python tools/pkg_query.py packages [pattern] [--ext .upk|.me1|.u]
    python tools/pkg_query.py find [pattern] [--class C] [--pkg P] [--canonical] [--unique]
    python tools/pkg_query.py object <target> [export_filter] [--pkg P] [--tree] [--all-copies]
    python tools/pkg_query.py props <prop_name> [--value V] [--class C] [--pkg P] [--canonical]
    python tools/pkg_query.py refs <target> [--pkg P] [--canonical]
    python tools/pkg_query.py imports [pattern] [--pkg P] [--class C]
    python tools/pkg_query.py classes [pattern] [--native-only]
    python tools/pkg_query.py type <Name> [--kind class|struct|enum|function|const]
    python tools/pkg_query.py gaps [--top 50]
    python tools/pkg_query.py sql "SELECT ..."

Uses Click and Rich for structured CLI tables/trees, plus `--json` before any subcommand for machine-readable JSON.
"""
from __future__ import annotations

import json
import shutil
import sqlite3
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import click
from rich import box
from rich.console import Console
from rich.markup import escape
from rich.panel import Panel
from rich.table import Table
from rich.tree import Tree

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_DB = ROOT / "build" / "packages.sqlite"

COMPRESSION_NAMES = {0: "none", 1: "zlib", 2: "lzo", 4: "lzx"}
RF_CDO = 0x0000000000000200
RF_ARCHETYPE = 0x0000000000000400


@dataclass
class QueryState:
    db_path: Path
    as_json: bool
    console: Console


def _u64(v: int) -> int:
    return v + (1 << 64) if v < 0 else v


def open_db(path: Path) -> sqlite3.Connection:
    if not path.is_file():
        raise click.ClickException(f"{path} does not exist yet — build it once with: python tools/pkg_dump.py")
    con = sqlite3.connect(f"{path.resolve().as_uri()}?mode=ro", uri=True)
    con.row_factory = sqlite3.Row
    con.execute("PRAGMA query_only = ON")
    return con


def _like(pattern: str) -> str:
    has_glob = "*" in pattern or "?" in pattern
    esc = pattern.replace("\\", "\\\\").replace("%", "\\%").replace("_", "\\_")
    if has_glob:
        return esc.replace("*", "%").replace("?", "_")
    return f"%{esc}%"


def _fmt_val(v: Any, indent: int = 0) -> str:
    if isinstance(v, dict):
        if set(v.keys()) == {"X", "Y", "Z"} and all(isinstance(x, (int, float)) for x in v.values()):
            return f"({v['X']}, {v['Y']}, {v['Z']})"
        if set(v.keys()) == {"X", "Y", "Z", "W"} and all(isinstance(x, (int, float)) for x in v.values()):
            return f"({v['X']}, {v['Y']}, {v['Z']}, {v['W']})"
        if set(v.keys()) == {"Pitch", "Yaw", "Roll"}:
            return f"(Pitch={v['Pitch']}, Yaw={v['Yaw']}, Roll={v['Roll']})"
        if set(v.keys()) == {"R", "G", "B", "A"}:
            return f"(R={v['R']}, G={v['G']}, B={v['B']}, A={v['A']})"
        inner = ", ".join(f"{k}={_fmt_val(val, indent + 2)}" for k, val in v.items())
        return f"({inner})"
    if isinstance(v, list):
        if not v:
            return "[]"
        if len(v) <= 4 and all(not isinstance(x, (dict, list)) for x in v):
            return "[" + ", ".join(_fmt_val(x, indent) for x in v) + "]"
        pad = " " * (indent + 2)
        lines = [f"{pad}[{i}] {_fmt_val(x, indent + 2)}" for i, x in enumerate(v)]
        return "[\n" + "\n".join(lines) + f"\n{' ' * indent}]"
    if isinstance(v, str):
        return v
    return json.dumps(v)


def _table(*cols: tuple[str, str]) -> Table:
    t = Table(box=box.SIMPLE, pad_edge=False, collapse_padding=True, show_edge=False, header_style="bold")
    for title, justify in cols:
        t.add_column(title, justify=justify)  # type: ignore[arg-type]
    return t


@click.group("pkg-query", context_settings={"help_option_names": ["-h", "--help"]})
@click.option("--db", type=click.Path(dir_okay=False, path_type=Path), default=DEFAULT_DB, show_default=True,
              help="Path to packages.sqlite.")
@click.option("--json", "as_json", is_flag=True, help="Output structured JSON.")
@click.pass_context
def cli(ctx: click.Context, db: Path, as_json: bool) -> None:
    """Query or search Mirror's Edge's offline package database (build/packages.sqlite)."""
    ctx.obj = QueryState(db_path=db, as_json=as_json, console=Console(highlight=False))


@cli.command("status")
@click.pass_obj
def cmd_status(st: QueryState) -> None:
    """Show database summary, counts, and build metadata."""
    with open_db(st.db_path) as con:
        meta = dict(con.execute("SELECT key, value FROM meta").fetchall())
        canonical_exports = con.execute("SELECT count(*) FROM exports WHERE is_forced_export = 0").fetchone()[0]
        native_classes = con.execute("SELECT count(DISTINCT class_id) FROM exports WHERE native_bytes > 0").fetchone()[0]
    info = {
        "db": str(st.db_path),
        "size_mb": round(st.db_path.stat().st_size / 1e6, 1),
        **meta,
        "canonical_exports": canonical_exports,
        "classes_with_native_bytes": native_classes,
    }
    if st.as_json:
        click.echo(json.dumps(info, indent=2))
        return
    t = Table.grid(padding=(0, 2))
    t.add_column(style="bold")
    t.add_column()
    t.add_row("Database", f"{escape(info['db'])} ({info['size_mb']} MB)")
    t.add_row("CookedPC", escape(meta.get("cooked_dir", "?")))
    t.add_row("Built", f"{meta.get('created_utc', '?')} ({meta.get('build_seconds', '?')}s)")
    t.add_row("Packages", f"{int(meta.get('package_count', 0)):,} (unreadable: {meta.get('unreadable_packages', '0')})")
    t.add_row("Exports", f"{int(meta.get('export_count', 0)):,} ({canonical_exports:,} canonical)")
    t.add_row("Imports", f"{int(meta.get('import_count', 0)):,}")
    t.add_row("Classes", f"{int(meta.get('class_count', 0)):,} ({native_classes} with native bytes)")
    t.add_row("Reflected types", f"{int(meta.get('type_count', 0)):,}")
    t.add_row("Property sets", f"{int(meta.get('property_set_count', 0)):,}")
    t.add_row("Asset headers", f"{int(meta.get('asset_meta_count', 0)):,}")
    st.console.print(Panel.fit(t, title="Package Database", border_style="cyan"))


@cli.command("packages")
@click.argument("pattern", required=False)
@click.option("--ext", help="Filter by extension (.u, .upk, .me1).")
@click.option("-n", "--limit", type=int, default=60, show_default=True)
@click.pass_obj
def cmd_packages(st: QueryState, pattern: str | None, ext: str | None, limit: int) -> None:
    """List or search packages by name or relative path."""
    where = []
    params: list[Any] = []
    if pattern:
        lk = _like(pattern)
        where.append(r"(name LIKE ? ESCAPE '\' OR rel_path LIKE ? ESCAPE '\')")
        params.extend([lk, lk])
    if ext:
        e_norm = ext if ext.startswith(".") else f".{ext}"
        where.append("ext = ?")
        params.append(e_norm.lower())
    sql = (
        "SELECT name, rel_path, ext, file_size, uncompressed_size, export_count, import_count, name_count,"
        " compression_flags, package_flags FROM packages"
        + (" WHERE " + " AND ".join(where) if where else "")
        + " ORDER BY rel_path COLLATE NOCASE LIMIT ?"
    )
    with open_db(st.db_path) as con:
        rows = [dict(r) for r in con.execute(sql, [*params, limit]).fetchall()]
    if st.as_json:
        click.echo(json.dumps(rows, indent=2))
        return
    t = _table(("Package", "left"), ("MB", "right"), ("Uncomp", "right"), ("Exports", "right"),
               ("Imports", "right"), ("Comp", "left"), ("Path", "left"))
    for r in rows:
        comp = COMPRESSION_NAMES.get(r["compression_flags"], f"0x{r['compression_flags']:x}")
        t.add_row(
            escape(r["name"]), f"{r['file_size']/1e6:.2f}", f"{r['uncompressed_size']/1e6:.2f}",
            str(r["export_count"]), str(r["import_count"]), comp, escape(r["rel_path"]),
        )
    st.console.print(t)


@cli.command("find")
@click.argument("pattern", required=False)
@click.option("-c", "--class", "cls", help="Filter by exact class name.")
@click.option("-p", "--pkg", help="Filter by package name/glob.")
@click.option("--canonical", is_flag=True, help="Exclude EF_ForcedExport copies.")
@click.option("--unique", is_flag=True, help="Group copies across seek-free maps by (class, full_path).")
@click.option("--native-only", is_flag=True, help="Only exports with native_bytes > 0.")
@click.option("-n", "--limit", type=int, default=50, show_default=True)
@click.pass_obj
def cmd_find(st: QueryState, pattern: str | None, cls: str | None, pkg: str | None,
             canonical: bool, unique: bool, native_only: bool, limit: int) -> None:
    """Search exports across all packages by path, name, or class."""
    where = []
    params: list[Any] = []
    if pattern:
        lk = _like(pattern)
        where.append(r"(e.full_path LIKE ? ESCAPE '\' OR e.name LIKE ? ESCAPE '\')")
        params.extend([lk, lk])
    if cls:
        where.append("c.name = ? COLLATE NOCASE")
        params.append(cls)
    if pkg:
        where.append(r"p.name LIKE ? ESCAPE '\'")
        params.append(_like(pkg))
    if canonical:
        where.append("e.is_forced_export = 0")
    if native_only:
        where.append("e.native_bytes > 0")

    wsql = (" WHERE " + " AND ".join(where)) if where else ""
    with open_db(st.db_path) as con:
        if unique:
            sql = f"""
                SELECT e.full_path, c.name AS class,
                       min(CASE WHEN e.is_forced_export = 0 THEN p.name ELSE 'z_' || p.name END) AS home_key,
                       count(*) AS copies, max(e.serial_size) AS serial_size, max(e.native_bytes) AS native_bytes
                FROM exports e
                JOIN classes c ON c.id = e.class_id
                JOIN packages p ON p.id = e.package_id
                {wsql}
                GROUP BY e.class_id, e.full_path COLLATE NOCASE
                ORDER BY e.full_path COLLATE NOCASE
                LIMIT ?
            """
            rows = [dict(r) for r in con.execute(sql, [*params, limit]).fetchall()]
            for r in rows:
                hk = r.pop("home_key")
                r["home_package"] = hk[2:] if hk.startswith("z_") else hk
            if st.as_json:
                click.echo(json.dumps(rows, indent=2))
                return
            t = _table(("Class", "left"), ("Size", "right"), ("Native", "right"), ("Copies", "right"),
                       ("Home", "left"), ("Full Path", "left"))
            for r in rows:
                t.add_row(escape(r["class"]), str(r["serial_size"]), str(r["native_bytes"]), str(r["copies"]),
                          escape(r["home_package"]), escape(r["full_path"]))
            st.console.print(t)
            return

        sql = f"""
            SELECT p.name AS package, e.export_index, c.name AS class, e.path, e.full_path, e.is_forced_export,
                   e.serial_size, e.native_bytes
            FROM exports e
            JOIN packages p ON p.id = e.package_id
            JOIN classes c ON c.id = e.class_id
            {wsql}
            ORDER BY e.is_forced_export ASC, p.name COLLATE NOCASE, e.export_index ASC
            LIMIT ?
        """
        rows = [dict(r) for r in con.execute(sql, [*params, limit]).fetchall()]
    if st.as_json:
        click.echo(json.dumps(rows, indent=2))
        return
    t = _table(("Package", "left"), ("#", "right"), ("Class", "left"), ("Size", "right"),
               ("Native", "right"), ("Path", "left"))
    for r in rows:
        path_cell = escape(r["path"]) + (" [dim][copy][/]" if r["is_forced_export"] else "")
        t.add_row(escape(r["package"]), str(r["export_index"]), escape(r["class"]),
                  str(r["serial_size"]), str(r["native_bytes"]), path_cell)
    st.console.print(t)


def _load_export_detail(row: sqlite3.Row) -> dict[str, Any]:
    d = dict(row)
    d["object_flags_hex"] = f"0x{_u64(d['object_flags']):016X}"
    d["properties"] = json.loads(d["prop_json"]) if d.get("prop_json") else {}
    d["asset"] = json.loads(d["asset_json"]) if d.get("asset_json") else None
    d.pop("prop_json", None)
    d.pop("asset_json", None)
    return d


def _build_export_tree(con: sqlite3.Connection, d: dict[str, Any], include_children: bool,
                       parent: Tree | None = None) -> Tree:
    flags_u = _u64(d["object_flags"])
    badges = []
    if flags_u & RF_CDO:
        badges.append("CDO")
    if flags_u & RF_ARCHETYPE:
        badges.append("Archetype")
    if d["is_forced_export"]:
        badges.append("ForcedExport")
    badge_str = f" [yellow][{'|'.join(badges)}][/]" if badges else ""
    label = (
        f"[bold cyan]{escape(d['class'])}[/]'{escape(d['full_path'])}' "
        f"[dim](in {escape(d['package'])} #{d['export_index']}, {d['serial_size']}B: "
        f"hdr={d['header_bytes']}, props={d['properties_bytes']}, native={d['native_bytes']})[/]{badge_str}"
    )
    node = Tree(label) if parent is None else parent.add(label)
    if d.get("super_path"):
        node.add(f"[dim]super:[/] {escape(d['super_path'])}")
    if d.get("archetype_path"):
        node.add(f"[dim]archetype:[/] {escape(d['archetype_path'])}")

    if d["properties"]:
        pnode = node.add("[bold]properties[/]")
        for k, v in d["properties"].items():
            pnode.add(f"[green]{escape(k)}[/] = {escape(_fmt_val(v, 2))}")

    if d["asset"]:
        am = d["asset"]
        anode = node.add(f"[bold]native ({escape(str(am.get('kind', d['class'])))})[/]")
        for k, v in am.items():
            if k == "kind":
                continue
            if k == "bones" and isinstance(v, list):
                bnode = anode.add(f"[magenta]bones ({len(v)})[/]")
                for bi, b in enumerate(v):
                    bnode.add(
                        f"[{bi}] [bold]{escape(b['name'])}[/] (parent={b['parent']}) "
                        f"pos={b['pos']} quat={b['quat']}"
                    )
            else:
                val_s = json.dumps(v) if isinstance(v, (dict, list)) else str(v)
                anode.add(f"[magenta]{escape(k)}:[/] {escape(val_s)}")

    if include_children:
        want_outer = d["export_index"] + 1
        children = con.execute(
            """
            SELECT e.*, p.name AS package, c.name AS class, ps.json AS prop_json, am.json AS asset_json
            FROM exports e
            JOIN packages p ON p.id = e.package_id
            JOIN classes c ON c.id = e.class_id
            LEFT JOIN property_sets ps ON ps.id = e.prop_id
            LEFT JOIN asset_meta am ON am.id = e.asset_id
            WHERE e.package_id = ? AND e.outer_index = ?
            ORDER BY e.export_index ASC
            """,
            (d["package_id"], want_outer),
        ).fetchall()
        for ch in children:
            _build_export_tree(con, _load_export_detail(ch), include_children=True, parent=node)
    return node


@cli.command("object")
@click.argument("target")
@click.argument("export_filter", required=False)
@click.option("-p", "--pkg", help="Restrict to package.")
@click.option("-t", "--tree", is_flag=True, help="Include nested subobjects and components.")
@click.option("--all-copies", is_flag=True, help="Include forced-export copies across maps.")
@click.option("-n", "--limit", type=int, default=10, show_default=True)
@click.pass_obj
def cmd_object(st: QueryState, target: str, export_filter: str | None, pkg: str | None,
               tree: bool, all_copies: bool, limit: int) -> None:
    """Inspect an export's header, decoded properties, native metadata, and subobjects."""
    t_clean = target.strip()
    if "'" in t_clean and t_clean.endswith("'"):
        t_clean = t_clean.split("'", 1)[1][:-1]

    where: list[str] = []
    params: list[Any] = []
    pkg_name = pkg
    rows = None

    with open_db(st.db_path) as con:
        if export_filter:
            pkg_name = pkg_name or t_clean
            ef = export_filter.strip()
            if ef.lstrip("#").isdigit():
                where.append("e.export_index = ?")
                params.append(int(ef.lstrip("#")))
            else:
                lk = _like(ef)
                where.append(r"(e.path LIKE ? ESCAPE '\' OR e.name LIKE ? ESCAPE '\')")
                params.extend([lk, lk])
        else:
            exact = con.execute(
                """
                SELECT e.*, p.name AS package, c.name AS class, ps.json AS prop_json, am.json AS asset_json
                FROM exports e
                JOIN packages p ON p.id = e.package_id
                JOIN classes c ON c.id = e.class_id
                LEFT JOIN property_sets ps ON ps.id = e.prop_id
                LEFT JOIN asset_meta am ON am.id = e.asset_id
                WHERE (e.full_path = ? COLLATE NOCASE OR e.name = ? COLLATE NOCASE)
                """ + (" AND p.name = ? COLLATE NOCASE" if pkg_name else "") + """
                ORDER BY e.is_forced_export ASC, p.name COLLATE NOCASE, e.export_index ASC
                LIMIT ?
                """,
                ([t_clean, t_clean, pkg_name, limit] if pkg_name else [t_clean, t_clean, limit]),
            ).fetchall()
            if exact:
                rows = exact
            else:
                lk = _like(t_clean)
                where.append(r"(e.full_path LIKE ? ESCAPE '\' OR e.path LIKE ? ESCAPE '\' OR e.name LIKE ? ESCAPE '\')")
                params.extend([lk, lk, lk])

        if export_filter or rows is None:
            if pkg_name:
                where.append("p.name = ? COLLATE NOCASE")
                params.append(pkg_name)
            if not all_copies and not pkg_name:
                where.append("e.is_forced_export = 0")
            sql = f"""
                SELECT e.*, p.name AS package, c.name AS class, ps.json AS prop_json, am.json AS asset_json
                FROM exports e
                JOIN packages p ON p.id = e.package_id
                JOIN classes c ON c.id = e.class_id
                LEFT JOIN property_sets ps ON ps.id = e.prop_id
                LEFT JOIN asset_meta am ON am.id = e.asset_id
                WHERE {' AND '.join(where)}
                ORDER BY e.is_forced_export ASC, p.name COLLATE NOCASE, e.export_index ASC
                LIMIT ?
            """
            rows = con.execute(sql, [*params, limit]).fetchall()

        if not all_copies and not pkg_name and rows:
            non_forced = [r for r in rows if r["is_forced_export"] == 0]
            if non_forced:
                rows = non_forced

        if not rows:
            raise click.ClickException(f"no exports matched {target!r}")

        if tree and len(rows) > 1:
            matched_keys = {(r["package_id"], r["export_index"] + 1) for r in rows}
            filtered = []
            for r in rows:
                cur_outer = r["outer_index"]
                pkg_id = r["package_id"]
                inside = False
                seen_o: set[int] = set()
                while cur_outer > 0 and cur_outer not in seen_o:
                    if (pkg_id, cur_outer) in matched_keys:
                        inside = True
                        break
                    seen_o.add(cur_outer)
                    parent_row = con.execute(
                        "SELECT outer_index FROM exports WHERE package_id = ? AND export_index = ?",
                        (pkg_id, cur_outer - 1),
                    ).fetchone()
                    cur_outer = parent_row[0] if parent_row else 0
                if not inside:
                    filtered.append(r)
            rows = filtered

        loaded = [_load_export_detail(r) for r in rows]
        if st.as_json:
            click.echo(json.dumps(loaded, indent=2))
            return
        for d in loaded:
            st.console.print(_build_export_tree(con, d, include_children=tree))


@cli.command("props")
@click.argument("prop_name")
@click.option("-v", "--value", help="Substring/glob match on property value.")
@click.option("-c", "--class", "cls", help="Filter by class name.")
@click.option("-p", "--pkg", help="Filter by package.")
@click.option("--canonical", is_flag=True, help="Exclude forced-export copies.")
@click.option("-n", "--limit", type=int, default=50, show_default=True)
@click.pass_obj
def cmd_props(st: QueryState, prop_name: str, value: str | None, cls: str | None,
              pkg: str | None, canonical: bool, limit: int) -> None:
    """Search decoded tagged properties across all objects (supports dotted JSON paths)."""
    top_key = prop_name.split(".", 1)[0]
    json_path = "$." + prop_name if not prop_name.startswith("$") else prop_name

    ps_where = [r"ps.json LIKE ? ESCAPE '\'"]
    ps_params: list[Any] = [_like(f'"{top_key}"')]
    if value:
        ps_where.append(r"ps.json LIKE ? ESCAPE '\'")
        ps_params.append(_like(value))

    where = [*ps_where, "json_extract(ps.json, ?) IS NOT NULL"]
    params: list[Any] = [*ps_params, json_path]
    if value:
        where.append(r"CAST(json_extract(ps.json, ?) AS TEXT) LIKE ? ESCAPE '\'")
        params.extend([json_path, _like(value)])
    if cls:
        where.append("c.name = ? COLLATE NOCASE")
        params.append(cls)
    if pkg:
        where.append(r"p.name LIKE ? ESCAPE '\'")
        params.append(_like(pkg))
    if canonical:
        where.append("e.is_forced_export = 0")

    sql = f"""
        SELECT p.name AS package, e.export_index, c.name AS class, e.full_path,
               json_extract(ps.json, ?) AS value
        FROM property_sets ps
        JOIN exports e ON e.prop_id = ps.id
        JOIN packages p ON p.id = e.package_id
        JOIN classes c ON c.id = e.class_id
        WHERE {' AND '.join(where)}
        ORDER BY e.is_forced_export ASC, e.full_path COLLATE NOCASE
        LIMIT ?
    """
    with open_db(st.db_path) as con:
        rows = [dict(r) for r in con.execute(sql, [json_path, *params, limit]).fetchall()]
    if st.as_json:
        click.echo(json.dumps(rows, indent=2))
        return
    t = _table(("Package", "left"), ("Class", "left"), ("Object", "left"), (prop_name, "left"))
    for r in rows:
        val = r["value"]
        if isinstance(val, str) and (val.startswith("{") or val.startswith("[")):
            try:
                val = _fmt_val(json.loads(val))
            except Exception:
                pass
        t.add_row(escape(r["package"]), escape(r["class"]), escape(r["full_path"]), escape(str(val)))
    st.console.print(t)


@cli.command("refs")
@click.argument("target")
@click.option("-p", "--pkg", help="Filter by referencing package.")
@click.option("--canonical", is_flag=True, help="Exclude forced-export copies.")
@click.option("-n", "--limit", type=int, default=50, show_default=True)
@click.pass_obj
def cmd_refs(st: QueryState, target: str, pkg: str | None, canonical: bool, limit: int) -> None:
    """Find objects and package imports referencing a path or object name."""
    needle = _like(target)
    pkg_clause = r" AND p.name LIKE ? ESCAPE '\'" if pkg else ""
    canon_clause = " AND e.is_forced_export = 0" if canonical else ""
    extra = [_like(pkg)] if pkg else []

    with open_db(st.db_path) as con:
        prop_hits = con.execute(
            f"""
            SELECT 'property' AS via, p.name AS package, c.name AS class, e.full_path, ps.json AS detail
            FROM property_sets ps
            JOIN exports e ON e.prop_id = ps.id
            JOIN packages p ON p.id = e.package_id
            JOIN classes c ON c.id = e.class_id
            WHERE ps.json LIKE ? ESCAPE '\\' {pkg_clause} {canon_clause}
            LIMIT ?
            """,
            [needle, *extra, limit],
        ).fetchall()

        arch_hits = con.execute(
            f"""
            SELECT 'archetype/super' AS via, p.name AS package, c.name AS class, e.full_path,
                   coalesce(e.archetype_path, '') || ' ' || coalesce(e.super_path, '') AS detail
            FROM exports e
            JOIN packages p ON p.id = e.package_id
            JOIN classes c ON c.id = e.class_id
            WHERE (e.archetype_path LIKE ? ESCAPE '\\' OR e.super_path LIKE ? ESCAPE '\\') {pkg_clause} {canon_clause}
            LIMIT ?
            """,
            [needle, needle, *extra, limit],
        ).fetchall()

        imp_hits = con.execute(
            f"""
            SELECT 'import' AS via, p.name AS package, i.class_name AS class, i.path AS full_path, i.class_package AS detail
            FROM imports i
            JOIN packages p ON p.id = i.package_id
            WHERE i.path LIKE ? ESCAPE '\\' {r"AND p.name LIKE ? ESCAPE '\'" if pkg else ""}
            LIMIT ?
            """,
            [needle, *extra, limit],
        ).fetchall()

    out = []
    target_low = target.lower()
    for r in [*prop_hits, *arch_hits, *imp_hits][:limit]:
        d = dict(r)
        if d["via"] == "property":
            matched_keys = [
                f"{k}={_fmt_val(v)}"
                for k, v in json.loads(d["detail"]).items()
                if target_low in json.dumps(v).lower()
            ]
            d["detail"] = "; ".join(matched_keys)[:180]
        out.append(d)

    if st.as_json:
        click.echo(json.dumps(out, indent=2))
        return
    t = _table(("Via", "left"), ("Package", "left"), ("Class", "left"), ("Object", "left"), ("Detail", "left"))
    for d in out:
        t.add_row(escape(d["via"]), escape(d["package"]), escape(d["class"]),
                  escape(d["full_path"]), escape(d["detail"].strip()))
    st.console.print(t)


@cli.command("imports")
@click.argument("pattern", required=False)
@click.option("-p", "--pkg", help="Filter by package.")
@click.option("-c", "--class", "cls", help="Filter by imported class.")
@click.option("-n", "--limit", type=int, default=50, show_default=True)
@click.pass_obj
def cmd_imports(st: QueryState, pattern: str | None, pkg: str | None, cls: str | None, limit: int) -> None:
    """Search package import tables."""
    where = []
    params: list[Any] = []
    if pattern:
        lk = _like(pattern)
        where.append(r"(i.path LIKE ? ESCAPE '\' OR i.name LIKE ? ESCAPE '\')")
        params.extend([lk, lk])
    if pkg:
        where.append(r"p.name LIKE ? ESCAPE '\'")
        params.append(_like(pkg))
    if cls:
        where.append("i.class_name = ? COLLATE NOCASE")
        params.append(cls)
    sql = (
        "SELECT p.name AS package, i.import_index, i.class_package, i.class_name, i.path"
        " FROM imports i JOIN packages p ON p.id = i.package_id"
        + (" WHERE " + " AND ".join(where) if where else "")
        + " ORDER BY p.name COLLATE NOCASE, i.import_index ASC LIMIT ?"
    )
    with open_db(st.db_path) as con:
        rows = [dict(r) for r in con.execute(sql, [*params, limit]).fetchall()]
    if st.as_json:
        click.echo(json.dumps(rows, indent=2))
        return
    t = _table(("Package", "left"), ("#", "right"), ("Class", "left"), ("Path", "left"))
    for r in rows:
        t.add_row(escape(r["package"]), str(-(r["import_index"] + 1)), escape(r["class_name"]), escape(r["path"]))
    st.console.print(t)


@cli.command("classes")
@click.argument("pattern", required=False)
@click.option("--native-only", is_flag=True, help="Only classes with native_bytes > 0.")
@click.option("-n", "--limit", type=int, default=60, show_default=True)
@click.pass_obj
def cmd_classes(st: QueryState, pattern: str | None, native_only: bool, limit: int) -> None:
    """List classes with super class, export counts, and native byte totals."""
    where = []
    params: list[Any] = []
    if pattern:
        where.append(r"c.name LIKE ? ESCAPE '\'")
        params.append(_like(pattern))
    having = " HAVING sum(CASE WHEN e.native_bytes > 0 THEN 1 ELSE 0 END) > 0" if native_only else ""
    sql = f"""
        SELECT c.name, c.super_name, c.script_package, c.is_component,
               count(e.id) AS exports,
               sum(CASE WHEN e.is_forced_export = 0 THEN 1 ELSE 0 END) AS canonical,
               coalesce(sum(e.serial_size), 0) AS total_bytes,
               coalesce(sum(CASE WHEN e.native_bytes > 0 THEN e.native_bytes ELSE 0 END), 0) AS native_bytes
        FROM classes c
        LEFT JOIN exports e ON e.class_id = c.id
        {"WHERE " + " AND ".join(where) if where else ""}
        GROUP BY c.id
        {having}
        ORDER BY exports DESC, c.name COLLATE NOCASE
        LIMIT ?
    """
    with open_db(st.db_path) as con:
        rows = [dict(r) for r in con.execute(sql, [*params, limit]).fetchall()]
    if st.as_json:
        click.echo(json.dumps(rows, indent=2))
        return
    t = _table(("Class", "left"), ("Super", "left"), ("Pkg", "left"), ("Exports", "right"),
               ("Canon", "right"), ("MB", "right"), ("Native MB", "right"))
    for r in rows:
        t.add_row(
            escape(r["name"]), escape(r["super_name"] or "-"), escape(r["script_package"] or "-"),
            str(r["exports"]), str(r["canonical"] or 0), f"{r['total_bytes']/1e6:.2f}", f"{r['native_bytes']/1e6:.2f}",
        )
    st.console.print(t)


@cli.command("type")
@click.argument("name")
@click.option("-k", "--kind", type=click.Choice(["class", "struct", "enum", "function", "const"]))
@click.pass_obj
def cmd_type(st: QueryState, name: str, kind: str | None) -> None:
    """Inspect a reflected UnrealScript Class, ScriptStruct, Enum, Function, or Const."""
    where = ["t.name = ? COLLATE NOCASE"]
    params: list[Any] = [name]
    if kind:
        where.append("t.kind = ?")
        params.append(kind)
    with open_db(st.db_path) as con:
        rows = con.execute(
            f"SELECT * FROM types t WHERE {' AND '.join(where)} "
            "ORDER BY CASE t.kind WHEN 'class' THEN 0 WHEN 'struct' THEN 1 ELSE 2 END",
            params,
        ).fetchall()
        if not rows:
            lk = _like(name)
            rows = con.execute(
                r"SELECT * FROM types t WHERE t.name LIKE ? ESCAPE '\'"
                + (" AND t.kind = ?" if kind else "")
                + " ORDER BY length(t.name), t.name LIMIT 10",
                ([lk, kind] if kind else [lk]),
            ).fetchall()
        if not rows:
            raise click.ClickException(f"no reflected type matched {name!r}")

        out = []
        for r in rows:
            d = dict(r)
            d["info"] = json.loads(d.pop("info_json"))
            if d["kind"] == "class":
                chain = []
                cur = d["super_name"]
                seen: set[str] = set()
                while cur and cur.lower() not in seen:
                    seen.add(cur.lower())
                    chain.append(cur)
                    sup_row = con.execute("SELECT super_name FROM classes WHERE name = ? COLLATE NOCASE", (cur,)).fetchone()
                    cur = sup_row[0] if sup_row else None
                d["super_chain"] = chain
                cdo = con.execute(
                    "SELECT ps.json FROM classes c JOIN property_sets ps ON ps.id = c.default_prop_id"
                    " WHERE c.name = ? COLLATE NOCASE",
                    (d["name"],),
                ).fetchone()
                d["defaults"] = json.loads(cdo[0]) if cdo else {}
            out.append(d)

    if st.as_json:
        click.echo(json.dumps(out, indent=2))
        return

    for d in out:
        hdr = f"[bold cyan]{d['kind']}[/] {escape(d['package'])}." + (
            f"{escape(d['outer_name'])}." if d["outer_name"] else ""
        ) + f"[bold]{escape(d['name'])}[/]"
        if d.get("super_chain"):
            hdr += " : " + " -> ".join(escape(s) for s in d["super_chain"])
        elif d.get("super_name"):
            hdr += f" : {escape(d['super_name'])}"
        hdr += f" [dim](flags=0x{d['flags']:X})[/]"
        root = Tree(hdr)
        info = d["info"]
        if d["kind"] == "enum":
            for vi, val in enumerate(info.get("values", [])):
                root.add(f"{vi:3d}: {escape(val)}")
        elif d["kind"] == "const":
            root.add(f"value = {escape(str(info.get('value')))}")
        elif d["kind"] == "struct":
            root.add(f"[dim]binary_when_cooked={info.get('binary_when_cooked')} immutable={info.get('immutable')}[/]")
            for f in info.get("fields", []):
                dim = f"[{f['dim']}]" if f.get("dim") else ""
                extra = f.get("ref") or f.get("enum") or (
                    f["inner"].get("ref") or f["inner"].get("type") if f.get("inner") else ""
                )
                ref = f"<{extra}>" if extra else ""
                root.add(f"[green]{escape(f['type'] + ref)}[/] {escape(f['name'] + dim)}")
        elif d["kind"] == "function":
            params_s = ", ".join(
                f"{p['role']} {p['type']}{('<' + p['ref'] + '>') if p.get('ref') else ''} {p['name']}"
                for p in info.get("params", [])
            )
            nat = f" [yellow][native={info['native']}][/]" if info.get("native") else ""
            root.add(f"({escape(params_s)}){nat}")
        elif d["kind"] == "class":
            props = info.get("properties", [])
            if props:
                pnode = root.add(f"[bold]properties ({len(props)})[/]")
                for f in props:
                    dim = f"[{f['dim']}]" if f.get("dim") else ""
                    extra = f.get("ref") or f.get("enum") or (
                        f["inner"].get("ref") or f["inner"].get("type") if f.get("inner") else ""
                    )
                    ref = f"<{extra}>" if extra else ""
                    pnode.add(f"[green]{escape(f['type'] + ref)}[/] {escape(f['name'] + dim)}")
            funcs = info.get("functions", [])
            if funcs:
                root.add(f"[bold]functions ({len(funcs)}):[/] {escape(', '.join(funcs))}")
            if d.get("defaults"):
                dnode = root.add("[bold]defaultproperties[/]")
                for k, v in d["defaults"].items():
                    dnode.add(f"[green]{escape(k)}[/] = {escape(_fmt_val(v, 2))}")
        st.console.print(root)


@cli.command("gaps")
@click.option("--top", type=int, default=50, show_default=True, help="Number of classes to list.")
@click.pass_obj
def cmd_gaps(st: QueryState, top: int) -> None:
    """Rank classes carrying native bytes after tagged properties across all packages."""
    sql = """
        SELECT c.name AS class, c.super_name, c.script_package,
               count(*) AS objects,
               sum(CASE WHEN e.is_forced_export = 0 THEN 1 ELSE 0 END) AS canonical,
               sum(e.serial_size) AS serial_bytes,
               sum(CASE WHEN e.native_bytes > 0 THEN e.native_bytes ELSE 0 END) AS native_bytes,
               min(e.native_bytes) AS min_native,
               max(e.native_bytes) AS max_native
        FROM exports e
        JOIN classes c ON c.id = e.class_id
        WHERE e.native_bytes > 0 AND e.class_id NOT IN (
            SELECT id FROM classes WHERE name IN (
                'Class','Function','ScriptStruct','Struct','State','Enum','Const','TextBuffer',
                'ByteProperty','IntProperty','BoolProperty','FloatProperty','ObjectProperty','ClassProperty',
                'NameProperty','StrProperty','ArrayProperty','StructProperty','MapProperty','DelegateProperty',
                'InterfaceProperty','ComponentProperty'
            )
        )
        GROUP BY e.class_id
        ORDER BY native_bytes DESC
        LIMIT ?
    """
    with open_db(st.db_path) as con:
        rows = [dict(r) for r in con.execute(sql, (top,)).fetchall()]
    if st.as_json:
        click.echo(json.dumps(rows, indent=2))
        return
    t = _table(("Class", "left"), ("Super", "left"), ("Objects", "right"), ("Canon", "right"),
               ("Native MB", "right"), ("Min B", "right"), ("Max B", "right"))
    for r in rows:
        t.add_row(
            escape(r["class"]), escape(r["super_name"] or "-"), str(r["objects"]), str(r["canonical"]),
            f"{r['native_bytes']/1e6:.2f}", str(r["min_native"]), str(r["max_native"]),
        )
    st.console.print(t)


@cli.command("sql")
@click.argument("query")
@click.option("-n", "--limit", type=int, default=200, show_default=True)
@click.pass_obj
def cmd_sql(st: QueryState, query: str, limit: int) -> None:
    """Run a read-only SQL SELECT query against packages.sqlite."""
    with open_db(st.db_path) as con:
        cur = con.execute(query)
        cols = [d[0] for d in (cur.description or [])]
        rows = cur.fetchmany(limit)
    if st.as_json:
        click.echo(json.dumps([dict(zip(cols, r)) for r in rows], indent=2))
        return
    t = _table(*((c, "left") for c in cols))
    for r in rows:
        t.add_row(*(escape("" if v is None else str(v)) for v in r))
    st.console.print(t)


def main(argv: list[str] | None = None) -> int:
    try:
        cli.main(args=argv, prog_name="pkg_query.py", standalone_mode=False)
        return 0
    except click.ClickException as exc:
        exc.show()
        return exc.exit_code
    except click.Abort:
        return 1


if __name__ == "__main__":
    sys.exit(main())
