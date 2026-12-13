from __future__ import annotations

import io
import json
import struct
import sys
import tempfile
import unittest
import zlib
from contextlib import redirect_stdout
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

import pkg_dump  # noqa: E402
import pkg_query  # noqa: E402


def _fstring(s: str) -> bytes:
    if not s:
        return struct.pack("<i", 0)
    raw = s.encode("cp1252") + b"\x00"
    return struct.pack("<i", len(raw)) + raw


def _fname(idx: int, num: int = 0) -> bytes:
    return struct.pack("<ii", idx, num)


def _build_synthetic_upk(compressed_zlib: bool = False) -> bytes:
    """Build a valid UE3 v536/licensee 43 package with imports, exports, properties, binary Matrix, and native bytes."""
    names = [
        "None",              # 0
        "Core",              # 1
        "Engine",            # 2
        "Class",             # 3
        "Package",           # 4
        "RB_BodySetup",      # 5
        "SkeletalMesh",      # 6
        "IntProperty",       # 7
        "FloatProperty",     # 8
        "BoolProperty",      # 9
        "StrProperty",       # 10
        "ObjectProperty",    # 11
        "StructProperty",    # 12
        "Vector",            # 13
        "Matrix",            # 14
        "BoneName",          # 15
        "NameProperty",      # 16
        "root",              # 17
        "MassScale",         # 18
        "bFixed",            # 19
        "TagLabel",          # 20
        "TM",                # 21
        "COMNudge",          # 22
        "RefMesh",           # 23
        "SK_TestCar",        # 24
        "BodySetup_0",       # 25
        "SharedPkg",         # 26
        "CopiedBody",        # 27
    ]
    nmap = {n: i for i, n in enumerate(names)}

    name_buf = b"".join(_fstring(n) + struct.pack("<Q", 0x0007001000000000) for n in names)

    # Imports:
    # -1: Package Core
    # -2: Package Engine
    # -3: Class Engine.RB_BodySetup
    # -4: Class Core.Package
    # -5: SkeletalMesh SharedPkg.SK_TestCar (outer = -6)
    # -6: Package Core.SharedPkg
    imports = [
        (nmap["Core"], nmap["Package"], 0, nmap["Core"]),
        (nmap["Core"], nmap["Package"], 0, nmap["Engine"]),
        (nmap["Core"], nmap["Class"], -2, nmap["RB_BodySetup"]),
        (nmap["Core"], nmap["Class"], -1, nmap["Package"]),
        (nmap["Engine"], nmap["SkeletalMesh"], -6, nmap["SK_TestCar"]),
        (nmap["Core"], nmap["Package"], 0, nmap["SharedPkg"]),
    ]
    imp_buf = b"".join(_fname(cp) + _fname(cn) + struct.pack("<i", outer) + _fname(on) for cp, cn, outer, on in imports)

    def prop_tag(name: str, ptype: str, val_bytes: bytes, struct_name: str | None = None, bool_val: bool | None = None) -> bytes:
        hdr = _fname(nmap[name]) + _fname(nmap[ptype]) + struct.pack("<ii", len(val_bytes), 0)
        if ptype == "StructProperty":
            hdr += _fname(nmap[struct_name or "Vector"])
        elif ptype == "BoolProperty":
            hdr += struct.pack("<i", 1 if bool_val else 0)
        return hdr + val_bytes

    # Identity 4x4 Matrix in UScriptStruct::SerializeBin order (TFieldIterator serializes Plane.W before Vector.X,Y,Z)
    ident_matrix = struct.pack(
        "<16f",
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0,
        1.0, 0.0, 0.0, 0.0,
    )
    body_props = (
        prop_tag("BoneName", "NameProperty", _fname(nmap["root"]))
        + prop_tag("MassScale", "FloatProperty", struct.pack("<f", 2.5))
        + prop_tag("bFixed", "BoolProperty", b"", bool_val=True)
        + prop_tag("TagLabel", "StrProperty", _fstring("Chassis"))
        + prop_tag("COMNudge", "StructProperty", struct.pack("<3f", 1.0, 2.0, 3.0), struct_name="Vector")
        + prop_tag("TM", "StructProperty", ident_matrix, struct_name="Matrix")
        + prop_tag("RefMesh", "ObjectProperty", struct.pack("<i", -5))
        + _fname(nmap["None"])
    )
    # Export 1 (#1): canonical RB_BodySetup (net_index=-1 + props + PreCachedPhysData count=0 native i32)
    exp0_data = struct.pack("<i", -1) + body_props + struct.pack("<i", 0)
    # Export 2 (#2): top-level ForcedExport Package "SharedPkg"
    exp1_data = struct.pack("<i", -1) + _fname(nmap["None"])
    # Export 3 (#3): ForcedExport child RB_BodySetup inside SharedPkg (outer = 2)
    exp2_data = struct.pack("<i", -1) + _fname(nmap["None"]) + struct.pack("<i", 2)

    # Compute offsets after summary + tables
    # Summary layout (uncompressed):
    # tag(4) + ver(4) + hdr_size(4) + folder("None"=9) + pkg_flags(4) + 6*4(24) + depends(4) + guid(16) +
    # gen_cnt(4) + gen0(12) + engine_ver(4) + cooker_ver(4) + comp_flags(4) + chunk_cnt(4) + pkg_src(4) + add_cook(4)
    # = 109 bytes
    summary_placeholder_len = 109

    def make_export_entry(cidx: int, outer: int, oname: int, ssize: int, soff: int, eflags: int = 0) -> bytes:
        return (
            struct.pack("<iii", cidx, 0, outer)
            + _fname(oname)
            + struct.pack("<iQiiiI", 0, 0x0007000000000000, ssize, soff, 0, eflags)
            + struct.pack("<i", 0)      # generation_net_object_count
            + (b"\x00" * 16)            # package_guid
            + struct.pack("<I", 0)      # package_flags
        )

    dummy_exp_len = len(make_export_entry(-3, 0, nmap["BodySetup_0"], 0, 0)) * 3
    depends_buf = struct.pack("<iii", 0, 0, 0)

    name_off = summary_placeholder_len
    imp_off = name_off + len(name_buf)
    exp_off = imp_off + len(imp_buf)
    dep_off = exp_off + dummy_exp_len
    hdr_end = dep_off + len(depends_buf)

    off0 = hdr_end
    off1 = off0 + len(exp0_data)
    off2 = off1 + len(exp1_data)

    exp_buf = (
        make_export_entry(-3, 0, nmap["BodySetup_0"], len(exp0_data), off0, 0)
        + make_export_entry(-4, 0, nmap["SharedPkg"], len(exp1_data), off1, pkg_dump.EF_FORCED_EXPORT)
        + make_export_entry(-3, 2, nmap["CopiedBody"], len(exp2_data), off2, 0)
    )
    assert len(exp_buf) == dummy_exp_len

    body = name_buf + imp_buf + exp_buf + depends_buf + exp0_data + exp1_data + exp2_data

    def make_summary(hdr_sz: int, n_off: int, e_off: int, i_off: int, d_off: int,
                     comp_flags: int, chunks: list[tuple[int, int, int, int]]) -> bytes:
        ver_packed = 536 | (43 << 16)
        out = (
            struct.pack("<IIi", pkg_dump.PKG_TAG, ver_packed, hdr_sz)
            + _fstring("None")
            + struct.pack("<Iiiiiiii", 0x00000008, len(names), n_off, 3, e_off, len(imports), i_off, d_off)
            + (b"\x00" * 16)
            + struct.pack("<iiiiiiI", 1, 3, len(names), 0, 3716, 60, comp_flags)
            + struct.pack("<i", len(chunks))
        )
        for uo, us, co, cs in chunks:
            out += struct.pack("<iiii", uo, us, co, cs)
        out += struct.pack("<Ii", 0, 0)
        return out

    if not compressed_zlib:
        summary = make_summary(hdr_end, name_off, exp_off, imp_off, dep_off, 0, [])
        assert len(summary) == summary_placeholder_len
        return summary + body

    # Compressed package: summary has 1 compressed chunk (+16 bytes -> shift uncompressed offsets by +16)
    shift = 16
    exp_buf_c = (
        make_export_entry(-3, 0, nmap["BodySetup_0"], len(exp0_data), off0 + shift, 0)
        + make_export_entry(-4, 0, nmap["SharedPkg"], len(exp1_data), off1 + shift, pkg_dump.EF_FORCED_EXPORT)
        + make_export_entry(-3, 2, nmap["CopiedBody"], len(exp2_data), off2 + shift, 0)
    )
    uncomp_payload = name_buf + imp_buf + exp_buf_c + depends_buf + exp0_data + exp1_data + exp2_data
    zblock = zlib.compress(uncomp_payload)
    chunk_hdr = struct.pack("<Iiiiii", pkg_dump.PKG_TAG, 0x20000, len(zblock), len(uncomp_payload),
                            len(zblock), len(uncomp_payload))
    comp_chunk = chunk_hdr + zblock
    uncomp_off = summary_placeholder_len + shift
    summary_c = make_summary(
        hdr_end + shift, name_off + shift, exp_off + shift, imp_off + shift, dep_off + shift,
        0x01, [(uncomp_off, len(uncomp_payload), uncomp_off, len(comp_chunk))]
    )
    assert len(summary_c) == uncomp_off
    return summary_c + comp_chunk


class PkgToolsTests(unittest.TestCase):
    def test_pure_python_lzo1x_decoder(self):
        # Literal run of 5 bytes ("HELLO") + M3 match repeating "HELLO" (distance=5, len=5 -> t=32|(5-2)=35) + EOS
        # First byte > 17: 17 + 5 = 22, followed by b"HELLO", then M3 (35, (4 << 2)=16, 0), then EOS (0x11, 0x00, 0x00)
        stream = bytes([22, *b"HELLO", 35, 16, 0, 0x11, 0x00, 0x00])
        self.assertEqual(pkg_dump.lzo1x_decompress_py(stream, 10), b"HELLOHELLO")

    def test_dump_and_query_roundtrip(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cooked = root / "CookedPC"
            (cooked / "Vehicles").mkdir(parents=True)
            (cooked / "Vehicles" / "TestVehicles.upk").write_bytes(_build_synthetic_upk(compressed_zlib=False))
            (cooked / "CompressedMap.me1").write_bytes(_build_synthetic_upk(compressed_zlib=True))

            db_path = root / "packages.sqlite"
            res = pkg_dump.dump_packages(cooked, db_path, jobs=1, quiet=True)
            self.assertEqual(res["packages"], 2)
            self.assertEqual(res["exports"], 6)
            self.assertEqual(res["imports"], 12)
            self.assertEqual(res["failed"], [])

            def run_query(*qargs: str) -> any:
                buf = io.StringIO()
                with redirect_stdout(buf):
                    rc = pkg_query.main(["--db", str(db_path), "--json", *qargs])
                self.assertEqual(rc, 0)
                return json.loads(buf.getvalue())

            status = run_query("status")
            self.assertEqual(int(status["package_count"]), 2)
            self.assertEqual(status["canonical_exports"], 4)

            # Canonical find excludes EF_ForcedExport child CopiedBody
            canon = run_query("find", "Body", "--canonical")
            self.assertEqual([r["path"] for r in canon], ["BodySetup_0", "BodySetup_0"])

            # Forced export keeps original package prefix ("SharedPkg.CopiedBody")
            forced = run_query("find", "CopiedBody")
            self.assertEqual(forced[0]["full_path"], "SharedPkg.CopiedBody")
            self.assertEqual(forced[0]["is_forced_export"], 1)

            # Inspect object properties, binary Matrix layout, and native RB_BodySetup metadata
            objs = run_query("object", "TestVehicles.BodySetup_0")
            self.assertEqual(len(objs), 1)
            obj = objs[0]
            self.assertEqual(obj["native_bytes"], 4)
            self.assertEqual(obj["asset"], {"kind": "RB_BodySetup", "precached_phys_data": 0})
            props = obj["properties"]
            self.assertEqual(props["BoneName"], "root")
            self.assertEqual(props["MassScale"], 2.5)
            self.assertIs(props["bFixed"], True)
            self.assertEqual(props["TagLabel"], "Chassis")
            self.assertEqual(props["COMNudge"], {"X": 1.0, "Y": 2.0, "Z": 3.0})
            self.assertEqual(props["RefMesh"], "SkeletalMesh'SharedPkg.SK_TestCar'")
            # Verify FMatrix Plane X,Y,Z,W order is exact identity
            self.assertEqual(
                props["TM"],
                {
                    "XPlane": {"X": 1.0, "Y": 0.0, "Z": 0.0, "W": 0.0},
                    "YPlane": {"X": 0.0, "Y": 1.0, "Z": 0.0, "W": 0.0},
                    "ZPlane": {"X": 0.0, "Y": 0.0, "Z": 1.0, "W": 0.0},
                    "WPlane": {"X": 0.0, "Y": 0.0, "Z": 0.0, "W": 1.0},
                },
            )

            # Property search & reverse references
            hits = run_query("props", "BoneName", "--value", "root", "--canonical")
            self.assertEqual(len(hits), 2)

            refs = run_query("refs", "SK_TestCar", "--canonical")
            self.assertTrue(any(r["via"] == "property" for r in refs))
            self.assertTrue(any(r["via"] == "import" for r in refs))

            gaps = run_query("gaps")
            self.assertEqual(gaps[0]["class"], "RB_BodySetup")
            self.assertEqual(gaps[0]["native_bytes"], 16)


if __name__ == "__main__":
    unittest.main()
