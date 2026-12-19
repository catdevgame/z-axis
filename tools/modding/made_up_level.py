#!/usr/bin/env python3
"""The small made-up level the two level converters are held to one result on (docs/CUSTOM-LEVELS.md "Two converters,
one result"), made here from numbers alone: nothing of a disc.

    python3 -I made_up_level.py --out ../../tests/src/made_up_level.txt
        the level as each game's files, and what the Python converters make of each for the other two games (size and
        SHA-256 of every file), as one text file. Run it again when a change to the converters is meant to change
        what they write, and commit the file with both converters' change.

Read by tests/src/app_support_tests.cpp (zx-tests: the app's converter makes the same files) and level_parity_test.py
(the Python converters still do, and zx-map-convert built on its own does).

What the level has is what the two have come apart on, or could:
  ramp        a plane y = x / 2 through points near and far from 0, whose triangles' normals have a component that is 0
              when each product is rounded on its own and 1e-17 when one is fused into the sum (rounding.h)
  ground      uneven, so every normal is a division and a square root of its own
  bushes      a cut-out, placed three times, turned: in DM2's files a colour key under a layer with no alpha test, as
              stock foliage (zge_level_gltf.py material_layer gives it one)
  concrete    an 8-bit BMP that counts fewer colours than its pixels use, as AI's lanterA01 and TELEPOLEA02 do
  stock's     a collidable face no strip draws, a drawn triangle with no face, a material that repeats a part of its
              texture (stock_habits), and a mirrored ledge
  globals     a clear colour and fog of its own, which each game's files keep as far as that game draws them
  high        a spawn 9 m over the ground, which DM2's files get lowered to it
  the rest    a ledge to grind, tag words, the spawns, a camera, two zones

The text file, a line a record:
  level GAME NAME                 a level folder; its files follow
  file EXT SIZE, then its base64 lines, each after a space
  made GAME TO PATH SIZE SHA256   a file the converters write from GAME's level for the game TO

Python 3.12+ (sum() and math.dist as collection/levels/arithmetic.h has them), standard library only.
"""
import argparse
import base64
import hashlib
import math
import os
import random
import struct
import sys
import tempfile

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import ai_level as L  # noqa: E402
import ai_level_convert as C  # noqa: E402
import gltf_model as G  # noqa: E402
import ai_level_write as W  # noqa: E402
import level_parity as P  # noqa: E402
import zge_level_gltf as Z  # noqa: E402

FILES = ("GEO", "INS", "DAT", "TXR", "ZIT")


def turned(degrees, axis):
    """A turn about an axis as glTF has it: (x, y, z, w)."""
    half, length = math.radians(degrees) / 2, math.sqrt(sum(a * a for a in axis))
    return tuple(a / length * math.sin(half) for a in axis) + (math.cos(half),)


def make_model(path):
    numbers = random.Random(1966)
    b = G.Builder()
    speckled = [[(90 + 9 * ((3 * x + 5 * y) % 16), 100 + 5 * (x % 16), 110 + 3 * (y % 16), 255) for x in range(16)] for y in range(16)]
    leaves = [[(40, 90 + 10 * (x % 8), 30, 255 if (x * 7 + y * 5) % 11 < 6 else 0) for x in range(16)] for y in range(16)]
    concrete_image = b.image("concrete", speckled)
    concrete = b.material("concrete", texture=concrete_image)
    tagged = b.material("concrete#tag=madeUpGap", texture=concrete_image)
    leaf = b.material("leaf#2sided", texture=b.image("leaf", leaves))

    ramp = C.MeshBuilder()
    near = [0.0013, -0.00071, 0.0029, -0.0047]
    for n in range(24):
        xs = (numbers.choice(near) * (1 + n / 7), 20 + numbers.random() * 60, 3 + numbers.random() * 11)
        zs = (-30 - n * 2 + numbers.random(), -30 - n * 2 + numbers.random(), -31.5 - n * 2 + numbers.random())
        base = len(ramp.positions)
        for x, z in zip(xs, zs):
            x = struct.unpack("<f", struct.pack("<f", x))[0]   # (half of a float is a float: the plane stays one)
            ramp.positions.append((x, x / 2, z))
            ramp.normals.append((-0.4472135954999579, 0.8944271909999159, 0.0))
            ramp.uvs.append((x / 8, z / 8))
        ramp.triangles.append((base, base + 1, base + 2))
    b.node("ramp", b.mesh("ramp", [ramp.primitive(tagged)]))

    ground, cells = C.MeshBuilder(), 6
    at = {(i, k): (i * 3.7 - 11.3 + numbers.random() * 0.3, numbers.random() * 0.4, k * 3.9 - 12.1 + numbers.random() * 0.2)
          for i in range(cells + 1) for k in range(cells + 1)}
    for i in range(cells):
        for k in range(cells):
            ground.quad(at[i, k + 1], at[i + 1, k + 1], at[i + 1, k], at[i, k])
    b.node("ground", b.mesh("ground", [ground.primitive(concrete)]))

    bush = C.MeshBuilder()
    bush.quad((-0.9, 0.0, 0.1), (0.9, 0.0, -0.1), (0.8, 1.7, -0.1), (-0.8, 1.7, 0.1), 0.55)
    bush.quad((0.1, 0.0, 0.9), (-0.1, 0.0, -0.9), (-0.1, 1.7, -0.8), (0.1, 1.7, 0.8), 0.55)
    mesh = b.mesh("bush", [bush.primitive(leaf)])
    b.node("bush_01#deco", mesh, (3.3, 0.2, -4.1), turned(37, (0.0, 1.0, 0.0)))
    b.node("bush_02#deco", mesh, (-5.7, 0.1, 2.9), turned(111, (0.1, 1.0, 0.2)))
    b.node("bush_03", mesh, (7.1, 0.3, 6.3), turned(-68, (0.3, 1.0, -0.1)), (1.3, 1.1, 0.7))

    ledge = C.MeshBuilder()
    ledge.box((-1.0, 0.0, -3.0), (1.0, 0.6, 3.0), 0.5)
    turn = turned(23, (0.0, 1.0, 0.0))
    b.node("ledge", b.mesh("ledge", [ledge.primitive(concrete)]), (-6.4, 0.3, -5.2), turn)
    b.node("ledge_edges#grind#metal", b.mesh("ledge_edges", [dict(positions=[(-1.0, 0.6, -3.0), (-1.0, 0.6, 3.0), (1.0, 0.6, -3.0), (1.0, 0.6, 3.0)],
                                                                  lines=[(0, 1), (2, 3)])]), (-6.4, 0.3, -5.2), turn)

    b.node("ledge_mirrored#mirrored", b.mesh("ledge", [ledge.primitive(concrete)]), (4.6, 0.3, -7.9), turned(-31, (0.2, 1.0, 0.1)))

    b.node("PlayerOne#spawn", translation=(0.3, 1.2, 4.7), rotation=turned(19, (0.0, 1.0, 0.0)))
    b.node("again#spawn=respawn", translation=(5.1, 1.1, -2.3), rotation=turned(-77, (0.0, 1.0, 0.0)))
    b.node("high#spawn=respawn", translation=(-2.1, 9.4, 1.7), rotation=turned(41, (0.0, 1.0, 0.0)))
    b.node("look#camera#fov=47", translation=(2.2, 6.1, 13.7), rotation=turned(160, (0.1, 1.0, 0.0)))
    b.node("air#globals#clear=12,34,56#fog=90,100,110#alpha=24#start=62.5#end=187.5#far=450")
    b.node("near#zone#sees=far", translation=(0.0, 8.0, 0.0), scale=(30.0, 20.0, 25.0))
    b.node("far#zone#sees=near", translation=(0.0, 20.0, -60.0), scale=(90.0, 60.0, 35.0))
    b.write(path)


def short_palette(txr):
    """The concrete texture's BMP counting one colour fewer than its pixels use."""
    tree = L.parse(txr)
    for chunk in tree[0].kids:
        name = chunk.kids[0].data[0x14:0x34].split(b"\0")[0]
        if name != b"concrete":
            continue
        bmp = bytearray(chunk.kids[1].data)
        pixels, width, height = struct.unpack_from("<I", bmp, 10)[0], *struct.unpack_from("<ii", bmp, 18)
        if bmp[:2] != b"BM" or struct.unpack_from("<H", bmp, 28)[0] != 8:
            raise ValueError("the made-up level's concrete is no 8-bit BMP")
        struct.pack_into("<I", bmp, 46, max(bmp[pixels:pixels + width * abs(height)]))
        chunk.kids[1].data = bytes(bmp)
        return bytes(L.serialize(tree))
    raise ValueError("the made-up level has no texture named concrete")


def stock_habits(game, geo):
    """The geometry with what stock levels have and the converters never write: a collidable face no strip draws (a ground
    triangle taken out of its strip), a drawn triangle with no face (a bush's last face taken out of the face list) and
    a material that repeats a part of its texture (the ground's: 8 of the 16 texels each way, from texel 8). In AI's and
    BMX XXX's the bush's material is a decal's (C.MATI_DECAL)."""
    rules = Z.GAMES[game]
    level = rules.records.Geometry.read(geo)
    parts = {o.header.name: o.parts[0] for o in level.objects}
    ground, _, table = parts["ground"]
    group = ground.groups[0]
    last = max(k for k in range(2, len(group.entries)) if not group.entries[k] & W.StripGroup.NO_TRIANGLE)
    group.entries[last] |= W.StripGroup.NO_TRIANGLE
    material = next(k for k in table.kids if k.tag == b"MATI")
    data = bytearray(material.data)
    words = list(struct.unpack_from("<2I", data, rules.mati_layer))
    words[0] = words[0] & 0xFF0003FF | 3 << 10 | 3 << 12 | 7 << 14
    words[1] = words[1] & 1 << 30 | 8 | 7 << 10 | 8 << 20
    struct.pack_into("<2I", data, rules.mati_layer, *words)
    material.data = bytes(data)
    bush, _, table = next(p for name, p in parts.items() if name.startswith("bush") and p[0].face_tags is None and p[0].edge_tags is None)
    if game != "dm2":
        material = next(k for k in table.kids if k.tag == b"MATI")
        material.data = struct.pack("<I", struct.unpack_from("<I", material.data)[0] | Z.C.MATI_DECAL) + material.data[4:]
    bush.faces.pop()
    if isinstance(bush.face_normals, W.IndexedStream):
        bush.face_normals.indices.pop()
    else:
        bush.face_normals = bush.face_normals[:-12]
    return level.write()


def make_levels(work):
    """{game: (level name, {EXT: bytes})}: the model made into each game's level by the Python converters."""
    model = os.path.join(work, "made-up.gltf")
    make_model(model)
    levels = {}
    for game in P.GAMES:
        out = os.path.join(work, "made-up-" + game)
        P.python_convert(HERE, game, model, out, os.path.join(work, "made-up-%s.log" % game))
        folder = os.path.join(out, "ASSETS", "LEVELS", P.SLOT[game])
        files = {ext: open(os.path.join(folder, "%s.%s" % (P.SLOT[game], ext)), "rb").read() for ext in FILES}
        files["TXR"] = short_palette(files["TXR"])
        files["GEO"] = stock_habits(game, files["GEO"])
        levels[game] = (P.SLOT[game], files)
    return levels


def write_folder(root, name, files):
    """The level's files in root/<name>; that folder."""
    folder = os.path.join(root, name)
    os.makedirs(folder, exist_ok=True)
    for ext, data in files.items():
        with open(os.path.join(folder, "%s.%s" % (name, ext)), "wb") as f:
            f.write(data)
    return folder


def python_made(levels, work):
    """{(game, to): {path: (size, sha256)}}: what the Python chain writes from each level for each other game."""
    made = {}
    for game, (name, files) in levels.items():
        folder = write_folder(os.path.join(work, "levels", game), name, files)
        model = os.path.join(work, "export-" + game, "model.gltf")
        P.python_export(HERE, game, folder, model, os.path.join(work, "export-%s.log" % game))
        for to in P.GAMES:
            if to != game:
                out = os.path.join(work, "py-%s-%s" % (game, to))
                P.python_convert(HERE, to, model, out, out + ".log")
                made[game, to] = hashes(out)
    return made


def hashes(folder):
    out = {}
    for path in sorted(P.tree(folder)):
        with open(os.path.join(folder, path), "rb") as f:
            data = f.read()
        out[path] = (len(data), hashlib.sha256(data).hexdigest())
    return out


def to_text(levels, made):
    lines = ["# The made-up level the two level converters are held to one result on: written by tools/modding/made_up_level.py,",
             "# which says what it has and what the lines are. Nothing of a disc."]
    for game, (name, files) in levels.items():
        lines.append("level %s %s" % (game, name))
        for ext, data in files.items():
            lines.append("file %s %d" % (ext, len(data)))
            text = base64.b64encode(data).decode()
            lines += [" " + text[i:i + 116] for i in range(0, len(text), 116)]
    for (game, to), files in made.items():
        lines += ["made %s %s %s %d %s" % (game, to, path, size, digest) for path, (size, digest) in files.items()]
    return "\n".join(lines) + "\n"


def from_text(text):
    """(levels, made) of the text file, as make_levels and python_made give them."""
    levels, made, game, ext, sizes, parts = {}, {}, None, None, {}, {}
    for line in text.splitlines():
        words = line.split()
        if line.startswith(" "):
            parts[game, ext].append(line.strip())
        elif words[0] == "level":
            game = words[1]
            levels[game] = (words[2], {})
        elif words[0] == "file":
            ext = words[1]
            sizes[game, ext], parts[game, ext] = int(words[2]), []
        elif words[0] == "made":
            made.setdefault((words[1], words[2]), {})[words[3]] = (int(words[4]), words[5])
    for (g, e), lines in parts.items():
        data = base64.b64decode("".join(lines))
        if len(data) != sizes[g, e]:
            raise ValueError("%s's %s: %d bytes, not %d" % (g, e, len(data), sizes[g, e]))
        levels[g][1][e] = data
    return levels, made


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", required=True, help="the text file (tests/src/made_up_level.txt)")
    args = parser.parse_args(argv)
    P.need_python()
    with tempfile.TemporaryDirectory() as work:
        levels = make_levels(work)
        text = to_text(levels, python_made(levels, work))
    with open(args.out, "w", newline="\n") as f:
        f.write(text)
    print("%s: %d bytes" % (args.out, len(text)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
