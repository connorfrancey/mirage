"""SQLite catalog creation, search, and asset relationships."""

from __future__ import annotations

import json
import shlex
import sqlite3
from contextlib import closing
from pathlib import Path
from tempfile import NamedTemporaryFile

from .config import MAX_ROWS, MAX_USERS, TEXTURE_TYPES

SQL_COLUMNS = ["full", "kind", "class", "summary", "package", "bytes"]    # What a click on a header sorts by
SORT_SQL = {"full": "full collate nocase", "kind": "kind", "class": "class collate nocase",
            "summary": "summary collate nocase", "package": "package collate nocase", "bytes": "bytes"}
# `field:word` in the search box
SEARCH_FIELDS = {"name": "full", "class": "class", "pkg": "package", "package": "package", "kind": "kind"}
HAYSTACK = ("lower(coalesce(full, '') || ' ' || coalesce(class, '') || ' ' || coalesce(package, '') || ' ' || "
            "coalesce(summary, ''))")


def load_catalog(jsonl: Path, db_path: Path) -> int:
    """`mirage_assets catalog`'s lines into SQLite; returns the number of assets.

    Written beside db_path and swapped in at the end, so an open asset window keeps the old catalog until then; the
    swap fails (PermissionError) while a window has it open.
    """
    rows, copies = [], {}
    with jsonl.open(encoding="utf-8", errors="replace") as lines:
        for line in lines:
            obj = json.loads(line)
            if "copies" in obj:
                copies = obj["copies"]
                continue
            rows.append(obj)
    with NamedTemporaryFile(dir=db_path.parent, suffix=".sqlite", delete=False) as file:
        temporary = Path(file.name)
    try:
        with closing(sqlite3.connect(temporary)) as db, db:
            # full: the asset's own "Package.Group.Name"; package and path identify the copy that was read.
            db.execute("create table assets(kind text, full text, package text, path text, class text, bytes integer, "
                       "summary text, info text, refs text, copies integer)")
            db.executemany("insert into assets values (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                           ((r["kind"], r["full"], r["package"], r["path"], r["class"], r["bytes"], r["summary"],
                             json.dumps(r["info"]), json.dumps(r["refs"]), copies.get(f"{r['class']} {r['full']}", 0) + 1)
                            for r in rows))
            db.execute("create index assets_kind on assets(kind)")
            db.execute("create index assets_full on assets(full collate nocase)")
            db.execute("create table asset_refs(target text collate nocase, source integer, "
                       "primary key(target, source)) without rowid")
            db.execute("insert or ignore into asset_refs select ref.value, assets.rowid "
                       "from assets, json_each(assets.refs) as ref")
        # os.replace, but through Path so a window holding the old file reports PermissionError the same way
        temporary.replace(db_path)
    finally:
        temporary.unlink(missing_ok=True)
    return len(rows)


def search_terms(text: str) -> list[str]:
    """The search tokens, with quoted phrases kept whole."""
    try:
        return shlex.split(text)
    except ValueError:      # An unclosed quote while typing
        return text.replace('"', " ").split()


class Catalog:
    """A read-only connection to a generated catalog."""

    def __init__(self, db_path: Path) -> None:
        self.db = sqlite3.connect(f"{db_path.resolve().as_uri()}?mode=ro", uri=True)
        self.db.execute("pragma query_only = on")
        self.indexed_refs = self.db.execute(
            "select 1 from sqlite_master where type = 'table' and name = 'asset_refs'"
        ).fetchone() is not None

    def close(self) -> None:
        self.db.close()

    def count(self) -> int:
        return self.db.execute("select count(*) from assets").fetchone()[0]

    def results(self, search: str, kind: str, texture: str, sort_column: int,
                descending: bool) -> tuple[int, list[tuple]]:
        where, args, order = self._results_query(search, kind, texture, sort_column, descending)
        total = self.db.execute(f"select count(*) {where}", args).fetchone()[0]
        columns = ", ".join(SQL_COLUMNS)
        rows = self.db.execute(f"select rowid, {columns} {where} {order} limit ?", (*args, MAX_ROWS)).fetchall()
        return total, rows

    def export_rows(self, search: str, kind: str, texture: str, sort_column: int,
                    descending: bool) -> sqlite3.Cursor:
        where, args, order = self._results_query(search, kind, texture, sort_column, descending)
        columns = ", ".join(SQL_COLUMNS)
        return self.db.execute(f"select {columns}, path, copies {where} {order}", args)

    @staticmethod
    def _results_query(search: str, kind: str, texture: str, sort_column: int,
                       descending: bool) -> tuple[str, list[str], str]:
        where, args = [], []
        for term in search_terms(search.lower()):
            exclude = term.startswith("-") and len(term) > 1
            if exclude:
                term = term[1:]
            field, _, value = term.partition(":")
            column = SEARCH_FIELDS.get(field) if value else None
            haystack = f"lower(coalesce({column}, ''))" if column else HAYSTACK
            where.append(f"instr({haystack}, ?) {'= 0' if exclude else '> 0'}")
            args.append(value if column else term)
        texture_type = TEXTURE_TYPES[texture] if kind in ("All", "Texture") else None
        if texture_type:
            kind = "Texture"
            where.append(texture_type)
        if kind != "All":
            where.append("kind = ?")
            args.append(kind)
        sql = "from assets"
        if where:
            sql += " where " + " and ".join(where)
        order = "desc" if descending else "asc"
        column = SQL_COLUMNS[max(0, min(sort_column, len(SQL_COLUMNS) - 1))]
        return sql, args, f"order by {SORT_SQL[column]} {order}, full, rowid"

    def row(self, rowid: int) -> dict | None:
        cursor = self.db.execute("select rowid, kind, full, package, path, class, bytes, summary, info, refs, copies "
                                 "from assets where rowid = ?", (rowid,))
        row = cursor.fetchone()
        return dict(zip([d[0] for d in cursor.description], row)) if row else None

    def find(self, ref: str, *, kind: str | None = None) -> int | None:
        """The catalog row of a qualified object path ("Package.Group.Name")."""
        match = "full = ? collate nocase"
        args = (ref,)
        if kind is not None:
            match += " and kind = ?"
            args += (kind,)
        row = self.db.execute(f"select rowid from assets where {match} order by rowid limit 1", args).fetchone()
        return row[0] if row else None

    def users_of(self, ref: str) -> list[tuple]:
        if self.indexed_refs:
            sql = ("select a.rowid, a.full, a.kind from asset_refs r join assets a on a.rowid = r.source "
                   "where r.target = ?")
        else:
            sql = ("select a.rowid, a.full, a.kind from assets a where exists "
                   "(select 1 from json_each(a.refs) where value = ? collate nocase)")
        return self.db.execute(sql + " order by a.full collate nocase, a.rowid limit ?",
                               (ref, MAX_USERS + 1)).fetchall()
