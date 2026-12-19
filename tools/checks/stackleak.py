#!/usr/bin/env python3
"""stackleak: the readable bodies that leave a stack word unlike the original where later code reads it.

A function's working values outlive its return in its frame, and a later function that reads a local it never
set reads them. A readable body that does not store what the original stored there hands that reader another
value: BMX XXX's drawBoxWidget (the w of a copied row, read by drawPrimitiveQuads), DM2's drawTextQuads and
groundMove (rows' w lanes, read by bonePoint and posePart) were each found by hand after a visible fault.

The replay sees it (docs/READABLE.md "How a function is proven"): with the folder's index of leftover reads
(`fncheck_corpus.py run --frame-index DIR`, zx-fncheck --frame-reads-out then --frame-reads-in) a call whose
frame differs from the original's at the return, in a byte the folder's next leftover read finds, by a reader
that acts on it, fails (`frame_residue_read`); and a word of a live frame a callee reads at its call fails with
or without the index (`callee_read`). This tool reads such a replay's lines and names each leak: the body, the
word, the reader.

    stackleak.py list LINES.jsonl [...] [--tsv OUT]
    stackleak.py check LINES.jsonl [...] --known FILE [--write-known]

  list    every leaking body of the lines, the most calls first: its address, name and status, the calls that
          leak of those recorded (and those where the reader finds a value, not zeros alone), the files, the
          first word with both sides' values and the readers. A body whose callee reads a stack word unlike
          the original's (callee_read) is listed with `callee`; a line says only its recording's first
          difference, so a body failing callee_read on another word first is listed apart (the replay fails
          it either way; a stack word behind that first difference is not seen). Exits 0.
  check   the same against the known list (tools/checks/stackleak_known.tsv: game, address, name, the first
          word when it was listed): a leaking body that is not in it fails (exit 1); a known one that leaks
          no more is said, and with --write-known the list is written again from the lines (the known list
          only shrinks by hand: a new row is a decision).

Lines from a replay without the index (frame_index -1) show only the callee's reads: `list` says so, `check`
refuses them (exit 2). Only recorded readers and recorded calls count: no leak listed is not proof of none.
"""
import argparse
import collections
import json
import os
import re
import sys

KNOWN = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'stackleak_known.tsv')

# zx-fncheck's first_residue_read: "call #73: EE 0x01eff850 (sp-0xf0) = 0x41cc1e18, the original's 0xc10ad0ff
# (byte 2: the original wrote it); read by drawGuiMenu 0x0015b2d8 call #3520 (vsync 16112)"
WORD = re.compile(r'EE (0x[0-9a-fA-F]+) \((sp[-+]0x[0-9a-fA-F]+)\) = (0x[0-9a-fA-F]+), the original\'s (0x[0-9a-fA-F]+)')
READER = re.compile(r'read by (\S+) (0x[0-9a-fA-F]+) call #\d+( through its callee)?')
# first_callee_read: "call 2 to 0x106298 drawTexturedPrimitives: the callee reads EE 0x01fdfde0 = 0x00a43e00, the
# original's 0x00000000 (byte 0x1)"
CALLEE = re.compile(r'call \d+ to (0x[0-9a-fA-F]+) (\S+?): the callee reads EE (0x[0-9a-fA-F]+)')
# A callee's read of a stack word: the recording's own account of what the callee read of the caller's frame says
# so (FRAME); the probe's says only the address, and the games' stacks are the top of RAM (the main thread's ends at
# 0x01F00000, BMX XXX's at 0x01FE0000; the other threads' sit under it).
FRAME = "in the caller's frame"
STACK_LOW = 0x01E00000

class Leak:
    """One body's leaks over the lines."""

    def __init__(self, game, address):
        self.game = game
        self.address = address
        self.name = ''
        self.status = ''
        self.recorded = 0     # recorded calls replayed
        self.files = 0        # recordings with a leaking call
        self.calls = 0        # calls whose residue a later read finds (frame_residue_read)
        self.value = 0        # of those, the reader finds a value, not zeros alone
        self.callee = 0       # calls where a callee reads a stack word unlike the original's
        self.other = 0        # calls failing callee_read in a recording whose first difference is not a stack word
        self.first = ''       # the first word, as zx-fncheck says it
        self.first_value = ''  # the first where the reader finds a value
        self.first_callee = ''
        self.first_other = ''
        self.readers = collections.Counter()

    @property
    def leaking(self):
        return self.calls > 0 or self.callee > 0

    def word(self):
        """(stack address, offset, readable's value, the original's) of the first word, '' each when not said."""
        m = WORD.search(self.first_value or self.first)
        return m.groups() if m else ('', '', '', '')

    def text(self):
        first = self.first_value or self.first or self.first_callee
        kinds = []
        if self.calls:
            kinds.append('%d of %d calls (%d of a value), %d files' % (self.calls, self.recorded, self.value, self.files))
        if self.callee:
            kinds.append('callee: %d calls' % self.callee)
        readers = ', '.join('%s %s' % r for r, _ in self.readers.most_common(3))
        if len(self.readers) > 3:
            readers += ' and %d more' % (len(self.readers) - 3)
        return '%s %s %s %s: %s: %s%s' % (self.game, self.address, self.name or '?', self.status or '-',
                                          '; '.join(kinds), first[:260], ('; readers: ' + readers) if readers else '')


def stack_read(text):
    """A callee_read's first difference when it names a word of the stack: (the callee's name, its address), else
    None."""
    m = CALLEE.search(text or '')
    if m and (FRAME in text or int(m.group(3), 16) >= STACK_LOW):
        return m.group(2), m.group(1)
    return None

def read_lines(paths):
    """The lines' leaks by (game, address), and how many result lines came with an index and without."""
    leaks = {}
    names = {}
    with_index = without = 0
    for path in paths:
        with open(path) as f:
            for line in f:
                try:
                    d = json.loads(line)
                except ValueError:
                    continue
                kind = d.get('kind')
                if kind == 'coverage':
                    names[(d.get('game', 'ai'), d['address'])] = d.get('name', '')
                    continue
                if kind != 'result' or d.get('readable') != '1':
                    continue
                key = (d.get('game', 'ai'), d['address'])
                leak = leaks.get(key)
                if leak is None:
                    leak = leaks[key] = Leak(*key)
                leak.status = d.get('status', '')
                leak.recorded += int(d.get('recorded', '0') or 0)
                if int(d.get('frame_index', '-1') or -1) < 0:
                    without += 1
                else:
                    with_index += 1
                n = int(d.get('frame_residue_read', '0') or 0)
                if n:
                    v = int(d.get('frame_residue_read_value', '0') or 0)
                    first = d.get('first_residue_read', '')
                    leak.files += 1
                    leak.calls += n
                    leak.value += v
                    if not leak.first:
                        leak.first = first
                    if v and not leak.first_value:
                        leak.first_value = first
                    m = READER.search(first)
                    if m:
                        leak.readers[(m.group(1), m.group(2))] += 1
                c = int(d.get('callee_read', '0') or 0)
                # (a recording's line says its first difference alone: a file whose first is a word of the heap
                # may hold a stack word behind it, so such a file is counted apart, never as clean)
                reader = stack_read(d.get('first_callee_read', '')) if c else None
                if reader:
                    leak.callee += c
                    leak.readers[reader] += 1
                    if not leak.first_callee:
                        leak.first_callee = 'callee: ' + d.get('first_callee_read', '')
                elif c:
                    leak.other += c
                    if not leak.first_other:
                        leak.first_other = d.get('first_callee_read', '')
    for key, leak in leaks.items():
        leak.name = names.get(key, '')
    return leaks, with_index, without


def read_known(path):
    """The known list: {(game, address): the row's fields}."""
    known = {}
    if not os.path.exists(path):
        return known
    with open(path) as f:
        for line in f:
            if not line.strip() or line.startswith('#'):
                continue
            fields = line.rstrip('\n').split('\t')
            if len(fields) >= 2:
                known[(fields[0], fields[1].lower())] = fields
    return known


def write_known(path, leaking):
    with open(path, 'w') as f:
        f.write('# The readable bodies known to leave a stack word unlike the original where later code reads it\n'
                '# (stackleak.py check; docs/READABLE.md "How a function is proven"): game, address, name, the\n'
                '# first word when listed. A body not here that leaks fails the check; a row goes when its body\n'
                '# stores what the original stored.\n')
        for leak in sorted(leaking, key=lambda l: (l.game, l.address)):
            address, offset, mine, theirs = leak.word()
            said = ('%s %s' % (offset, address)).strip() or ('callee' if leak.callee else '')
            f.write('%s\t%s\t%s\t%s\n' % (leak.game, leak.address.lower(), leak.name or '?', said))


def order(leaking):
    return sorted(leaking, key=lambda l: (l.game, -l.value, -(l.calls + l.callee), l.address))


def summary(leaks, leaking):
    by_game = collections.Counter(l.game for l in leaks.values())
    out = []
    for game in sorted(by_game):
        mine = [l for l in leaking if l.game == game]
        out.append('%s: %d of %d readable functions leak (%d of a value, %d through a callee), %d calls' % (
            game, len(mine), by_game[game], sum(1 for l in mine if l.value), sum(1 for l in mine if l.callee),
            sum(l.calls + l.callee for l in mine)))
    return out


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = p.add_subparsers(dest='command', required=True)
    ls = sub.add_parser('list', help='every leaking body of the lines')
    ls.add_argument('lines', nargs='+')
    ls.add_argument('--tsv', metavar='OUT', help='the list as a table too: game, address, name, status, calls, '
                    'of a value, callee calls, recorded, files, word, offset, readable, original, readers')
    ck = sub.add_parser('check', help='the lines against the known list')
    ck.add_argument('lines', nargs='+')
    ck.add_argument('--known', default=KNOWN)
    ck.add_argument('--write-known', action='store_true')
    a = p.parse_args(argv)

    leaks, with_index, without = read_lines(a.lines)
    if without:
        print('stackleak: %d of %d result lines come from a replay with no index of leftover reads (frame_index -1): '
              'what their bodies leave in a frame that has returned is not seen, only what a callee reads of a live '
              'one. The whole check: fncheck_corpus.py run --frame-index DIR' % (without, with_index + without))
    if not with_index and a.command == 'check':
        return 2
    leaking = [l for l in leaks.values() if l.leaking]
    for line in summary(leaks, leaking):
        print('stackleak: ' + line)
    others = [l for l in leaks.values() if l.other]
    if others:
        print('stackleak: %d bodies fail callee_read in recordings whose first difference is not a stack word (%d calls): '
              'the replay fails them itself, and a stack word behind that first difference is not seen here' % (
                  len(others), sum(l.other for l in others)))
        if a.command == 'list':
            for leak in sorted(others, key=lambda l: (l.game, -l.other, l.address)):
                print('  %s %s %s: %d calls: %s' % (leak.game, leak.address, leak.name or '?', leak.other, leak.first_other[:200]))

    if a.command == 'list':
        for leak in order(leaking):
            print(leak.text())
        if a.tsv:
            with open(a.tsv, 'w') as f:
                for leak in order(leaking):
                    f.write('\t'.join([leak.game, leak.address, leak.name or '?', leak.status, str(leak.calls),
                                       str(leak.value), str(leak.callee), str(leak.recorded), str(leak.files)]
                                      + list(leak.word())
                                      + [' '.join('%s@%s' % r for r, _ in leak.readers.most_common())]) + '\n')
        return 0

    known = read_known(a.known)
    new = [l for l in leaking if (l.game, l.address.lower()) not in known]
    replayed = {(l.game, l.address.lower()) for l in leaks.values()}
    still = {(l.game, l.address.lower()) for l in leaking}
    gone = sorted(k for k in known if k in replayed and k not in still)
    for key in gone:
        print('stackleak: known and leaking no more (take its row out of %s): %s %s %s' % (
            os.path.basename(a.known), key[0], key[1], known[key][2] if len(known[key]) > 2 else ''))
    for leak in order(new):
        print('stackleak: NEW ' + leak.text())
    if a.write_known:
        write_known(a.known, leaking)
        print('stackleak: %s written: %d rows' % (a.known, len(leaking)))
        return 0
    if new:
        print('stackleak: FAIL: %d readable bodies leave a stack word unlike the original where later code reads it '
              'and are not in %s. Store what the original stores there (an ee::Local of the frame word: '
              'docs/READABLE.md), or say why the word is the same and add the row.' % (len(new), os.path.basename(a.known)))
        return 1
    print('stackleak: ok: %d leaking bodies, all known (%d known rows, %d leaking no more)' % (
        len(leaking), len(known), len(gone)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
