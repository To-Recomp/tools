// SPDX-License-Identifier: GPL-3.0-or-later
// Written by reference/assemble_flow.py from the assembly source next to it; regenerate instead of editing.
static const uint32_t kHostBadCallWords[] = {
    0xe59f1008, 0xe12fff31, 0xe3a00000, 0xef000003,
    0x00100200,
};
static const struct { const char* name; uint32_t addr; bool thumb; } kHostBadCallSyms[] = {
    {"_start", 0x00100000, false},
};
