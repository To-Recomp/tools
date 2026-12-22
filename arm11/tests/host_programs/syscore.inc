// SPDX-License-Identifier: GPL-3.0-or-later
// Written by reference/assemble_flow.py from the assembly source next to it; regenerate instead of editing.
static const uint32_t kHostSyscoreWords[] = {
    0xe3a00018, 0xe59f1060, 0xe3a02000, 0xe59f305c,
    0xe3a04001, 0xef000008, 0xe3500000, 0x13a00001,
    0x1a000009, 0xe59f0048, 0xe3a01000, 0xef00000a,
    0xe59f5040, 0xe3a00001, 0xe5850000, 0xe59f0038,
    0xe3a01000, 0xef00000a, 0xeafffffb, 0xef000003,
    0xeafffffd, 0xe59f501c, 0xe5950000, 0xe3500000,
    0x0afffffc, 0xe3a00007, 0xef000003, 0x00100054,
    0x0fffd000, 0x02faf080, 0x0fffe000, 0x000f4240,
};
static const struct { const char* name; uint32_t addr; bool thumb; } kHostSyscoreSyms[] = {
    {"_start", 0x00100000, false},
};
