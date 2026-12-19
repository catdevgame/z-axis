#!/usr/bin/env python3
"""Which share of the Steam survey's graphics cards holds 60, from one card's measured GPU time.

    surveyshare.py CARDS.tsv --ref MARK LABEL=MS... [--budget MS]

CARDS.tsv: a row per card of the survey with the columns card, share_percent, g3d_mark, g3d_low, g3d_high
(PassMark's G3D mark; a generic name, "Intel UHD Graphics", has only a low and a high pick). --ref: the mark of
the card the times were measured on. LABEL=MS: a setting and its GPU ms per game frame there ("3x=0.9").

A card's time is estimated as MS * MARK / its own mark, and it holds 60 when that is inside the budget (default
13.3 ms: 16.7 less a fifth for the frames heavier than the median). Two bounds are printed: the low one takes the
generic names at their low pick and counts the survey's "Other" as not holding, the high one takes them at their
high pick and leaves "Other" out of the sum. Then the slowest card that holds, and the time on the cards where the
slowest 5, 10 and 25 % of players end.

The error: G3D is one number for a whole card, measured on other work than this renderer's; integrated graphics
share their memory with the processor and do worse than their mark as the pixels grow. Read a share as good to
several points, and a card within a third of the budget as undecided. The processor's side is not in it.
"""
import csv
import sys


def number(text):
    text = (text or "").strip()
    return float(text) if text else None


def main(argv):
    path, ref, budget, settings = None, None, 13.3, []
    i = 1
    while i < len(argv):
        if argv[i] == "--ref":
            ref = float(argv[i + 1]); i += 2
        elif argv[i] == "--budget":
            budget = float(argv[i + 1]); i += 2
        elif "=" in argv[i]:
            label, ms = argv[i].rsplit("=", 1)
            settings.append((label, float(ms))); i += 1
        else:
            path = argv[i]; i += 1
    if not path or not ref or not settings:
        print(__doc__)
        return 2
    cards, other = [], 0.0  # (low mark, high mark, share, name)
    for row in csv.DictReader(open(path, encoding="utf-8"), delimiter="\t"):
        share, mark = number(row["share_percent"]) or 0.0, number(row["g3d_mark"])
        low = mark or number(row["g3d_low"])
        high = mark or number(row["g3d_high"])
        if low and high:
            cards.append((low, high, share, row["card"]))
        else:
            other += share
    known = sum(c[2] for c in cards)
    cards.sort()
    ends = {}
    for pick in (0, 1):
        total = 0.0
        for card in sorted(cards, key=lambda c: c[pick]):
            before, total = total, total + card[2]
            for percent in (5, 10, 25):
                if before < percent / 100 * known <= total:
                    ends.setdefault(percent, []).append(card[pick])
    print(f"{len(cards)} cards hold {known:.1f} % of the survey, {other:.1f} % have no mark; budget {budget:g} ms of GPU a frame")
    print("setting\tGPU ms measured\tmark needed\tholds 60, low %\thigh %\tslowest card that holds\t"
          + "\t".join(f"ms where the slowest {p} % end" for p in sorted(ends)))
    for label, ms in settings:
        need = ms * ref / budget
        low = 100 * sum(c[2] for c in cards if c[0] >= need) / (known + other)
        high = 100 * sum(c[2] for c in cards if c[1] >= need) / known
        slowest = next((c[3] for c in cards if c[0] >= need), "none")
        times = "\t".join(f"{ms * ref / ends[p][1]:.1f} to {ms * ref / ends[p][0]:.1f}" for p in sorted(ends))
        print(f"{label}\t{ms:g}\t{need:.0f}\t{low:.1f}\t{high:.1f}\t{slowest}\t{times}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
