#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Cross-check of the generated-code semantics against an independent ARM implementation.

tests/e2e_cases.txt lists single-instruction-family functions (assembled with llvm-mc) and cases (inputs -> expected registers).
The C++ test test_e2e_cases generates C++ for those functions, compiles and runs them and compares with the expected values.
This script produces and verifies the expected values with Unicorn (QEMU's ARM1176 model, ARMv6K + VFPv2):

  reference.py fill  <cases>   assemble instruction lines that have no encoding yet, record the expected outputs of cases without '->'
  reference.py check <cases>   re-assemble every line and re-run every case in Unicorn; fail on any difference

Not run by CI (needs `pip install unicorn` and llvm-mc); the committed file carries the recorded values.
File format: see the header of e2e_cases.txt. Default machine state: all registers 0, sp (r13) 0x00310000, lr (r14) 0x00180000
(0x00180001 for Thumb functions, the return sentinel), flags 0, data memory 0x00200000-0x0020FFFF and stack 0x00300000-0x0031FFFF zeroed.
"""
import re
import subprocess
import sys

from unicorn import (UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE, Uc, UcError)
from unicorn.arm_const import *

FN_BASE, FN_STEP = 0x00101000, 0x100
SENTINEL = 0x00180000
DATA, DATA_SIZE = 0x00200000, 0x10000
STACK, STACK_SIZE = 0x00300000, 0x20000
TEXT, TEXT_SIZE = 0x00100000, 0x00100000  # mapped so literal pools and the sentinel exist
REGS = [UC_ARM_REG_R0 + i for i in range(13)] + [UC_ARM_REG_SP, UC_ARM_REG_LR]
FLAGS = ["n", "z", "c", "v", "q"]


def assemble(mode, lines):
    """llvm-mc encodings (as hex strings, 8 digits for ARM, 4 or 8 for Thumb) of each asm line."""
    triple = "armv6k-none-eabi" if mode == "arm" else "thumbv6k-none-eabi"
    src = (".syntax unified\n" + (".thumb\n" if mode == "thumb" else ".arm\n")) + "\n".join(lines) + "\n"
    p = subprocess.run(["llvm-mc", "--triple=" + triple, "-mattr=+vfp2", "--show-encoding"], input=src, capture_output=True, text=True)
    if p.returncode:
        sys.exit("llvm-mc failed:\n" + p.stderr + src)
    out = []
    for ln in p.stdout.splitlines():
        m = re.search(r"@ encoding: \[(.*)\]", ln)
        if not m:
            continue
        b = [int(x, 16) for x in m.group(1).split(",")]
        if mode == "arm":
            out.append("%08x" % int.from_bytes(bytes(b), "little"))
        else:  # Thumb: halfwords in memory order
            out.append("".join("%02x%02x" % (b[i + 1], b[i]) for i in range(0, len(b), 2)))
    if len(out) != len(lines):
        sys.exit("llvm-mc produced %d encodings for %d lines" % (len(out), len(lines)))
    return out


def parse_tokens(s):
    t = {}
    dumps = []
    for tok in s.split():
        if tok == "vfp":
            t["vfp"] = 1
        elif tok.startswith("d:") and "=" in tok:
            k, v = tok.split("=")
            t["d:%08x" % int(k[2:], 16)] = int(v, 16)
        elif tok.startswith("d:"):
            dumps.append(int(tok[2:], 16))
        else:
            k, v = tok.split("=")
            t[k] = int(v, 16)
    return t, dumps


def run_case(mode, addr, inputs, dumps, code_words_by_addr):
    """Executes the function at addr; returns the final machine state as a dict of token -> int."""
    uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    uc.ctl_set_cpu_model(UC_CPU_ARM_1176)
    uc.mem_map(TEXT, TEXT_SIZE)
    uc.mem_map(DATA, DATA_SIZE)
    uc.mem_map(STACK, STACK_SIZE)
    for a, b in code_words_by_addr.items():
        uc.mem_write(a, b)
    thumb = mode == "thumb"
    # mode first (user registers are banked per mode), then the registers
    cpsr = 0x10
    for k, v in inputs.items():
        if k in FLAGS:
            cpsr |= v << {"n": 31, "z": 30, "c": 29, "v": 28, "q": 27}[k]
        elif k == "ge":
            cpsr |= v << 16
    uc.reg_write(UC_ARM_REG_CPSR, cpsr)
    # VFP on: CPACR cp10/cp11 full access, FPEXC.EN
    uc.reg_write(UC_ARM_REG_C1_C0_2, 0xF00000)
    uc.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
    for i, r in enumerate(REGS):
        uc.reg_write(r, 0)
    uc.reg_write(UC_ARM_REG_SP, 0x310000)
    uc.reg_write(UC_ARM_REG_LR, SENTINEL | (1 if thumb else 0))
    for k, v in inputs.items():
        if k == "vfp":
            continue
        if k.startswith("m:"):
            uc.mem_write(int(k[2:], 16), v.to_bytes(4, "little"))
        elif k[0] == "r":
            uc.reg_write(REGS[int(k[1:])] if int(k[1:]) < 13 else {13: UC_ARM_REG_SP, 14: UC_ARM_REG_LR}[int(k[1:])], v)
        elif k[0] == "s" and k[1:].isdigit():
            uc.reg_write(UC_ARM_REG_S0 + int(k[1:]), v)
        elif k == "fpscr":
            uc.reg_write(UC_ARM_REG_FPSCR, v)
        elif k in FLAGS or k == "ge":
            pass
        else:
            sys.exit("unknown input token " + k)
    start = addr | (1 if thumb else 0)
    try:
        uc.emu_start(start, SENTINEL, count=1000)
    except UcError as e:
        return {"fault": str(e)}
    st = {}
    for i in range(15):
        st["r%d" % i] = uc.reg_read(REGS[i])
    cp = uc.reg_read(UC_ARM_REG_CPSR)
    for k, sh in (("n", 31), ("z", 30), ("c", 29), ("v", 28), ("q", 27)):
        st[k] = (cp >> sh) & 1
    st["ge"] = (cp >> 16) & 15
    if "vfp" in inputs or any(k.startswith("s") and k[1:].isdigit() for k in inputs):
        st["fpscr"] = uc.reg_read(UC_ARM_REG_FPSCR)
        for i in range(32):
            st["s%d" % i] = uc.reg_read(UC_ARM_REG_S0 + i)
    for a in dumps:
        st["d:%08x" % a] = int.from_bytes(uc.mem_read(a, 4), "little")
    return st


def initial_state(mode, inputs):
    st = {"r%d" % i: 0 for i in range(15)}
    st["r13"] = 0x310000
    st["r14"] = SENTINEL | (1 if mode == "thumb" else 0)
    for k in FLAGS + ["ge"]:
        st[k] = 0
    for k, v in inputs.items():
        if k[0] == "r" and k[1:].isdigit() or k in FLAGS or k == "ge" or (k[0] == "s" and k[1:].isdigit()) or k == "fpscr":
            st[k] = v
    return st


def expected_tokens(mode, inputs, final, dumps):
    init = initial_state(mode, inputs)
    out = []
    for k, v in final.items():
        if k.startswith("d:") or init.get(k, 0 if (k.startswith("s") or k == "fpscr") else None) != v:
            out.append("%s=%x" % (k, v) if k.startswith("d:") else "%s=%08x" % (k, v) if k[0] in "rs" and k[1:].isdigit() or k == "fpscr" else "%s=%x" % (k, v))
    return out


def load(path):
    items, fns = [], {}
    cur = None
    for raw in open(path).read().split("\n"):
        m_ = re.search(r"\s\s+# ?", raw)
        line, comment = (raw[:m_.start()], raw[m_.end():]) if m_ else (raw, "")
        s = line.strip()
        if not s or s.startswith("#"):
            items.append(("raw", raw))
        elif s.startswith("fn "):
            parts = s.split()
            cur = {"name": parts[1], "mode": parts[2], "insns": [], "index": len(fns)}
            fns[cur["name"]] = cur
            items.append(("fn", cur))
        elif s.startswith("case "):
            head, *rest = [x.strip() for x in s[5:].split("|")]
            inputs = rest[0] if rest else ""
            exp = None
            if len(rest) > 1 and rest[1].startswith("->"):
                exp = rest[1][2:].strip()
            items.append(("case", {"fn": head, "inputs": inputs, "expected": exp, "comment": comment.strip()}))
        else:
            enc, sep, asm = s.partition("|")
            if sep:
                ins = {"enc": enc.strip(), "asm": asm.strip(), "comment": comment.strip()}
            else:
                ins = {"enc": None, "asm": s, "comment": comment.strip()}
            cur["insns"].append(ins)
            items.append(("insn", ins))
    return items, fns


def code_of(fns):
    mem = {}
    for f in fns.values():
        addr = FN_BASE + FN_STEP * f["index"]
        b = b""
        for ins in f["insns"]:
            h = ins["enc"]
            if f["mode"] == "arm":
                b += int(h, 16).to_bytes(4, "little")
            else:
                for i in range(0, len(h), 4):
                    b += int(h[i:i + 4], 16).to_bytes(2, "little")
        mem[addr] = b
    return mem


def render(items):
    out = []
    for kind, v in items:
        if kind == "raw":
            out.append(v)
        elif kind == "fn":
            out.append("fn %s %s" % (v["name"], v["mode"]))
        elif kind == "insn":
            out.append("  %-9s | %s%s" % (v["enc"], v["asm"], ("  # " + v["comment"]) if v["comment"] else ""))
        else:
            s = "case %s | %s" % (v["fn"], v["inputs"])
            if v["expected"] is not None:
                s += " | -> " + v["expected"]
            if v["comment"]:
                s += "  # " + v["comment"]
            out.append(s)
    return "\n".join(out)


def main():
    if len(sys.argv) != 3 or sys.argv[1] not in ("fill", "check"):
        sys.exit(__doc__)
    mode_, path = sys.argv[1], sys.argv[2]
    items, fns = load(path)
    # encodings
    for f in fns.values():
        missing = [i for i in f["insns"] if i["enc"] is None]
        if mode_ == "fill" and missing:
            for ins, enc in zip(missing, assemble(f["mode"], [i["asm"] for i in missing])):
                ins["enc"] = enc
        elif mode_ == "check":
            for ins, enc in zip(f["insns"], assemble(f["mode"], [i["asm"] for i in f["insns"]])):
                if ins["enc"] != enc:
                    sys.exit("%s: '%s' encodes as %s, file says %s" % (f["name"], ins["asm"], enc, ins["enc"]))
    mem = code_of(fns)
    bad = 0
    for kind, c in items:
        if kind != "case":
            continue
        f = fns[c["fn"]]
        inputs, dumps = parse_tokens(c["inputs"])
        addr = FN_BASE + FN_STEP * f["index"]
        final = run_case(f["mode"], addr, inputs, dumps, mem)
        if "fault" in final:
            sys.exit("case %s | %s: unicorn fault %s" % (c["fn"], c["inputs"], final["fault"]))
        toks = expected_tokens(f["mode"], inputs, final, dumps)
        if c["expected"] is None:
            if mode_ == "check":
                sys.exit("case without expected values: %s | %s" % (c["fn"], c["inputs"]))
            c["expected"] = " ".join(toks)
        elif mode_ == "check":
            want, _ = parse_tokens(c["expected"])
            for t in toks:
                k, v = t.split("=")
                if k.startswith("d:"):
                    pass
            exp_all = dict(initial_state(f["mode"], inputs))
            for k, v in want.items():
                exp_all[k] = v
            for k, v in final.items():
                if k.startswith("d:"):
                    if want.get(k) != v:
                        print("MISMATCH %s | %s: %s unicorn %x file %s" % (c["fn"], c["inputs"], k, v, want.get(k)))
                        bad += 1
                elif exp_all.get(k, 0) != v:
                    print("MISMATCH %s | %s: %s unicorn %x file %x" % (c["fn"], c["inputs"], k, v, exp_all.get(k, 0)))
                    bad += 1
    if mode_ == "fill":
        open(path, "w").write(render(items))
        print("filled", path)
    else:
        print("%d mismatch(es)" % bad)
        sys.exit(1 if bad else 0)


main()
