#!/usr/bin/env python3
"""List the functions whose code addresses a small-data variable: `OP rD, disp(r13)` or `(r2)` with r13/r2 + disp = ADDR.

    sdaxref.py main.dol ADDR [--funcs functions.txt]

r13 and r2 come from the entry code's `lis`/`ori` pairs (the last pair into r13 and r2 before the first call of `main`'s
caller); pass --r13/--r2 to override. A pooled string or a variable of the SDK that the compiler addresses through the
small-data base is found this way where strxref.py (lis+addi) finds nothing.
"""
import argparse
import bisect
import struct

import identify as idf


def find_base(dol, reg):
    """r13/r2 of the entry code: the `lis rR; ori rR,rR` pair near the start of the first text section."""
    o, a, s = dol.text[0]
    words = struct.unpack(">%dI" % (s // 4), dol.data[o:o + s - s % 4])
    out = None
    for i, w in enumerate(words[:len(words)]):
        if w >> 26 == 15 and (w >> 21) & 31 == reg and (w >> 16) & 31 == 0 and i + 1 < len(words):
            n = words[i + 1]
            if n >> 26 == 24 and (n >> 21) & 31 == reg and (n >> 16) & 31 == reg:
                out = ((w & 0xFFFF) << 16 | (n & 0xFFFF))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dol")
    ap.add_argument("addr")
    ap.add_argument("--funcs")
    ap.add_argument("--r13", type=lambda x: int(x, 0))
    ap.add_argument("--r2", type=lambda x: int(x, 0))
    args = ap.parse_args()
    dol = idf.read_dol(args.dol)
    want = int(args.addr, 0)
    bases = {13: args.r13 or find_base(dol, 13), 2: args.r2 or find_base(dol, 2)}
    starts = []
    if args.funcs:
        with open(args.funcs) as f:
            starts = [int(x, 16) for x in f if x.strip()]
    tgt = idf.Target(dol, starts)
    print("bases:", {k: hex(v) if v else None for k, v in bases.items()})
    for o, a, s in dol.text:
        words = struct.unpack(">%dI" % (s // 4), dol.data[o:o + s - s % 4])
        for i, w in enumerate(words):
            ra = (w >> 16) & 31
            if w >> 26 in (14, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 48, 49, 50, 51, 52, 53, 54, 55) and ra in bases and bases[ra]:
                disp = w & 0xFFFF
                disp -= (disp >> 15) << 16
                if (bases[ra] + disp) & 0xFFFFFFFF == want:
                    f = tgt.containing(a + 4 * i)
                    print(f"0x{a + 4 * i:08X} in function 0x{f.addr:08X}" if f else f"0x{a + 4 * i:08X}")


if __name__ == "__main__":
    main()
