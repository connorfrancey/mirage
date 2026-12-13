#!/usr/bin/env python3
"""Dump all Mirror's Edge UE3 packages (TdGame/CookedPC) into a single SQLite database for offline agent lookup.

    python tools/pkg_dump.py [--cooked DIR] [--db build/packages.sqlite] [--jobs N] [--rebuild] [--package GLOB]

Reads package summaries, LZO/zlib-compressed chunks, name/import/export tables, UObject headers, reflected classes/
structs/enums/functions from script packages (.u), all tagged properties (including binary immutable structs and typed
arrays), exact native-data byte counts, and native headers of meshes, textures, sounds, and physics body setups.
"""
from __future__ import annotations

import ctypes
import ctypes.util
import fnmatch
import hashlib
import json
import multiprocessing as mp
import os
import re
import sqlite3
import struct
import sys
import time
import zlib
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

import click
from rich.console import Console
from rich.panel import Panel
from rich.progress import BarColumn, MofNCompleteColumn, Progress, SpinnerColumn, TextColumn, TimeElapsedColumn

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_DB = ROOT / "build" / "packages.sqlite"
SCHEMA_VERSION = "1"

PKG_TAG = 0x9E2A83C1
PKG_TAG_SWAPPED = 0xC1832A9E
PACKAGE_EXTS = {".u", ".upk", ".me1", ".umap"}

# UE3 EObjectFlags (64-bit on-disk values for file_version >= 195, matching UnrealLib::ObjectFlag)
RF_HAS_STACK = 0x0200000000000000
RF_CLASS_DEFAULT_OBJECT = 0x0000000000000200
EF_FORCED_EXPORT = 0x00000001

# UE3 StructFlags / PropertyFlags / FunctionFlags
STRUCT_IMMUTABLE = 0x00000020
STRUCT_IMMUTABLE_WHEN_COOKED = 0x00000080
PROP_NET = 0x00000020
PROP_PARM = 0x00000080
PROP_OUT_PARM = 0x00000100
PROP_RETURN_PARM = 0x00000400
PROP_OPTIONAL_PARM = 0x00000010
FUNC_NET = 0x00000040
CLASS_COLLAPSE_CATEGORIES = 0x00002000

# UE3 BulkDataFlags
BULK_STORE_IN_SEPARATE_FILE = 0x01
BULK_STORE_ONLY_PAYLOAD = 0x40
BULK_UNUSED = 0x20

_S_I16 = struct.Struct("<h")
_S_U16 = struct.Struct("<H")
_S_I32 = struct.Struct("<i")
_S_U32 = struct.Struct("<I")
_S_U64 = struct.Struct("<Q")
_S_F32 = struct.Struct("<f")
_S_2I32 = struct.Struct("<ii")
_S_3I32 = struct.Struct("<iii")
_S_4I32 = struct.Struct("<iiii")
_S_4U32 = struct.Struct("<IIII")
_S_3F32 = struct.Struct("<fff")
_S_4F32 = struct.Struct("<ffff")
_S_7F32 = struct.Struct("<fffffff")
_S_BULK = struct.Struct("<Iiii")

REFLECTION_PROPERTY_TYPES = {
    "ByteProperty": "Byte",
    "IntProperty": "Int",
    "BoolProperty": "Bool",
    "FloatProperty": "Float",
    "ObjectProperty": "Object",
    "NameProperty": "Name",
    "DelegateProperty": "Delegate",
    "ClassProperty": "Class",
    "ArrayProperty": "Array",
    "StructProperty": "Struct",
    "StrProperty": "Str",
    "MapProperty": "Map",
    "InterfaceProperty": "Interface",
    "ComponentProperty": "Component",
    "FixedArrayProperty": "FixedArray",
    "PointerProperty": "Pointer",
}

FIELD_KINDS = {"Class", "State", "Function", "ScriptStruct", "Struct", "Enum", "Const", "TextBuffer"}

INTRINSIC_NON_COMPONENT_CLASSES = {
    "class", "package", "metadata", "objectredirector", "textbuffer", "enum", "const", "struct", "scriptstruct",
    "function", "state", "field", "linker", "linkerload", "linkersave", "packagemap", "subsystem", "system",
    *{k.lower() for k in REFLECTION_PROPERTY_TYPES},
}


# ----------------------------------------------------------------------------------------------------------------------
# LZO1X decompression (native liblzo2 when present, pure-Python fallback otherwise)
# ----------------------------------------------------------------------------------------------------------------------

def _load_native_lzo():
    candidates = ["lzo2", "liblzo2.so.2", "lzo2.dll", "liblzo2-2.dll"]
    found = ctypes.util.find_library("lzo2")
    if found:
        candidates.insert(0, found)
    for name in candidates:
        try:
            lib = ctypes.CDLL(name)
            fn = lib.lzo1x_decompress_safe
            fn.argtypes = [
                ctypes.c_char_p,
                ctypes.c_size_t,
                ctypes.c_char_p,
                ctypes.POINTER(ctypes.c_size_t),
                ctypes.c_void_p,
            ]
            fn.restype = ctypes.c_int
            return fn
        except OSError:
            continue
    return None


_NATIVE_LZO = _load_native_lzo()


def lzo1x_decompress_py(src: bytes | memoryview, expected_len: int) -> bytes:
    """Pure-Python LZO1X-1 safe decompressor matching UnrealLib's Lzo1xDecoder."""
    mv = memoryview(src)
    n_in = len(mv)
    if n_in == 0:
        raise ValueError("empty LZO1X stream")
    out = bytearray(expected_len)
    ip = 0
    op = 0

    STATE_INST = 0
    STATE_AFTER_RUN = 1
    STATE_MATCH = 2
    state = STATE_INST
    t = 0

    if mv[0] > 17:
        t = mv[0] - 17
        ip = 1
        if t < 4:
            out[op:op + t] = mv[ip:ip + t]
            ip += t
            op += t
            t = mv[ip]
            ip += 1
            state = STATE_MATCH
        else:
            out[op:op + t] = mv[ip:ip + t]
            ip += t
            op += t
            state = STATE_AFTER_RUN

    while True:
        trailing = 0
        if state == STATE_INST:
            t = mv[ip]
            ip += 1
            if t >= 16:
                state = STATE_MATCH
                continue
            if t == 0:
                while mv[ip] == 0:
                    t += 255
                    ip += 1
                t += 15 + mv[ip]
                ip += 1
            cnt = t + 3
            out[op:op + cnt] = mv[ip:ip + cnt]
            ip += cnt
            op += cnt
            state = STATE_AFTER_RUN
            continue

        if state == STATE_AFTER_RUN:
            t = mv[ip]
            ip += 1
            if t >= 16:
                state = STATE_MATCH
                continue
            dist = 1 + 0x0800 + (t >> 2) + (mv[ip] << 2)
            ip += 1
            length = 3
            trailing = t & 3
        else:
            if t >= 64:
                dist = 1 + ((t >> 2) & 7) + (mv[ip] << 3)
                ip += 1
                length = (t >> 5) + 1
                trailing = t & 3
            elif t >= 32:
                length = t & 31
                if length == 0:
                    while mv[ip] == 0:
                        length += 255
                        ip += 1
                    length += 31 + mv[ip]
                    ip += 1
                b0 = mv[ip]
                b1 = mv[ip + 1]
                ip += 2
                dist = 1 + (b0 >> 2) + (b1 << 6)
                length += 2
                trailing = b0 & 3
            elif t >= 16:
                high = (t & 8) << 11
                length = t & 7
                if length == 0:
                    while mv[ip] == 0:
                        length += 255
                        ip += 1
                    length += 7 + mv[ip]
                    ip += 1
                b0 = mv[ip]
                b1 = mv[ip + 1]
                ip += 2
                dist = high + (b0 >> 2) + (b1 << 6)
                if dist == 0:
                    if ip != n_in or op != expected_len:
                        raise ValueError(f"LZO1X size mismatch (in {ip}/{n_in}, out {op}/{expected_len})")
                    return bytes(out)
                dist += 0x4000
                length += 2
                trailing = b0 & 3
            else:
                dist = 1 + (t >> 2) + (mv[ip] << 2)
                ip += 1
                length = 2
                trailing = t & 3

        start = op - dist
        if start < 0 or op + length > expected_len:
            raise ValueError("LZO1X match out of bounds")
        if dist >= length:
            out[op:op + length] = out[start:start + length]
            op += length
        else:
            for _ in range(length):
                out[op] = out[start]
                op += 1
                start += 1

        if trailing == 0:
            state = STATE_INST
        else:
            out[op:op + trailing] = mv[ip:ip + trailing]
            ip += trailing
            op += trailing
            t = mv[ip]
            ip += 1
            state = STATE_MATCH


def lzo1x_decompress(src: bytes | memoryview, expected_len: int) -> bytes:
    if _NATIVE_LZO is not None:
        src_bytes = src if isinstance(src, bytes) else bytes(src)
        out_buf = ctypes.create_string_buffer(expected_len)
        out_len = ctypes.c_size_t(expected_len)
        rc = _NATIVE_LZO(src_bytes, len(src_bytes), out_buf, ctypes.byref(out_len), None)
        if rc != 0 or out_len.value != expected_len:
            raise ValueError(f"lzo1x_decompress_safe failed (rc={rc}, got={out_len.value}, expected={expected_len})")
        return out_buf.raw
    return lzo1x_decompress_py(src, expected_len)


# ----------------------------------------------------------------------------------------------------------------------
# Binary reader & UE3 package format
# ----------------------------------------------------------------------------------------------------------------------

class BinaryReader:
    __slots__ = ("buf", "pos", "end", "file_version", "licensee_version")

    def __init__(self, buf: bytes | memoryview, pos: int = 0, end: int | None = None,
                 file_version: int = 536, licensee_version: int = 43) -> None:
        self.buf = buf if isinstance(buf, memoryview) else memoryview(buf)
        self.pos = pos
        self.end = len(self.buf) if end is None else end
        self.file_version = file_version
        self.licensee_version = licensee_version

    def remaining(self) -> int:
        return self.end - self.pos

    def sub(self, size: int) -> BinaryReader:
        if size < 0 or self.pos + size > self.end:
            raise ValueError(f"sub-reader out of range ({self.pos}+{size} > {self.end})")
        r = BinaryReader(self.buf, self.pos, self.pos + size, self.file_version, self.licensee_version)
        self.pos += size
        return r

    def skip(self, n: int) -> None:
        if n < 0 or self.pos + n > self.end:
            raise ValueError(f"skip out of range ({self.pos}+{n} > {self.end})")
        self.pos += n

    def u8(self) -> int:
        if self.pos >= self.end:
            raise ValueError("EOF reading u8")
        v = self.buf[self.pos]
        self.pos += 1
        return v

    def u16(self) -> int:
        if self.pos + 2 > self.end:
            raise ValueError("EOF reading u16")
        (v,) = _S_U16.unpack_from(self.buf, self.pos)
        self.pos += 2
        return v

    def i16(self) -> int:
        if self.pos + 2 > self.end:
            raise ValueError("EOF reading i16")
        (v,) = _S_I16.unpack_from(self.buf, self.pos)
        self.pos += 2
        return v

    def i32(self) -> int:
        if self.pos + 4 > self.end:
            raise ValueError("EOF reading i32")
        (v,) = _S_I32.unpack_from(self.buf, self.pos)
        self.pos += 4
        return v

    def u32(self) -> int:
        if self.pos + 4 > self.end:
            raise ValueError("EOF reading u32")
        (v,) = _S_U32.unpack_from(self.buf, self.pos)
        self.pos += 4
        return v

    def u64(self) -> int:
        if self.pos + 8 > self.end:
            raise ValueError("EOF reading u64")
        (v,) = _S_U64.unpack_from(self.buf, self.pos)
        self.pos += 8
        return v

    def f32(self) -> float:
        if self.pos + 4 > self.end:
            raise ValueError("EOF reading f32")
        (v,) = _S_F32.unpack_from(self.buf, self.pos)
        self.pos += 4
        return v

    def fname_raw(self) -> tuple[int, int]:
        if self.file_version >= 343:
            if self.pos + 8 > self.end:
                raise ValueError("EOF reading FName")
            idx, num = _S_2I32.unpack_from(self.buf, self.pos)
            self.pos += 8
            return idx, num
        return self.i32(), 0

    def fname_str(self, names: list[str]) -> str:
        idx, num = self.fname_raw()
        if idx < 0 or idx >= len(names):
            raise ValueError(f"FName index {idx} out of range ({len(names)})")
        base = names[idx]
        return base if num <= 0 else f"{base}_{num - 1}"

    def fstring(self) -> str:
        length = self.i32()
        if length == 0:
            return ""
        if length > 0:
            if self.pos + length > self.end:
                raise ValueError("EOF reading ANSI FString")
            raw = bytes(self.buf[self.pos:self.pos + length])
            self.pos += length
            if raw.endswith(b"\x00"):
                raw = raw[:-1]
            return raw.decode("cp1252", errors="replace")
        count = -length
        byte_len = count * 2
        if self.pos + byte_len > self.end:
            raise ValueError("EOF reading UTF-16 FString")
        raw = bytes(self.buf[self.pos:self.pos + byte_len])
        self.pos += byte_len
        if len(raw) >= 2 and raw[-2:] == b"\x00\x00":
            raw = raw[:-2]
        return raw.decode("utf-16-le", errors="replace")

    def guid_hex(self) -> str:
        if self.pos + 16 > self.end:
            raise ValueError("EOF reading GUID")
        a, b, c, d = _S_4U32.unpack_from(self.buf, self.pos)
        self.pos += 16
        return f"{a:08X}-{b:08X}-{c:08X}-{d:08X}"

    def skip_bulk_data(self) -> tuple[int, int, int, int]:
        if self.pos + 16 > self.end:
            raise ValueError("EOF reading BulkData")
        flags, elem_count, size_on_disk, offset_in_file = _S_BULK.unpack_from(self.buf, self.pos)
        self.pos += 16
        is_inline = (flags & (BULK_STORE_IN_SEPARATE_FILE | BULK_STORE_ONLY_PAYLOAD)) == 0
        if is_inline and size_on_disk > 0:
            self.skip(size_on_disk)
        return flags, elem_count, size_on_disk, offset_in_file


@dataclass
class PackageSummary:
    file_version: int = 0
    licensee_version: int = 0
    header_size: int = 0
    folder_name: str = ""
    package_flags: int = 0
    name_count: int = 0
    name_offset: int = 0
    export_count: int = 0
    export_offset: int = 0
    import_count: int = 0
    import_offset: int = 0
    depends_offset: int = 0
    guid: str = ""
    engine_version: int = 0
    cooker_version: int = 0
    compression_flags: int = 0
    compressed_chunks: list[tuple[int, int, int, int]] = field(default_factory=list)


def read_summary(raw: bytes | memoryview) -> PackageSummary:
    r = BinaryReader(raw)
    tag = r.u32()
    if tag == PKG_TAG_SWAPPED:
        raise ValueError("big-endian console package is not supported")
    if tag != PKG_TAG:
        raise ValueError(f"bad package signature 0x{tag:08X}")
    ver = r.u32()
    s = PackageSummary()
    s.file_version = ver & 0xFFFF
    s.licensee_version = (ver >> 16) & 0xFFFF
    v = s.file_version
    if v < 249 or v > 868:
        raise ValueError(f"unsupported file version {v}")
    r.file_version = v
    r.licensee_version = s.licensee_version
    s.header_size = r.i32()
    if v >= 269:
        s.folder_name = r.fstring()
    s.package_flags = r.u32()
    s.name_count, s.name_offset = r.i32(), r.i32()
    s.export_count, s.export_offset = r.i32(), r.i32()
    s.import_count, s.import_offset = r.i32(), r.i32()
    if v >= 415:
        s.depends_offset = r.i32()
    if v >= 623:
        r.skip(12)
    if v >= 584:
        r.skip(4)
    s.guid = r.guid_hex()
    gen_count = r.i32()
    if gen_count < 0 or gen_count > 1024:
        raise ValueError(f"invalid generation count {gen_count}")
    r.skip(gen_count * (12 if v >= 322 else 8))
    if v >= 245:
        s.engine_version = r.i32()
    if v >= 277:
        s.cooker_version = r.i32()
    if v >= 334:
        s.compression_flags = r.u32()
        chunk_count = r.i32()
        if chunk_count < 0 or chunk_count > 65536:
            raise ValueError(f"invalid chunk count {chunk_count}")
        for _ in range(chunk_count):
            s.compressed_chunks.append(_S_4I32.unpack_from(r.buf, r.pos))
            r.pos += 16
    return s


def decompress_package(raw: bytes, summary: PackageSummary) -> memoryview:
    if not summary.compressed_chunks:
        return memoryview(raw)
    flags = summary.compression_flags
    if flags == 0x01:
        method = "zlib"
    elif flags == 0x02:
        method = "lzo"
    else:
        raise ValueError(f"unsupported compression flags 0x{flags:X}")

    chunks = sorted(summary.compressed_chunks, key=lambda c: c[0])
    first_off = chunks[0][0]
    total = first_off + sum(c[1] for c in chunks)
    out = bytearray(total)
    out[:first_off] = raw[:first_off]
    mv_raw = memoryview(raw)

    for uncomp_off, uncomp_size, comp_off, comp_size in chunks:
        cr = BinaryReader(mv_raw, comp_off, comp_off + comp_size)
        ctag = cr.u32()
        if ctag != PKG_TAG:
            raise ValueError(f"bad chunk signature 0x{ctag:08X}")
        block_size = cr.i32()
        if (block_size & 0xFFFFFFFF) == PKG_TAG:
            block_size = 0x20000
        _sum_comp, sum_uncomp = cr.i32(), cr.i32()
        if sum_uncomp != uncomp_size:
            raise ValueError(f"chunk size mismatch ({sum_uncomp} != {uncomp_size})")
        block_count = (uncomp_size + block_size - 1) // block_size
        blocks = []
        for _ in range(block_count):
            b_comp, b_uncomp = _S_2I32.unpack_from(cr.buf, cr.pos)
            cr.pos += 8
            blocks.append((b_comp, b_uncomp))
        write_pos = uncomp_off
        for b_comp, b_uncomp in blocks:
            block_src = mv_raw[cr.pos:cr.pos + b_comp]
            cr.pos += b_comp
            if method == "zlib":
                dec = zlib.decompress(block_src)
                if len(dec) != b_uncomp:
                    raise ValueError("zlib block size mismatch")
            else:
                dec = lzo1x_decompress(block_src, b_uncomp)
            out[write_pos:write_pos + b_uncomp] = dec
            write_pos += b_uncomp
    return memoryview(out)


@dataclass
class ExportRec:
    class_index: int
    super_index: int
    outer: int
    name: str
    archetype: int
    object_flags: int
    serial_size: int
    serial_offset: int
    export_flags: int


@dataclass
class ImportRec:
    class_package: str
    class_name: str
    outer: int
    name: str


@dataclass
class ParsedPackage:
    name: str
    summary: PackageSummary
    data: memoryview
    names: list[str]
    imports: list[ImportRec]
    exports: list[ExportRec]
    import_paths: list[str]
    export_paths: list[str]
    export_full_paths: list[str]
    export_forced: list[int]

    def obj_name(self, idx: int) -> str:
        if idx == 0:
            return "None"
        if idx > 0:
            return self.exports[idx - 1].name if idx - 1 < len(self.exports) else f"<export#{idx}>"
        i = -idx - 1
        return self.imports[i].name if i < len(self.imports) else f"<import#{idx}>"

    def obj_class(self, idx: int) -> str:
        if idx == 0:
            return "None"
        if idx < 0:
            i = -idx - 1
            return self.imports[i].class_name if i < len(self.imports) else "Unknown"
        cidx = self.exports[idx - 1].class_index
        return "Class" if cidx == 0 else self.obj_name(cidx)

    def obj_path(self, idx: int) -> str:
        if idx == 0:
            return "None"
        if idx > 0:
            return self.export_paths[idx - 1] if idx - 1 < len(self.export_paths) else f"<export#{idx}>"
        i = -idx - 1
        return self.import_paths[i] if i < len(self.import_paths) else f"<import#{idx}>"

    def qualified_ref(self, idx: int) -> str | None:
        if idx == 0:
            return None
        cls = self.obj_class(idx)
        if idx < 0:
            return f"{cls}'{self.obj_path(idx)}'"
        return f"{cls}'{self.export_full_paths[idx - 1]}'"


def parse_package(raw: bytes, pkg_name: str) -> ParsedPackage:
    s = read_summary(raw)
    v = s.file_version
    data = decompress_package(raw, s)

    # Names
    nr = BinaryReader(data, s.name_offset, len(data), v, s.licensee_version)
    names: list[str] = []
    has_64_flags = v >= 195
    for _ in range(s.name_count):
        txt = nr.fstring()
        nr.skip(8 if has_64_flags else 4)
        names.append(txt)

    # Imports
    ir = BinaryReader(data, s.import_offset, len(data), v, s.licensee_version)
    imports: list[ImportRec] = []
    for _ in range(s.import_count):
        cp = ir.fname_str(names)
        cn = ir.fname_str(names)
        outer = ir.i32()
        on = ir.fname_str(names)
        imports.append(ImportRec(cp, cn, outer, on))

    # Exports
    er = BinaryReader(data, s.export_offset, len(data), v, s.licensee_version)
    exports: list[ExportRec] = []
    has_comp_map = 178 <= v < 543
    for _ in range(s.export_count):
        cidx = er.i32()
        sidx = er.i32()
        outer = er.i32()
        oname = er.fname_str(names)
        arch = er.i32() if v >= 220 else 0
        oflags = er.u64() if v >= 195 else er.u32()
        ssize = er.i32()
        soff = er.i32() if (ssize > 0 or v >= 249) else 0
        if has_comp_map:
            cmap_n = er.i32()
            if cmap_n > 0:
                er.skip(cmap_n * (12 if v >= 343 else 8))
        eflags = er.u32() if v >= 247 else 0
        if v >= 322:
            gen_n = er.i32()
            if gen_n > 0:
                er.skip(gen_n * 4)
            er.skip(16)
            if v >= 475:
                er.skip(4)
        exports.append(ExportRec(cidx, sidx, outer, oname, arch, oflags, ssize, soff, eflags))

    # Build local paths & canonical full_paths
    n_exp = len(exports)
    n_imp = len(imports)
    exp_paths = [""] * n_exp
    imp_paths = [""] * n_imp

    def resolve_path(idx: int) -> str:
        chain: list[str] = []
        seen: set[int] = set()
        cur = idx
        while cur != 0:
            if cur in seen:
                chain.append("<cycle>")
                break
            seen.add(cur)
            if cur > 0:
                if cur - 1 >= n_exp:
                    chain.append("<invalid>")
                    break
                e = exports[cur - 1]
                chain.append(e.name)
                cur = e.outer
            else:
                ii = -cur - 1
                if ii >= n_imp:
                    chain.append("<invalid>")
                    break
                im = imports[ii]
                chain.append(im.name)
                cur = im.outer
        chain.reverse()
        return ".".join(chain)

    for i in range(n_imp):
        imp_paths[i] = resolve_path(-(i + 1))
    for i in range(n_exp):
        exp_paths[i] = resolve_path(i + 1)

    exp_full: list[str] = []
    exp_forced: list[int] = []
    for i in range(n_exp):
        top = i + 1
        steps = 0
        while top > 0 and steps <= n_exp:
            outer = exports[top - 1].outer
            if outer <= 0 or outer > n_exp:
                break
            top = outer
            steps += 1
        forced = int(top != (i + 1) and (exports[top - 1].export_flags & EF_FORCED_EXPORT) != 0)
        p = exp_paths[i]
        exp_full.append(p if forced else f"{pkg_name}.{p}")
        exp_forced.append(forced)

    return ParsedPackage(
        name=pkg_name,
        summary=s,
        data=data,
        names=names,
        imports=imports,
        exports=exports,
        import_paths=imp_paths,
        export_paths=exp_paths,
        export_full_paths=exp_full,
        export_forced=exp_forced,
    )


# ----------------------------------------------------------------------------------------------------------------------
# Reflection Schema & Property Decoding
# ----------------------------------------------------------------------------------------------------------------------

@dataclass
class TypeDesc:
    kind: str  # Byte, Int, Bool, Float, Object, Name, Delegate, Class, Array, Struct, Str, Map, Interface, Component, FixedArray, Pointer
    struct_name: str = ""
    enum_name: str = ""
    is_enum: bool = False
    inner: TypeDesc | None = None
    value_type: TypeDesc | None = None
    fixed_count: int = 0


@dataclass
class StructLayout:
    name: str
    binary: bool
    fields: list[tuple[str, TypeDesc, int]]  # (name, type_desc, array_dim)


def _builtin_structs() -> dict[str, StructLayout]:
    f = TypeDesc("Float")
    i = TypeDesc("Int")
    b = TypeDesc("Byte")
    vec = TypeDesc("Struct", struct_name="Vector")
    plane = TypeDesc("Struct", struct_name="Plane")
    defs = [
        ("Vector", [("X", f), ("Y", f), ("Z", f)]),
        ("Vector2D", [("X", f), ("Y", f)]),
        ("Vector4", [("X", f), ("Y", f), ("Z", f), ("W", f)]),
        ("Plane", [("W", f), ("X", f), ("Y", f), ("Z", f)]),
        ("Sphere", [("W", f), ("X", f), ("Y", f), ("Z", f)]),
        ("Quat", [("X", f), ("Y", f), ("Z", f), ("W", f)]),
        ("Rotator", [("Pitch", i), ("Yaw", i), ("Roll", i)]),
        ("Color", [("B", b), ("G", b), ("R", b), ("A", b)]),
        ("LinearColor", [("R", f), ("G", f), ("B", f), ("A", f)]),
        ("Guid", [("A", i), ("B", i), ("C", i), ("D", i)]),
        ("IntPoint", [("X", i), ("Y", i)]),
        ("Box", [("Min", vec), ("Max", vec), ("IsValid", b)]),
        ("TwoVectors", [("v1", vec), ("v2", vec)]),
        ("Matrix", [("XPlane", plane), ("YPlane", plane), ("ZPlane", plane), ("WPlane", plane)]),
    ]
    out: dict[str, StructLayout] = {}
    for name, flds in defs:
        out[name.lower()] = StructLayout(name=name, binary=True, fields=[(fn, td, 1) for fn, td in flds])
    return out


BUILTIN_STRUCTS = _builtin_structs()


@dataclass
class SchemaBundle:
    component_classes: set[str] = field(default_factory=lambda: {"component", "actorcomponent", "primitivecomponent",
                                                                 "distributionfloat", "distributionvector"})
    class_supers: dict[str, str] = field(default_factory=dict)       # lower_name -> SuperName
    class_packages: dict[str, str] = field(default_factory=dict)     # lower_name -> PackageName
    class_flags: dict[str, int] = field(default_factory=dict)        # lower_name -> flags
    struct_layouts: dict[str, StructLayout] = field(default_factory=dict)  # lower_name -> StructLayout (cooked)
    owner_props: dict[tuple[str, str], TypeDesc] = field(default_factory=dict)  # (lower_owner, lower_prop) -> TypeDesc


def read_uobject_header(r: BinaryReader, obj_flags: int, is_class: bool, is_component: bool,
                        is_cdo_template: bool) -> int:
    start = r.pos
    v = r.file_version
    if (obj_flags & RF_CLASS_DEFAULT_OBJECT) != 0:
        if v >= 322:
            r.skip(4)
        return r.pos - start
    if (obj_flags & RF_HAS_STACK) != 0:
        node = r.i32()
        r.skip(4)  # state_node
        r.skip(4 if v >= 691 else 8)  # probe_mask
        r.skip(2 if v >= 566 else 4)  # latent_action
        if v >= 189:
            stack_n = r.i32()
            if stack_n < 0 or stack_n > 1024:
                raise ValueError(f"bad state stack count {stack_n}")
            r.skip(stack_n * 12)
        if node != 0:
            r.skip(4)
    if is_component and v >= 224:
        r.skip(4)  # owner_class
        if v < 267 or is_cdo_template:
            r.fname_raw()
    if v >= 322:
        r.skip(4)  # net_index
    return r.pos - start


def _clean_float(v: float) -> float | str:
    if v != v:
        return "NaN"
    if v == float("inf"):
        return "Inf"
    if v == float("-inf"):
        return "-Inf"
    return round(v, 6)


def read_tagged_properties(
    r: BinaryReader,
    pkg: ParsedPackage,
    owner: str,
    schema: SchemaBundle,
    cooked: bool = True,
    depth: int = 0,
) -> dict[str, Any]:
    if depth > 32:
        raise ValueError("property nesting > 32")
    names = pkg.names
    v = r.file_version
    props: dict[str, Any] = {}
    indexed: dict[str, dict[int, Any]] = {}

    while True:
        name_idx, name_num = r.fname_raw()
        if name_idx < 0 or name_idx >= len(names):
            raise ValueError(f"bad property tag name index {name_idx}")
        base_name = names[name_idx]
        if base_name.lower() == "none" and name_num <= 0:
            break
        prop_name = base_name if name_num <= 0 else f"{base_name}_{name_num - 1}"
        type_name = r.fname_str(names)
        kind = REFLECTION_PROPERTY_TYPES.get(type_name)
        if kind is None:
            raise ValueError(f"unknown property tag type {type_name!r}")
        size = r.i32()
        arr_idx = r.i32()
        tag_extra = 8 if (kind == "Struct" or (kind == "Byte" and v >= 633)) else ((1 if v >= 673 else 4) if kind == "Bool" else 0)
        if size < 0 or r.pos + tag_extra > r.end:
            raise ValueError(f"invalid tag header for {prop_name}")

        struct_name = ""
        bool_val = False
        if kind == "Struct":
            struct_name = r.fname_str(names)
        elif kind == "Byte":
            if v >= 633:
                r.fname_raw()  # enum_name
        elif kind == "Bool":
            bool_val = (r.u8() != 0) if v >= 673 else (r.i32() != 0)

        if r.pos + size > r.end:
            raise ValueError(f"tag {prop_name} size {size} overruns export")
        val_start = r.pos
        vr = r.sub(size)

        val = _decode_tag_value(vr, kind, size, bool_val, struct_name, prop_name, owner, pkg, schema, cooked, depth)
        if vr.remaining() != 0:
            # Retry Struct as tagged if binary layout mismatched
            recovered = False
            if kind == "Struct":
                try:
                    retry = BinaryReader(r.buf, val_start, val_start + size, v, r.licensee_version)
                    tval = read_tagged_properties(retry, pkg, struct_name, schema, cooked, depth + 1)
                    if retry.remaining() == 0:
                        val = tval
                        recovered = True
                except Exception:
                    pass
            if not recovered:
                val = f"<raw:{size}B:{bytes(r.buf[val_start:min(val_start + size, val_start + 24)]).hex()}>"

        if arr_idx == 0 and prop_name not in indexed:
            if prop_name in props:
                indexed[prop_name] = {0: props.pop(prop_name), 0: val}
            else:
                props[prop_name] = val
        else:
            bucket = indexed.setdefault(prop_name, {})
            if prop_name in props:
                bucket[0] = props.pop(prop_name)
            bucket[arr_idx] = val

    for k, bucket in indexed.items():
        props[k] = {str(i): bucket[i] for i in sorted(bucket)}
    return props


def _find_struct_layout(name: str, schema: SchemaBundle, cooked: bool) -> StructLayout | None:
    low = name.lower()
    # Builtin Core math structs always take precedence so FPlane (X,Y,Z,W) and FMatrix match C++ operator<<
    if low in BUILTIN_STRUCTS:
        return BUILTIN_STRUCTS[low]
    return schema.struct_layouts.get(low)


def _find_owner_prop(owner: str, prop_name: str, schema: SchemaBundle) -> TypeDesc | None:
    cur = owner.lower()
    p_low = prop_name.lower()
    seen: set[str] = set()
    while cur and cur not in seen:
        seen.add(cur)
        hit = schema.owner_props.get((cur, p_low))
        if hit is not None:
            return hit
        sup = schema.class_supers.get(cur)
        cur = sup.lower() if sup else ""
    return None


def _decode_element(vr: BinaryReader, td: TypeDesc, owner: str, pkg: ParsedPackage,
                    schema: SchemaBundle, cooked: bool, depth: int, in_binary_struct: bool = False) -> Any:
    if depth > 32:
        raise ValueError("element depth > 32")
    k = td.kind
    if k == "Byte":
        if td.is_enum and not in_binary_struct:
            return vr.fname_str(pkg.names)
        return vr.u8()
    if k == "Int":
        return vr.i32()
    if k == "Bool":
        return vr.u8() != 0
    if k == "Float":
        return _clean_float(vr.f32())
    if k in ("Object", "Class", "Component", "Interface"):
        return pkg.qualified_ref(vr.i32())
    if k == "Name":
        return vr.fname_str(pkg.names)
    if k == "Str":
        return vr.fstring()
    if k == "Delegate":
        obj = pkg.qualified_ref(vr.i32())
        fn = vr.fname_str(pkg.names)
        return {"object": obj, "function": fn}
    if k == "Struct":
        return _decode_struct(vr, td.struct_name, pkg, schema, cooked, depth + 1)
    if k == "Array":
        if td.inner is None:
            raise ValueError("array inner unknown")
        cnt = vr.i32()
        if cnt < 0 or cnt > vr.remaining():
            raise ValueError(f"bad array count {cnt}")
        return [_decode_element(vr, td.inner, owner, pkg, schema, cooked, depth + 1, False) for _ in range(cnt)]
    raise ValueError(f"unsupported element kind {k}")


def _decode_struct(vr: BinaryReader, struct_name: str, pkg: ParsedPackage, schema: SchemaBundle,
                   cooked: bool, depth: int) -> Any:
    layout = _find_struct_layout(struct_name, schema, cooked)
    if layout is not None and layout.binary:
        out: dict[str, Any] = {}
        for fname, ftype, dim in layout.fields:
            if dim <= 1:
                out[fname] = _decode_element(vr, ftype, layout.name, pkg, schema, cooked, depth + 1, True)
            else:
                out[fname] = [_decode_element(vr, ftype, layout.name, pkg, schema, cooked, depth + 1, True)
                              for _ in range(dim)]
        return out
    return read_tagged_properties(vr, pkg, struct_name, schema, cooked, depth + 1)


def _decode_tag_value(vr: BinaryReader, kind: str, size: int, bool_val: bool, struct_name: str,
                      prop_name: str, owner: str, pkg: ParsedPackage, schema: SchemaBundle,
                      cooked: bool, depth: int) -> Any:
    try:
        if kind == "Bool":
            return bool_val
        if kind == "Byte":
            return vr.u8() if size == 1 else vr.fname_str(pkg.names)
        if kind == "Int":
            return vr.i32()
        if kind == "Float":
            return _clean_float(vr.f32())
        if kind in ("Object", "Class", "Component", "Interface"):
            return pkg.qualified_ref(vr.i32())
        if kind == "Name":
            return vr.fname_str(pkg.names)
        if kind == "Str":
            return vr.fstring()
        if kind == "Delegate":
            return {"object": pkg.qualified_ref(vr.i32()), "function": vr.fname_str(pkg.names)}
        if kind == "Struct":
            return _decode_struct(vr, struct_name, pkg, schema, cooked, depth + 1)
        if kind == "Array":
            cnt = vr.i32()
            if cnt == 0 and vr.remaining() == 0:
                return []
            if cnt < 0 or cnt > 1_000_000:
                raise ValueError(f"invalid array count {cnt}")
            prop_td = _find_owner_prop(owner, prop_name, schema)
            if prop_td is not None and prop_td.kind == "Array" and prop_td.inner is not None:
                return [_decode_element(vr, prop_td.inner, owner, pkg, schema, cooked, depth + 1, False)
                        for _ in range(cnt)]
            # Fallback: try self-describing tagged struct array
            saved = vr.pos
            try:
                elems = [read_tagged_properties(vr, pkg, "", schema, cooked, depth + 1) for _ in range(cnt)]
                if vr.remaining() == 0:
                    return elems
            except Exception:
                pass
            vr.pos = saved
            rem = vr.remaining()
            preview = bytes(vr.buf[vr.pos:min(vr.end, vr.pos + 24)]).hex()
            vr.skip(rem)
            return {"_count": cnt, "_raw_bytes": rem, "_hex": preview}
    except Exception:
        pass
    rem = vr.remaining()
    preview = bytes(vr.buf[vr.pos:min(vr.end, vr.pos + 24)]).hex()
    vr.skip(rem)
    return f"<raw:{size}B:{preview}>"


# ----------------------------------------------------------------------------------------------------------------------
# Pass 1: Extract Reflection Schema & Types from Script Packages (.u)
# ----------------------------------------------------------------------------------------------------------------------

def build_reflection_schema(script_files: list[Path]) -> tuple[SchemaBundle, list[tuple]]:
    """Parse all .u script packages to build the exact class tree, struct layouts, property types, and `types` rows."""
    schema = SchemaBundle()
    pkgs: dict[str, ParsedPackage] = {}
    for f in sorted(script_files, key=lambda p: p.name.lower()):
        try:
            p = parse_package(f.read_bytes(), f.stem)
            pkgs[p.name.lower()] = p
        except Exception:
            continue

    # Map every exported Class and ScriptStruct across script packages
    class_refs: dict[str, tuple[ParsedPackage, int]] = {}
    struct_refs: dict[str, tuple[ParsedPackage, int]] = {}
    for p in pkgs.values():
        for i, e in enumerate(p.exports):
            idx = i + 1
            if e.class_index == 0:
                low = e.name.lower()
                class_refs.setdefault(low, (p, idx))
                schema.class_packages.setdefault(low, p.name)
                if e.super_index != 0:
                    schema.class_supers.setdefault(low, p.obj_name(e.super_index))
            elif p.obj_class(idx).lower() == "scriptstruct":
                struct_refs.setdefault(e.name.lower(), (p, idx))

    # Determine component classes by walking super chains up to Component
    for cname in list(class_refs):
        cur = cname
        seen: set[str] = set()
        while cur and cur not in seen:
            if cur == "component":
                schema.component_classes.add(cname)
                break
            seen.add(cur)
            sup = schema.class_supers.get(cur, "")
            cur = sup.lower() if sup else ""

    # Parse reflection fields inside each .u package
    prop_cache: dict[tuple[str, int], tuple[str, TypeDesc, int, int]] = {}

    def resolve_export(pkg: ParsedPackage, idx: int) -> tuple[ParsedPackage, int] | None:
        if idx == 0:
            return None
        if idx > 0:
            return (pkg, idx) if idx - 1 < len(pkg.exports) else None
        ii = -idx - 1
        if ii >= len(pkg.imports):
            return None
        imp = pkg.imports[ii]
        path = pkg.import_paths[ii]
        parts = path.split(".")
        target_pkg = pkgs.get(parts[0].lower())
        if target_pkg is None:
            return None
        want = ".".join(parts[1:]).lower()
        for ei, pstr in enumerate(target_pkg.export_paths):
            if pstr.lower() == want and target_pkg.obj_class(ei + 1).lower() == imp.class_name.lower():
                return (target_pkg, ei + 1)
        for ei, pstr in enumerate(target_pkg.export_paths):
            if pstr.lower() == want:
                return (target_pkg, ei + 1)
        return None

    def parse_property_export(pkg: ParsedPackage, idx: int) -> tuple[str, TypeDesc, int, int, int] | None:
        """Returns (prop_name, TypeDesc, array_dim, prop_flags, next_index)."""
        e = pkg.exports[idx - 1]
        cls = pkg.obj_class(idx)
        pkind = REFLECTION_PROPERTY_TYPES.get(cls)
        if pkind is None:
            return None
        r = BinaryReader(pkg.data, e.serial_offset, e.serial_offset + e.serial_size,
                         pkg.summary.file_version, pkg.summary.licensee_version)
        is_cdo_tmpl = False
        cur_o = idx
        while cur_o > 0:
            if (pkg.exports[cur_o - 1].object_flags & RF_CLASS_DEFAULT_OBJECT) != 0:
                is_cdo_tmpl = True
                break
            cur_o = pkg.exports[cur_o - 1].outer
        read_uobject_header(r, e.object_flags, False, False, is_cdo_tmpl)
        # Skip any tagged properties on the UProperty (usually just None)
        read_tagged_properties(r, pkg, cls, schema, cooked=False)
        v = r.file_version
        if v < 756:
            r.i32()  # UField.super
        next_idx = r.i32()
        raw_dim = r.i32()
        dim = raw_dim & 0xFFFF
        pflags = r.u64() if v >= 190 else r.u32()
        r.fname_raw()  # category
        if v >= 401:
            r.i32()  # array_enum
        if (pflags & PROP_NET) != 0:
            r.u16()
        td = TypeDesc(pkind)
        if pkind == "Byte":
            enum_ref = r.i32()
            if enum_ref != 0:
                td.is_enum = True
                td.enum_name = pkg.obj_name(enum_ref)
        elif pkind in ("Object", "Component", "Interface"):
            cref = r.i32()
            td.struct_name = pkg.obj_name(cref) if cref != 0 else ""
        elif pkind == "Struct":
            sref = r.i32()
            td.struct_name = pkg.obj_name(sref) if sref != 0 else ""
        elif pkind == "Array":
            iref = r.i32()
            target = resolve_export(pkg, iref)
            if target is not None:
                inner_res = parse_property_export(target[0], target[1])
                if inner_res is not None:
                    td.inner = inner_res[1]
        elif pkind == "Class":
            cref = r.i32()
            r.i32()  # meta_class
            td.struct_name = pkg.obj_name(cref) if cref != 0 else ""
        elif pkind == "Map":
            r.i32()
            r.i32()
        elif pkind == "FixedArray":
            iref = r.i32()
            td.fixed_count = r.i32()
            target = resolve_export(pkg, iref)
            if target is not None:
                inner_res = parse_property_export(target[0], target[1])
                if inner_res is not None:
                    td.inner = inner_res[1]
        elif pkind == "Delegate":
            r.i32()
            if v >= 185:
                if v < 375:
                    r.fname_raw()
                else:
                    r.i32()
        prop_cache[(pkg.name.lower(), idx)] = (e.name, td, dim, pflags)
        return (e.name, td, dim, pflags, next_idx)

    def read_struct_header(pkg: ParsedPackage, idx: int) -> tuple[BinaryReader, int, int, int]:
        """Returns (reader_after_ustruct, super_idx, next_idx, children_idx)."""
        e = pkg.exports[idx - 1]
        is_cls = e.class_index == 0
        r = BinaryReader(pkg.data, e.serial_offset, e.serial_offset + e.serial_size,
                         pkg.summary.file_version, pkg.summary.licensee_version)
        read_uobject_header(r, e.object_flags, is_cls, False, False)
        if not is_cls:
            read_tagged_properties(r, pkg, pkg.obj_class(idx), schema, cooked=False)
        v = r.file_version
        super_idx = r.i32() if v < 756 else 0
        next_idx = r.i32()
        if v >= 756:
            super_idx = r.i32()
        r.i32()  # script_text
        children_idx = r.i32()
        if v >= 120:
            r.i32()  # cpp_text
        r.i32()  # line
        r.i32()  # text_pos
        script_size = r.i32()
        storage = r.i32() if v >= 639 else script_size
        if storage > 0:
            r.skip(storage)
        return r, super_idx, next_idx, children_idx

    def next_of_field(pkg: ParsedPackage, idx: int) -> int:
        e = pkg.exports[idx - 1]
        cls = pkg.obj_class(idx)
        if cls in REFLECTION_PROPERTY_TYPES:
            res = parse_property_export(pkg, idx)
            return res[4] if res else 0
        if cls == "TextBuffer":
            return 0
        r = BinaryReader(pkg.data, e.serial_offset, e.serial_offset + e.serial_size,
                         pkg.summary.file_version, pkg.summary.licensee_version)
        read_uobject_header(r, e.object_flags, e.class_index == 0, False, False)
        if e.class_index != 0:
            read_tagged_properties(r, pkg, cls, schema, cooked=False)
        if r.file_version < 756:
            r.i32()
        return r.i32()

    # Pass 1a: Build StructLayout for every ScriptStruct (cooked=True)
    struct_meta: dict[tuple[str, int], tuple[int, int, list[tuple[str, TypeDesc, int, int]]]] = {}
    for p in pkgs.values():
        for i, e in enumerate(p.exports):
            idx = i + 1
            if p.obj_class(idx) != "ScriptStruct":
                continue
            try:
                r, sup_idx, _next_idx, child_idx = read_struct_header(p, idx)
                sflags = r.u32() if r.file_version >= 242 else 0
                fields_here: list[tuple[str, TypeDesc, int, int]] = []
                cur_c = child_idx
                seen_c: set[int] = set()
                while cur_c > 0 and cur_c not in seen_c and cur_c <= len(p.exports):
                    seen_c.add(cur_c)
                    ccls = p.obj_class(cur_c)
                    if ccls in REFLECTION_PROPERTY_TYPES:
                        pres = parse_property_export(p, cur_c)
                        if pres is None:
                            break
                        fields_here.append((pres[0], pres[1], pres[2], pres[3]))
                        schema.owner_props[(e.name.lower(), pres[0].lower())] = pres[1]
                        cur_c = pres[4]
                    else:
                        cur_c = next_of_field(p, cur_c)
                struct_meta[(p.name.lower(), idx)] = (sup_idx, sflags, fields_here)
                if sup_idx != 0:
                    schema.class_supers.setdefault(e.name.lower(), p.obj_name(sup_idx))
            except Exception:
                continue

    for sname_low, (spkg, sidx) in struct_refs.items():
        chain: list[tuple[ParsedPackage, int]] = []
        cur: tuple[ParsedPackage, int] | None = (spkg, sidx)
        seen_s: set[tuple[str, int]] = set()
        ok = True
        while cur is not None:
            key = (cur[0].name.lower(), cur[1])
            if key in seen_s or key not in struct_meta:
                ok = False
                break
            seen_s.add(key)
            chain.append(cur)
            sup_i = struct_meta[key][0]
            if sup_i == 0:
                break
            cur = resolve_export(cur[0], sup_i)
            if cur is None:
                ok = False
                break
        if ok and chain:
            top_flags = struct_meta[(spkg.name.lower(), sidx)][1]
            is_bin = (top_flags & (STRUCT_IMMUTABLE | STRUCT_IMMUTABLE_WHEN_COOKED)) != 0
            # UScriptStruct::SerializeBin walks TFieldIterator (derived struct's Children first, then SuperStruct)
            all_fields: list[tuple[str, TypeDesc, int]] = []
            for cp, ci in chain:
                for fn, ftd, fdim, _fflags in struct_meta[(cp.name.lower(), ci)][2]:
                    all_fields.append((fn, ftd, fdim))
            schema.struct_layouts.setdefault(sname_low, StructLayout(spkg.exports[sidx - 1].name, is_bin, all_fields))

    # Pass 1b: Parse Classes, Functions, Enums, Consts and collect `types` table rows
    types_rows: list[tuple] = []

    def td_to_dict(td: TypeDesc) -> dict[str, Any]:
        d: dict[str, Any] = {"type": td.kind}
        if td.struct_name:
            d["ref"] = td.struct_name
        if td.enum_name:
            d["enum"] = td.enum_name
        if td.inner is not None:
            d["inner"] = td_to_dict(td.inner)
        if td.fixed_count:
            d["fixed_count"] = td.fixed_count
        return d

    for p in pkgs.values():
        for i, e in enumerate(p.exports):
            idx = i + 1
            cls = "Class" if e.class_index == 0 else p.obj_class(idx)
            outer_name = p.obj_path(e.outer) if e.outer != 0 else None
            try:
                if cls == "Enum":
                    r = BinaryReader(p.data, e.serial_offset, e.serial_offset + e.serial_size,
                                     p.summary.file_version, p.summary.licensee_version)
                    read_uobject_header(r, e.object_flags, False, False, False)
                    read_tagged_properties(r, p, cls, schema, cooked=False)
                    if r.file_version < 756:
                        r.i32()
                    r.i32()  # next
                    cnt = r.i32()
                    vals = [r.fname_str(p.names) for _ in range(max(0, cnt))]
                    types_rows.append(("enum", p.name, outer_name, e.name, None, 0, json.dumps({"values": vals})))
                elif cls == "Const":
                    r = BinaryReader(p.data, e.serial_offset, e.serial_offset + e.serial_size,
                                     p.summary.file_version, p.summary.licensee_version)
                    read_uobject_header(r, e.object_flags, False, False, False)
                    read_tagged_properties(r, p, cls, schema, cooked=False)
                    if r.file_version < 756:
                        r.i32()
                    r.i32()
                    val = r.fstring()
                    types_rows.append(("const", p.name, outer_name, e.name, None, 0, json.dumps({"value": val})))
                elif cls == "ScriptStruct":
                    key = (p.name.lower(), idx)
                    if key not in struct_meta:
                        continue
                    sup_idx, sflags, flds = struct_meta[key]
                    sup_name = p.obj_name(sup_idx) if sup_idx != 0 else None
                    info = {
                        "binary_when_cooked": bool(sflags & (STRUCT_IMMUTABLE | STRUCT_IMMUTABLE_WHEN_COOKED)),
                        "immutable": bool(sflags & STRUCT_IMMUTABLE),
                        "fields": [
                            {"name": fn, **td_to_dict(ftd), **({"dim": fdim} if fdim > 1 else {}), "flags": ffl}
                            for fn, ftd, fdim, ffl in flds
                        ],
                    }
                    types_rows.append(("struct", p.name, outer_name, e.name, sup_name, sflags, json.dumps(info)))
                elif cls == "Function":
                    r, sup_idx, _next_idx, child_idx = read_struct_header(p, idx)
                    native_tok = r.u16()
                    oper_prec = r.u8()
                    fflags = r.u32()
                    if (fflags & FUNC_NET) != 0:
                        r.u16()
                    friendly = r.fname_str(p.names) if r.file_version >= 160 else e.name
                    params = []
                    cur_c = child_idx
                    seen_c: set[int] = set()
                    while cur_c > 0 and cur_c not in seen_c and cur_c <= len(p.exports):
                        seen_c.add(cur_c)
                        if p.obj_class(cur_c) in REFLECTION_PROPERTY_TYPES:
                            pres = parse_property_export(p, cur_c)
                            if pres is None:
                                break
                            pfn, ptd, pdim, pfl, nxt = pres
                            if (pfl & PROP_PARM) != 0:
                                role = ("return" if (pfl & PROP_RETURN_PARM) else
                                        "out" if (pfl & PROP_OUT_PARM) else
                                        "optional" if (pfl & PROP_OPTIONAL_PARM) else "in")
                                params.append({"name": pfn, "role": role, **td_to_dict(ptd),
                                               **({"dim": pdim} if pdim > 1 else {})})
                            cur_c = nxt
                        else:
                            cur_c = next_of_field(p, cur_c)
                    info = {"native": native_tok, "friendly": friendly, "oper_precedence": oper_prec, "params": params}
                    sup_name = p.obj_name(sup_idx) if sup_idx != 0 else None
                    types_rows.append(("function", p.name, outer_name, e.name, sup_name, fflags, json.dumps(info)))
                elif cls == "Class":
                    r, sup_idx, _next_idx, child_idx = read_struct_header(p, idx)
                    v = r.file_version
                    # UState
                    if v < 691:
                        r.u64()
                        r.u64()
                    else:
                        r.u32()
                    r.u16()  # label_table_offset
                    r.u32()  # state_flags
                    if v >= 160:
                        fmap_n = r.i32()
                        r.skip(max(0, fmap_n) * 12)
                    # UClass
                    cflags = r.u32()
                    if 276 <= v < 547:
                        r.u8()
                    within = p.obj_name(r.i32())
                    config_name = r.fname_str(p.names)
                    schema.class_flags[e.name.lower()] = cflags
                    cprops = []
                    cfuncs = []
                    cur_c = child_idx
                    seen_c = set()
                    while cur_c > 0 and cur_c not in seen_c and cur_c <= len(p.exports):
                        seen_c.add(cur_c)
                        ccls = p.obj_class(cur_c)
                        if ccls in REFLECTION_PROPERTY_TYPES:
                            pres = parse_property_export(p, cur_c)
                            if pres is None:
                                break
                            pfn, ptd, pdim, pfl, nxt = pres
                            schema.owner_props[(e.name.lower(), pfn.lower())] = ptd
                            cprops.append({"name": pfn, **td_to_dict(ptd), **({"dim": pdim} if pdim > 1 else {}),
                                           "flags": pfl})
                            cur_c = nxt
                        else:
                            if ccls == "Function":
                                cfuncs.append(p.exports[cur_c - 1].name)
                            cur_c = next_of_field(p, cur_c)
                    sup_name = p.obj_name(sup_idx) if sup_idx != 0 else (
                        p.obj_name(e.super_index) if e.super_index != 0 else None
                    )
                    info = {"within": within, "config": config_name, "properties": cprops, "functions": cfuncs}
                    types_rows.append(("class", p.name, outer_name, e.name, sup_name, cflags, json.dumps(info)))
            except Exception:
                continue

    return schema, types_rows


# ----------------------------------------------------------------------------------------------------------------------
# Native Asset Header Summaries (zero heavy buffer decoding)
# ----------------------------------------------------------------------------------------------------------------------

TEXTURE2D_CLASSES = {
    "texture2d", "lightmaptexture2d", "shadowmaptexture2d", "terrainweightmaptexture", "textureflipbook"
}


def extract_asset_meta(cls_low: str, nr: BinaryReader, pkg: ParsedPackage, exp_idx: int) -> dict[str, Any] | None:
    v = nr.file_version
    try:
        if cls_low == "skeletalmesh":
            if v < 493 or v >= 592:
                return None
            is_me = (v == 536 and nr.licensee_version == 43)
            if is_me:
                nr.i32()  # Mirror's Edge leading licensee int32
            ox, oy, oz, ex, ey, ez, srad = _S_7F32.unpack_from(nr.buf, nr.pos)
            nr.pos += 28
            mat_n = nr.i32()
            mats = [pkg.qualified_ref(nr.i32()) for _ in range(max(0, mat_n))]
            mx, my, mz = _S_3F32.unpack_from(nr.buf, nr.pos)
            nr.pos += 12
            rp, ry, rr = _S_3I32.unpack_from(nr.buf, nr.pos)
            nr.pos += 12
            bone_n = nr.i32()
            bones = []
            for _ in range(max(0, bone_n)):
                bname = nr.fname_str(pkg.names)
                nr.u32()  # flags
                qx, qy, qz, qw = _S_4F32.unpack_from(nr.buf, nr.pos)
                nr.pos += 16
                bx, by, bz = _S_3F32.unpack_from(nr.buf, nr.pos)
                nr.pos += 12
                _nchild, parent = _S_2I32.unpack_from(nr.buf, nr.pos)
                nr.pos += 8
                if v >= 515:
                    nr.skip(4)  # bone color
                bones.append({
                    "name": bname,
                    "parent": parent,
                    "pos": [round(bx, 4), round(by, 4), round(bz, 4)],
                    "quat": [round(qx, 5), round(qy, 5), round(qz, 5), round(qw, 5)],
                })
            skeletal_depth = nr.i32()
            lod_n = nr.i32()
            lod0_tris = 0
            lod0_verts = 0
            lod0_sections = 0
            if lod_n > 0:
                sec_n = nr.i32()
                lod0_sections = sec_n
                for _ in range(sec_n):
                    nr.skip(8)  # mat_idx(2), chunk_idx(2), first_idx(4)
                    lod0_tris += nr.u16()
                elem_sz, idx_cnt = _S_2I32.unpack_from(nr.buf, nr.pos)
                nr.pos += 8 + elem_sz * idx_cnt
                sh_n = nr.i32()
                nr.skip(sh_n * 2)
                ab_n = nr.i32()
                nr.skip(ab_n * 2)
                ds_n = nr.i32()
                nr.skip(ds_n)
                chunk_n = nr.i32()
                chunk_uv = 3 if is_me else (4 if v >= 709 else 1)
                rigid_sz = 24 + chunk_uv * 8 + 1
                soft_sz = 24 + chunk_uv * 8 + 8
                for _ in range(chunk_n):
                    nr.skip(4)  # first_vertex
                    rn = nr.i32()
                    nr.skip(rn * rigid_sz)
                    sn = nr.i32()
                    nr.skip(sn * soft_sz)
                    bm_n = nr.i32()
                    nr.skip(bm_n * 2 + 12)
                nr.skip(4)  # lod.size
                lod0_verts = nr.i32()
            return {
                "kind": "SkeletalMesh",
                "bounds_origin": [round(ox, 3), round(oy, 3), round(oz, 3)],
                "bounds_extent": [round(ex, 3), round(ey, 3), round(ez, 3)],
                "bounds_radius": round(srad, 3),
                "origin": [round(mx, 3), round(my, 3), round(mz, 3)],
                "rot_origin": [rp, ry, rr],
                "skeletal_depth": skeletal_depth,
                "lods": lod_n,
                "lod0_verts": lod0_verts,
                "lod0_tris": lod0_tris,
                "lod0_sections": lod0_sections,
                "materials": mats,
                "bones": bones,
            }

        if cls_low == "staticmesh":
            if v < 472 or v >= 770:
                return None
            ox, oy, oz, ex, ey, ez, srad = _S_7F32.unpack_from(nr.buf, nr.pos)
            nr.pos += 28
            body_setup = pkg.qualified_ref(nr.i32())
            nsz, ncnt = _S_2I32.unpack_from(nr.buf, nr.pos)
            nr.pos += 8 + nsz * ncnt
            tsz, tcnt = _S_2I32.unpack_from(nr.buf, nr.pos)
            nr.pos += 8 + tsz * tcnt
            internal_ver = nr.i32()
            if internal_ver >= 17 and v < 593:
                tag_n = nr.i32()
                for _ in range(max(0, tag_n)):
                    nr.fstring()
            lod_n = nr.i32()
            sections = []
            verts = 0
            uv_sets = 0
            if lod_n > 0:
                nr.skip_bulk_data()  # raw_triangles
                sec_n = nr.i32()
                for _ in range(sec_n):
                    mat = pkg.qualified_ref(nr.i32())
                    ec = nr.i32() != 0
                    nr.skip(8 if v >= 473 else 4)  # old_enable_collision + shadow
                    _fi, ntri, _minv, _maxv = _S_4I32.unpack_from(nr.buf, nr.pos)
                    nr.pos += 16
                    if v >= 492:
                        nr.skip(4)
                    if v >= 514:
                        fn = nr.i32()
                        nr.skip(max(0, fn) * 8)
                    sections.append({"material": mat, "tris": ntri, "collision": ec})
                _vsz, verts = _S_2I32.unpack_from(nr.buf, nr.pos)
                nr.pos += 8
                psz, pcnt = _S_2I32.unpack_from(nr.buf, nr.pos)
                nr.pos += 8 + psz * pcnt
                uv_sets = nr.i32()
            return {
                "kind": "StaticMesh",
                "bounds_origin": [round(ox, 3), round(oy, 3), round(oz, 3)],
                "bounds_extent": [round(ex, 3), round(ey, 3), round(ez, 3)],
                "bounds_radius": round(srad, 3),
                "body_setup": body_setup,
                "kdop_nodes": ncnt,
                "kdop_tris": tcnt,
                "internal_version": internal_ver,
                "lods": lod_n,
                "lod0_verts": verts,
                "lod0_tris": sum(s["tris"] for s in sections),
                "lod0_uv_sets": uv_sets,
                "sections": sections,
            }

        if cls_low in TEXTURE2D_CLASSES:
            nr.skip_bulk_data()  # source_art
            mip_n = nr.i32()
            mips = []
            inline_bytes = 0
            external_mips = 0
            for _ in range(max(0, mip_n)):
                flags, elem_cnt, disk_sz, _off = nr.skip_bulk_data()
                sx, sy = _S_2I32.unpack_from(nr.buf, nr.pos)
                nr.pos += 8
                has_data = (flags & BULK_UNUSED) == 0 and elem_cnt > 0
                inline = (flags & (BULK_STORE_IN_SEPARATE_FILE | BULK_STORE_ONLY_PAYLOAD)) == 0
                if has_data:
                    if inline:
                        inline_bytes += disk_sz
                    else:
                        external_mips += 1
                    mips.append({"w": sx, "h": sy, "storage": "inline" if inline else "external", "bytes": disk_sz})
            return {
                "kind": "Texture2D",
                "mip_total": mip_n,
                "populated_mips": len(mips),
                "largest_mip": f"{mips[0]['w']}x{mips[0]['h']}" if mips else None,
                "inline_bytes": inline_bytes,
                "external_mips": external_mips,
            }

        if cls_low == "soundnodewave":
            if v < 380:
                return None
            raw_b = nr.skip_bulk_data()
            pc_b = nr.skip_bulk_data()
            xb_b = nr.skip_bulk_data()
            ps_b = nr.skip_bulk_data()
            return {
                "kind": "SoundNodeWave",
                "raw_bytes": raw_b[1] if (raw_b[0] & BULK_UNUSED) == 0 else 0,
                "pc_ogg_bytes": pc_b[1] if (pc_b[0] & BULK_UNUSED) == 0 else 0,
                "xbox_bytes": xb_b[1] if (xb_b[0] & BULK_UNUSED) == 0 else 0,
                "ps3_bytes": ps_b[1] if (ps_b[0] & BULK_UNUSED) == 0 else 0,
            }

        if cls_low == "rb_bodysetup":
            if nr.remaining() >= 4:
                return {"kind": "RB_BodySetup", "precached_phys_data": nr.i32()}
    except Exception:
        return None
    return None


# ----------------------------------------------------------------------------------------------------------------------
# Worker & SQLite Database Builder
# ----------------------------------------------------------------------------------------------------------------------

_WORKER_SCHEMA: SchemaBundle | None = None


def _init_worker(schema: SchemaBundle) -> None:
    global _WORKER_SCHEMA
    _WORKER_SCHEMA = schema


def _dump_one_package(task: tuple[str, str, int, int]) -> dict[str, Any]:
    full_file, rel_path, fsize, mtime_ns = task
    schema = _WORKER_SCHEMA or SchemaBundle()
    p_path = Path(full_file)
    try:
        raw = p_path.read_bytes()
        pkg = parse_package(raw, p_path.stem)
    except Exception as exc:
        return {"ok": False, "rel_path": rel_path, "error": str(exc)}

    s = pkg.summary
    cooked = (s.package_flags & 0x00000008) != 0
    imports_out = [
        (i, im.class_package, im.class_name, im.outer, im.name, pkg.import_paths[i])
        for i, im in enumerate(pkg.imports)
    ]

    exports_out = []
    for i, e in enumerate(pkg.exports):
        idx = i + 1
        cls = pkg.obj_class(idx)
        cls_low = cls.lower()
        is_cls = e.class_index == 0

        # Check CDO template outer chain
        is_cdo_tmpl = False
        cur_o = idx
        steps = 0
        while 0 < cur_o <= len(pkg.exports) and steps <= len(pkg.exports):
            if (pkg.exports[cur_o - 1].object_flags & RF_CLASS_DEFAULT_OBJECT) != 0:
                is_cdo_tmpl = True
                break
            cur_o = pkg.exports[cur_o - 1].outer
            steps += 1

        if cls_low in schema.component_classes:
            is_comp: bool | None = True
        elif is_cls or cls_low in schema.class_packages or cls_low in INTRINSIC_NON_COMPONENT_CLASSES:
            is_comp = False
        elif cls_low.endswith("component") or cls_low.startswith("distribution"):
            is_comp = True
        else:
            is_comp = False

        hdr_bytes = 0
        prop_bytes = 0
        native_bytes = e.serial_size
        prop_json: str | None = None
        asset_json: str | None = None

        if e.serial_size > 0 and e.serial_offset >= 0 and e.serial_offset + e.serial_size <= len(pkg.data):
            try:
                r = BinaryReader(pkg.data, e.serial_offset, e.serial_offset + e.serial_size,
                                 s.file_version, s.licensee_version)
                hdr_bytes = read_uobject_header(r, e.object_flags, is_cls, bool(is_comp), is_cdo_tmpl)
                if not is_cls:
                    p_start = r.pos
                    props = read_tagged_properties(r, pkg, cls, schema, cooked=cooked)
                    prop_bytes = r.pos - p_start
                    if props:
                        prop_json = json.dumps(props, separators=(",", ":"), ensure_ascii=False, sort_keys=True)
                native_bytes = e.serial_size - hdr_bytes - prop_bytes
                if native_bytes > 0 and (
                    cls_low in TEXTURE2D_CLASSES
                    or cls_low in ("skeletalmesh", "staticmesh", "soundnodewave", "rb_bodysetup")
                ):
                    am = extract_asset_meta(cls_low, r, pkg, idx)
                    if am is not None:
                        asset_json = json.dumps(am, separators=(",", ":"), ensure_ascii=False)
            except Exception:
                hdr_bytes = -1
                prop_bytes = -1
                native_bytes = -1

        sup_path = pkg.qualified_ref(e.super_index) if e.super_index != 0 else None
        arch_path = pkg.qualified_ref(e.archetype) if e.archetype != 0 else None

        exports_out.append((
            i,
            e.name,
            pkg.export_paths[i],
            pkg.export_full_paths[i],
            pkg.export_forced[i],
            cls,
            e.outer,
            sup_path,
            arch_path,
            e.object_flags,
            e.export_flags,
            e.serial_offset,
            e.serial_size,
            hdr_bytes,
            prop_bytes,
            native_bytes,
            prop_json,
            asset_json,
        ))

    return {
        "ok": True,
        "pkg": (
            pkg.name,
            rel_path,
            p_path.suffix.lower(),
            fsize,
            mtime_ns,
            len(pkg.data),
            s.file_version,
            s.licensee_version,
            s.engine_version,
            s.cooker_version,
            s.package_flags,
            s.compression_flags,
            s.name_count,
            s.import_count,
            s.export_count,
            s.guid,
        ),
        "imports": imports_out,
        "exports": exports_out,
    }


DDL = """
CREATE TABLE meta (
    key TEXT PRIMARY KEY,
    value TEXT NOT NULL
);

CREATE TABLE packages (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL COLLATE NOCASE,
    rel_path TEXT NOT NULL UNIQUE,
    ext TEXT NOT NULL,
    file_size INTEGER NOT NULL,
    mtime_ns INTEGER NOT NULL,
    uncompressed_size INTEGER NOT NULL,
    file_version INTEGER NOT NULL,
    licensee_version INTEGER NOT NULL,
    engine_version INTEGER NOT NULL,
    cooker_version INTEGER NOT NULL,
    package_flags INTEGER NOT NULL,
    compression_flags INTEGER NOT NULL,
    name_count INTEGER NOT NULL,
    import_count INTEGER NOT NULL,
    export_count INTEGER NOT NULL,
    guid TEXT NOT NULL
);

CREATE TABLE classes (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL UNIQUE COLLATE NOCASE,
    script_package TEXT,
    super_name TEXT COLLATE NOCASE,
    is_component INTEGER NOT NULL DEFAULT 0,
    class_flags INTEGER NOT NULL DEFAULT 0,
    default_prop_id INTEGER
);

CREATE TABLE types (
    id INTEGER PRIMARY KEY,
    kind TEXT NOT NULL,
    package TEXT NOT NULL COLLATE NOCASE,
    outer_name TEXT COLLATE NOCASE,
    name TEXT NOT NULL COLLATE NOCASE,
    super_name TEXT COLLATE NOCASE,
    flags INTEGER NOT NULL DEFAULT 0,
    info_json TEXT NOT NULL
);

CREATE TABLE property_sets (
    id INTEGER PRIMARY KEY,
    json TEXT NOT NULL
);

CREATE TABLE asset_meta (
    id INTEGER PRIMARY KEY,
    json TEXT NOT NULL
);

CREATE TABLE exports (
    id INTEGER PRIMARY KEY,
    package_id INTEGER NOT NULL,
    export_index INTEGER NOT NULL,
    name TEXT NOT NULL COLLATE NOCASE,
    path TEXT NOT NULL COLLATE NOCASE,
    full_path TEXT NOT NULL COLLATE NOCASE,
    is_forced_export INTEGER NOT NULL,
    class_id INTEGER NOT NULL,
    outer_index INTEGER NOT NULL,
    super_path TEXT,
    archetype_path TEXT,
    object_flags INTEGER NOT NULL,
    export_flags INTEGER NOT NULL,
    serial_offset INTEGER NOT NULL,
    serial_size INTEGER NOT NULL,
    header_bytes INTEGER NOT NULL,
    properties_bytes INTEGER NOT NULL,
    native_bytes INTEGER NOT NULL,
    prop_id INTEGER,
    asset_id INTEGER
);

CREATE TABLE imports (
    id INTEGER PRIMARY KEY,
    package_id INTEGER NOT NULL,
    import_index INTEGER NOT NULL,
    class_package TEXT NOT NULL,
    class_name TEXT NOT NULL COLLATE NOCASE,
    outer_index INTEGER NOT NULL,
    name TEXT NOT NULL COLLATE NOCASE,
    path TEXT NOT NULL COLLATE NOCASE
);
"""

INDEX_DDL = """
CREATE INDEX packages_name_idx ON packages(name COLLATE NOCASE);
CREATE INDEX exports_pkg_idx ON exports(package_id, export_index);
CREATE INDEX exports_class_idx ON exports(class_id, is_forced_export);
CREATE INDEX exports_name_idx ON exports(name COLLATE NOCASE);
CREATE INDEX exports_full_path_idx ON exports(full_path COLLATE NOCASE);
CREATE INDEX exports_prop_idx ON exports(prop_id) WHERE prop_id IS NOT NULL;
CREATE INDEX imports_pkg_idx ON imports(package_id, import_index);
CREATE INDEX imports_name_idx ON imports(name COLLATE NOCASE);
CREATE INDEX imports_path_idx ON imports(path COLLATE NOCASE);
CREATE INDEX types_name_idx ON types(name COLLATE NOCASE, kind);
"""


def _translate_host_path(raw: str) -> Path:
    """Convert C:\\... <-> /mnt/c/... automatically when running across Windows / WSL."""
    if os.name != "nt" and len(raw) >= 3 and raw[1] == ":" and raw[2] in ("\\", "/"):
        drive = raw[0].lower()
        rest = raw[3:].replace("\\", "/")
        return Path(f"/mnt/{drive}/{rest}")
    return Path(raw)


def find_cooked_pc(explicit: Path | None = None) -> Path:
    if explicit is not None:
        if (explicit / "TdGame" / "CookedPC").is_dir():
            return explicit / "TdGame" / "CookedPC"
        if explicit.is_dir():
            return explicit
        raise FileNotFoundError(f"CookedPC directory not found: {explicit}")

    for env_key in ("MIRAGE_COOKED_PC", "UNREALLIB_MIRRORSEDGE_DIR", "MIRAGE_GAME_DIR"):
        val = os.environ.get(env_key)
        if val:
            p = _translate_host_path(val)
            if (p / "TdGame" / "CookedPC").is_dir():
                return p / "TdGame" / "CookedPC"
            if p.is_dir():
                return p

    dev_toml = ROOT / "mirage-dev.toml"
    if dev_toml.is_file():
        m = re.search(r"^\s*dir\s*=\s*['\"]([^'\"]+)['\"]", dev_toml.read_text(encoding="utf-8", errors="replace"), re.M)
        if m:
            p = _translate_host_path(m.group(1)) / "TdGame" / "CookedPC"
            if p.is_dir():
                return p

    candidates = [
        Path(r"C:\Program Files (x86)\Steam\steamapps\common\mirrors edge\TdGame\CookedPC"),
        Path(r"C:\GOG Games\Mirror's Edge\TdGame\CookedPC"),
        Path("/mnt/c/Program Files (x86)/Steam/steamapps/common/mirrors edge/TdGame/CookedPC"),
        Path("/mnt/c/GOG Games/Mirror's Edge/TdGame/CookedPC"),
    ]
    for c in candidates:
        if c.is_dir():
            return c
    raise FileNotFoundError("Could not locate Mirror's Edge TdGame/CookedPC (pass --cooked <DIR>)")


def dump_packages(
    cooked_dir: Path,
    db_path: Path = DEFAULT_DB,
    jobs: int | None = None,
    package_filter: str | None = None,
    quiet: bool = False,
) -> dict[str, Any]:
    t0 = time.perf_counter()
    all_files: list[tuple[str, str, int, int]] = []
    script_files: list[Path] = []
    for root, _, filenames in os.walk(cooked_dir):
        for fname in filenames:
            ext = os.path.splitext(fname)[1].lower()
            if ext not in PACKAGE_EXTS:
                continue
            fpath = Path(root) / fname
            if ext == ".u":
                script_files.append(fpath)
            rel = fpath.relative_to(cooked_dir).as_posix()
            if package_filter and not (
                fnmatch.fnmatch(fpath.stem.lower(), package_filter.lower())
                or fnmatch.fnmatch(rel.lower(), package_filter.lower())
            ):
                continue
            st = fpath.stat()
            # Unchecked_i64 fit in SQLite signed 64-bit int
            all_files.append((str(fpath), rel, st.st_size, st.st_mtime_ns & 0x7FFFFFFFFFFFFFFF))

    all_files.sort(key=lambda item: item[1].lower())
    if not all_files:
        raise RuntimeError(f"no UE3 packages matched in {cooked_dir}")

    if not quiet:
        lzo_mode = "native liblzo2" if _NATIVE_LZO is not None else "pure-Python LZO1X"
        print(f"pkg_dump: reading reflection schema from {len(script_files)} script package(s) ({lzo_mode})...",
              file=sys.stderr)
    schema, types_rows = build_reflection_schema(script_files)

    db_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = db_path.with_name(f"{db_path.name}.{os.getpid()}.tmp")
    tmp_path.unlink(missing_ok=True)

    workers = max(1, jobs or min(os.cpu_count() or 4, 16))
    if len(all_files) < 8:
        workers = 1

    class_ids: dict[str, int] = {}
    class_rows: list[list[Any]] = []

    def get_class_id(cname: str) -> int:
        low = cname.lower()
        cid = class_ids.get(low)
        if cid is not None:
            return cid
        cid = len(class_rows) + 1
        class_ids[low] = cid
        class_rows.append([
            cid,
            cname,
            schema.class_packages.get(low),
            schema.class_supers.get(low),
            1 if low in schema.component_classes else 0,
            schema.class_flags.get(low, 0),
            None,
        ])
        return cid

    for cname_low, spkg in schema.class_packages.items():
        # Preserve original casing from types_rows if available
        get_class_id(cname_low)
    for kind, _pkg, _outer, tname, _sup, _fl, _info in types_rows:
        if kind == "class":
            cid = get_class_id(tname)
            class_rows[cid - 1][1] = tname

    prop_ids: dict[bytes, int] = {}
    prop_batch: list[tuple[int, str]] = []
    asset_ids: dict[bytes, int] = {}
    asset_batch: list[tuple[int, str]] = []

    def intern_prop(j: str | None) -> int | None:
        if j is None:
            return None
        digest = hashlib.blake2b(j.encode("utf-8"), digest_size=16).digest()
        pid = prop_ids.get(digest)
        if pid is None:
            pid = len(prop_ids) + 1
            prop_ids[digest] = pid
            prop_batch.append((pid, j))
        return pid

    def intern_asset(j: str | None) -> int | None:
        if j is None:
            return None
        digest = hashlib.blake2b(j.encode("utf-8"), digest_size=16).digest()
        aid = asset_ids.get(digest)
        if aid is None:
            aid = len(asset_ids) + 1
            asset_ids[digest] = aid
            asset_batch.append((aid, j))
        return aid

    def u64_to_i64(v: int) -> int:
        return v - (1 << 64) if v >= (1 << 63) else v

    pkg_count = 0
    exp_count = 0
    imp_count = 0
    failed: list[tuple[str, str]] = []

    err_console = Console(stderr=True, highlight=False)
    total_pkgs = len(all_files)

    try:
        con = sqlite3.connect(tmp_path)
        con.executescript(
            "PRAGMA page_size = 8192;"
            "PRAGMA journal_mode = OFF;"
            "PRAGMA synchronous = OFF;"
            "PRAGMA temp_store = MEMORY;"
            "PRAGMA cache_size = -262144;"
            + DDL
        )

        def consume(res: dict[str, Any]) -> None:
            nonlocal pkg_count, exp_count, imp_count
            if not res["ok"]:
                failed.append((res["rel_path"], res["error"]))
                return
            pkg_count += 1
            pkg_id = pkg_count
            p_tuple = res["pkg"]
            con.execute(
                "INSERT INTO packages VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                (pkg_id, *p_tuple),
            )
            imps = res["imports"]
            if imps:
                con.executemany(
                    "INSERT INTO imports(package_id, import_index, class_package, class_name, outer_index, name, path)"
                    " VALUES (?,?,?,?,?,?,?)",
                    ((pkg_id, *im) for im in imps),
                )
                imp_count += len(imps)

            exps = res["exports"]
            exp_rows = []
            pkg_is_script = p_tuple[2] == ".u"
            for (
                eidx, ename, epath, efull, eforced, ecls, eouter, esup, earch,
                eoflags, eeflags, esoff, essize, ehdr, epropb, enatb, pjson, ajson
            ) in exps:
                cid = get_class_id(ecls)
                if class_rows[cid - 1][1].islower() and not ecls.islower():
                    class_rows[cid - 1][1] = ecls
                pid = intern_prop(pjson)
                aid = intern_asset(ajson)
                if pkg_is_script and (eoflags & RF_CLASS_DEFAULT_OBJECT) != 0 and pid is not None and not eforced:
                    if class_rows[cid - 1][6] is None:
                        class_rows[cid - 1][6] = pid
                exp_rows.append((
                    pkg_id, eidx, ename, epath, efull, eforced, cid, eouter, esup, earch,
                    u64_to_i64(eoflags), eeflags, esoff, essize, ehdr, epropb, enatb, pid, aid,
                ))
            if prop_batch:
                con.executemany("INSERT INTO property_sets VALUES (?,?)", prop_batch)
                prop_batch.clear()
            if asset_batch:
                con.executemany("INSERT INTO asset_meta VALUES (?,?)", asset_batch)
                asset_batch.clear()
            if exp_rows:
                con.executemany(
                    "INSERT INTO exports(package_id, export_index, name, path, full_path, is_forced_export, class_id,"
                    " outer_index, super_path, archetype_path, object_flags, export_flags, serial_offset, serial_size,"
                    " header_bytes, properties_bytes, native_bytes, prop_id, asset_id)"
                    " VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                    exp_rows,
                )
                exp_count += len(exp_rows)

        progress = Progress(
            SpinnerColumn(),
            TextColumn("[bold cyan]{task.description}"),
            BarColumn(),
            MofNCompleteColumn(),
            TextColumn("{task.fields[detail]}"),
            TimeElapsedColumn(),
            console=err_console,
            disable=quiet,
        )
        with progress:
            tid = progress.add_task("Dumping packages", total=total_pkgs, detail="")
            if workers == 1:
                _init_worker(schema)
                for task in all_files:
                    consume(_dump_one_package(task))
                    progress.update(tid, advance=1, detail=f"{exp_count:,} exports")
            else:
                ctx = mp.get_context("fork" if "fork" in mp.get_all_start_methods() else "spawn")
                with ctx.Pool(processes=workers, initializer=_init_worker, initargs=(schema,)) as pool:
                    for res in pool.imap_unordered(_dump_one_package, all_files, chunksize=8):
                        consume(res)
                        progress.update(
                            tid,
                            advance=1,
                            detail=f"{exp_count:,} exports, {len(prop_ids):,} prop sets",
                        )

        con.executemany("INSERT INTO classes VALUES (?,?,?,?,?,?,?)", class_rows)
        if types_rows:
            con.executemany(
                "INSERT INTO types(kind, package, outer_name, name, super_name, flags, info_json)"
                " VALUES (?,?,?,?,?,?,?)",
                types_rows,
            )

        if not quiet:
            err_console.print("[dim]Building SQLite indexes...[/]")
        con.executescript(INDEX_DDL)

        elapsed = round(time.perf_counter() - t0, 2)
        meta_rows = [
            ("schema_version", SCHEMA_VERSION),
            ("cooked_dir", str(cooked_dir)),
            ("created_utc", datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")),
            ("package_count", str(pkg_count)),
            ("export_count", str(exp_count)),
            ("import_count", str(imp_count)),
            ("class_count", str(len(class_rows))),
            ("type_count", str(len(types_rows))),
            ("property_set_count", str(len(prop_ids))),
            ("asset_meta_count", str(len(asset_ids))),
            ("unreadable_packages", str(len(failed))),
            ("build_seconds", str(elapsed)),
        ]
        con.executemany("INSERT INTO meta VALUES (?,?)", meta_rows)
        con.commit()
        con.execute("PRAGMA journal_mode = DELETE;")
        con.close()
        tmp_path.replace(db_path)
    finally:
        tmp_path.unlink(missing_ok=True)

    summary_out = {
        "db": str(db_path),
        "db_mb": round(db_path.stat().st_size / 1e6, 1),
        "packages": pkg_count,
        "exports": exp_count,
        "imports": imp_count,
        "classes": len(class_rows),
        "types": len(types_rows),
        "property_sets": len(prop_ids),
        "asset_meta": len(asset_ids),
        "failed": failed,
        "seconds": elapsed,
    }
    return summary_out


@click.command("pkg-dump", context_settings={"help_option_names": ["-h", "--help"]})
@click.option("--cooked", type=click.Path(file_okay=False, path_type=Path),
              help="Mirror's Edge TdGame/CookedPC directory (auto-detected if omitted).")
@click.option("--db", type=click.Path(dir_okay=False, path_type=Path), default=DEFAULT_DB, show_default=True,
              help="Output SQLite database path.")
@click.option("-j", "--jobs", type=int, default=None, help="Worker processes (default: up to 16).")
@click.option("--package", "package_filter", help="Only dump packages matching glob (e.g. VH_*).")
@click.option("--rebuild", is_flag=True, help="Rebuild database even if it already exists.")
@click.option("--json", "as_json", is_flag=True, help="Print summary as JSON.")
@click.option("-q", "--quiet", is_flag=True, help="Suppress progress output on stderr.")
def cli(cooked: Path | None, db: Path, jobs: int | None, package_filter: str | None,
        rebuild: bool, as_json: bool, quiet: bool) -> None:
    """Dump all Mirror's Edge UE3 packages (TdGame/CookedPC) into a SQLite database for offline agent lookup."""
    out_console = Console(highlight=False)
    err_console = Console(stderr=True, highlight=False)

    if db.is_file() and not rebuild and not package_filter:
        con = sqlite3.connect(f"{db.resolve().as_uri()}?mode=ro", uri=True)
        meta = dict(con.execute("SELECT key, value FROM meta").fetchall())
        con.close()
        if meta.get("schema_version") == SCHEMA_VERSION:
            if as_json:
                click.echo(json.dumps({"reused": True, **meta}, indent=2))
            else:
                out_console.print(
                    f"[green]{db}[/] is up to date ({int(meta.get('package_count', 0)):,} packages, "
                    f"{int(meta.get('export_count', 0)):,} exports, {db.stat().st_size / 1e6:.1f} MB; "
                    f"[dim]--rebuild[/] to regenerate)."
                )
            return

    try:
        cooked_dir = find_cooked_pc(cooked)
        res = dump_packages(cooked_dir, db, jobs=jobs, package_filter=package_filter, quiet=quiet or as_json)
    except Exception as exc:
        raise click.ClickException(str(exc)) from exc

    if as_json:
        click.echo(json.dumps(res, indent=2))
        return

    out_console.print(
        Panel.fit(
            f"[bold]{res['db']}[/] ({res['db_mb']} MB in {res['seconds']}s)\n"
            f"Packages: [cyan]{res['packages']:,}[/]  Exports: [cyan]{res['exports']:,}[/]  "
            f"Imports: [cyan]{res['imports']:,}[/]\n"
            f"Classes: [cyan]{res['classes']:,}[/]  Reflected types: [cyan]{res['types']:,}[/]  "
            f"Unique property sets: [cyan]{res['property_sets']:,}[/]  Asset headers: [cyan]{res['asset_meta']:,}[/]\n"
            f"Unreadable packages: [yellow]{len(res['failed'])}[/]",
            title="Package Database Built",
            border_style="green",
        )
    )
    for rel, err in res["failed"][:10]:
        err_console.print(f"[red]failed[/] {rel}: {err}")


def main(argv: list[str] | None = None) -> int:
    try:
        cli.main(args=argv, prog_name="pkg_dump.py", standalone_mode=False)
        return 0
    except click.ClickException as exc:
        exc.show()
        return exc.exit_code
    except click.Abort:
        return 1


if __name__ == "__main__":
    sys.exit(main())
