#!/usr/bin/env python3
"""eetime.py: emulated EE time of two runs of one input, side by side (docs/READABLE.md "EE time").

Generated code charges 32 EE cycles at every branch back and 8 at every call it dispatches; a readable body
charges the 8s only. Emulated time decides when vsyncs fall, so at the PS2's clock (no ZX_EE_SCALE) the defaults
and ZX_READABLE=off take different vsyncs for the same work. The gate judges logic at 4096x and does not see it.
This tool measures it from two runs made with ZX_EE_TIME=<prefix> (ps2/ee/profile.cpp: <prefix>.vsync.tsv, the
cycles charged in every vsync; with ZX_EE_TIME_FUNCTIONS=1 <prefix>.fn.tsv, each function's own charges;
<prefix>.on.tsv, the readable functions switched on) and a state log with the game's frame counter (career_ab.py
run's state.log; the counter is its `level frame` field).

  eetime.py check OFF ON [--to TICK]       the time check: the cycles charged in every vsync, one side against the
                                           other. Exit 0 only when every vsync to TICK (default: the last both have)
                                           was charged the same; else the first vsync that differs and the gap.
  eetime.py cycles OFF ON [--from T --to T]  charged cycles a vsync, both sides: totals, the share of branches back,
                                           the vsyncs over the PS2's budget (4,915,249 cycles a vsync)
  eetime.py frames STATE.log FIELD         the game's frames against vsyncs: each level's first frame (the counter's
                                           restarts), vsyncs a frame, the frames that took more than one
  eetime.py drift OFF_STATE ON_STATE FIELD [--at 3600,36000]
                                           the same input on both sides: where each level starts, and how many game
                                           frames each side has run that many vsyncs into its longest level
  eetime.py top OFF [ON] [-n 20]
                                           the functions by cycles not charged: what OFF's run charged at the branches
                                           back of each function's own code (exact with ZX_READABLE=off: every call
                                           goes through the function table), kept to the functions ON's run had readable
                                           (its on.tsv; without ON every function)

OFF and ON are the ZX_EE_TIME prefixes of the two runs.
"""
import argparse
import collections
import re
import sys

VSYNC_CYCLES = 4915249  # 16,667 us of the EE's 294,912,000 Hz (EeScheduler.cpp kVBlankPeriodCycles)


def vsyncs(prefix):
    """{tick: (ee_cycle, charged, charged_loops)}"""
    rows = {}
    with open(prefix + '.vsync.tsv') as f:
        next(f)
        for line in f:
            p = line.split('\t')
            if len(p) == 4:
                rows[int(p[0])] = (int(p[1]), int(p[2]), int(p[3]))
    return rows


def functions(prefix):
    """{address: (readable, calls, charged, charged_loops)}"""
    rows = {}
    with open(prefix + '.fn.tsv') as f:
        next(f)
        for line in f:
            p = line.split('\t')
            if len(p) == 5:
                rows[int(p[0], 16)] = (int(p[1]), int(p[2]), int(p[3]), int(p[4]))
    return rows


def switched_on(prefix):
    """{address: name}"""
    rows = {}
    with open(prefix + '.on.tsv') as f:
        for line in f:
            p = line.rstrip('\n').split('\t')
            if len(p) == 2:
                rows[int(p[0], 16)] = p[1]
    return rows


def frame_lines(path, field):
    """[(tick, value)] at every change of the field."""
    field = field.lower().replace('0x', '')
    out = []
    last = None
    pattern = re.compile(r'\[state\] tick=(\d+) .*?\b' + field + r'=([0-9a-f]+)')
    with open(path, errors='replace') as f:
        for line in f:
            m = pattern.match(line)
            if m:
                value = int(m.group(2), 16)
                if value != last:
                    out.append((int(m.group(1)), value))
                    last = value
    return out


def levels(changes):
    """The stretches in which the counter runs: [(first tick, [(tick, value)...])], one per restart of the counter."""
    out = []
    current = None
    previous = None
    for tick, value in changes:
        if previous is None or value < previous or (value > previous + 4 and previous == 0):
            current = []
            out.append(current)
        current.append((tick, value))
        previous = value
    return [(level[1][0] if len(level) > 1 else level[0][0], level) for level in out if len(level) > 1]


def cmd_check(args):
    a, b = vsyncs(args.off), vsyncs(args.on)
    last = min(max(a), max(b))
    if args.to:
        last = min(last, args.to)
    differing = [t for t in sorted(a) if t <= last and t in b and a[t][1:] != b[t][1:]]
    total_a = sum(a[t][1] for t in a if t <= last)
    total_b = sum(b[t][1] for t in b if t <= last)
    print('time check to vsync %d: OFF charged %s cycles, ON %s (%.1f%% of OFF); %d of %d vsyncs differ' %
          (last, format(total_a, ','), format(total_b, ','), 100.0 * total_b / max(1, total_a), len(differing), last))
    if differing:
        t = differing[0]
        print('first at vsync %d: OFF %d (%d at branches back), ON %d (%d)' % (t, a[t][1], a[t][2], b[t][1], b[t][2]))
        return 1
    print('PASS: every vsync was charged the same')
    return 0


def cmd_cycles(args):
    for label, prefix in (('OFF', args.off), ('ON', args.on)):
        rows = vsyncs(prefix)
        ticks = [t for t in sorted(rows) if (args.frm or 0) <= t <= (args.to or 1 << 62)]
        charged = sorted(rows[t][1] for t in ticks)
        total = sum(charged)
        loops = sum(rows[t][2] for t in ticks)
        over = sum(1 for c in charged if c > VSYNC_CYCLES * 0.98)
        n = len(charged)
        print('%s %s: vsyncs %d..%d (%d): charged %s cycles (%s at branches back, %.1f%%); a vsync: median %s, p90 %s, '
              'p99 %s, max %s; %d vsyncs charged the whole budget (%d cycles)' %
              (label, prefix.split('/')[-1], ticks[0], ticks[-1], n, format(total, ','), format(loops, ','),
               100.0 * loops / max(1, total), format(charged[n // 2], ','), format(charged[n * 9 // 10], ','),
               format(charged[n * 99 // 100], ','), format(charged[-1], ','), over, VSYNC_CYCLES))
    return 0


def describe_frames(changes):
    found = levels(changes)
    lines = []
    for start, level in found:
        gaps = collections.Counter()
        slow = []
        for (t0, v0), (t1, v1) in zip(level, level[1:]):
            if v1 == v0 + 1:
                gaps[t1 - t0] += 1
                if t1 - t0 > 1 and v0 > 0:
                    slow.append((t0, t1 - t0))
        lines.append('  level from vsync %d: %d frames to vsync %d; vsyncs a frame %s; %d frames over one vsync after the first%s' %
                     (start, level[-1][1], level[-1][0], dict(sorted(gaps.items())), len(slow),
                      (': ' + ' '.join('%d+%d' % s for s in slow[:24]) + (' ...' if len(slow) > 24 else '')) if slow else ''))
    return found, lines


def cmd_frames(args):
    found, lines = describe_frames(frame_lines(args.state, args.field))
    print('%s: %d levels' % (args.state, len(found)))
    print('\n'.join(lines))
    return 0


def frames_at(level, start, offset):
    """The counter's value `offset` vsyncs after the level's first frame (None past its end)."""
    value = None
    for tick, v in level:
        if tick - start > offset:
            return value
        value = v
    return value if level[-1][0] - start >= offset else None


def cmd_drift(args):
    sides = []
    for label, path in (('OFF', args.off), ('ON', args.on)):
        found, lines = describe_frames(frame_lines(path, args.field))
        print('%s %s: %d levels' % (label, path, len(found)))
        print('\n'.join(lines))
        sides.append(found)
    if not sides[0] or not sides[1]:
        print('no level on one side')
        return 1
    # (the longest stretch on each side: the front end counts frames too)
    (a_start, a), (b_start, b) = [max(found, key=lambda level: len(level[1])) for found in sides]
    print('the longest level starts at vsync %d (OFF), %d (ON): ON %+d vsyncs' % (a_start, b_start, b_start - a_start))
    for offset in [int(x) for x in args.at.split(',')]:
        fa, fb = frames_at(a, a_start, offset), frames_at(b, b_start, offset)
        if fa is None or fb is None:
            print('  %d vsyncs in: past the end of the level on %s' % (offset, 'OFF' if fa is None else 'ON'))
        else:
            print('  %d vsyncs in (%.0f s): frame %d (OFF), %d (ON): ON %+d frames' % (offset, offset / 59.94, fa, fb, fb - fa))
    return 0


def not_charged(off_prefix, on_prefix):
    """[(loop cycles, address, name, calls)] of OFF's run, for the functions ON's run had readable, largest first;
    the totals (all functions' loop cycles, those functions', all cycles)."""
    off = functions(off_prefix)
    names = switched_on(on_prefix) if on_prefix else None
    rows = []
    total_loops = sum(r[3] for r in off.values())
    total = sum(r[2] for r in off.values())
    for address, (_, calls, charged, loops) in off.items():
        if loops and (names is None or address in names):
            rows.append((loops, address, names.get(address, '') if names else '', calls))
    rows.sort(reverse=True)
    return rows, total_loops, sum(r[0] for r in rows), total


def cmd_top(args):
    rows, total_loops, kept, total = not_charged(args.off, args.on)
    whole = sum(v[1] for v in vsyncs(args.off).values())
    print('OFF charged %s cycles in all; %s (%.1f%%) inside the calls counted (the rest: functions entered before the '
          'first vsync, the scheduler\'s own dispatches)' % (format(whole, ','), format(total, ','), 100.0 * total / max(1, whole)))
    names = {}
    if args.names:
        with open(args.names) as f:
            for line in f:
                p = line.rstrip('\n').split('\t')
                if len(p) >= 2:
                    try:
                        names[int(p[0], 16)] = p[1]
                    except ValueError:
                        pass
    print('OFF charged %s cycles, %s of them at branches back (%.1f%%); %s at the branches back of the %d functions %s' %
          (format(total, ','), format(total_loops, ','), 100.0 * total_loops / max(1, total), format(kept, ','), len(rows),
           'ON runs readable (%.1f%% of the loop cycles: not charged with the defaults)' % (100.0 * kept / max(1, total_loops))
           if args.on else 'with any'))
    running = 0
    print('rank\taddress\tname\tcalls\tloop_cycles\tcycles_a_call\tshare\tcumulative')
    for i, (loops, address, name, calls) in enumerate(rows[:args.n]):
        running += loops
        print('%d\t0x%08x\t%s\t%d\t%d\t%.1f\t%.1f%%\t%.1f%%' % (i + 1, address, name or names.get(address, ''), calls, loops,
                                                             loops / max(1, calls), 100.0 * loops / max(1, kept),
                                                             100.0 * running / max(1, kept)))
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    c = sub.add_parser('check'); c.add_argument('off'); c.add_argument('on'); c.add_argument('--to', type=int)
    c = sub.add_parser('cycles'); c.add_argument('off'); c.add_argument('on')
    c.add_argument('--from', dest='frm', type=int); c.add_argument('--to', type=int)
    c = sub.add_parser('frames'); c.add_argument('state'); c.add_argument('field')
    c = sub.add_parser('drift'); c.add_argument('off'); c.add_argument('on'); c.add_argument('field')
    c.add_argument('--at', default='3600,36000')
    c = sub.add_parser('top'); c.add_argument('off'); c.add_argument('on', nargs='?')
    c.add_argument('-n', type=int, default=20); c.add_argument('--names')
    args = ap.parse_args()
    return {'check': cmd_check, 'cycles': cmd_cycles, 'frames': cmd_frames, 'drift': cmd_drift,
            'top': cmd_top}[args.cmd](args)


if __name__ == '__main__':
    sys.exit(main())
