#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Assembles a test program (llvm-mc, ld.lld, llvm-objcopy, llvm-readelf) at a base address and writes a C++ include with the words of
the text and the address of every global symbol (k<Prefix>Words, k<Prefix>Syms).
Usage: assemble_flow.py <program.s> <program.inc> <base address, hex> <Prefix>
Used for tests/flow_programs.s (0x101000, Flow) and tests/host_programs/*.s (0x100000, Host<Name>); see tests/README in the arm11 README."""
import os
import subprocess
import sys
import tempfile

src, dst, BASE, PREFIX = sys.argv[1], sys.argv[2], int(sys.argv[3], 16), sys.argv[4]
with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR", "/var/tmp")) as d:
    obj, elf, binf = d + "/f.o", d + "/f.elf", d + "/f.bin"
    subprocess.check_call(["llvm-mc", "--triple=armv6k-none-eabi", "-filetype=obj", "-o", obj, src])
    subprocess.check_call(["ld.lld", "-Ttext=0x%x" % BASE, "-e", "0", "-o", elf, obj])
    subprocess.check_call(["llvm-objcopy", "-O", "binary", "--only-section=.text", elf, binf])
    syms = []
    for ln in subprocess.check_output(["llvm-readelf", "-s", elf], text=True).split("\n"):
        f = ln.split()
        if len(f) == 8 and f[4] == "GLOBAL" and f[6] != "UND":
            syms.append("%s %s %s" % (f[1], f[3], f[7]))
    data = open(binf, "rb").read()
    data += b"\0" * (-len(data) % 4)
    out = ["// SPDX-License-Identifier: GPL-3.0-or-later",
           "// Written by reference/assemble_flow.py from the assembly source next to it; regenerate instead of editing.",
           "static const uint32_t k%sWords[] = {" % PREFIX]
    for i in range(0, len(data), 16):
        out.append("    " + ", ".join("0x%08x" % int.from_bytes(data[j:j + 4], "little") for j in range(i, min(i + 16, len(data)), 4)) + ",")
    out.append("};")
    out.append("static const struct { const char* name; uint32_t addr; bool thumb; } k%sSyms[] = {" % PREFIX)
    for s in sorted(x for x in syms if x):
        addr, kind, name = s.split()
        a = int(addr, 16)
        out.append('    {"%s", 0x%08x, %s},' % (name, a & ~1, "true" if a & 1 else "false"))
    out.append("};")
    open(dst, "w").write("\n".join(out) + "\n")
