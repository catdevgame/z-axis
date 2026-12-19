#!/usr/bin/env python3
"""The two level converters held to one result on the small made-up level (made_up_level.py; docs/CUSTOM-LEVELS.md "Two
converters, one result"). zx-tests holds the app's converter to the same file.

    python3 -B tools/modding/level_parity_test.py [-v]

The builds of zx-map-convert here need a C++ compiler ($CXX, or c++) and are left out without one.
"""
import os
import platform
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import dm2_level as D  # noqa: E402
import level_parity as P  # noqa: E402
import made_up_level as M  # noqa: E402
import zge_level_gltf as Z  # noqa: E402

ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
LEVEL = os.path.join(ROOT, "tests", "src", "made_up_level.txt")
CXX = os.environ.get("CXX", "c++")
# (an x86-64 compiler fuses only for a processor it is told has the instruction; AArch64's always has it)
FMA = ["-mfma"] if platform.machine().lower() in ("x86_64", "amd64") else []


def bmp8(colours, pixels, width, height, alpha=0):
    """An 8-bit BMP counting `colours` colours (the i-th (i, i, i)), its pixels after them."""
    data = bytearray(54)
    data[:2] = b"BM"
    struct.pack_into("<I", data, 10, 54 + 4 * colours)
    struct.pack_into("<Iii", data, 14, 40, width, height)
    struct.pack_into("<HH", data, 26, 1, 8)
    struct.pack_into("<I", data, 46, colours)
    for i in range(colours):
        data += bytes((i, i, i, alpha))
    data += bytes(pixels)
    struct.pack_into("<I", data, 2, len(data))
    return bytes(data)


class ShortPaletteTest(unittest.TestCase):
    """AI's lanterA01 (MOVIE) and TELEPOLEA02 (MUSEUM): pixels past the palette the header counts."""

    def test_a_pixel_past_the_palette_is_the_zero_entry(self):
        data = bmp8(3, [0, 2, 3, 255], 4, 1, alpha=128)
        self.assertEqual(D.decode_bmp(data), (4, 1, [[(0, 0, 0, 128), (2, 2, 2, 128), (0, 0, 0, 0), (0, 0, 0, 0)]]))
        self.assertEqual(Z.decode_bmp(data, False, False)[2][0][2:], [(0, 0, 0, 255)] * 2)

    def test_a_file_that_ends_early_is_refused_with_a_reason(self):
        whole = bmp8(3, [0, 1, 2, 2], 4, 1)
        for size in (0, 4, 53, 60, len(whole) - 1):
            with self.subTest(size=size), self.assertRaises(ValueError):
                Z.decode_bmp(whole[:size], True, False)


@unittest.skipIf(sys.version_info < (3, 12), "sum() and math.dist round otherwise before Python 3.12")
class OneResultTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with open(LEVEL) as f:
            cls.levels, cls.made = M.from_text(f.read())

    def setUp(self):
        self.work = tempfile.mkdtemp(prefix="level_parity_test")
        self.addCleanup(shutil.rmtree, self.work, True)

    def test_the_level_goes_between_every_two_games(self):
        self.assertEqual(sorted(self.made), sorted((a, b) for a in P.GAMES for b in P.GAMES if a != b))

    def test_the_python_converters_make_the_files(self):
        self.assertEqual(M.python_made(self.levels, self.work), self.made)

    def native_made(self, tool):
        made = {}
        for game, (name, files) in self.levels.items():
            folder = M.write_folder(os.path.join(self.work, "native", game), name, files)
            for to in P.GAMES:
                if to != game:
                    out = os.path.join(self.work, "cxx-%s-%s" % (game, to))
                    shutil.rmtree(out, ignore_errors=True)
                    P.checked([tool, "convert", "--game", game, folder, "--to", to, "--slot", P.SLOT[to], "--out", out], out + ".log")
                    made[game, to] = M.hashes(out)
        return made

    @unittest.skipUnless(shutil.which(CXX), "no C++ compiler")
    def test_the_apps_converter_makes_them_in_a_build_without_the_flag(self):
        version = subprocess.run([CXX, "--version"], capture_output=True, text=True, timeout=60).stdout
        if "clang" not in version:
            self.skipTest("only clang takes the sources' own setting (collection/levels/rounding.h)")
        builds = {}
        for name, flags in (("plain", FMA), ("fused", FMA + ["-ffp-contract=fast"])):
            tool = os.path.join(self.work, "zx-map-convert-" + name)
            builds[name] = (tool, subprocess.Popen(P.tool_command(CXX, ROOT, tool, flags), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True))
        for name, (tool, build) in builds.items():
            output = build.communicate(timeout=P.TIMEOUT)[0]
            self.assertEqual(build.returncode, 0, "%s: %s" % (name, output))
        self.assertEqual(self.native_made(builds["plain"][0]), self.made)
        # The level tells: products fused into sums whatever the sources say give other files.
        self.assertNotEqual(self.native_made(builds["fused"][0]), self.made, "the made-up level no longer shows a fused build")


if __name__ == "__main__":
    unittest.main()
