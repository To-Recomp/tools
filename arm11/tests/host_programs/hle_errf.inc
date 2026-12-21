// SPDX-License-Identifier: GPL-3.0-or-later
// Written by reference/assemble_flow.py from the assembly source next to it; regenerate instead of editing.
static const uint32_t kHostHleErrfWords[] = {
    0xee1d4f70, 0xe28f1060, 0xef00002d, 0xe3500000,
    0x13a00001, 0x1a000013, 0xe1a05001, 0xe3a00b42,
    0xe5840080, 0xe3a01000, 0xe2842084, 0xe3a03020,
    0xe4821004, 0xe2533001, 0x1afffffc, 0xe3a00004,
    0xe5840084, 0xe59f0028, 0xe5840088, 0xe3a00601,
    0xe584008c, 0xe59f001c, 0xe58400a4, 0xe1a00005,
    0xef000032, 0xe3a00005, 0xef000003, 0x3a727265,
    0x00000066, 0xc8804464, 0x6d6f6f62,
};
static const struct { const char* name; uint32_t addr; bool thumb; } kHostHleErrfSyms[] = {
    {"_start", 0x00100000, false},
};
