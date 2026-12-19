#!/usr/bin/env python3
"""Tests of stackleak.py: the leaks it reads from a replay's lines, the known list, the lines with no index.

    python3 -B tools/checks/stackleak_test.py [-v]
"""
import contextlib
import io
import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import stackleak  # noqa: E402

RESIDUE = ("call #0: EE 0x01eff67c (sp-0xf4) = 0x00000000, the original's 0x0152fe30 (byte 0: the original wrote "
           "it); read by bonePoint 0x0011f250 call #200 (vsync 27911)")
ZEROS = ("call #2: EE 0x01fdfb60 (sp-0x140) = 0x00a64940, the original's 0x00000000 (byte 0: the original wrote "
         "it); read by drawTextQuads 0x0015a328 call #1568 (vsync 1637, zeros)")
CALLEE = ("call 2 to 0x106bf0 drawPrimitiveQuads: the callee reads EE 0x01fdfde0 = 0x3f800000, the original's "
          "0x00000000 (byte 0x1)")
HEAP = "call 1 to 0x106298 drawTexturedPrimitives: the callee reads EE 0x00a43e00 = 0x00000001, the original's 0x00000000 (byte 0x1)"


def result(game, address, **fields):
    d = dict(kind='result', game=game, address=address, readable='1', status='verified', recorded='50',
             frame_index='4096', frame_residue_read='0', frame_residue_read_value='0', first_residue_read='',
             callee_read='0', first_callee_read='')
    d.update(fields)
    return d


def coverage(game, address, name):
    return dict(kind='coverage', game=game, address=address, name=name)


class StackLeak(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)

    def lines(self, rows, name='lines.jsonl'):
        path = os.path.join(self.dir.name, name)
        with open(path, 'w') as f:
            for row in rows:
                f.write(json.dumps(row) + '\n')
        return path

    def run_tool(self, *argv):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = stackleak.main(list(argv))
        return code, out.getvalue()

    def rows(self):
        return [
            coverage('dm2', '0x00198430', 'groundMove'),
            result('dm2', '0x00198430', frame_residue_read='12', frame_residue_read_value='9', first_residue_read=RESIDUE),
            result('dm2', '0x00198430', recorded='30', frame_residue_read='3', first_residue_read=RESIDUE),
            coverage('bmx', '0x00147ff0', 'searchTreeWalkDescending'),
            result('bmx', '0x00147ff0', frame_residue_read='4', first_residue_read=ZEROS),
            coverage('bmx', '0x00182818', 'drawBoxWidget'),
            result('bmx', '0x00182818', callee_read='37', first_callee_read=CALLEE),
            coverage('bmx', '0x00102440', 'drawWorld'),
            result('bmx', '0x00102440', callee_read='200', first_callee_read=HEAP),   # not a stack word
            coverage('dm2', '0x00148270', 'drawTextQuads'),
            result('dm2', '0x00148270'),                                             # clean
            dict(kind='result', game='dm2', address='0x00100008', readable='0', frame_residue_read='5'),
        ]

    def test_reads_the_leaks(self):
        leaks, with_index, without = stackleak.read_lines([self.lines(self.rows())])
        self.assertEqual((with_index, without), (6, 0))
        ground = leaks[('dm2', '0x00198430')]
        self.assertEqual((ground.name, ground.calls, ground.value, ground.files, ground.recorded), ('groundMove', 15, 9, 2, 80))
        self.assertEqual(ground.word(), ('0x01eff67c', 'sp-0xf4', '0x00000000', '0x0152fe30'))
        self.assertEqual(ground.readers.most_common(1)[0][0], ('bonePoint', '0x0011f250'))
        box = leaks[('bmx', '0x00182818')]
        self.assertEqual((box.calls, box.callee), (0, 37))
        self.assertEqual(list(box.readers), [('drawPrimitiveQuads', '0x106bf0')])
        self.assertTrue(box.leaking)
        self.assertFalse(leaks[('bmx', '0x00102440')].leaking)
        self.assertFalse(leaks[('dm2', '0x00148270')].leaking)
        self.assertNotIn(('dm2', '0x00100008'), leaks)

    def test_list(self):
        tsv = os.path.join(self.dir.name, 'out.tsv')
        code, out = self.run_tool('list', self.lines(self.rows()), '--tsv', tsv)
        self.assertEqual(code, 0)
        self.assertIn('dm2: 1 of 2 readable functions leak (1 of a value, 0 through a callee), 15 calls', out)
        self.assertIn('bmx: 2 of 3 readable functions leak (0 of a value, 1 through a callee), 41 calls', out)
        self.assertIn('dm2 0x00198430 groundMove verified: 15 of 80 calls (9 of a value), 2 files', out)
        self.assertIn('readers: bonePoint 0x0011f250', out)
        self.assertIn('bmx 0x00182818 drawBoxWidget verified: callee: 37 calls', out)
        self.assertNotIn('drawWorld verified', out)
        with open(tsv) as f:
            table = [line.rstrip('\n').split('\t') for line in f]
        self.assertEqual(len(table), 3)
        self.assertEqual(table[-1][:6], ['dm2', '0x00198430', 'groundMove', 'verified', '15', '9'])

    def test_check_new_known_and_gone(self):
        lines = self.lines(self.rows())
        known = os.path.join(self.dir.name, 'known.tsv')
        code, out = self.run_tool('check', lines, '--known', known)
        self.assertEqual(code, 1)
        self.assertIn('FAIL: 3 readable bodies', out)
        self.assertIn('NEW dm2 0x00198430 groundMove', out)
        code, out = self.run_tool('check', lines, '--known', known, '--write-known')
        self.assertEqual(code, 0)
        rows = stackleak.read_known(known)
        self.assertEqual(sorted(rows), [('bmx', '0x00147ff0'), ('bmx', '0x00182818'), ('dm2', '0x00198430')])
        self.assertEqual(rows[('dm2', '0x00198430')][2:], ['groundMove', 'sp-0xf4 0x01eff67c'])
        self.assertEqual(rows[('bmx', '0x00182818')][3], 'callee')
        code, out = self.run_tool('check', lines, '--known', known)
        self.assertEqual(code, 0)
        self.assertIn('ok: 3 leaking bodies, all known', out)
        # groundMove fixed: said, still a pass; a body that was not replayed is not said to be gone
        fixed = [r for r in self.rows() if r.get('address') not in ('0x00198430', '0x00147ff0')]
        fixed += [result('dm2', '0x00198430')]
        code, out = self.run_tool('check', self.lines(fixed, 'fixed.jsonl'), '--known', known)
        self.assertEqual(code, 0)
        self.assertIn('known and leaking no more (take its row out of known.tsv): dm2 0x00198430 groundMove', out)
        self.assertNotIn('0x00147ff0', out)

    def test_lines_without_the_index_show_the_callee_reads_only(self):
        rows = [dict(r, frame_index='-1', frame_residue_read='0') if r.get('kind') == 'result' else r for r in self.rows()]
        code, out = self.run_tool('list', self.lines(rows))
        self.assertEqual(code, 0)
        self.assertIn('6 of 6 result lines come from a replay with no index', out)
        self.assertIn('bmx 0x00182818 drawBoxWidget verified: callee: 37 calls', out)
        self.assertNotIn('groundMove', out)
        code, out = self.run_tool('check', self.lines(rows), '--known', os.path.join(self.dir.name, 'none.tsv'))
        self.assertEqual(code, 2)
        mixed = self.rows() + [result('dm2', '0x00111111', frame_index='-1')]
        code, out = self.run_tool('list', self.lines(mixed, 'mixed.jsonl'))
        self.assertEqual(code, 0)
        self.assertIn('1 of 7 result lines come from a replay with no index', out)

    def test_a_callee_read_the_recording_places_in_the_frame(self):
        said = ("call 2 to 0x106368 drawPrimitiveQuads: the callee reads EE 0x00a0fccc = 0x002582b8, the original's "
                "0x00000000 (byte 0x0, in the caller's frame, as the recording has the callee read it)")
        self.assertEqual(stackleak.stack_read(said), ('drawPrimitiveQuads', '0x106368'))
        self.assertIsNone(stackleak.stack_read(HEAP))
        self.assertEqual(stackleak.stack_read(CALLEE), ('drawPrimitiveQuads', '0x106bf0'))

    def test_a_first_difference_off_the_stack_is_counted_apart(self):
        code, out = self.run_tool('list', self.lines(self.rows()))
        self.assertIn('1 bodies fail callee_read in recordings whose first difference is not a stack word (200 calls)', out)
        self.assertIn('  bmx 0x00102440 drawWorld: 200 calls: call 1 to 0x106298 drawTexturedPrimitives', out)
        # one body, a heap word first in one recording and a stack word first in another: a leak, and counted apart too
        rows = self.rows() + [result('bmx', '0x00102440', callee_read='7', first_callee_read=CALLEE)]
        leaks, _, _ = stackleak.read_lines([self.lines(rows, 'both.jsonl')])
        world = leaks[('bmx', '0x00102440')]
        self.assertEqual((world.callee, world.other, world.leaking), (7, 200, True))

    def test_the_tracked_known_list(self):
        # (the list is part of the check: without the file every leak would be new, and an empty read would pass here)
        self.assertTrue(os.path.isfile(stackleak.KNOWN), stackleak.KNOWN + ' is not in the tree')
        known = stackleak.read_known(stackleak.KNOWN)
        self.assertTrue(known, 'no rows in ' + stackleak.KNOWN)
        for key, fields in known.items():
            self.assertIn(key[0], ('ai', 'dm2', 'bmx'))
            self.assertRegex(key[1], r'^0x[0-9a-f]{8}$')
            self.assertGreaterEqual(len(fields), 3)

if __name__ == '__main__':
    unittest.main()
