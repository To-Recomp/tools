// SPDX-License-Identifier: GPL-3.0-or-later
// Written by reference/assemble_flow.py from the assembly source next to it; regenerate instead of editing.
static const uint32_t kHostMutexExitWords[] = {
    0xe3a01000, 0xef000013, 0xe1a08001, 0xe3a00030,
    0xe59f106c, 0xe1a02008, 0xe59f3068, 0xe3a04000,
    0xef000008, 0xe3500000, 0x13a00001, 0x1a00000e,
    0xe1a00001, 0xe3e02000, 0xe3e03000, 0xef000024,
    0xe3500000, 0x13a00002, 0x1a000007, 0xe1a00008,
    0xe59f2034, 0xe3a03000, 0xef000024, 0xe3500000,
    0x13a00003, 0x1a000000, 0xe3a00000, 0xef000003,
    0xe92d4010, 0xe3e02000, 0xe3e03000, 0xef000024,
    0xef000009, 0x00100070, 0x0fffd000, 0x3b9aca00,
};
static const struct { const char* name; uint32_t addr; bool thumb; } kHostMutexExitSyms[] = {
    {"_start", 0x00100000, false},
};
