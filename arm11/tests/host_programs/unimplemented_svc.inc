// SPDX-License-Identifier: GPL-3.0-or-later
// Written by reference/assemble_flow.py from the assembly source next to it; regenerate instead of editing.
static const uint32_t kHostUnimplementedSvcWords[] = {
    0xe3a00001, 0xef000011, 0xe3a00000, 0xef000003,
};
static const struct { const char* name; uint32_t addr; bool thumb; } kHostUnimplementedSvcSyms[] = {
    {"_start", 0x00100000, false},
};
