#!/usr/bin/env python3
"""stock_fit.py: which stock level fits which other game's player, measured.

Custom Freeplay lists every stock level of every set-up game for every player
(collection/maps.h stockLevels). A level made in another game is converted at
the start (collection/levels), and one that does not convert (over the target
game's budgets) is not listed. Converting all of them at every start of the
app would take seconds, so the list reads a table measured here once and
checked into the tree, collection/stock_fit.inc, with the digest of the
converter's sources it was measured with. A unit test (tests/src/
app_support_tests.cpp "stock levels: the fit table is the converter's") fails
when collection/levels has changed since: measure again.

    stock_fit.py measure --tool BUILD/runtime/zx-map-convert --ai DISC --dm2 DISC --bmx DISC [--out FILE]
        every stock level of each game converted for each other game's first
        slot with the tree's own converter (zx-map-convert convert, built
        from this tree), in a scratch folder that is removed; the table
        written to collection/stock_fit.inc (or --out). DISC is a game's
        PS2 disc as a folder (the one ASSETS is in).
    stock_fit.py digest
        the digest of collection/levels as it is now
    stock_fit.py check
        exit 1 when the table's digest is not the tree's

The digest: SHA-256 over collection/levels' files in name order, each as its
name, a zero byte and its bytes without carriage returns (a Windows checkout's
line ends do not change it).

Never commit what the tool writes from a disc but the table: the rest is the
disc's data.
"""
import argparse
import concurrent.futures
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LEVELS_DIR = os.path.join(ROOT, "collection", "levels")
TABLE = os.path.join(ROOT, "collection", "stock_fit.inc")

# Each game's stock levels (collection/maps.cpp kStockLevels has the same folders: the unit test compares).
STOCK = {
    "ai": "MOVIE CIVIC INDUST BRDWLK CANNERY HANGER MUSEUM TUT ZOO".split(),
    "dm2": "WOODWARD TRAINYAR SWAMPYTR COMMERCI GALLOON CLOVERLE DEVILSPE AIRPORT".split(),
    "bmx": "CHL_MULY CHL_DAM CHL_MNCO CHL_NASA CHL_SHEP CHL_SYRA CMP_RMPG CMP_ROOT".split(),
}
GAMES = ("ai", "dm2", "bmx")


def digest():
    h = hashlib.sha256()
    for name in sorted(os.listdir(LEVELS_DIR)):
        path = os.path.join(LEVELS_DIR, name)
        if not os.path.isfile(path):
            continue
        with open(path, "rb") as f:
            data = f.read().replace(b"\r", b"")
        h.update(name.encode("utf-8") + b"\0" + data)
    return h.hexdigest()


def table_digest():
    with open(TABLE, encoding="utf-8") as f:
        found = re.search(r'STOCK_FIT_DIGEST\("([0-9a-f]+)"\)', f.read())
    return found.group(1) if found else ""


def level_folder(disc, level):
    """The disc folder's ASSETS/LEVELS/<level>, any case; None without one."""
    at = disc
    for want in ("ASSETS", "LEVELS", level):
        names = {n.upper(): n for n in os.listdir(at)} if os.path.isdir(at) else {}
        if want not in names:
            return None
        at = os.path.join(at, names[want])
    return at


def convert(tool, game, folder, to, scratch):
    """(fits, level bytes, the converter's reason)"""
    out = tempfile.mkdtemp(prefix="%s-%s-" % (game, to), dir=scratch)
    try:
        run = subprocess.run([tool, "convert", "--game", game, folder, "--to", to, "--out", out],
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=600)
        size = 0
        for base, _, files in os.walk(out):
            size += sum(os.path.getsize(os.path.join(base, f)) for f in files if f.rsplit(".", 1)[-1].upper() in ("GEO", "INS", "DAT", "TXR"))
        if run.returncode == 0:
            return True, size, ""
        why = [line for line in run.stderr.strip().splitlines() if line.strip()]
        reason = why[-1] if why else "exit %d" % run.returncode
        return False, 0, reason.replace("zx-map-convert: ", "", 1)
    finally:
        shutil.rmtree(out, ignore_errors=True)


def measure(args):
    discs = {"ai": args.ai, "dm2": args.dm2, "bmx": args.bmx}
    jobs = []
    for game in GAMES:
        for level in STOCK[game]:
            folder = level_folder(discs[game], level)
            if folder is None:
                sys.exit("stock_fit: no ASSETS/LEVELS/%s in %s" % (level, discs[game]))
            for to in GAMES:
                if to != game:
                    jobs.append((game, level, to, folder))
    scratch = tempfile.mkdtemp(prefix="stock-fit-")
    try:
        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            results = list(pool.map(lambda j: convert(args.tool, j[0], j[3], j[2], scratch), jobs))
    finally:
        shutil.rmtree(scratch, ignore_errors=True)
    lines = [
        "// Made by tools/modding/stock_fit.py measure: not edited by hand. Which stock level converts for which other",
        "// game's player (collection/maps.h stockLevelFit), measured with the converter whose sources' digest is below",
        "// (collection/levels). A change there: measure again (the unit test says so).",
        "// STOCK_FIT(the level's game, its folder, the player's game, fits, the converted level files' bytes, why not)",
        'STOCK_FIT_DIGEST("%s")' % digest(),
    ]
    fits = 0
    for (game, level, to, _), (ok, size, why) in zip(jobs, results):
        fits += ok
        lines.append('STOCK_FIT("%s", "%s", "%s", %s, %d, "%s")' % (game, level, to, "true" if ok else "false", size,
                                                                 why.replace("\\", "\\\\").replace('"', '\\"')))
        print("%-4s %-9s -> %-4s %s" % (game, level, to, "fits (%d bytes)" % size if ok else "does not fit: " + why))
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    print("%d of %d pairs fit; %s written" % (fits, len(jobs), args.out))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    m = commands.add_parser("measure")
    m.add_argument("--tool", required=True)
    for game in GAMES:
        m.add_argument("--" + game, required=True)
    m.add_argument("--out", default=TABLE)
    m.add_argument("--jobs", type=int, default=6)
    commands.add_parser("digest")
    commands.add_parser("check")
    args = parser.parse_args()
    if args.command == "measure":
        measure(args)
    elif args.command == "digest":
        print(digest())
    else:
        now, table = digest(), table_digest()
        if now != table:
            sys.exit("stock_fit: collection/stock_fit.inc was measured with %s, collection/levels is %s now: measure again" % (table or "nothing", now))
        print("stock_fit: the table is the converter's (%s)" % now[:12])


if __name__ == "__main__":
    main()
