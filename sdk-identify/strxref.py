#!/usr/bin/env python3
"""Find the functions of a DOL that use a string: the way to name an SDK function by its panic or assert message.

    strxref.py main.dol REGEX [--funcs functions.txt] [--min-len 6]

Lists every string of the DOL's sections that matches REGEX with its address, then the code addresses that build that
address (`lis`+`addi`) and the function each lies in (function starts as identify.py's Target rebuilds them from
--funcs, one hexadecimal start per line, e.g. the gcrecomp recompiler's function list). Prints addresses and the
text of the strings only; nothing is stored.
"""
import argparse
import bisect
import re
import sys

import identify as idf


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dol")
    ap.add_argument("regex")
    ap.add_argument("--funcs", help="one hex function start per line")
    ap.add_argument("--min-len", type=int, default=6)
    args = ap.parse_args()
    dol = idf.read_dol(args.dol)
    starts = []
    if args.funcs:
        with open(args.funcs) as f:
            starts = [int(x, 16) for x in f if x.strip()]
    tgt = idf.Target(dol, starts)
    rx = re.compile(args.regex.encode())
    found = {}
    for o, a, s in dol.sections:
        if dol.in_text(a):
            continue
        for m in re.finditer(rb"[\x20-\x7e\n\t]{%d,}" % args.min_len, dol.data[o:o + s]):
            if rx.search(m.group(0)):
                found[a + m.start()] = m.group(0).decode("ascii", "replace").replace("\n", "\\n")
    # A reference may point into the string (a prefix such as "@@@ " is often skipped, or a pooled string is addressed
    # from a nearby base), so every address of the string counts.
    owner = {a + i: a for a, t in found.items() for i in range(len(t))}
    users = {}
    for ad, us in dol.addr_references(set(owner)).items():
        users.setdefault(owner[ad], []).extend(us)
    for a in sorted(found):
        print(f"0x{a:08X}  {found[a][:90]}")
        for u in sorted(users.get(a, [])):
            f = tgt.containing(u)
            print(f"      used at 0x{u:08X} in function 0x{f.addr:08X}" if f else f"      used at 0x{u:08X}")


if __name__ == "__main__":
    main()
