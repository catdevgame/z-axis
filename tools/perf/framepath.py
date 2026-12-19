#!/usr/bin/env python3
"""Where a game frame's time goes, per thread, from a frame timeline trace (ps2/runtime/frame_trace.h).

    framepath.py FILE... [--from MS] [--to MS] [--tsv]

Record with ZX_FTRACE=<file> (from the start of the process, written after ZX_FTRACE_SECS) or with the
control channel (ZX_CONTROL: "ftrace start", "ftrace stop FILE"). For each file, over the vsyncs inside
[--from, --to] (ms from the trace's first event; default: all of it), in ms per game frame:

  EE     the game thread: its waits apart (idle until its next event: the frame's slack; for the VU1 and
         GS workers: drains and the buffer swap; disc opens and reads; file writes), the rest is game code
  VU1    the VIF1/VU1 worker's tasks
  GS     the GS worker's tasks (and its submits between them), and inside them what is not turning primitives into draws: GPU submits,
         fence waits, pipelines made, textures decoded, made and uploaded, targets loaded and written back,
         replacement pictures, waits for the backend's lock and for another thread's command buffer
  HOST   the window thread: the picture's latch, the swapchain acquire (the wait for the display), its
         submits, the rest of its loop
  other  every other thread that left marks (the texture stock, the pipeline thread)

and the frame's critical path: a paced game frame holds its rate while each of the three chains below
ends inside one frame period (16.7 ms at 60), each on a processor of its own:

  the EE's      game code + its waits for the workers (a drain makes the workers' time the EE's)
  the workers'  VU1 tasks + GS tasks (the GS worker makes the frame's picture at the buffer swap)
  the window's  latch + acquire + present, per display refresh

Game frames are the EE's buffer swaps (kSwapPosted), else its DISPFB writes with a new FBP, else the
display buffer changes the window saw, else guest vsyncs. --tsv: one line per file for a table.
"""
import bisect
import os
import re
import statistics
import struct
import sys

HEADER = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "ps2", "runtime", "frame_trace.h")


def kinds():
    body = re.search(r"enum Kind : uint16_t\s*\{(.*?)\};", open(HEADER).read(), re.S).group(1)
    names = [m.group(1) for m in re.finditer(r"^\s*(k\w+)\s*(?:=\s*1)?\s*,", body, re.M)]
    return {n: i + 1 for i, n in enumerate(names)}


K = kinds()
# begin kind -> end kind
PAIRS = {K["kTaskBegin"]: K["kTaskEnd"], K["kDrainBegin"]: K["kDrainEnd"], K["kSwapWaitBegin"]: K["kSwapWaitEnd"],
         K["kHostFrameBegin"]: K["kHostFrameEnd"], K["kGpuClaimBegin"]: K["kGpuClaimEnd"],
         K["kGpuSubmitBegin"]: K["kGpuSubmitEnd"], K["kGpuPassBegin"]: K["kGpuPassEnd"], K["kLatchBegin"]: K["kLatchEnd"]}
for _n in ("kUser1", "kUser2", "kUser3", "kUser4", "kUser5", "kUser6", "kUser7", "kUser8", "kPipelineCreate",
           "kTextureDecode", "kTargetLoad", "kTargetDownload", "kReplacementUpload", "kCpuDraw", "kMipCopy",
           "kBufferCreate", "kDiscOpen", "kDiscRead", "kFileWrite", "kEeIdle"):
    PAIRS[K[_n]] = K[_n] + 100
ENDS = {v: k for k, v in PAIRS.items()}
# What the GS worker's task time holds besides turning primitives into draws (label, begin kind).
GS_PARTS = [("GPU submits", "kGpuSubmitBegin"), ("fence waits", "kUser2"), ("pipelines made", "kPipelineCreate"),
            ("textures decoded", "kTextureDecode"), ("textures made", "kUser5"), ("uploads", "kUser6"),
            ("targets loaded", "kTargetLoad"), ("targets written back", "kTargetDownload"),
            ("replacement pictures", "kReplacementUpload"), ("CPU draws", "kCpuDraw"), ("mip copies", "kMipCopy"),
            ("buffers made", "kBufferCreate"), ("backend lock waits", "kUser4"), ("command buffer waits", "kGpuClaimBegin"),
            ("downloads", "kUser1"), ("gathers", "kUser8")]


def load(path):
    data = open(path, "rb").read()
    ev = [struct.unpack_from("<qIHH", data, o) for o in range(0, len(data) - 15, 16)]
    ev.sort(key=lambda e: e[0])
    return ev


def spans_of(ev):
    """(thread, begin kind) -> outermost [begin ns, end ns, arg] spans, in time order."""
    out, state = {}, {}
    for ns, t, kind, a in ev:
        if kind in PAIRS:
            st = state.setdefault((t, kind), [0, 0, 0])
            if st[0] == 0:
                st[1], st[2] = ns, a
            st[0] += 1
        elif kind in ENDS:
            st = state.get((t, ENDS[kind]))
            if st and st[0] > 0:
                st[0] -= 1
                if st[0] == 0:
                    out.setdefault((t, ENDS[kind]), []).append((st[1], ns, st[2]))
    return out


def clip(spans, lo, hi):
    """ns of the spans inside [lo, hi)."""
    if not spans:
        return 0
    starts = [s for s, _, _ in spans]
    j = max(0, bisect.bisect_left(starts, lo) - 1)
    total = 0
    while j < len(spans) and spans[j][0] < hi:
        s, e, _ = spans[j]
        if e > lo:
            total += min(e, hi) - max(s, lo)
        j += 1
    return total


def union(lists):
    """The spans of several lists merged into one sorted list without overlaps."""
    out = []
    for s, e, _ in sorted(x for spans in lists for x in spans):
        if out and s <= out[-1][1]:
            if e > out[-1][1]:
                out[-1] = (out[-1][0], e, 0)
        else:
            out.append((s, e, 0))
    return out


def overlap(a, b, lo, hi):
    """ns inside [lo, hi) that are in a span of a and in one of b (both sorted, b without overlaps)."""
    total = 0
    starts = [s for s, _, _ in b]
    for s, e, _ in a:
        s, e = max(s, lo), min(e, hi)
        if e <= s:
            continue
        j = max(0, bisect.bisect_left(starts, s) - 1)
        while j < len(b) and b[j][0] < e:
            total += max(0, min(e, b[j][1]) - max(s, b[j][0]))
            j += 1
    return total


def count(spans, lo, hi):
    return sum(1 for s, _, _ in spans if lo <= s < hi)


def q(values, p):
    v = sorted(values)
    return v[min(len(v) - 1, int(p * len(v)))] if v else 0.0


def analyse(path, lo_ms, hi_ms):
    ev = load(path)
    if not ev:
        return None
    t0 = ev[0][0]
    names = {}
    for ns, th, kind, arg in ev:
        if kind == K["kTaskBegin"]:
            names.setdefault(th, "VU1" if arg == 1 else "GS")
        elif kind in (K["kSwapPosted"], K["kVsync"], K["kEeIdle"]):
            names.setdefault(th, "EE")
        elif kind == K["kHostFrameBegin"]:
            names.setdefault(th, "HOST")
    by = {v: k for k, v in names.items()}
    ee, vu, gs, host = by.get("EE"), by.get("VU1"), by.get("GS"), by.get("HOST")
    lo = t0 + int(lo_ms * 1e6) if lo_ms is not None else t0
    hi = t0 + int(hi_ms * 1e6) if hi_ms is not None else ev[-1][0]
    vs = [ns for ns, t, k, a in ev if k == K["kVsync"] and lo <= ns <= hi]
    if len(vs) >= 2:
        lo, hi = vs[0], vs[-1]  # whole vsyncs
    sp = spans_of(ev)
    get = lambda th, kind: sp.get((th, K[kind]), []) if th is not None else []

    # Game frames.
    swaps = [ns for ns, t, k, a in ev if k == K["kSwapPosted"] and lo <= ns <= hi]
    how = "the EE's buffer swaps"
    if len(swaps) < 2:
        swaps, last = [], None
        for ns, t, k, a in ev:
            if k == K["kDisplayWrite"]:
                if a != last and lo <= ns <= hi:
                    swaps.append(ns)
                last = a
        how = "the EE's DISPFB writes"
    flips = sum(1 for ns, t, k, a in ev if k == K["kFlipSeen"] and lo <= ns <= hi)
    if len(swaps) < 2:
        # (the window's own count of new pictures, and guest vsyncs as the frames' edges: a latch is a refresh late)
        swaps, how = vs, "guest vsyncs" + (f"; the window saw {flips} new pictures" if flips else "")
    frames = max(1, flips if how.startswith("guest") and flips else len(swaps) - 1)
    span_ns = hi - lo
    secs = span_ns / 1e9
    r = {"file": path, "secs": secs, "vsyncs": max(0, len(vs) - 1), "frames": frames, "how": how,
         "fps": frames / secs if secs else 0.0, "threads": names}
    per = lambda ns: ns / 1e6 / frames  # ms per game frame

    # EE.
    idle = clip(get(ee, "kEeIdle"), lo, hi)
    drains = get(ee, "kDrainBegin")
    drain_vu = clip([s for s in drains if s[2] == 1], lo, hi)
    drain_gs = clip([s for s in drains if s[2] != 1], lo, hi)
    swapw = clip(get(ee, "kSwapWaitBegin"), lo, hi)
    disc = clip(get(ee, "kDiscOpen"), lo, hi) + clip(get(ee, "kDiscRead"), lo, hi)
    fwrite = clip(get(ee, "kFileWrite"), lo, hi)
    r["ee"] = {"idle": per(idle), "drain_vu1": per(drain_vu), "drain_gs": per(drain_gs), "swap_wait": per(swapw),
               "disc": per(disc), "file_write": per(fwrite),
               "code": per(span_ns - idle - drain_vu - drain_gs - swapw - disc - fwrite),
               "drains": count(drains, lo, hi) / frames}
    # The workers.
    r["vu1"] = per(clip(get(vu, "kTaskBegin"), lo, hi))
    # (the worker also submits between tasks, when its queue runs dry: busy is its tasks and everything marked)
    gs_tasks = get(gs, "kTaskBegin")
    gs_marked = union([get(gs, kind) for _, kind in GS_PARTS])
    gs_busy = union([gs_tasks, gs_marked])
    gs_task = clip(gs_busy, lo, hi)
    parts = {}
    for label, kind in GS_PARTS:
        ns = clip(get(gs, kind), lo, hi)
        if ns:
            parts[label] = (per(ns), count(get(gs, kind), lo, hi) / frames)
    r["gs"] = {"tasks": per(gs_task), "parts": parts,
               "draws": per(gs_task - clip(gs_marked, lo, hi)),
               "passes": count(get(gs, "kGpuPassBegin"), lo, hi) / frames,
               "submits": count(get(gs, "kGpuSubmitBegin"), lo, hi) / frames}
    # The window thread.
    hf = get(host, "kHostFrameBegin")
    nhost = max(1, count(hf, lo, hi))
    r["host"] = {"per_sec": count(hf, lo, hi) / secs if secs else 0.0,
                 "latch": clip(get(host, "kLatchBegin"), lo, hi) / 1e6 / nhost,
                 "acquire": clip(get(host, "kUser1"), lo, hi) / 1e6 / nhost,
                 "submit": clip(get(host, "kGpuSubmitBegin"), lo, hi) / 1e6 / nhost,
                 "lock": clip(get(host, "kUser4"), lo, hi) / 1e6 / nhost,
                 "pipelines": clip(get(host, "kPipelineCreate"), lo, hi) / 1e6 / nhost,
                 "frame": clip(union([hf, get(host, "kUser1")]), lo, hi) / 1e6 / nhost}
    # Other threads' marked work.
    others = {}
    for (th, kind), spans in sp.items():
        if th in names:
            continue
        ns = clip(spans, lo, hi)
        if ns:
            label = next((n for n, v in K.items() if v == kind), str(kind))
            others[f"thread {th} {label}"] = per(ns)
    r["others"] = others

    # Per game frame: the EE's chain and the workers' chain (distribution, for "steady").
    eeIdle, eeDisc = get(ee, "kEeIdle"), get(ee, "kDiscOpen") + get(ee, "kDiscRead")
    eeDisc.sort()
    vuT, gsT = get(vu, "kTaskBegin"), gs_busy
    wall, eechain, workers = [], [], []
    for a, b in zip(swaps, swaps[1:]):
        wall.append((b - a) / 1e6)
        eechain.append((b - a - clip(eeIdle, a, b) - clip(eeDisc, a, b)) / 1e6)
        workers.append((clip(vuT, a, b) + clip(gsT, a, b)) / 1e6)
    r["dist"] = {"wall": wall, "ee": eechain, "workers": workers}
    return r


def text(r):
    out = []
    d = r["dist"]
    out.append(f"{r['file']}: {r['secs']:.1f} s, {r['vsyncs']} guest vsyncs, {r['frames']} game frames ({r['how']}): "
               f"{r['fps']:.1f} game frames a second; threads {r['threads']}")
    e = r["ee"]
    out.append("  ms per game frame")
    out.append(f"  EE    game code {e['code']:.2f} | waits: for the VU1 worker {e['drain_vu1']:.2f}, for the GS worker {e['drain_gs']:.2f} "
               f"({e['drains']:.1f} drains a frame), at the buffer swap {e['swap_wait']:.2f}, disc {e['disc']:.2f}, "
               f"file writes {e['file_write']:.2f} | idle (slack) {e['idle']:.2f}")
    out.append(f"  VU1   tasks {r['vu1']:.2f}")
    g = r["gs"]
    parts = ", ".join(f"{label} {v:.2f} ({n:.1f}x)" for label, (v, n) in sorted(g["parts"].items(), key=lambda kv: -kv[1][0]))
    out.append(f"  GS    busy {g['tasks']:.2f}: primitives into draws {g['draws']:.2f}"
               + (f"; {parts}" if parts else "") + f" | {g['passes']:.1f} passes, {g['submits']:.1f} submits a frame")
    h = r["host"]
    out.append(f"  HOST  {h['per_sec']:.1f} loops a second, ms per loop: frame {h['frame']:.2f} = latch {h['latch']:.2f}, "
               f"swapchain acquire {h['acquire']:.2f}, submits {h['submit']:.2f}, backend lock {h['lock']:.2f}, "
               f"pipelines {h['pipelines']:.2f}, the rest {h['frame'] - h['latch'] - h['acquire'] - h['submit'] - h['lock'] - h['pipelines']:.2f}")
    for label, v in sorted(r["others"].items(), key=lambda kv: -kv[1]):
        if v >= 0.005:
            out.append(f"  other {label} {v:.2f}")
    if d["wall"]:
        line = lambda name, v: f"{name} median {statistics.median(v):.2f} p99 {q(v, .99):.2f} max {max(v):.2f}"
        out.append("  per game frame, ms: " + line("wall", d["wall"]) + " | " + line("the EE's chain (code + waits for the workers)", d["ee"])
                   + " | " + line("the workers' chain (VU1 + GS tasks)", d["workers"]))
        period = statistics.median(d["wall"])
        over = sum(1 for v in d["wall"] if v > 1.5 * period)
        out.append(f"  frames longer than 1.5 periods ({1.5 * period:.1f} ms): {over} of {len(d['wall'])}; "
                   f"room at the median: the EE's chain {period - statistics.median(d['ee']):.2f} ms, "
                   f"the workers' {period - statistics.median(d['workers']):.2f} ms of {period:.2f}")
    return "\n".join(out)


TSV = ["file", "game frames/s", "EE code", "EE waits VU1", "EE waits GS", "EE swap wait", "EE disc", "EE idle", "VU1 tasks",
       "GS tasks", "GS draws", "GS submits ms", "GS fence waits", "HOST loops/s", "HOST frame ms", "HOST acquire",
       "frame wall p50", "p99", "max", "EE chain p50", "p99", "workers chain p50", "p99"]


def tsv(r):
    e, g, h, d = r["ee"], r["gs"], r["host"], r["dist"]
    part = lambda label: g["parts"].get(label, (0.0, 0.0))[0]
    med = lambda v: statistics.median(v) if v else 0.0
    cells = [r["file"], r["fps"], e["code"], e["drain_vu1"], e["drain_gs"], e["swap_wait"], e["disc"], e["idle"], r["vu1"],
             g["tasks"], g["draws"], part("GPU submits"), part("fence waits"), h["per_sec"], h["frame"], h["acquire"],
             med(d["wall"]), q(d["wall"], .99), max(d["wall"] or [0.0]), med(d["ee"]), q(d["ee"], .99),
             med(d["workers"]), q(d["workers"], .99)]
    return "\t".join(c if isinstance(c, str) else f"{c:.2f}" for c in cells)


def main(argv):
    files, lo, hi, as_tsv = [], None, None, False
    i = 1
    while i < len(argv):
        if argv[i] == "--from":
            lo = float(argv[i + 1]); i += 2
        elif argv[i] == "--to":
            hi = float(argv[i + 1]); i += 2
        elif argv[i] == "--tsv":
            as_tsv = True; i += 1
        else:
            files.append(argv[i]); i += 1
    if not files:
        print(__doc__)
        return 2
    if as_tsv:
        print("\t".join(TSV))
    for f in files:
        r = analyse(f, lo, hi)
        if r is None:
            print(f"{f}: empty")
            continue
        print(tsv(r) if as_tsv else text(r))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
