#!/usr/bin/env python3
"""What a start waited on, second by second, from a frame timeline trace (ps2/runtime/frame_trace.h).

    coldstart.py FILE [--step SECONDS] [--top N]

Record with ZX_FTRACE=<file> (from the start of the process; ZX_FTRACE_SECS=<n> for its length). For each
step of the trace (5 s by default): guest vsyncs and window loops a second, and the seconds each thread spent
in each marked kind of work or wait (disc opens and reads, pipelines made, textures decoded, made and
uploaded, buffers made, GPU submits, fence waits, the swapchain acquire, the EE's waits for the workers and
its idle time). Then the totals per thread and kind with the longest single span, and the N longest spans.
A start that crawls shows here whether its time went to the disc, to GPU objects or to a wait on another
thread: time no mark covers is the thread's own code (or the thread kept off the processor).
"""
import sys

import framepath as fp

LABEL = {"kTaskBegin": "worker task", "kDrainBegin": "wait for a worker", "kSwapWaitBegin": "wait at the buffer swap",
         "kHostFrameBegin": "window loop", "kGpuClaimBegin": "wait for a command buffer", "kGpuSubmitBegin": "GPU submit",
         "kGpuPassBegin": "pass recorded", "kLatchBegin": "picture latch", "kUser1": "swapchain acquire / download",
         "kUser2": "fence wait", "kUser3": "command buffer acquire", "kUser4": "backend lock wait", "kUser5": "texture made",
         "kUser6": "upload", "kUser7": "materialize", "kUser8": "gather", "kPipelineCreate": "pipeline made",
         "kTextureDecode": "texture decoded", "kTargetLoad": "target loaded", "kTargetDownload": "target written back",
         "kReplacementUpload": "replacement picture", "kCpuDraw": "CPU draw", "kMipCopy": "mip copy",
         "kBufferCreate": "buffer made", "kDiscOpen": "disc open", "kDiscRead": "disc read", "kFileWrite": "file write",
         "kEeIdle": "idle"}
# (spans that hold others: left out of the per-step lines unless nothing else explains the time)
OUTER = {"kTaskBegin", "kHostFrameBegin", "kGpuPassBegin"}


def main(argv):
    files, step, top = [], 5.0, 12
    i = 1
    while i < len(argv):
        if argv[i] == "--step":
            step = float(argv[i + 1]); i += 2
        elif argv[i] == "--top":
            top = int(argv[i + 1]); i += 2
        else:
            files.append(argv[i]); i += 1
    if len(files) != 1:
        print(__doc__)
        return 2
    ev = fp.load(files[0])
    if not ev:
        print("empty")
        return 1
    K = fp.K
    name_of = {v: k for k, v in K.items()}
    names = {}
    for ns, th, kind, arg in ev:
        if kind == K["kTaskBegin"]:
            names.setdefault(th, "VU1" if arg == 1 else "GS")
        elif kind in (K["kSwapPosted"], K["kVsync"], K["kEeIdle"]):
            names.setdefault(th, "EE")
        elif kind == K["kHostFrameBegin"]:
            names.setdefault(th, "HOST")
    who = lambda th: names.get(th, f"t{th}")
    sp = fp.spans_of(ev)
    t0, t1 = ev[0][0], ev[-1][0]
    print(f"{files[0]}: {len(ev)} events, {t0 / 1e9:.1f} s to {t1 / 1e9:.1f} s after the process started; threads "
          + ", ".join(f"{t}={n}" for t, n in sorted(names.items())))
    vs = [ns for ns, t, k, a in ev if k == K["kVsync"]]
    hosts = [ns for ns, t, k, a in ev if k == K["kHostFrameBegin"]]
    print(f"\nper {step:g} s: guest vsyncs/s, window loops/s, then seconds per thread and kind (0.05 s and over)")
    lo = int(t0 // int(step * 1e9)) * int(step * 1e9)
    while lo < t1:
        hi = lo + int(step * 1e9)
        cells = []
        for (th, kind), spans in sorted(sp.items(), key=lambda kv: (who(kv[0][0]), kv[0][1])):
            label = name_of[kind]
            if label in OUTER:
                continue
            s = fp.clip(spans, lo, hi) / 1e9
            if s >= 0.05:
                cells.append(f"{who(th)} {LABEL.get(label, label)} {s:.2f}")
        nv = sum(1 for v in vs if lo <= v < hi) / step
        nh = sum(1 for v in hosts if lo <= v < hi) / step
        print(f"  {lo / 1e9:6.0f} s  vsyncs {nv:5.1f}  loops {nh:6.1f}  | " + "; ".join(cells))
        lo = hi
    print("\ntotals: thread, kind, count, seconds, longest ms")
    rows = []
    for (th, kind), spans in sp.items():
        total = sum(e - s for s, e, _ in spans) / 1e9
        rows.append((total, who(th), LABEL.get(name_of[kind], name_of[kind]), len(spans), max(e - s for s, e, _ in spans) / 1e6))
    for total, w, label, n, longest in sorted(rows, reverse=True):
        if total >= 0.01:
            print(f"  {w:5s} {label:30s} {n:8d} {total:9.2f} {longest:10.1f}")
    print(f"\nthe {top} longest spans that hold no other (ms, at s, thread, kind, arg)")
    inner = []
    for (th, kind), spans in sp.items():
        if name_of[kind] in OUTER or name_of[kind] == "kEeIdle":
            continue
        inner += [((e - s) / 1e6, s / 1e9, who(th), LABEL.get(name_of[kind], name_of[kind]), a) for s, e, a in spans]
    for ms, at, w, label, a in sorted(inner, reverse=True)[:top]:
        print(f"  {ms:10.1f} {at:8.2f} {w:5s} {label} {a}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
