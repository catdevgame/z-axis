#!/usr/bin/env python3
"""The two level converters held to one result: the app's (collection/levels, through zx-map-convert) and the
tooling's Python chain (zge_level_gltf.py export, then ai_level_convert.py, dm2_level_convert.py or
bmx_level_convert.py convert) run on the same level folders, every file each writes compared byte for byte
(docs/CUSTOM-LEVELS.md "Two converters, one result").

    python3 -I level_parity.py discs --tool BUILD/zx-map-convert --work DIR [--out TABLE.tsv] [--jobs 3]
                               [--ai DIR] [--ai-xbox DIR] [--dm2 DIR] [--bmx DIR] [--only GAME:LEVEL ...] [--py DIR]
        every stock level of each game (the level folders of the discs' copies: tools/paths.env's data folders, or
        the ASSETS/LEVELS folders given) converted for each other game by both; a row a pair: both results, the
        files equal and different, the bytes, the files that differ. Exit 1 when a pair differs: one converter
        converts what the other refuses, a file's bytes differ, or a converter stops without a refusal (a crash).
        Reads the level folders, writes under --work only, and removes each pair's files when its row is written
        (they are the disc's data; --keep leaves them).
    python3 -I level_parity.py pair --tool BUILD/zx-map-convert --work DIR --game GAME FOLDER --to GAME [--py DIR]
        one level folder for one game, its row printed and its files kept under --work (cxx/, py/)
    python3 -I level_parity.py build-tool --out FILE [--cxx c++]
        zx-map-convert built on its own (no CMake, no game code), with the flag the app's build gives the
        converter's sources (ps2/CMakeLists.txt ZX_FP_NO_CONTRACT: a product and a sum each rounded on its own)

--tool is the build's zx-map-convert (ninja -C BUILD zx-map-convert) or build-tool's. --py is another tree's
tools/modding, for a measurement of that tree's Python chain. The slots are each game's first (TUT, WOODWARD,
CHL_MULY), the ones a converted map goes to unless it names another. The same comparison on a small level of no disc
is made_up_level.py's, in zx-tests and level_parity_test.py.

Python 3.12+ (the converters' sum() and math.dist: collection/levels/arithmetic.h has that version's), standard
library only.
"""
import argparse
import concurrent.futures
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
GAMES = ("ai", "dm2", "bmx")
SLOT = {"ai": "TUT", "dm2": "WOODWARD", "bmx": "CHL_MULY"}
# the Python converter of each target game and the option its slot goes by
CONVERTER = {"ai": ("ai_level_convert.py", "--slot"), "dm2": ("dm2_level_convert.py", "--level"), "bmx": ("bmx_level_convert.py", "--slot")}
TIMEOUT = 1800   # seconds a converter may take on one level


def run(command, log):
    """The command's exit code (124: over TIMEOUT), its output in `log`."""
    with open(log, "w") as f:
        try:
            return subprocess.run(command, stdout=f, stderr=subprocess.STDOUT, timeout=TIMEOUT).returncode
        except subprocess.TimeoutExpired:
            f.write("\nlevel_parity.py: stopped after %d s\n" % TIMEOUT)
            return 124


def need_python():
    if sys.version_info < (3, 12):
        raise SystemExit("level_parity.py: Python 3.12 or later: sum() and math.dist round otherwise before it")


def export_command(py, game, folder, model):
    return [sys.executable, "-I", os.path.join(py, "zge_level_gltf.py"), "export", "--game", game, folder, "--out", model]


def convert_command(py, to, model, out):
    script, option = CONVERTER[to]
    return [sys.executable, "-I", os.path.join(py, script), "convert", model, "--out", out, option, SLOT[to]]


def checked(command, log):
    """run(), which must succeed."""
    code = run(command, log)
    if code != 0:
        with open(log, errors="replace") as f:
            raise RuntimeError("%s: exit %d: %s" % (" ".join(command), code, f.read()[-2000:]))


def python_export(py, game, folder, model, log):
    checked(export_command(py, game, folder, model), log)


def python_convert(py, to, model, out, log):
    checked(convert_command(py, to, model, out), log)


def last_line(log):
    try:
        lines = [l.strip() for l in open(log, errors="replace").read().splitlines() if l.strip()]
    except OSError:
        return ""
    return lines[-1][:200].replace("\t", " ") if lines else ""


def tree(folder):
    """relative path -> size of every file under a folder."""
    out = {}
    for base, _dirs, names in os.walk(folder):
        for n in names:
            path = os.path.join(base, n)
            out[os.path.relpath(path, folder).replace(os.sep, "/")] = os.path.getsize(path)
    return out


def same_bytes(a, b):
    with open(a, "rb") as fa, open(b, "rb") as fb:
        while True:
            x, y = fa.read(1 << 20), fb.read(1 << 20)
            if x != y:
                return False
            if not x:
                return True


def first_difference(a, b):
    x, y = open(a, "rb").read(), open(b, "rb").read()
    for i in range(min(len(x), len(y))):
        if x[i] != y[i]:
            return i
    return min(len(x), len(y))


class Row:
    """One level for one game: what each converter did and how their files compare."""
    COLUMNS = ("game", "level", "to", "cxx", "python", "equal", "different", "cxx_bytes", "python_bytes", "verdict", "note")

    def __init__(self, game, level, to):
        self.game, self.level, self.to = game, level, to
        self.cxx = self.python = "-"
        self.equal = self.different = self.cxx_bytes = self.python_bytes = 0
        self.verdict, self.note = "", ""

    def cells(self):
        return [str(getattr(self, c)) for c in self.COLUMNS]

    def agrees(self):
        return self.verdict in ("EQUAL", "BOTH REFUSE")


def compare(row, cxx_dir, py_dir):
    a, b = tree(cxx_dir) if row.cxx == "ok" else {}, tree(py_dir) if row.python == "ok" else {}
    row.cxx_bytes, row.python_bytes = sum(a.values()), sum(b.values())
    notes = []
    for rel in sorted(set(a) | set(b)):
        if rel not in a or rel not in b:
            row.different += 1
            notes.append("%s only %s" % (rel.rsplit("/", 1)[-1], "C++" if rel in a else "Python"))
        elif a[rel] == b[rel] and same_bytes(os.path.join(cxx_dir, rel), os.path.join(py_dir, rel)):
            row.equal += 1
        else:
            row.different += 1
            notes.append("%s %d B against %d B, first at byte %d" %
                         (rel.rsplit("/", 1)[-1], a[rel], b[rel], first_difference(os.path.join(cxx_dir, rel), os.path.join(py_dir, rel))))
    if "crashed" in row.python or row.cxx.startswith("failed"):
        row.verdict = "CRASHED"   # no refusal with a reason: a fault in that converter
    elif row.cxx != "ok" and row.python != "ok":
        row.verdict = "BOTH REFUSE"
    elif row.cxx != row.python:
        row.verdict = "ONE CONVERTS"
    else:
        row.verdict = "DIFFERENT" if row.different else "EQUAL"
    return notes


def one_level(tool, py, game, folder, targets, work, keep, mark=""):
    """The rows of one level folder for the target games (mark: after the level's name in its rows)."""
    level = os.path.basename(folder.rstrip("/")).upper()
    base = os.path.join(work, "%s-%s" % (game, level))
    os.makedirs(base, exist_ok=True)
    model = os.path.join(base, "model.gltf")
    exported = run(export_command(py, game, folder, model), os.path.join(base, "export.log"))
    rows = []
    for to in targets:
        row = Row(game, level + mark, to)
        cxx_dir, py_dir = os.path.join(base, to, "cxx"), os.path.join(base, to, "py")
        for d in (cxx_dir, py_dir):
            shutil.rmtree(d, ignore_errors=True)
        os.makedirs(os.path.join(base, to), exist_ok=True)
        cxx_log, py_log = os.path.join(base, to, "cxx.log"), os.path.join(base, to, "py.log")
        code = run([tool, "convert", "--game", game, folder, "--to", to, "--slot", SLOT[to], "--out", cxx_dir], cxx_log)
        row.cxx = "ok" if code == 0 else "refused" if code == 1 else "failed %d" % code
        notes = []
        if row.cxx != "ok":
            notes.append("C++: " + last_line(cxx_log))
        if exported != 0:
            crashed = "Traceback" in open(os.path.join(base, "export.log"), errors="replace").read()
            row.python = "export crashed" if crashed else "export refused"
            notes.append("Python: " + last_line(os.path.join(base, "export.log")))
        else:
            code = run(convert_command(py, to, model, py_dir), py_log)
            crashed = code != 0 and "Traceback" in open(py_log, errors="replace").read()
            row.python = "ok" if code == 0 else "crashed" if crashed else "refused"
            if row.python != "ok":
                notes.append("Python: " + last_line(py_log))
        notes += compare(row, cxx_dir, py_dir)
        row.note = "; ".join(notes)
        if not keep:
            shutil.rmtree(cxx_dir, ignore_errors=True)
            shutil.rmtree(py_dir, ignore_errors=True)
        rows.append(row)
    if not keep:   # the model's images and buffer with it: the disc's data
        for name in os.listdir(base):
            path = os.path.join(base, name)
            if os.path.isfile(path) and not name.endswith(".log"):
                os.remove(path)
    return rows


def level_folders(root):
    """The level folders of an ASSETS/LEVELS folder: each with its own <NAME>.GEO."""
    out = []
    if root and os.path.isdir(root):
        for name in sorted(os.listdir(root)):
            folder = os.path.join(root, name)
            if os.path.isdir(folder) and any(f.upper() == name.upper() + ".GEO" for f in os.listdir(folder)):
                out.append(folder)
    return out


def default_roots():
    sys.path.insert(0, os.path.join(HERE, ".."))   # (tools/: zpaths.py)
    import zpaths
    levels = os.path.join("ASSETS", "LEVELS")
    return {"ai": os.path.join(zpaths.AI_DATA, "recomp", "disc-root", levels),
            "ai-xbox": os.path.join(zpaths.AI_DATA, "dist", ".xbox-converted", levels),
            "dm2": os.path.join(zpaths.DM2_DATA, "disc", levels),
            "bmx": os.path.join(zpaths.BMX_DATA, "disc", levels)}


def print_table(rows, out):
    lines = ["\t".join(Row.COLUMNS)] + ["\t".join(r.cells()) for r in rows]
    if out:
        with open(out, "w") as f:
            f.write("\n".join(lines) + "\n")
    for line in lines:
        print(line)
    verdicts = {}
    for r in rows:
        verdicts[r.verdict] = verdicts.get(r.verdict, 0) + 1
    converting = [r for r in rows if r.cxx == "ok" or r.python == "ok"]
    print("level_parity: %d pairs: %s; of the %d that convert, %d byte-equal in every file (%d files equal, %d different)" %
          (len(rows), ", ".join("%d %s" % (n, v) for v, n in sorted(verdicts.items())), len(converting),
           sum(r.verdict == "EQUAL" for r in rows), sum(r.equal for r in rows), sum(r.different for r in rows)))
    return 0 if all(r.agrees() for r in rows) else 1


def cmd_discs(args):
    roots = default_roots() if not (args.ai or args.dm2 or args.bmx or args.ai_xbox) else {}
    for name, given in (("ai", args.ai), ("ai-xbox", args.ai_xbox), ("dm2", args.dm2), ("bmx", args.bmx)):
        if given:
            roots[name] = given
    jobs = []
    for name in ("ai", "ai-xbox", "dm2", "bmx"):
        game = name.split("-")[0]
        for folder in level_folders(roots.get(name)):
            level = os.path.basename(folder).upper()
            if args.only and "%s:%s" % (name, level) not in args.only and "%s:%s" % (game, level) not in args.only:
                continue
            jobs.append((game, folder, os.path.join(args.work, name), " (Xbox)" if name == "ai-xbox" else ""))
    if not jobs:
        raise SystemExit("level_parity.py: no level folder found (--ai, --dm2, --bmx: ASSETS/LEVELS folders)")
    tool, py = os.path.abspath(args.tool), os.path.abspath(args.py)
    rows = []
    with concurrent.futures.ThreadPoolExecutor(max(1, args.jobs)) as pool:
        for got in pool.map(lambda j: one_level(tool, py, j[0], j[1], [g for g in GAMES if g != j[0]], j[2], args.keep, j[3]), jobs):
            rows += got
            for r in got:
                print("%s %s -> %s: %s" % (r.game, r.level, r.to, r.verdict), file=sys.stderr, flush=True)
    return print_table(rows, args.out)


def cmd_pair(args):
    rows = one_level(os.path.abspath(args.tool), os.path.abspath(args.py), args.game, os.path.abspath(args.folder), [args.to],
                     args.work, True)
    return print_table(rows, None)


def tool_command(cxx, root, out, flags=("-ffp-contract=off",)):
    """zx-map-convert's sources compiled on their own, as the app's build compiles the converter (flags: other ones)."""
    levels = os.path.join(root, "collection", "levels")
    sources = sorted(os.path.join(levels, f) for f in os.listdir(levels) if f.endswith(".cpp"))
    return [cxx, "-std=c++20", "-O2", *flags, "-I", root] + sources + [os.path.join(HERE, "map_convert.cpp"), "-o", out]


def cmd_build_tool(args):
    root = os.path.abspath(os.path.join(HERE, "..", ".."))
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    return subprocess.run(tool_command(args.cxx, root, os.path.abspath(args.out)), timeout=TIMEOUT).returncode


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    d = sub.add_parser("discs")
    p = sub.add_parser("pair")
    for q in (d, p):
        q.add_argument("--tool", required=True, help="zx-map-convert (the build's, or build-tool's)")
        q.add_argument("--work", required=True, help="a scratch folder: the converters' files and logs")
        q.add_argument("--py", default=HERE, help="the tools/modding whose Python converters run (default: this one)")
    d.add_argument("--out", help="the table as a .tsv")
    d.add_argument("--jobs", type=int, default=3)
    d.add_argument("--keep", action="store_true", help="keep the converters' files (the disc's data: never commit them)")
    d.add_argument("--only", nargs="*", help="GAME:LEVEL pairs (ai:MOVIE dm2:WOODWARD) instead of every level")
    for name in ("ai", "ai-xbox", "dm2", "bmx"):
        d.add_argument("--" + name, help="an ASSETS/LEVELS folder of %s's levels" % name)
    d.set_defaults(run=cmd_discs)
    p.add_argument("--game", required=True, choices=GAMES)
    p.add_argument("folder")
    p.add_argument("--to", required=True, choices=GAMES)
    p.set_defaults(run=cmd_pair)
    b = sub.add_parser("build-tool")
    b.add_argument("--out", required=True)
    b.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    b.set_defaults(run=cmd_build_tool)
    args = parser.parse_args(argv)
    if args.command != "build-tool":
        need_python()
    return args.run(args)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
