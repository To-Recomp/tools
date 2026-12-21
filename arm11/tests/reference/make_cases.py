#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes the source of tests/e2e_cases.txt: the functions (assembly text, one instruction family each) and the inputs of the cases.
Usage: make_cases.py > ../e2e_cases.txt && reference.py fill ../e2e_cases.txt   (the second step assembles and records the expected outputs)

File format:
  fn <name> arm|thumb          a function; the instruction lines that follow are `<encoding> | <assembly>` (the encoding is filled in)
  case <fn> | <inputs> [| -> <expected>]
Inputs and expected values are `rN=HEX`, `sN=HEX`, `fpscr=HEX`, flags `n= z= c= v= q=` (0/1), `ge=HEX`, `m:ADDR=HEX` (word stored before),
`d:ADDR` (dump the word after; the expected side has `d:ADDR=HEX`). Registers and flags not listed in the expected values must be unchanged.
Function k is placed at 0x00101000 + 0x100*k.
"""
import itertools
import struct
import sys

out = []
names = set()


def fn(name, mode, *asm):
    assert name not in names, name
    names.add(name)
    out.append("fn %s %s" % (name, mode))
    for a in asm:
        out.append("  " + a)
    out.append("  bx lr")


def case(name, **kw):
    out.append("case %s | %s" % (name, " ".join(tokens(kw))))


def tokens(kw):
    toks = []
    for k, v in kw.items():
        if k.startswith("m_"):
            toks.append("m:%08x=%x" % (int(k[2:], 16), v))
        elif k.startswith("d_"):
            toks.append("d:%08x" % int(k[2:], 16))
        elif k == "vfp":
            toks.append("vfp")
        else:
            toks.append("%s=%x" % (k, v))
    return toks


def cases(name, rows):
    for r in rows:
        case(name, **r)


def comment(s):
    out.append("")
    out.append("# " + s)


def f32(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def f64(x):
    u = struct.unpack("<Q", struct.pack("<d", x))[0]
    return u & 0xFFFFFFFF, u >> 32


V = [0, 1, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x12345678, 0x0000FFFF, 0xFFFF0000, 0x80008001, 0x00FF00FF]
FL = [dict(c=0), dict(c=1)]

out.append("# Test cases for the generated code, one instruction family per function. Written by reference/make_cases.py, expected values recorded")
out.append("# and re-checked by reference/reference.py (Unicorn, ARM1176). See the header of reference/make_cases.py for the format.")

# ---- data processing ----------------------------------------------------------------------------------------------------
comment("data processing, immediate and register operands, with and without S")
for op in ["add", "sub", "rsb", "adc", "sbc", "rsc", "and", "orr", "eor", "bic"]:
    for s in ["", "s"]:
        fn("dp_%s%s_reg" % (op, s), "arm", "%s%s r0, r1, r2" % (op, s))
        rows = []
        for a, b in [(0, 0), (1, 1), (5, 3), (3, 5), (0x7FFFFFFF, 1), (0x80000000, 1), (0x80000000, 0x80000000), (0xFFFFFFFF, 1), (0xFFFFFFFF, 0xFFFFFFFF), (0x12345678, 0x0F0F0F0F)]:
            for c in (0, 1):
                rows.append(dict(r1=a, r2=b, c=c))
        cases("dp_%s%s_reg" % (op, s), rows)
    fn("dp_%s_imm" % op, "arm", "%ss r0, r1, #0xff000000" % op)
    cases("dp_%s_imm" % op, [dict(r1=a, c=c) for a in (0, 0x80000000, 0x12345678, 0xFFFFFFFF) for c in (0, 1)])
    fn("dp_%s_imm_small" % op, "arm", "%ss r0, r1, #7" % op)
    cases("dp_%s_imm_small" % op, [dict(r1=a, c=c) for a in (0, 7, 0x80000000, 0xFFFFFFFF) for c in (0, 1)])
for op in ["tst", "teq", "cmp", "cmn"]:
    fn("dp_%s_reg" % op, "arm", "%s r1, r2" % op)
    cases("dp_%s_reg" % op, [dict(r1=a, r2=b, c=c) for a, b in [(0, 0), (1, 2), (2, 1), (0x80000000, 1), (0x7FFFFFFF, 0xFFFFFFFF), (0xFFFFFFFF, 1)] for c in (0, 1)])
    fn("dp_%s_imm" % op, "arm", "%s r1, #0x80000000" % op)
    cases("dp_%s_imm" % op, [dict(r1=a, c=c) for a in (0, 0x80000000, 0x7FFFFFFF) for c in (0, 1)])
for op in ["mov", "mvn"]:
    for s in ["", "s"]:
        fn("dp_%s%s_imm" % (op, s), "arm", "%s%s r0, #0xc0000034" % (op, s))
        cases("dp_%s%s_imm" % (op, s), [dict(c=c, n=n) for c in (0, 1) for n in (0, 1)])
        fn("dp_%s%s_imm0" % (op, s), "arm", "%s%s r0, #0" % (op, s))
        cases("dp_%s%s_imm0" % (op, s), [dict(c=c) for c in (0, 1)])

comment("shifter operand: immediate shifts, with S for the carry-out of logical operations")
for sh, amts in [("lsl", [1, 4, 31]), ("lsr", [1, 4, 31, 32]), ("asr", [1, 4, 31, 32]), ("ror", [1, 4, 31])]:
    for amt in amts:
        nm = "shift_%s%d" % (sh, amt)
        fn(nm, "arm", "movs r0, r1, %s #%d" % (sh, amt), "adds r3, r1, r1, %s #%d" % (sh, amt))
        cases(nm, [dict(r1=v, c=c) for v in (0, 1, 0x80000000, 0x80000001, 0xFFFFFFFF, 0x12345678) for c in (0, 1)])
fn("shift_rrx", "arm", "movs r0, r1, rrx", "orrs r3, r2, r1, rrx")
cases("shift_rrx", [dict(r1=v, r2=0x10, c=c) for v in (0, 1, 0x80000000, 3) for c in (0, 1)])
for sh in ["lsl", "lsr", "asr", "ror"]:
    nm = "shift_reg_%s" % sh
    fn(nm, "arm", "movs r0, r1, %s r2" % sh, "eors r3, r1, r1, %s r2" % sh, "add r4, r1, r1, %s r2" % sh)
    cases(nm, [dict(r1=v, r2=a, c=c) for v in (1, 0x80000001, 0xFFFFFFFF, 0x12345678) for a in (0, 1, 4, 31, 32, 33, 64, 0x100, 0x101, 0xFF) for c in (0, 1)])
fn("shift_pc_reads", "arm", "mov r0, pc", "add r1, pc, #4", "sub r2, pc, #8", "mov r3, pc, lsl #1", "ldr r4, [pc, #-8]", "str pc, [r13, #-4]", "ldr r5, [r13, #-4]")
case("shift_pc_reads", d_310000=0)

comment("condition codes: every condition against every N Z C V combination")
conds = ["eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al"]
for cc in conds:
    fn("cond_%s" % cc, "arm", "mov%s r0, #1" % cc, "add%s r1, r1, #2" % cc)
    cases("cond_%s" % cc, [dict(n=n, z=z, c=c, v=v, r0=0, r1=10) for n in (0, 1) for z in (0, 1) for c in (0, 1) for v in (0, 1)])

# ---- multiplies ---------------------------------------------------------------------------------------------------------
comment("multiplies")
M = [(0, 0), (1, 1), (3, 5), (0xFFFFFFFF, 1), (0xFFFFFFFF, 0xFFFFFFFF), (0x80000000, 2), (0x7FFFFFFF, 0x7FFFFFFF), (0x12345678, 0x9ABCDEF0), (0x8000, 0x8000)]
fn("mul", "arm", "mul r0, r1, r2")
cases("mul", [dict(r1=a, r2=b) for a, b in M])
fn("muls", "arm", "muls r0, r1, r2")
cases("muls", [dict(r1=a, r2=b, c=c, v=1) for a, b in M for c in (0, 1)])
fn("mla", "arm", "mla r0, r1, r2, r3")
cases("mla", [dict(r1=a, r2=b, r3=0x11111111) for a, b in M])
fn("mlas", "arm", "mlas r0, r1, r2, r3")
cases("mlas", [dict(r1=a, r2=b, r3=0xFFFFFFFF) for a, b in M])
for op in ["umull", "umlal", "smull", "smlal"]:
    for s in ["", "s"]:
        nm = op + s
        fn(nm, "arm", "%s%s r0, r3, r1, r2" % (op, s))
        cases(nm, [dict(r1=a, r2=b, r0=0x89ABCDEF, r3=0x00000001, c=1, v=1) for a, b in M])
fn("umaal", "arm", "umaal r0, r3, r1, r2")
cases("umaal", [dict(r1=a, r2=b, r0=0xFFFFFFFF, r3=0xFFFFFFFF) for a, b in M])
for x in "bt":
    for y in "bt":
        fn("smla%s%s" % (x, y), "arm", "smla%s%s r0, r1, r2, r3" % (x, y))
        cases("smla%s%s" % (x, y), [dict(r1=a, r2=b, r3=c3) for a, b in [(0x00010002, 0x00030004), (0xFFFF8000, 0x7FFF8000), (0x80008000, 0x80008000)] for c3 in (0, 0x7FFFFFFF, 0x80000000)])
        fn("smul%s%s" % (x, y), "arm", "smul%s%s r0, r1, r2" % (x, y))
        cases("smul%s%s" % (x, y), [dict(r1=a, r2=b) for a, b in [(0x00010002, 0x00030004), (0xFFFF8000, 0x7FFF8000), (0x80008000, 0x80008000)]])
        fn("smlal%s%s" % (x, y), "arm", "smlal%s%s r0, r3, r1, r2" % (x, y))
        cases("smlal%s%s" % (x, y), [dict(r1=a, r2=b, r0=0xFFFFFFF0, r3=0x00000001) for a, b in [(0x00010002, 0x00030004), (0xFFFF8000, 0x7FFF8000)]])
for y in "bt":
    fn("smlaw%s" % y, "arm", "smlaw%s r0, r1, r2, r3" % y)
    cases("smlaw%s" % y, [dict(r1=a, r2=b, r3=c3) for a, b in [(0x12345678, 0x00030004), (0x80000000, 0x8000FFFF), (0x7FFFFFFF, 0x7FFF7FFF)] for c3 in (0, 0x7FFFFFFF)])
    fn("smulw%s" % y, "arm", "smulw%s r0, r1, r2" % y)
    cases("smulw%s" % y, [dict(r1=a, r2=b) for a, b in [(0x12345678, 0x00030004), (0x80000000, 0x8000FFFF), (0x7FFFFFFF, 0x7FFF7FFF)]])
D = [(0x00020003, 0x00050007), (0xFFFF8000, 0x7FFF8000), (0x80008000, 0x80008000), (0x12345678, 0x9ABCDEF0)]
for nm in ["smlad", "smladx", "smlsd", "smlsdx"]:
    fn(nm, "arm", "%s r0, r1, r2, r3" % nm)
    # no 0x80000000 accumulator: QEMU sets Q when the sum of the two products alone overflows, the ARM ARM only when the total does
    cases(nm, [dict(r1=a, r2=b, r3=c3) for a, b in D for c3 in (0, 0x7FFFFFFF, 1)])
for nm in ["smuad", "smuadx", "smusd", "smusdx"]:
    fn(nm, "arm", "%s r0, r1, r2" % nm)
    cases(nm, [dict(r1=a, r2=b) for a, b in D])
for nm in ["smlald", "smlaldx", "smlsld", "smlsldx"]:
    fn(nm, "arm", "%s r0, r3, r1, r2" % nm)
    cases(nm, [dict(r1=a, r2=b, r0=0xFFFFFFF0, r3=1) for a, b in D])
for nm in ["smmla", "smmlar", "smmls", "smmlsr"]:
    fn(nm, "arm", "%s r0, r1, r2, r3" % nm)
    cases(nm, [dict(r1=a, r2=b, r3=c3) for a, b in [(0x12345678, 0x9ABCDEF0), (0x80000000, 0x80000000), (0xFFFFFFFF, 3), (0x7FFFFFFF, 0x7FFFFFFF)] for c3 in (0, 0x12345678, 0xFFFFFFFF)])
for nm in ["smmul", "smmulr"]:
    fn(nm, "arm", "%s r0, r1, r2" % nm)
    cases(nm, [dict(r1=a, r2=b) for a, b in [(0x12345678, 0x9ABCDEF0), (0x80000000, 0x80000000), (0xFFFFFFFF, 3), (0x7FFFFFFF, 0x7FFFFFFF)]])
fn("usad8", "arm", "usad8 r0, r1, r2")
cases("usad8", [dict(r1=a, r2=b) for a, b in [(0x01020304, 0x04030201), (0xFF00FF00, 0x00FF00FF), (0, 0)]])
fn("usada8", "arm", "usada8 r0, r1, r2, r3")
cases("usada8", [dict(r1=a, r2=b, r3=c3) for a, b in [(0x01020304, 0x04030201), (0xFF00FF00, 0x00FF00FF)] for c3 in (0, 100)])

# ---- saturation, media --------------------------------------------------------------------------------------------------
comment("saturating arithmetic, packing, byte operations")
S2 = [(0, 0), (1, 2), (0x7FFFFFFF, 1), (0x80000000, 0xFFFFFFFF), (0x7FFFFFFF, 0x7FFFFFFF), (0x80000000, 0x80000000), (0x40000000, 0x40000000), (0xC0000000, 0xC0000000)]
for nm in ["qadd", "qsub", "qdadd", "qdsub"]:
    fn(nm, "arm", "%s r0, r1, r2" % nm)
    cases(nm, [dict(r1=a, r2=b) for a, b in S2])
for n in (1, 8, 16, 32):
    fn("ssat_%d" % n, "arm", "ssat r0, #%d, r1" % n)
    cases("ssat_%d" % n, [dict(r1=v) for v in (0, 1, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFFFF80, 0xFFFFFF7F, 0x7FFFFFFF, 0x80000000, 0xFFFF8000, 0xFFFF7FFF)])
for n in (0, 1, 8, 16, 31):
    fn("usat_%d" % n, "arm", "usat r0, #%d, r1" % n)
    cases("usat_%d" % n, [dict(r1=v) for v in (0, 1, 0xFF, 0x100, 0xFFFF, 0x10000, 0xFFFFFFFF, 0x7FFFFFFF, 0x80000000)])
fn("ssat_shift", "arm", "ssat r0, #8, r1, lsl #4", "ssat r3, #8, r1, asr #4", "usat r4, #8, r1, lsl #3", "usat r5, #8, r1, asr #16")
cases("ssat_shift", [dict(r1=v) for v in (0, 0x10, 0x7FF, 0x800, 0xFFFFFFF0, 0xFFFF0000, 0x12345678)])
for n in (1, 8, 16):
    fn("ssat16_%d" % n, "arm", "ssat16 r0, #%d, r1" % n)
    cases("ssat16_%d" % n, [dict(r1=v) for v in (0x00010001, 0x7FFF8000, 0x80007FFF, 0xFF80007F, 0x01230456)])
for n in (0, 8, 15):
    fn("usat16_%d" % n, "arm", "usat16 r0, #%d, r1" % n)
    cases("usat16_%d" % n, [dict(r1=v) for v in (0x00010001, 0x7FFF8000, 0x80007FFF, 0x01230456, 0xFFFF0100)])
fn("pkhbt", "arm", "pkhbt r0, r1, r2", "pkhbt r3, r1, r2, lsl #8")
cases("pkhbt", [dict(r1=0x12345678, r2=0x9ABCDEF0), dict(r1=0xFFFFFFFF, r2=0x00010002)])
fn("pkhtb", "arm", "pkhtb r0, r1, r2", "pkhtb r3, r1, r2, asr #8", "pkhtb r4, r1, r2, asr #32")
cases("pkhtb", [dict(r1=0x12345678, r2=0x9ABCDEF0), dict(r1=0xFFFFFFFF, r2=0x80010002)])
fn("sel", "arm", "sel r0, r1, r2")
cases("sel", [dict(r1=0x11223344, r2=0xAABBCCDD, ge=g) for g in range(16)])
fn("clz", "arm", "clz r0, r1")
cases("clz", [dict(r1=v) for v in (0, 1, 2, 0x80000000, 0xFFFFFFFF, 0x00010000, 0x12345678)])
for nm in ["rev", "rev16", "revsh"]:
    fn(nm, "arm", "%s r0, r1" % nm)
    cases(nm, [dict(r1=v) for v in (0, 0x12345678, 0x80FF0180, 0xFFFF0000, 0x000080FF)])
for nm in ["sxtb", "sxth", "uxtb", "uxth", "sxtb16", "uxtb16"]:
    fn(nm, "arm", "%s r0, r1" % nm, "%s r3, r1, ror #8" % nm, "%s r4, r1, ror #16" % nm, "%s r5, r1, ror #24" % nm)
    cases(nm, [dict(r1=v) for v in (0, 0x12345678, 0x80FF0180, 0xFFFFFFFF, 0x8000807F)])
for nm in ["sxtab", "sxtah", "uxtab", "uxtah", "sxtab16", "uxtab16"]:
    fn(nm, "arm", "%s r0, r2, r1" % nm, "%s r3, r2, r1, ror #8" % nm, "%s r4, r2, r1, ror #16" % nm, "%s r5, r2, r1, ror #24" % nm)
    cases(nm, [dict(r1=v, r2=w) for v in (0, 0x12345678, 0x80FF0180, 0xFFFFFFFF) for w in (0, 0x00010001, 0xFFFF0000, 0x7FFF7FFF)])
comment("parallel add and subtract (S Q SH U UQ UH x ADD16 ASX SAX SUB16 ADD8 SUB8): result and GE flags")
PV = [(0x00010002, 0x00030004), (0x7FFF8000, 0x00010001), (0x80007FFF, 0xFFFF0001), (0xFFFFFFFF, 0x00000001), (0x01FF807F, 0x01010101), (0x12345678, 0x9ABCDEF0), (0x80808080, 0x7F7F7F7F)]
for pre in ["s", "q", "sh", "u", "uq", "uh"]:
    for op in ["add16", "asx", "sax", "sub16", "add8", "sub8"]:
        nm = "par_%s%s" % (pre, op)
        fn(nm, "arm", "%s%s r0, r1, r2" % (pre, op))
        cases(nm, [dict(r1=a, r2=b, ge=g) for a, b in PV for g in (0, 0xF)])

# ---- loads and stores ---------------------------------------------------------------------------------------------------
comment("loads and stores: offsets, pre and post indexing, write-back, register offsets, sizes, unaligned words")
B = 0x200100
MEM = {"m_200100": 0x89ABCDEF, "m_200104": 0x01234567, "m_200108": 0xFEDCBA98, "m_20010c": 0x80FF7F01, "m_2000fc": 0x55667788, "m_200110": 0x22334455}
for op in ["ldr", "ldrb", "ldrh", "ldrsb", "ldrsh"]:
    for nm, asm, extra in [
        ("imm", "%s r0, [r1, #4]", {}),
        ("neg", "%s r0, [r1, #-4]", {}),
        ("pre", "%s r0, [r1, #4]!", {}),
        ("post", "%s r0, [r1], #4", {}),
        ("postneg", "%s r0, [r1], #-4", {}),
        ("reg", "%s r0, [r1, r2]", {"r2": 4}),
        ("regneg", "%s r0, [r1, -r2]", {"r2": 4}),
        ("regpre", "%s r0, [r1, r2]!", {"r2": 8}),
        ("regpost", "%s r0, [r1], r2", {"r2": 8}),
    ] + ([("regshift", "%s r0, [r1, r2, lsl #2]", {"r2": 1}), ("regshiftpost", "%s r0, [r1], r2, lsr #1", {"r2": 8})] if op in ("ldr", "ldrb") else []):
        fn("mem_%s_%s" % (op, nm), "arm", asm % op)
        row = dict(r1=B, **MEM)
        row.update(extra)
        case("mem_%s_%s" % (op, nm), **row)
        for off in (1, 2, 3):
            case("mem_%s_%s" % (op, nm), **dict(row, r1=B + off))
for op in ["str", "strb", "strh"]:
    for nm, asm, extra in [
        ("imm", "%s r0, [r1, #4]", {}),
        ("pre", "%s r0, [r1, #4]!", {}),
        ("post", "%s r0, [r1], #-4", {}),
        ("reg", "%s r0, [r1, r2]", {"r2": 4}),
        ("regpost", "%s r0, [r1], r2", {"r2": 8}),
    ] + ([("regshift", "%s r0, [r1, r2, lsl #2]", {"r2": 1})] if op != "strh" else []):
        fn("mem_%s_%s" % (op, nm), "arm", asm % op)
        row = dict(r0=0xA1B2C3D4, r1=B, d_200100=0, d_2000fc=0, d_200104=0, d_200108=0, d_200110=0, **MEM)
        row.update(extra)
        case("mem_%s_%s" % (op, nm), **row)
        case("mem_%s_%s" % (op, nm), **dict(row, r1=B + 1))
for nm, asm in [("imm", "ldrd r2, r3, [r1, #8]"), ("pre", "ldrd r2, r3, [r1, #8]!"), ("post", "ldrd r2, r3, [r1], #-8"), ("reg", "ldrd r2, r3, [r1, r4]")]:
    fn("mem_ldrd_" + nm, "arm", asm)
    case("mem_ldrd_" + nm, r1=B, r4=4, **MEM)
for nm, asm in [("imm", "strd r2, r3, [r1, #8]"), ("pre", "strd r2, r3, [r1, #8]!"), ("post", "strd r2, r3, [r1], #-8"), ("reg", "strd r2, r3, [r1, r4]")]:
    fn("mem_strd_" + nm, "arm", asm)
    case("mem_strd_" + nm, r1=B, r2=0x11112222, r3=0x33334444, r4=4, d_200100=0, d_200104=0, d_200108=0, d_20010c=0, d_200110=0, d_200114=0)
comment("load and store multiple: the four addressing modes, with and without write-back, push and pop")
R5 = dict(r2=0x22, r3=0x33, r5=0x55, r7=0x77, r1=B + 0x20)
for mode in ["ia", "ib", "da", "db"]:
    for wb in ["", "!"]:
        fn("stm_%s%s" % (mode, "wb" if wb else ""), "arm", "stm%s r1%s, {r2, r3, r5, r7}" % (mode, wb))
        case("stm_%s%s" % (mode, "wb" if wb else ""), **dict(R5, **{"d_%x" % (B + 0x20 + k): 0 for k in range(-16, 20, 4)}))
        fn("ldm_%s%s" % (mode, "wb" if wb else ""), "arm", "ldm%s r1%s, {r2, r3, r5, r7}" % (mode, wb))
        case("ldm_%s%s" % (mode, "wb" if wb else ""), r1=B + 0x20, **{"m_%x" % (B + 0x20 + k): 0x1000 + k for k in range(-16, 20, 4)})
fn("stm_base_in_list", "arm", "stmia r1!, {r1, r2}", "stmdb r3!, {r2, r3}")
case("stm_base_in_list", r1=B, r2=0x22, r3=B + 0x40, d_200100=0, d_200104=0, d_200138=0, d_20013c=0)
fn("ldm_base_in_list", "arm", "ldmia r1!, {r1, r2}", "ldmia r3, {r3, r4}")
case("ldm_base_in_list", r1=B, r3=B + 0x20, m_200100=0xAAAA0001, m_200104=0xBBBB0002, m_200120=0xCCCC0003, m_200124=0xDDDD0004)
fn("push_pop", "arm", "push {r0, r1, r4, lr}", "mov r0, #0", "mov r1, #0", "mov r4, #0", "pop {r0, r1, r4, lr}")
case("push_pop", r0=0xA0, r1=0xA1, r4=0xA4, r14=0x00180000)
fn("stm_lr_pc", "arm", "stmdb sp!, {r4, pc}", "ldr r0, [sp, #4]", "add sp, sp, #8")
case("stm_lr_pc", r4=4)
comment("swap and exclusive accesses")
fn("swp", "arm", "swp r0, r2, [r1]", "swpb r3, r2, [r1]")
case("swp", r1=B, r2=0x11223344, m_200100=0xAABBCCDD, d_200100=0)
fn("ldrex_strex", "arm", "ldrex r0, [r1]", "strex r4, r2, [r1]", "strex r5, r2, [r1]")
case("ldrex_strex", r1=B, r2=0x11223344, m_200100=0xAABBCCDD, d_200100=0)
fn("strex_alone", "arm", "strex r4, r2, [r1]")
case("strex_alone", r1=B, r2=0x11223344, m_200100=0xAABBCCDD, d_200100=0)
fn("ldrex_clrex_strex", "arm", "ldrex r0, [r1]", "clrex", "strex r4, r2, [r1]")
case("ldrex_clrex_strex", r1=B, r2=0x11223344, m_200100=0xAABBCCDD, d_200100=0)
fn("ldrex_other_addr", "arm", "ldrex r0, [r1]", "add r6, r1, #4", "strex r4, r2, [r6]")
case("ldrex_other_addr", r1=B, r2=0x11223344, d_200104=0)
fn("ldrexb_strexb", "arm", "ldrexb r0, [r1]", "strexb r4, r2, [r1]")
case("ldrexb_strexb", r1=B + 1, r2=0xFFFFFFA5, m_200100=0xAABBCCDD, d_200100=0)
fn("ldrexh_strexh", "arm", "ldrexh r0, [r1]", "strexh r4, r2, [r1]")
case("ldrexh_strexh", r1=B + 2, r2=0xFFFFA5A5, m_200100=0xAABBCCDD, d_200100=0)
fn("ldrexd_strexd", "arm", "ldrexd r2, r3, [r1]", "strexd r4, r6, r7, [r1]")
case("ldrexd_strexd", r1=B, r6=0x66666666, r7=0x77777777, m_200100=0xAABBCCDD, m_200104=0x01020304, d_200100=0, d_200104=0)

# ---- status register ----------------------------------------------------------------------------------------------------
comment("status register")
fn("mrs", "arm", "mrs r0, apsr")
cases("mrs", [dict(n=n, z=z, c=c, v=v, q=q, ge=g) for n, z, c, v, q, g in [(0, 0, 0, 0, 0, 0), (1, 0, 1, 0, 1, 5), (0, 1, 0, 1, 0, 0xF), (1, 1, 1, 1, 1, 0xA)]])
fn("msr_f", "arm", "msr apsr_nzcvq, r1")
cases("msr_f", [dict(r1=v) for v in (0, 0xF8000000, 0x50000000, 0xA8000000, 0xFFFFFFFF)])
fn("msr_g", "arm", "msr apsr_g, r1")
cases("msr_g", [dict(r1=v) for v in (0, 0x000F0000, 0x00050000, 0xFFFFFFFF)])
fn("msr_imm", "arm", "msr apsr_nzcvq, #0xf0000000")
case("msr_imm")
fn("nop_hints", "arm", "nop", "pld [r1]", "pld [r1, #8]")
case("nop_hints", r1=B)

# ---- VFP ----------------------------------------------------------------------------------------------------------------
comment("VFP single precision (values chosen without NaN payloads)")
FS = [(1.5, 2.25), (-3.0, 4.0), (0.0, -0.0), (1e30, 1e30), (1.0, 3.0), (-1.0, 0.0)]
for nm in ["vadd", "vsub", "vmul", "vdiv", "vnmul"]:
    fn("vfp32_" + nm, "arm", "%s.f32 s0, s1, s2" % nm)
    cases("vfp32_" + nm, [dict(s1=f32(a), s2=f32(b), vfp=1) for a, b in FS])
for nm in ["vmla", "vmls", "vnmla", "vnmls"]:
    fn("vfp32_" + nm, "arm", "%s.f32 s0, s1, s2" % nm)
    cases("vfp32_" + nm, [dict(s0=f32(10.0), s1=f32(a), s2=f32(b), vfp=1) for a, b in FS])
for nm in ["vabs", "vneg", "vsqrt", "vmov"]:
    fn("vfp32_" + nm, "arm", "%s.f32 s0, s1" % nm if nm != "vmov" else "vmov.f32 s0, s1")
    cases("vfp32_" + nm, [dict(s1=f32(v), vfp=1) for v in (4.0, -2.5, 0.0, 1e-3, 2.0)])
fn("vfp32_vcmp", "arm", "vcmp.f32 s1, s2", "vmrs APSR_nzcv, fpscr", "movvs r0, #9", "movmi r3, #1", "moveq r4, #1", "movcs r5, #1")
cases("vfp32_vcmp", [dict(s1=f32(a), s2=f32(b), vfp=1) for a, b in [(1.0, 2.0), (2.0, 1.0), (1.0, 1.0), (0.0, -0.0)]] + [dict(s1=0x7FC00000, s2=f32(1.0), vfp=1)])
fn("vfp32_vcmpe0", "arm", "vcmpe.f32 s1, #0", "vmrs r0, fpscr")
cases("vfp32_vcmpe0", [dict(s1=f32(v), vfp=1) for v in (1.0, -1.0, 0.0)])
comment("VFP double precision")
FD = [(1.5, 2.25), (-3.0, 4.0), (1e300, 1e300), (1.0, 3.0), (-1.0, 0.0)]


def dpair(reg, v):
    lo, hi = f64(v)
    return {"s%d" % (2 * reg): lo, "s%d" % (2 * reg + 1): hi}


for nm in ["vadd", "vsub", "vmul", "vdiv", "vnmul"]:
    fn("vfp64_" + nm, "arm", "%s.f64 d0, d1, d2" % nm)
    cases("vfp64_" + nm, [dict(vfp=1, **dpair(1, a), **dpair(2, b)) for a, b in FD])
for nm in ["vmla", "vmls", "vnmla", "vnmls"]:
    fn("vfp64_" + nm, "arm", "%s.f64 d0, d1, d2" % nm)
    cases("vfp64_" + nm, [dict(vfp=1, **dpair(0, 10.0), **dpair(1, a), **dpair(2, b)) for a, b in FD])
for nm in ["vabs", "vneg", "vsqrt", "vmov"]:
    fn("vfp64_" + nm, "arm", "%s.f64 d0, d1" % nm)
    cases("vfp64_" + nm, [dict(vfp=1, **dpair(1, v)) for v in (4.0, -2.5, 0.0, 2.0)])
fn("vfp64_vcmp", "arm", "vcmp.f64 d1, d2", "vmrs APSR_nzcv, fpscr", "movmi r3, #1", "moveq r4, #1", "movcs r5, #1")
cases("vfp64_vcmp", [dict(vfp=1, **dpair(1, a), **dpair(2, b)) for a, b in [(1.0, 2.0), (2.0, 1.0), (1.0, 1.0)]])
comment("VFP conversions and register transfers")
fn("vcvt_f64_f32", "arm", "vcvt.f64.f32 d0, s2", "vcvt.f32.f64 s6, d0")
cases("vcvt_f64_f32", [dict(s2=f32(v), vfp=1) for v in (1.5, -0.1, 3.4e38, 0.0)])
for nm, asm in [("s32_f32", "vcvt.s32.f32 s0, s1"), ("u32_f32", "vcvt.u32.f32 s0, s1"), ("s32_f32r", "vcvtr.s32.f32 s0, s1"), ("u32_f32r", "vcvtr.u32.f32 s0, s1")]:
    fn("vcvt_" + nm, "arm", asm)
    cases("vcvt_" + nm, [dict(s1=f32(v), vfp=1) for v in (1.5, 2.5, -1.5, -0.4, 3e9, -3e9, 1e20, 0.0)])
    cases("vcvt_" + nm, [dict(s1=f32(v), fpscr=m << 22, vfp=1) for v in (1.5, -1.5, 2.5) for m in (1, 2, 3)])
fn("vcvt_s32_f64", "arm", "vcvt.s32.f64 s0, d1", "vcvt.u32.f64 s3, d1", "vcvtr.s32.f64 s4, d1")
cases("vcvt_s32_f64", [dict(vfp=1, **dpair(1, v)) for v in (1.5, -2.5, 4e9, -4e9, 7.0)])
fn("vcvt_f32_s32", "arm", "vcvt.f32.s32 s0, s1", "vcvt.f32.u32 s3, s1", "vcvt.f64.s32 d3, s1", "vcvt.f64.u32 d4, s1")
cases("vcvt_f32_s32", [dict(s1=v, vfp=1) for v in (0, 1, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 16777217)])
fn("vmov_core", "arm", "vmov r0, s1", "vmov s2, r3", "vmov r4, r5, d2", "vmov d3, r6, r7", "vmov r8, r9, s6, s7", "vmov s10, s11, r6, r7")
case("vmov_core", s1=0x11111111, r3=0x33333333, s4=0x44444444, s5=0x55555555, r6=0x66666666, r7=0x77777777, s6=0x88888888, s7=0x99999999, vfp=1)
fn("vmov_scalar", "arm", "vmov.32 r0, d1[0]", "vmov.32 r3, d1[1]", "vmov.32 d2[0], r4", "vmov.32 d2[1], r5")
case("vmov_scalar", s2=0x11111111, s3=0x22222222, r4=0x44444444, r5=0x55555555, vfp=1)
fn("vmrs_vmsr", "arm", "vmrs r0, fpscr", "vmsr fpscr, r1", "vmrs r3, fpscr")
case("vmrs_vmsr", r1=0x03000000, vfp=1)
case("vmrs_vmsr", r1=0x00000000, fpscr=0x80000000, vfp=1)
comment("VFP short vectors (FPSCR LEN and STRIDE): banks of 8 singles / 4 doubles, a scalar operand in bank 0, wrapping inside the bank")
LEN4, LEN3 = 0x00030000, 0x00020000  # no STRIDE cases: QEMU takes STRIDE=0b11 as 4, the manual says 2
VA = dict(s16=f32(1.0), s17=f32(2.0), s18=f32(3.0), s19=f32(4.0), s24=f32(10.0), s25=f32(20.0), s26=f32(30.0), s27=f32(40.0))
fn("vecf_add", "arm", "vadd.f32 s8, s16, s24")
case("vecf_add", fpscr=LEN4, vfp=1, **VA)
case("vecf_add", fpscr=LEN3, vfp=1, **VA)
case("vecf_add", fpscr=0, vfp=1, **VA)
fn("vecf_mul_scalar", "arm", "vmul.f32 s8, s16, s1")  # s1 is in bank 0: the same factor for every element
case("vecf_mul_scalar", fpscr=LEN4, s1=f32(0.5), vfp=1, **VA)
fn("vecf_dest_scalar", "arm", "vadd.f32 s2, s16, s24")  # destination in bank 0: scalar whatever LEN says
case("vecf_dest_scalar", fpscr=LEN4, vfp=1, **VA)
fn("vecf_wrap", "arm", "vadd.f32 s14, s22, s30")  # every operand wraps inside its bank: s14 s15 s8, s22 s23 s16, s30 s31 s24
case("vecf_wrap", fpscr=LEN3, s22=f32(1.0), s23=f32(2.0), s16=f32(5.0), s30=f32(10.0), s31=f32(20.0), s24=f32(50.0), vfp=1)
fn("vecf_cpy", "arm", "vmov.f32 s8, s16", "vneg.f32 s12, s24")
case("vecf_cpy", fpscr=LEN3, vfp=1, **VA)
fn("vecf_mac", "arm", "vmla.f32 s8, s16, s24")
case("vecf_mac", fpscr=LEN4, s8=f32(100.0), s9=f32(200.0), s10=f32(300.0), s11=f32(400.0), vfp=1, **VA)
fn("vecd_add", "arm", "vadd.f64 d4, d8, d12")
case("vecd_add", fpscr=0x00010000, s16=0, s17=0x3ff00000, s18=0, s19=0x40000000, s24=0, s25=0x40240000, s26=0, s27=0x40340000, vfp=1)
comment("VFP loads and stores")
fn("vldr_vstr", "arm", "vldr s0, [r1, #4]", "vldr d1, [r1, #8]", "vstr s0, [r1, #32]", "vstr d1, [r1, #40]", "vldr s6, [r1, #-4]")
case("vldr_vstr", r1=B, vfp=1, d_200120=0, d_200128=0, d_20012c=0, **MEM)
fn("vldm_ia", "arm", "vldmia r1!, {s0-s3}", "vldmia r2, {d4-d5}")
case("vldm_ia", r1=B, r2=B + 0x10, vfp=1, **dict(MEM, m_200114=0x11, m_200118=0x22, m_20011c=0x33))
fn("vstm_ia", "arm", "vstmia r1!, {s0-s2}", "vstmia r2, {d4-d5}")
case("vstm_ia", r1=B, r2=B + 0x20, s0=0x10, s1=0x11, s2=0x12, s8=0x20, s9=0x21, s10=0x22, s11=0x23, vfp=1, **{"d_%x" % (B + k): 0 for k in range(0, 0x30, 4)})
fn("vpush_vpop", "arm", "vpush {d8-d9}", "vpush {s4-s5}", "vmov.f32 s16, s4", "vpop {s4-s5}", "vpop {d8-d9}", "ldr r0, [sp, #-4]")
case("vpush_vpop", s16=0x16, s17=0x17, s18=0x18, s19=0x19, s4=0x4, s5=0x5, vfp=1, d_30ffe0=0, d_30fff8=0)

# ---- Thumb --------------------------------------------------------------------------------------------------------------
comment("Thumb: flag setting outside an IT block, shifts, ALU, high registers, loads, stores, push, pop, multiple")
T2 = [(0, 0), (1, 1), (5, 3), (0x7FFFFFFF, 1), (0x80000000, 1), (0xFFFFFFFF, 1), (0x80000000, 0x80000000), (0x12345678, 0x0F0F0F0F)]
for op in ["adds", "subs", "ands", "eors", "orrs", "bics", "adcs", "sbcs", "muls"]:
    if op in ("adds", "subs"):
        fn("t_%s_reg" % op, "thumb", "%s r0, r1, r2" % op)
    elif op == "muls":
        fn("t_muls", "thumb", "muls r0, r1, r0")
    else:
        fn("t_%s" % op, "thumb", "%s r0, r1" % op)
    nm = "t_%s_reg" % op if op in ("adds", "subs") else "t_%s" % op
    cases(nm, [dict(r0=a, r1=b, r2=b, c=c) for a, b in T2 for c in (0, 1)])
for op in ["cmp", "cmn", "tst"]:
    fn("t_%s" % op, "thumb", "%s r1, r2" % op)
    cases("t_%s" % op, [dict(r1=a, r2=b, c=c) for a, b in T2 for c in (0, 1)])
for op in ["mvns", "negs", "rev", "rev16", "revsh", "sxtb", "sxth", "uxtb", "uxth"]:
    fn("t_%s" % op, "thumb", "%s r0, r1" % op)
    cases("t_%s" % op, [dict(r1=v, c=c) for v in (0, 1, 0x80000000, 0xFFFFFFFF, 0x12345678, 0x80FF0180) for c in (0, 1)])
for op in ["movs", "cmp", "adds", "subs"]:
    fn("t_%s_imm8" % op, "thumb", "%s r0, #200" % op)
    cases("t_%s_imm8" % op, [dict(r0=v, c=c) for v in (0, 100, 200, 0x7FFFFFFF, 0xFFFFFFFF) for c in (0, 1)])
fn("t_addsub_imm3", "thumb", "adds r0, r1, #7", "subs r3, r1, #7")
cases("t_addsub_imm3", [dict(r1=v) for v in (0, 7, 0x7FFFFFFF, 0x80000000)])
for sh in ["lsls", "lsrs", "asrs"]:
    fn("t_%s_imm" % sh, "thumb", "%s r0, r1, #5" % sh, "%s r3, r1, #0" % sh if sh == "lsls" else "%s r3, r1, #32" % sh)
    cases("t_%s_imm" % sh, [dict(r1=v, c=c) for v in (0, 1, 0x80000000, 0xFFFFFFFF, 0x12345678) for c in (0, 1)])
for sh in ["lsls", "lsrs", "asrs", "rors"]:
    fn("t_%s_reg" % sh, "thumb", "%s r0, r1" % sh)
    cases("t_%s_reg" % sh, [dict(r0=v, r1=a, c=c) for v in (1, 0x80000001, 0xFFFFFFFF) for a in (0, 1, 31, 32, 33) for c in (0, 1)])
fn("t_hireg", "thumb", "mov r8, r1", "add r8, r2", "cmp r8, r2", "mov r0, r8", "add r1, r8", "mov r3, r13", "add r3, r13")
cases("t_hireg", [dict(r1=5, r2=7), dict(r1=0xFFFFFFFF, r2=1)])
fn("t_pc", "thumb", "mov r0, pc", "adr r1, #8", "nop")
case("t_pc")
fn("t_ldr_str", "thumb", "ldr r0, [r1, #4]", "ldr r3, [r1, r2]", "ldrb r4, [r1, #1]", "ldrh r5, [r1, #2]", "ldrsb r6, [r1, r2]", "ldrsh r7, [r1, r2]", "str r0, [r1, #16]", "strb r0, [r1, #20]", "strh r0, [r1, #22]", "str r0, [r1, r2]")
case("t_ldr_str", r1=B, r2=4, d_200110=0, d_200114=0, d_200116=0, d_200104=0, **MEM)
fn("t_sp", "thumb", "ldr r0, [sp, #4]", "str r1, [sp, #8]", "add r2, sp, #12", "add sp, #16", "sub sp, #16", "ldr r3, [sp, #8]")
case("t_sp", r1=0x1234, m_300004=0, d_300008=0, **{"m_310004": 0xAABB, "m_310008": 0})
fn("t_push_pop", "thumb", "push {r0, r1, r4, lr}", "movs r0, #0", "movs r1, #0", "movs r4, #0", "pop {r0, r1, r4}", "pop {r3}")
case("t_push_pop", r0=0xA0, r1=0xA1, r4=0xA4, r14=0x00180001)
fn("t_ldmia_stmia", "thumb", "stmia r1!, {r2, r3}", "ldmia r1!, {r4, r5}", "ldmia r6, {r6, r7}")
case("t_ldmia_stmia", r1=B, r2=0x22, r3=0x33, r6=B + 0x10, d_200100=0, d_200104=0, d_200108=0, d_20010c=0, m_200108=0x44, m_20010c=0x55, m_200110=0x66, m_200114=0x77)
fn("t_nzcv_chain", "thumb", "movs r0, #1", "lsls r0, r0, #31", "adds r0, r0, r0", "adcs r3, r3", "sbcs r4, r4")
case("t_nzcv_chain", r3=0x80000000, r4=0)

# ---- Thumb/ARM sequences that use several instructions ------------------------------------------------------------------
comment("sequences: 64-bit arithmetic with carry, bit counting, memory copy through post-indexed accesses")
fn("seq_add64", "arm", "adds r0, r0, r2", "adc r1, r1, r3")
cases("seq_add64", [dict(r0=0xFFFFFFFF, r1=0, r2=1, r3=0), dict(r0=0xFFFFFFFF, r1=0xFFFFFFFF, r2=1, r3=0)])
fn("seq_sub64", "arm", "subs r0, r0, r2", "sbc r1, r1, r3")
cases("seq_sub64", [dict(r0=0, r1=1, r2=1, r3=0), dict(r0=0, r1=0, r2=1, r3=0)])
fn("seq_copy", "arm", "ldr r2, [r0], #4", "str r2, [r1], #4", "ldrb r2, [r0], #1", "strb r2, [r1], #1")
case("seq_copy", r0=B, r1=B + 0x40, d_200140=0, d_200144=0, **MEM)

sys.stdout.write("\n".join(out) + "\n")
