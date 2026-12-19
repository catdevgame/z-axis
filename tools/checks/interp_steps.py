#!/usr/bin/env python3
"""How evenly the game's time moves on the display with Frame Interpolation on, from a run's ZX_INTERP_LOG file.

    interp_steps.py LOG [--from SECONDS] [--to SECONDS] [--pattern N]

The log has a line for every refresh that interpolates (runtime/frame_interpolation.cpp): the latch in ms, its
display time in vblank ticks, the shown frame's tick, the next frame's (0: none), where between them the picture
is and what was shown ("between"; "again": the pair's last picture between once more; or why the frame was
shown as it is).

The game time a refresh shows is shown + t * (next - shown), in ticks (a tick is one frame of a game at 60). An
eye that follows a moving thing sees it where a straight line through those times puts it, so the measure is how
far the shown times are from the best straight line over each quarter second: `off line` in game frames (RMS),
for what was shown and for the same refreshes with every picture between left out (`frames only`: what the
display shows with the setting off, a frame later). Steps: the change of game time from one refresh to the next,
as a share of the mean step: 0 is a picture shown twice, 1 an even step.
"""
import argparse
import math
import sys
from collections import Counter


def off_line(times, values, window_ms=250.0):
    """RMS distance of values from the best straight line over each window of the run."""
    total, count, start = 0.0, 0, 0
    while start < len(times):
        end = start
        while end < len(times) and times[end] - times[start] < window_ms:
            end += 1
        n = end - start
        if n >= 8:
            ts, vs = times[start:end], values[start:end]
            mt, mv = sum(ts) / n, sum(vs) / n
            den = sum((t - mt) ** 2 for t in ts)
            slope = sum((t - mt) * (v - mv) for t, v in zip(ts, vs)) / den if den else 0.0
            total += sum((v - (mv + slope * (t - mt))) ** 2 for t, v in zip(ts, vs))
            count += n
        start = end
    return math.sqrt(total / count) if count else 0.0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("log")
    ap.add_argument("--from", dest="first", type=float, default=0.0, help="seconds into the log")
    ap.add_argument("--to", dest="last", type=float, default=1e9)
    ap.add_argument("--pattern", type=int, default=0, help="print the first N refreshes of the range")
    args = ap.parse_args()

    rows = []
    for line in open(args.log):
        p = line.split()
        if len(p) != 6:
            continue
        ms, tick, shown, nxt, t, what = float(p[0]), float(p[1]), int(p[2]), int(p[3]), float(p[4]), p[5]
        if not args.first * 1000.0 <= ms < args.last * 1000.0:
            continue
        rows.append((ms, tick, shown, nxt, t, what))
    if len(rows) < 16:
        print("too few refreshes in the range")
        return 1

    times = [r[0] for r in rows]
    # ("again": the pair's last picture between shown once more, no new one made)
    shown = [r[2] + r[4] * (r[3] - r[2]) if r[5] in ("between", "again") else float(r[2]) for r in rows]
    frames = [float(r[2]) for r in rows]
    span = (times[-1] - times[0]) / 1000.0
    game = (rows[-1][2] - rows[0][2]) / span if span > 0 else 0.0
    made = len({r[2] for r in rows})
    what = Counter(r[5] for r in rows)
    steps = [b - a for a, b in zip(shown, shown[1:])]
    mean = sum(steps) / len(steps)
    rel = [s / mean for s in steps] if mean > 0 else []
    repeated = sum(1 for s in rel if s < 0.1)
    back = sum(1 for s in rel if s < -0.1)
    big = sum(1 for s in rel if s > 1.75)
    dev = math.sqrt(sum((s - 1.0) ** 2 for s in rel) / len(rel)) if rel else 0.0
    # (how far behind the display time the shown time is: the next frame not there when its time came)
    behind = [r[1] - s for r, s in zip(rows, shown)]
    print(f"{len(rows)} refreshes in {span:.1f} s ({len(rows) / span:.1f}/s), game ticks {game:.1f}/s, "
          f"frames shown {made / span:.1f}/s")
    print("shown: " + " ".join(f"{k}={v} ({100.0 * v / len(rows):.1f}%)" for k, v in what.most_common()))
    print(f"off line (game frames, RMS): shown {off_line(times, shown):.3f} | frames only {off_line(times, frames):.3f}")
    print(f"steps: uneven {dev:.2f} (0 even) | repeated {100.0 * repeated / len(rel):.1f}% | "
          f"over 1.75x {100.0 * big / len(rel):.1f}% | backward {100.0 * back / len(rel):.1f}%")
    print(f"behind the display time (ticks): mean {sum(behind) / len(behind):.2f} max {max(behind):.2f}")
    for r, s in list(zip(rows, shown))[: args.pattern]:
        print(f"  {r[0]:9.2f} ms  display {r[1]:10.3f}  {r[2]} -> {r[3]}  t={r[4]:.2f}  shows {s:10.3f}  {r[5]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
