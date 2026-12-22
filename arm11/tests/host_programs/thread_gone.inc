// SPDX-License-Identifier: GPL-3.0-or-later
// Written by reference/assemble_flow.py from the assembly source next to it; regenerate instead of editing.
static const uint32_t kHostThreadGoneWords[] = {
    0xe3a00030, 0xe59f1024, 0xe3a02000, 0xe59f3020,
    0xe3a04000, 0xef000008, 0xe59f0018, 0xe3a01000,
    0xef00000a, 0xeafffffe, 0xe3a00000, 0xef000009,
    0x00100028, 0x0fffd000, 0x05f5e100,
};
static const struct { const char* name; uint32_t addr; bool thumb; } kHostThreadGoneSyms[] = {
    {"_start", 0x00100000, false},
};
