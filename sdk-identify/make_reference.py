#!/usr/bin/env python3
"""Turn a named main.dol (addr,name CSV plus the source unit of each name) into the symbols.txt and splits.txt that
identify.py reads as a --reference. For a game whose names came from this tool (tos-recomp/symbols/<ID>.matches.tsv)
rather than from a decompilation project.

    make_reference.py --dol main.dol --csv ID.csv --matches ID.matches.tsv --out-prefix ref/ID

Writes <prefix>.symbols.txt and <prefix>.splits.txt. A name is kept when the matches file gives it a dolphin/* unit
(hand names, unit "manual", have none and are left out); its size is the function body Target rebuilds from the
named addresses, so the references of a decompilation project and of this script look the same to identify.py.
"""
import argparse
import csv
import sys

import identify as idf


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dol", required=True)
    ap.add_argument("--csv", required=True)
    ap.add_argument("--matches", required=True)
    ap.add_argument("--out-prefix", required=True)
    args = ap.parse_args()

    unit_of = {}
    with open(args.matches) as f:
        for row in csv.DictReader(f, delimiter="\t"):
            if row["unit"].startswith("dolphin/"):
                unit_of[int(row["address"], 16)] = row["unit"]
    names = {}
    with open(args.csv) as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            if line:
                a, n = line.split(",")
                names[int(a, 16)] = n.strip()
    named = sorted(a for a in names if a in unit_of)
    tgt = idf.Target(idf.read_dol(args.dol), named)
    syms, spans = [], []
    for a in named:
        fn = tgt.by_addr.get(a)
        if fn is None or len(fn.words) < 1:
            continue
        size = 4 * len(fn.words)
        syms.append((names[a], a, size))
        if spans and spans[-1][0] == unit_of[a]:
            spans[-1][2] = a + size
        else:
            spans.append([unit_of[a], a, a + size])
    with open(args.out_prefix + ".symbols.txt", "w") as f:
        for n, a, s in syms:
            f.write(f"{n} = .text:0x{a:08X}; // type:function size:0x{s:X}\n")
    with open(args.out_prefix + ".splits.txt", "w") as f:
        for u, s, e in spans:
            f.write(f"{u}:\n\t.text       start:0x{s:08X} end:0x{e:08X}\n\n")
    print(f"{len(syms)} functions in {len(spans)} unit spans", file=sys.stderr)


if __name__ == "__main__":
    main()
