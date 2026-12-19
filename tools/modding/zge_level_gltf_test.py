"""Regression checks for DM2 TBMP colour-key material layers."""
import struct
import unittest
from types import SimpleNamespace

import zge_level_gltf as zge

def bmp(rgba):
    data = bytearray(58)
    data[:2] = b"BM"
    struct.pack_into("<I", data, 2, len(data))
    struct.pack_into("<I", data, 10, 54)
    struct.pack_into("<ii", data, 18, 1, 1)
    struct.pack_into("<H", data, 28, 32)
    r, g, b, a = rgba
    data[54:58] = bytes((b, g, r, a))
    return bytes(data)

def exporter(game, tag, rgba):
    exp = zge.Export(game, {}, "test")
    exp.library[7] = ("texture", [SimpleNamespace(tag=tag, data=bmp(rgba))])
    return exp

def mati(exp, words):
    data = bytearray(exp.game.mati_layer + 16)
    data[0] = 2
    struct.pack_into("<4I", data, exp.game.mati_layer, *words)
    return SimpleNamespace(data=bytes(data))

class ColourKeyLayerTest(unittest.TestCase):
    def test_keyed_tbmp_gets_cutout_preserving_other_bits(self):
        exp = exporter("dm2", b"TBMP", (255, 0, 255, 255))
        words = (0x20, 0x12345678, 0x87654321, 0x1c000101)
        source = mati(exp, words)
        both, layer = exp.material_layer(source, 7)
        expected = (words[3] & ~(0x3fff << 10)) | (1 << 10) | (6 << 11) | (0x40 << 14)
        self.assertTrue(both)
        self.assertEqual(struct.unpack("<4I", layer), words[:3] + (expected,))
        self.assertEqual(struct.unpack_from("<4I", source.data, exp.game.mati_layer), words)
        self.assertIn(7, exp.keyed_textures)

    def test_existing_test_is_untouched(self):
        exp = exporter("dm2", b"TBMP", (255, 0, 255, 255))
        words = (0, 1, 2, 0x1c000101 | (1 << 10) | (3 << 11) | (7 << 14))
        _, layer = exp.material_layer(mati(exp, words), 7)
        self.assertEqual(struct.unpack("<4I", layer), words)

    def test_unkeyed_inputs_do_not_gain_a_test(self):
        cases = [("dm2", b"TBMP", (1, 2, 3, 255)), ("dm2", b"TZMP", (1, 2, 3, 0)), ("ai", b"TBMP", (255, 0, 255, 255)), ("bmx", b"TBMP", (255, 0, 255, 255))]
        for game, tag, rgba in cases:
            with self.subTest(game=game, tag=tag):
                exp = exporter(game, tag, rgba)
                _, layer = exp.material_layer(mati(exp, (0, 1, 2, 0x1c000101)), 7)
                self.assertIsNone(layer)

    def test_unkeyed_blend_state_is_preserved(self):
        exp = exporter("dm2", b"TBMP", (1, 2, 3, 255))
        words = (0x20, 1, 2, 0x1c000101)
        _, layer = exp.material_layer(mati(exp, words), 7)
        self.assertEqual(struct.unpack("<4I", layer), words)
    def test_mesh_only_resolves_used_materials_once(self):
        exp = exporter("dm2", b"TBMP", (255, 0, 255, 255))
        data = mati(exp, (0, 1, 2, 0x1c000101)).data
        used = SimpleNamespace(tag=b"MATI", tid=7, data=data)
        unused = SimpleNamespace(tag=b"MATI", tid=8, data=data)
        face = SimpleNamespace(vertices=(0, 1, 2), material=0, flags=0)
        part = SimpleNamespace(positions=[(0, 0, 0), (1, 0, 0), (0, 1, 0)], faces=[face, face], normals=None, uvs=None, colours=None)
        table = SimpleNamespace(kids=[used, unused])
        seen = []
        exp.material_texture = lambda m: (m.tid, None)
        exp.material_layer = lambda m, tid, water: (seen.append((m.tid, tid)) or (False, None))
        exp.material = lambda tid, tags, region: tid
        exp.builder.mesh = lambda *args: 0
        exp.mesh_of("test", part, table, [0, 1], False)
        self.assertEqual(seen, [(7, 7)])


if __name__ == "__main__":
    unittest.main()
