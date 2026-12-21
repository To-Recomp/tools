// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

#include "arm11/insn.hpp"

namespace arm11::detail {

inline uint32_t bits(uint32_t w, int hi, int lo) { return (w >> lo) & ((2u << (hi - lo)) - 1u); }
inline bool bit(uint32_t w, int n) { return (w >> n) & 1; }
inline int32_t sext(uint32_t v, int n) { return int32_t(v << (32 - n)) >> (32 - n); }
inline uint32_t ror32(uint32_t v, unsigned n) { n &= 31; return n ? (v >> n) | (v << (32 - n)) : v; }

inline Insn start(uint32_t raw, uint32_t addr, uint8_t size, bool thumb) {
    Insn i;
    i.raw = raw;
    i.addr = addr;
    i.size = size;
    i.thumb = thumb;
    return i;
}

inline Insn undefined(const Insn& from) {
    Insn i;
    i.raw = from.raw;
    i.addr = from.addr;
    i.size = from.size;
    i.thumb = from.thumb;
    i.cond = from.cond;
    return i;  // Op::Undefined, Flow::Next
}

inline void set_branch(Insn& i, Flow f, uint32_t target, bool target_thumb) {
    i.flow = f;
    i.has_target = true;
    i.target = target;
    i.target_thumb = target_thumb;
    i.writes_pc = true;
}

// Writes of PC by anything that is not a direct branch: Return for the usual epilogues, IndirectBranch otherwise.
inline void set_pc_write(Insn& i, bool is_return) {
    i.flow = is_return ? Flow::Return : Flow::IndirectBranch;
    i.writes_pc = true;
}

}  // namespace arm11::detail
