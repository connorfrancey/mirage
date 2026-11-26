"""Builds this mod's content/ from Mirror's Edge beta packages: Faith's first-person arms, her voice and body sounds,
and her first-person unarmed animations. The packages are EA's and aren't in this repository; content/ is made on
your machine from your copies of them (and the installed game, to find what the beta changed) and is ignored by git.

    uv run python mods/beta-faith/make_content.py [--beta <folder>] [--extractor <UnrealPackageExtractor.exe>]

<folder> (default: Desktop/beta_faith) holds the beta packages as the game lays them out:
    Animations/AS_C1P_Unarmed.upk         every first-person unarmed sequence, as content/animations/<Name>.json clips:
                                          each stands in for the game's sequence of its name (runtime/anim/anim.h); the
                                          beta-only ones (cough, MeleePunchFinish1..4, ...) are new sequences
    Audio/A_Character_Female_01.upk       each wave the beta has that the game has too but differently, as
    Audio/A_Character_Oral.upk            content/sounds/<Package.Group.Name>.ogg (beta-only waves have no cue: skipped)
    Characters/CH_TKY_Crim_Fixer_1P.upk   SK_UpperBody, the beta arms (skin and the "Asia Fixer" sleeves), as
                                          content/meshes/CH_TKY_Crim_Fixer_1P.SK_UpperBody.glb with its textures, then
                                          converted (`mirage model --convert`)

UnrealPackageExtractor is UnrealLib's (docs/models.md); it is looked for on PATH when --extractor isn't given."""

import argparse
import hashlib
import json
import math
import shutil
import struct
import subprocess
import sys
import tempfile
from io import BytesIO
from pathlib import Path

from PIL import Image

from mirage_tools import gametest

HERE = Path(__file__).resolve().parent
CONTENT = HERE / "content"
ROOT = HERE.parents[1]
SCALE = 50.0  # Game units a glTF meter (`mirage model`'s default)
MESH = "CH_TKY_Crim_Fixer_1P.SK_UpperBody"
SOUND_PACKAGES = ("A_Character_Female_01", "A_Character_Oral")


# ---- ActorX files (UnrealLib's PSK and PSA) --------------------------------------------------------------------------
def chunks(path):
    """{chunk id: (record size, count, bytes)}"""
    data, at, out = path.read_bytes(), 0, {}
    while at + 32 <= len(data):
        cid = data[at:at + 20].split(b"\0")[0].decode()
        size, count = struct.unpack_from("<ii", data, at + 24)
        at += 32
        out[cid] = (size, count, data[at:at + size * count])
        at += size * count
    return out


def text(record, length=64):
    return record[:length].split(b"\0")[0].decode("latin-1").strip()


def records(chunk):
    size, count, data = chunk
    return [data[i * size:(i + 1) * size] for i in range(count)]


# ---- Extraction ------------------------------------------------------------------------------------------------------
def extract(extractor, package, out, kinds, cooked):
    subprocess.run([str(extractor), str(package), "-o", str(out), "-s", str(cooked), "-q", "-t", *kinds], check=True)
    return out / package.stem


# ---- Sounds ----------------------------------------------------------------------------------------------------------
def sounds(extractor, beta, cooked, work):
    out = CONTENT / "sounds"
    made = skipped = 0
    for name in SOUND_PACKAGES:
        new = extract(extractor, beta / "Audio" / f"{name}.upk", work / "beta", ["sounds"], cooked)
        old = extract(extractor, cooked / "Audio" / f"{name}.upk", work / "game", ["sounds"], cooked)
        for f in sorted(p for p in new.rglob("*") if p.is_file()):
            rel = f.relative_to(new).with_suffix("")
            game = list((old / rel).parent.glob(rel.name + ".*")) if (old / rel).parent.is_dir() else []
            if not game:
                skipped += 1  # No such wave in the game: no cue plays it
                continue
            if hashlib.sha1(f.read_bytes()).digest() == hashlib.sha1(game[0].read_bytes()).digest():
                continue
            target = out / (".".join((name, *rel.parts)) + ".ogg")
            target.parent.mkdir(parents=True, exist_ok=True)
            if f.suffix.lower() == ".ogg":
                shutil.copyfile(f, target)
            else:
                subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-i", str(f), "-c:a", "libvorbis", str(target)],
                               check=True)
            made += 1
    print(f"sounds: {made} replaced, {skipped} beta-only skipped")


# ---- Animations ------------------------------------------------------------------------------------------------------
def rounded(values):
    return [round(v, 6) for v in values]


def animations(extractor, beta, cooked, work):
    psa = extract(extractor, beta / "Animations" / "AS_C1P_Unarmed.upk", work / "beta", ["animations"], cooked)
    c = chunks(psa / "AS_C1P_Unarmed.psa")
    bones = [text(r) for r in records(c["BONENAMES"])]
    keys = c["ANIMKEYS"][2]
    out = CONTENT / "animations"
    out.mkdir(parents=True, exist_ok=True)
    count = 0
    for info in records(c["ANIMINFO"]):
        name = text(info)
        rate = struct.unpack_from("<f", info, 152)[0]
        first, frames = struct.unpack_from("<ii", info, 160)
        tracks = {}
        for b, bone in enumerate(bones):
            pos, rot = [], []
            for f in range(frames):
                px, py, pz, qx, qy, qz, qw = struct.unpack_from("<7f", keys, ((first + f) * len(bones) + b) * 32)
                # UnrealLib's PSA is the track mirrored for Blender: position (x, -y, z), rotation (x, -y, z, -w).
                # The track keeps a non-root bone's rotation as the conjugate of its bone-space one, which a clip holds
                # (runtime/anim/anim_clip.cpp, Install); the root's as it is.
                pos.append(rounded((px, -py, pz)))
                rot.append(rounded((qx, -qy, qz, qw) if b else (-qx, qy, -qz, qw)))
            tracks[bone] = {"pos": pos[:1] if all(p == pos[0] for p in pos) else pos,
                            "rot": rot[:1] if all(q == rot[0] for q in rot) else rot}
        # UnrealLib writes the rate as frames / length (the sequence's RateScale folded in: 1 in the game's sets)
        clip = {"name": name, "length": round(frames / rate, 6) if rate > 0 else 1.0, "rate": 1.0, "frames": frames,
                "meshes": {"Mesh1p": tracks}}
        (out / f"{name}.json").write_text(json.dumps(clip, separators=(",", ":")), encoding="utf-8")
        count += 1
    print(f"animations: {count} clips")


# ---- The arms --------------------------------------------------------------------------------------------------------
def png(image):
    buffer = BytesIO()
    image.save(buffer, "PNG", optimize=True)
    return buffer.getvalue()


def material_images(folder, colour, normal, specular):
    """The base colour, the normal map with green flipped (the converter flips glTF's convention to the game's, and
    these are the game's already) and a metallic-roughness image whose roughness is 1 - the specular map (the converter
    makes the specular map 1 - roughness)."""
    c = Image.open(folder / f"{colour}.png").convert("RGB")
    r, g, b = Image.open(folder / f"{normal}.png").convert("RGB").split()
    n = Image.merge("RGB", (r, g.point(lambda v: 255 - v), b))
    s = Image.open(folder / f"{specular}.png").convert("L")
    mr = Image.merge("RGB", (Image.new("L", s.size, 255), s.point(lambda v: 255 - v), Image.new("L", s.size, 0)))
    return png(c), png(n), png(mr)


def arms(extractor, beta, cooked, work):
    folder = extract(extractor, beta / "Characters" / "CH_TKY_Crim_Fixer_1P.upk", work / "beta",
                     ["meshes", "textures"], cooked)
    c = chunks(folder / "SK_UpperBody.psk")
    points = [struct.unpack_from("<3f", r) for r in records(c["PNTS0000"])]
    wedges = [struct.unpack_from("<I2fB", r) for r in records(c["VTXW0000"])]  # point (u16 + pad), u, v, material
    faces = [struct.unpack_from("<3HBB", r) for r in records(c["FACE0000"])]
    materials = [text(r) for r in records(c["MATT0000"])]
    bones = [text(r) for r in records(c["REFSKELT"])]
    influences = {}
    for r in records(c["RAWWEIGHTS"]):
        weight, point, bone = struct.unpack_from("<fii", r)
        influences.setdefault(point, []).append((weight, bone))

    # The game's (x, y, z) is the PSK's (x, -y, z); the file's (glTF: Y up, meters) is the game's (x, z, y) / 50
    file_points = [(x / SCALE, z / SCALE, -y / SCALE) for x, y, z in points]

    def cross(a, b):
        return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])

    def sub(a, b):
        return tuple(x - y for x, y in zip(a, b))

    # Triangles as the file's front faces (counter-clockwise: outward gives the mesh a positive volume); a smooth
    # normal a point
    triangles = [(wedges[w0][0] & 0xFFFF, wedges[w1][0] & 0xFFFF, wedges[w2][0] & 0xFFFF) for w0, w1, w2, *_ in faces]
    volume = sum(sum(a * b for a, b in zip(file_points[i], cross(file_points[j], file_points[k])))
                 for i, j, k in triangles)
    flip = volume < 0
    normals = [[0.0, 0.0, 0.0] for _ in points]
    for i, j, k in triangles:
        n = cross(sub(file_points[j], file_points[i]), sub(file_points[k], file_points[i]))
        if flip:
            n = tuple(-v for v in n)
        for p in (i, j, k):
            for a in range(3):
                normals[p][a] += n[a]
    normals = [tuple(v / (math.sqrt(sum(x * x for x in n)) or 1.0) for v in n) for n in normals]

    blob, views, accessors = bytearray(), [], []

    def add(data, target=None):
        while len(blob) % 4:
            blob.append(0)
        view = {"buffer": 0, "byteOffset": len(blob), "byteLength": len(data)}
        if target:
            view["target"] = target
        blob.extend(data)
        views.append(view)
        return len(views) - 1

    def accessor(data, ctype, count, atype, target=34962, **extra):
        accessors.append({"bufferView": add(data, target), "componentType": ctype, "count": count, "type": atype,
                          **extra})
        return len(accessors) - 1

    # One primitive a material (in the beta's order: skin, then sleeves), its vertices the wedges it uses
    FLOAT, UBYTE, USHORT = 5126, 5121, 5123
    primitives = []
    for m in range(len(materials)):
        index, used, tris = {}, [], []
        for w0, w1, w2, mat, _ in faces:
            if mat != m:
                continue
            for w in (w0, w2, w1) if flip else (w0, w1, w2):
                if w not in index:
                    index[w] = len(used)
                    used.append(w)
                tris.append(index[w])
        pos = [file_points[wedges[w][0] & 0xFFFF] for w in used]
        joints, weights = [], []
        for w in used:
            top = sorted(influences.get(wedges[w][0] & 0xFFFF, []), reverse=True)[:4]
            total = sum(x for x, _ in top) or 1.0
            top += [(0.0, 0)] * (4 - len(top))
            joints.append(tuple(b for _, b in top))
            weights.append(tuple(x / total for x, _ in top))
        primitives.append({
            "attributes": {
                "POSITION": accessor(b"".join(struct.pack("<3f", *p) for p in pos), FLOAT, len(pos), "VEC3",
                                     min=[min(p[k] for p in pos) for k in range(3)],
                                     max=[max(p[k] for p in pos) for k in range(3)]),
                "NORMAL": accessor(b"".join(struct.pack("<3f", *normals[wedges[w][0] & 0xFFFF]) for w in used),
                                   FLOAT, len(used), "VEC3"),
                "TEXCOORD_0": accessor(b"".join(struct.pack("<2f", wedges[w][1], wedges[w][2]) for w in used),
                                       FLOAT, len(used), "VEC2"),
                "JOINTS_0": accessor(b"".join(struct.pack("<4B", *j) for j in joints), UBYTE, len(used), "VEC4"),
                "WEIGHTS_0": accessor(b"".join(struct.pack("<4f", *w) for w in weights), FLOAT, len(used), "VEC4"),
            },
            "indices": accessor(b"".join(struct.pack("<H", i) for i in tris), USHORT, len(tris), "SCALAR", 34963),
            "material": m,
        })

    # Each material's textures: its beta material's diffuse, normal and specular maps
    maps = {"Female_1p": ("Female_1p_C", "Female_1p_N", "Female_1p_S"),
            "Asia_Fixer_Merged_D_2k_Mat": ("Asia_Fixer_Merged_D_2k", "Asia_Fixer_Merged_N_2k",
                                           "Asia_Fixer_Merged_S_2k")}
    images, textures, gltf_materials = [], [], []
    for name in materials:
        slots = []
        for data in material_images(folder, *maps[name]):
            images.append({"bufferView": add(data), "mimeType": "image/png"})
            textures.append({"source": len(images) - 1})
            slots.append(len(textures) - 1)
        # Not a game material's name, so the section shows these textures
        gltf_materials.append({"name": f"Beta_{name}",
                               "pbrMetallicRoughness": {"baseColorTexture": {"index": slots[0]},
                                                        "metallicRoughnessTexture": {"index": slots[2]},
                                                        "metallicFactor": 0.0},
                               "normalTexture": {"index": slots[1]}})

    # Joints where nothing moves them: only their names count (the game's skeleton is kept)
    ibm = accessor(b"".join(struct.pack("<16f", 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1) for _ in bones),
                   FLOAT, len(bones), "MAT4", target=None)
    gltf = {
        "asset": {"version": "2.0", "generator": "mods/beta-faith/make_content.py"},
        "scene": 0,
        "scenes": [{"nodes": [0, *range(1, len(bones) + 1)]}],
        "nodes": [{"name": "SK_UpperBody", "mesh": 0, "skin": 0}] + [{"name": b} for b in bones],
        "skins": [{"joints": list(range(1, len(bones) + 1)), "inverseBindMatrices": ibm}],
        "meshes": [{"name": "SK_UpperBody", "primitives": primitives}],
        "materials": gltf_materials,
        "images": images,
        "textures": textures,
        "buffers": [{"byteLength": len(blob)}],
        "bufferViews": views,
        "accessors": accessors,
    }
    body = json.dumps(gltf, separators=(",", ":")).encode()
    body += b" " * (-len(body) % 4)
    while len(blob) % 4:
        blob.append(0)
    out = CONTENT / "meshes" / f"{MESH}.glb"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(struct.pack("<3I", 0x46546C67, 2, 12 + 8 + len(body) + 8 + len(blob))
                    + struct.pack("<2I", len(body), 0x4E4F534A) + body
                    + struct.pack("<2I", len(blob), 0x004E4942) + bytes(blob))
    print(f"arms: {len(wedges)} vertices, {len(faces)} triangles, {len(bones)} bones"
          f"{' (winding flipped)' if flip else ''}")
    subprocess.run(["uv", "run", "mirage", "model", str(out), "--convert"], check=True, cwd=ROOT)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--beta", type=Path, default=Path.home() / "Desktop" / "beta_faith")
    parser.add_argument("--extractor", type=Path, default=shutil.which("UnrealPackageExtractor"))
    args = parser.parse_args()
    if not args.extractor or not Path(args.extractor).is_file():
        sys.exit("UnrealPackageExtractor not found: pass --extractor")
    game = gametest.find_game_dir()
    if not game:
        sys.exit("Mirror's Edge isn't installed where Mirage looks for it")
    cooked = game.parent / "TdGame" / "CookedPC"
    shutil.rmtree(CONTENT, ignore_errors=True)
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        sounds(args.extractor, args.beta, cooked, work)
        animations(args.extractor, args.beta, cooked, work)
        arms(args.extractor, args.beta, cooked, work)


if __name__ == "__main__":
    main()
