// SPDX-License-Identifier: GPL-3.0-or-later
// Instruction semantics called by the generated code with constant register numbers and immediates (the host compiler folds them).
// ARMv6K + VFPv2 as the 3DS ARM11 runs it in user mode: unaligned accesses allowed, no exceptions other than the faults of Cpu.
#pragma once
#include <cfenv>
#include <climits>
#include <cmath>
#include <cstring>

#include "arm11rt/cpu.hpp"

namespace arm11rt {

// ---- memory access ------------------------------------------------------------------------------------------------------

uint32_t ld_slow(Cpu& c, uint32_t a, unsigned n);          // n = 1, 2, 4 bytes, little endian, may cross pages
void st_slow(Cpu& c, uint32_t a, uint32_t v, unsigned n);

inline uint32_t ld32(Cpu& c, uint32_t a) {
    const uint8_t* p = c.pg_r[a >> kPageShift];
    const uint32_t o = a & (kPageSize - 1);
    if (ARM11_LIKELY(p && o <= kPageSize - 4)) {
        uint32_t v;
        std::memcpy(&v, p + o, 4);
        return v;
    }
    return ld_slow(c, a, 4);
}
inline uint32_t ld16(Cpu& c, uint32_t a) {
    const uint8_t* p = c.pg_r[a >> kPageShift];
    const uint32_t o = a & (kPageSize - 1);
    if (ARM11_LIKELY(p && o <= kPageSize - 2)) {
        uint16_t v;
        std::memcpy(&v, p + o, 2);
        return v;
    }
    return ld_slow(c, a, 2);
}
inline uint32_t ld8(Cpu& c, uint32_t a) {
    const uint8_t* p = c.pg_r[a >> kPageShift];
    if (ARM11_LIKELY(p)) return p[a & (kPageSize - 1)];
    return ld_slow(c, a, 1);
}
inline uint32_t ld16s(Cpu& c, uint32_t a) { return uint32_t(int32_t(int16_t(ld16(c, a)))); }
inline uint32_t ld8s(Cpu& c, uint32_t a) { return uint32_t(int32_t(int8_t(ld8(c, a)))); }

inline void st32(Cpu& c, uint32_t a, uint32_t v) {
    uint8_t* p = c.pg_w[a >> kPageShift];
    const uint32_t o = a & (kPageSize - 1);
    if (ARM11_LIKELY(p && o <= kPageSize - 4)) {
        std::memcpy(p + o, &v, 4);
        return;
    }
    st_slow(c, a, v, 4);
}
inline void st16(Cpu& c, uint32_t a, uint32_t v) {
    uint8_t* p = c.pg_w[a >> kPageShift];
    const uint32_t o = a & (kPageSize - 1);
    if (ARM11_LIKELY(p && o <= kPageSize - 2)) {
        const uint16_t h = uint16_t(v);
        std::memcpy(p + o, &h, 2);
        return;
    }
    st_slow(c, a, v, 2);
}
inline void st8(Cpu& c, uint32_t a, uint32_t v) {
    uint8_t* p = c.pg_w[a >> kPageShift];
    if (ARM11_LIKELY(p)) {
        p[a & (kPageSize - 1)] = uint8_t(v);
        return;
    }
    st_slow(c, a, v, 1);
}

// Exclusive monitor (LDREX/STREX). The store succeeds when the monitor is open for the same address and size and the memory
// still holds the value that was loaded (host compare-and-swap). A store by another thread that restores the old value in
// between is not noticed (ABA): the exclusive pair then behaves as if no store happened.
uint32_t ldrex(Cpu& c, uint32_t a, unsigned size);               // size 1, 2, 4
uint32_t strex(Cpu& c, uint32_t a, uint32_t v, unsigned size);   // returns 0 on success, 1 on failure
void ldrexd(Cpu& c, uint32_t a, uint32_t& lo, uint32_t& hi);
uint32_t strexd(Cpu& c, uint32_t a, uint32_t lo, uint32_t hi);
inline void clrex(Cpu& c) { c.ex_size = 0; }
uint32_t swp(Cpu& c, uint32_t a, uint32_t v, unsigned size);     // atomic exchange, returns the old value

inline void ld64(Cpu& c, uint32_t a, uint32_t& lo, uint32_t& hi) {
    lo = ld32(c, a);
    hi = ld32(c, a + 4);
}
inline void st64(Cpu& c, uint32_t a, uint32_t lo, uint32_t hi) {
    st32(c, a, lo);
    st32(c, a + 4, hi);
}

// ---- flags and the shifter ----------------------------------------------------------------------------------------------

inline uint32_t add_nzcv(Cpu& c, uint32_t a, uint32_t b, uint32_t cin) {
    const uint64_t s = uint64_t(a) + b + cin;
    const uint32_t r = uint32_t(s);
    c.nf = uint8_t(r >> 31);
    c.zf = r == 0;
    c.cf = uint8_t(s >> 32);
    c.vf = uint8_t((~(a ^ b) & (a ^ r)) >> 31);
    return r;
}
inline uint32_t sub_nzcv(Cpu& c, uint32_t a, uint32_t b) { return add_nzcv(c, a, ~b, 1); }
inline uint32_t logic_nz(Cpu& c, uint32_t r) {
    c.nf = uint8_t(r >> 31);
    c.zf = r == 0;
    return r;
}

// Shifts by an immediate (amount already in the architectural range: LSL 1..31, LSR/ASR 1..32, ROR 1..31) and by a register
// (amount = Rs & 0xFF, any value). The `_c` forms also set the carry flag (shifter carry-out).
inline uint32_t lsl_i(uint32_t v, unsigned n) { return v << n; }
inline uint32_t lsr_i(uint32_t v, unsigned n) { return n >= 32 ? 0 : v >> n; }
inline uint32_t asr_i(uint32_t v, unsigned n) { return uint32_t(int32_t(v) >> (n >= 32 ? 31 : n)); }
inline uint32_t ror_i(uint32_t v, unsigned n) { n &= 31; return n ? (v >> n) | (v << (32 - n)) : v; }
inline uint32_t rrx_i(const Cpu& c, uint32_t v) { return (uint32_t(c.cf) << 31) | (v >> 1); }
inline uint32_t lsl_ic(Cpu& c, uint32_t v, unsigned n) { c.cf = uint8_t((v >> (32 - n)) & 1); return v << n; }
inline uint32_t lsr_ic(Cpu& c, uint32_t v, unsigned n) { c.cf = uint8_t(n >= 32 ? v >> 31 : (v >> (n - 1)) & 1); return lsr_i(v, n); }
inline uint32_t asr_ic(Cpu& c, uint32_t v, unsigned n) { c.cf = uint8_t(n >= 32 ? v >> 31 : (v >> (n - 1)) & 1); return asr_i(v, n); }
inline uint32_t ror_ic(Cpu& c, uint32_t v, unsigned n) { const uint32_t r = ror_i(v, n); c.cf = uint8_t(r >> 31); return r; }
inline uint32_t rrx_ic(Cpu& c, uint32_t v) { const uint32_t r = rrx_i(c, v); c.cf = uint8_t(v & 1); return r; }

inline uint32_t lsl_r(uint32_t v, uint32_t n) { return n >= 32 ? 0 : v << n; }
inline uint32_t lsr_r(uint32_t v, uint32_t n) { return n >= 32 ? 0 : v >> n; }
inline uint32_t asr_r(uint32_t v, uint32_t n) { return uint32_t(int32_t(v) >> (n >= 32 ? 31 : n)); }
inline uint32_t ror_r(uint32_t v, uint32_t n) { return ror_i(v, n & 31); }
inline uint32_t lsl_rc(Cpu& c, uint32_t v, uint32_t n) {
    if (n == 0) return v;
    c.cf = n > 32 ? 0 : uint8_t((v >> (32 - n)) & 1);
    return lsl_r(v, n);
}
inline uint32_t lsr_rc(Cpu& c, uint32_t v, uint32_t n) {
    if (n == 0) return v;
    c.cf = n > 32 ? 0 : uint8_t((v >> (n - 1)) & 1);
    return lsr_r(v, n);
}
inline uint32_t asr_rc(Cpu& c, uint32_t v, uint32_t n) {
    if (n == 0) return v;
    c.cf = n >= 32 ? uint8_t(v >> 31) : uint8_t((v >> (n - 1)) & 1);
    return asr_r(v, n);
}
inline uint32_t ror_rc(Cpu& c, uint32_t v, uint32_t n) {
    if (n == 0) return v;
    n &= 31;
    const uint32_t r = ror_i(v, n);
    c.cf = uint8_t(r >> 31);  // n == 0 here means a multiple of 32: the value is unchanged and the carry is bit 31
    return r;
}

// Condition codes.
inline bool cond_hi(const Cpu& c) { return c.cf && !c.zf; }
inline bool cond_ge(const Cpu& c) { return c.nf == c.vf; }
inline bool cond_gt(const Cpu& c) { return !c.zf && c.nf == c.vf; }

// ---- multiplies ---------------------------------------------------------------------------------------------------------

inline void set_nz64(Cpu& c, uint64_t v) {
    c.nf = uint8_t(v >> 63);
    c.zf = v == 0;
}
inline int32_t half(uint32_t v, bool top) { return int16_t(top ? v >> 16 : v); }
inline uint32_t sat32(Cpu& c, int64_t s) {
    if (s > INT32_MAX) { c.qf = 1; return 0x7FFFFFFFu; }
    if (s < INT32_MIN) { c.qf = 1; return 0x80000000u; }
    return uint32_t(s);
}
inline void q_overflow(Cpu& c, int64_t s) {
    if (s > INT32_MAX || s < INT32_MIN) c.qf = 1;
}

inline void umull(Cpu& c, int lo, int hi, uint32_t a, uint32_t b, bool s) {
    const uint64_t p = uint64_t(a) * b;
    c.r[lo] = uint32_t(p), c.r[hi] = uint32_t(p >> 32);
    if (s) set_nz64(c, p);
}
inline void umlal(Cpu& c, int lo, int hi, uint32_t a, uint32_t b, bool s) {
    const uint64_t p = uint64_t(a) * b + (uint64_t(c.r[hi]) << 32 | c.r[lo]);
    c.r[lo] = uint32_t(p), c.r[hi] = uint32_t(p >> 32);
    if (s) set_nz64(c, p);
}
inline void smull(Cpu& c, int lo, int hi, uint32_t a, uint32_t b, bool s) {
    const uint64_t p = uint64_t(int64_t(int32_t(a)) * int32_t(b));
    c.r[lo] = uint32_t(p), c.r[hi] = uint32_t(p >> 32);
    if (s) set_nz64(c, p);
}
inline void smlal(Cpu& c, int lo, int hi, uint32_t a, uint32_t b, bool s) {
    const uint64_t p = uint64_t(int64_t(int32_t(a)) * int32_t(b)) + (uint64_t(c.r[hi]) << 32 | c.r[lo]);
    c.r[lo] = uint32_t(p), c.r[hi] = uint32_t(p >> 32);
    if (s) set_nz64(c, p);
}
inline void umaal(Cpu& c, int lo, int hi, uint32_t a, uint32_t b) {
    const uint64_t p = uint64_t(a) * b + c.r[lo] + c.r[hi];
    c.r[lo] = uint32_t(p), c.r[hi] = uint32_t(p >> 32);
}
// SMLA<x><y>, SMUL<x><y>: Q is set when the accumulate overflows.
inline uint32_t smla(Cpu& c, uint32_t a, uint32_t b, uint32_t acc, bool x, bool y) {
    const int64_t s = int64_t(half(a, x)) * half(b, y) + int32_t(acc);
    q_overflow(c, s);
    return uint32_t(s);
}
inline uint32_t smul(uint32_t a, uint32_t b, bool x, bool y) { return uint32_t(half(a, x) * half(b, y)); }
inline uint32_t smlaw(Cpu& c, uint32_t a, uint32_t b, uint32_t acc, bool y) {
    const int64_t s = ((int64_t(int32_t(a)) * half(b, y)) >> 16) + int32_t(acc);
    q_overflow(c, s);
    return uint32_t(s);
}
inline uint32_t smulw(uint32_t a, uint32_t b, bool y) { return uint32_t((int64_t(int32_t(a)) * half(b, y)) >> 16); }
inline void smlalxy(Cpu& c, int lo, int hi, uint32_t a, uint32_t b, bool x, bool y) {
    const int64_t p = int64_t(half(a, x)) * half(b, y) + int64_t(uint64_t(c.r[hi]) << 32 | c.r[lo]);
    c.r[lo] = uint32_t(p), c.r[hi] = uint32_t(uint64_t(p) >> 32);
}
inline uint32_t swap_halves(uint32_t v) { return v << 16 | v >> 16; }
// SMLAD/SMUAD (sub = false) and SMLSD/SMUSD (sub = true); acc = 0 for the SMUxD forms. X swaps the halves of b.
inline uint32_t smlad(Cpu& c, uint32_t a, uint32_t b, uint32_t acc, bool sub, bool x) {
    if (x) b = swap_halves(b);
    const int64_t p1 = int64_t(half(a, false)) * half(b, false), p2 = int64_t(half(a, true)) * half(b, true);
    const int64_t s = (sub ? p1 - p2 : p1 + p2) + int32_t(acc);
    q_overflow(c, s);
    return uint32_t(s);
}
inline void smlald(Cpu& c, int lo, int hi, uint32_t a, uint32_t b, bool sub, bool x) {
    if (x) b = swap_halves(b);
    const int64_t p1 = int64_t(half(a, false)) * half(b, false), p2 = int64_t(half(a, true)) * half(b, true);
    const uint64_t s = uint64_t(sub ? p1 - p2 : p1 + p2) + (uint64_t(c.r[hi]) << 32 | c.r[lo]);
    c.r[lo] = uint32_t(s), c.r[hi] = uint32_t(s >> 32);
}
// SMMLA / SMMUL (acc = 0) and SMMLS; round adds 0x80000000 before the shift.
inline uint32_t smmla(uint32_t a, uint32_t b, uint32_t acc, bool round) {
    int64_t s = int64_t(uint64_t(acc) << 32) + int64_t(int32_t(a)) * int32_t(b);
    if (round) s += 0x80000000LL;
    return uint32_t(uint64_t(s) >> 32);
}
inline uint32_t smmls(uint32_t a, uint32_t b, uint32_t acc, bool round) {
    int64_t s = int64_t(uint64_t(acc) << 32) - int64_t(int32_t(a)) * int32_t(b);
    if (round) s += 0x80000000LL;
    return uint32_t(uint64_t(s) >> 32);
}
inline uint32_t usad8(uint32_t a, uint32_t b, uint32_t acc) {
    uint32_t s = acc;
    for (int i = 0; i < 32; i += 8) {
        const int x = int((a >> i) & 0xFF), y = int((b >> i) & 0xFF);
        s += uint32_t(x > y ? x - y : y - x);
    }
    return s;
}

// ---- saturation, packing, extension, parallel arithmetic ----------------------------------------------------------------

inline uint32_t qadd(Cpu& c, uint32_t a, uint32_t b) { return sat32(c, int64_t(int32_t(a)) + int32_t(b)); }
inline uint32_t qsub(Cpu& c, uint32_t a, uint32_t b) { return sat32(c, int64_t(int32_t(a)) - int32_t(b)); }
inline uint32_t qdadd(Cpu& c, uint32_t a, uint32_t b) { return qadd(c, a, sat32(c, 2 * int64_t(int32_t(b)))); }
inline uint32_t qdsub(Cpu& c, uint32_t a, uint32_t b) { return qsub(c, a, sat32(c, 2 * int64_t(int32_t(b)))); }
inline uint32_t ssat(Cpu& c, uint32_t v, unsigned n) {  // n = 1..32
    const int64_t hi = (int64_t(1) << (n - 1)) - 1, lo = -(int64_t(1) << (n - 1)), x = int32_t(v);
    if (x > hi) { c.qf = 1; return uint32_t(hi); }
    if (x < lo) { c.qf = 1; return uint32_t(lo); }
    return v;
}
inline uint32_t usat(Cpu& c, uint32_t v, unsigned n) {  // n = 0..31
    const int64_t hi = (int64_t(1) << n) - 1, x = int32_t(v);
    if (x > hi) { c.qf = 1; return uint32_t(hi); }
    if (x < 0) { c.qf = 1; return 0; }
    return v;
}
inline uint32_t ssat16(Cpu& c, uint32_t v, unsigned n) {
    const uint32_t lo = ssat(c, uint32_t(int32_t(int16_t(v))), n), hi = ssat(c, uint32_t(int32_t(int16_t(v >> 16))), n);
    return (lo & 0xFFFF) | hi << 16;
}
inline uint32_t usat16(Cpu& c, uint32_t v, unsigned n) {
    const uint32_t lo = usat(c, uint32_t(int32_t(int16_t(v))), n), hi = usat(c, uint32_t(int32_t(int16_t(v >> 16))), n);
    return (lo & 0xFFFF) | hi << 16;
}
inline uint32_t pkhbt(uint32_t rn, uint32_t shifted_rm) { return (rn & 0xFFFF) | (shifted_rm & 0xFFFF0000u); }
inline uint32_t pkhtb(uint32_t rn, uint32_t shifted_rm) { return (rn & 0xFFFF0000u) | (shifted_rm & 0xFFFF); }
inline uint32_t sel(const Cpu& c, uint32_t a, uint32_t b) {
    uint32_t r = 0;
    for (int i = 0; i < 4; i++) r |= ((c.ge >> i) & 1 ? a : b) & (0xFFu << (8 * i));
    return r;
}
inline uint32_t sxtb(uint32_t v) { return uint32_t(int32_t(int8_t(v))); }
inline uint32_t sxth(uint32_t v) { return uint32_t(int32_t(int16_t(v))); }
inline uint32_t sxtb16(uint32_t v) { return (sxtb(v) & 0xFFFF) | (sxtb(v >> 16) << 16); }
inline uint32_t uxtb16(uint32_t v) { return v & 0x00FF00FFu; }
inline uint32_t add16x2(uint32_t a, uint32_t b) { return (((a & 0xFFFF) + (b & 0xFFFF)) & 0xFFFF) | ((a & 0xFFFF0000u) + (b & 0xFFFF0000u)); }
inline uint32_t rev(uint32_t v) { return v >> 24 | (v >> 8 & 0xFF00) | (v << 8 & 0xFF0000) | v << 24; }
inline uint32_t rev16(uint32_t v) { return (v >> 8 & 0x00FF00FFu) | (v << 8 & 0xFF00FF00u); }
inline uint32_t revsh(uint32_t v) { return uint32_t(int32_t(int16_t((v >> 8 & 0xFF) | (v << 8 & 0xFF00)))); }
inline uint32_t clz(uint32_t v) {
    if (!v) return 32;
    uint32_t n = 0;
    while (!(v & 0x80000000u)) v <<= 1, n++;
    return n;
}

// Parallel add/subtract. prefix: 0 S, 1 Q, 2 SH, 3 U, 4 UQ, 5 UH. op: 0 ADD16, 1 ASX, 2 SAX, 3 SUB16, 4 ADD8, 5 SUB8.
// S and U set GE; the others do not.
inline uint32_t parallel(Cpu& c, int prefix, int op, uint32_t a, uint32_t b) {
    const bool sgn = prefix <= 2, wide = op < 4;
    const int bits = wide ? 16 : 8, lanes = wide ? 2 : 4;
    const int64_t mask = (int64_t(1) << bits) - 1;
    uint32_t res = 0, ge = 0;
    for (int i = 0; i < lanes; i++) {
        const int j = (op == 1 || op == 2) ? lanes - 1 - i : i;  // operand lane of b
        auto lane = [&](uint32_t v, int k) -> int64_t {
            const int64_t u = (v >> (bits * k)) & mask;
            return sgn ? (u >= (int64_t(1) << (bits - 1)) ? u - (int64_t(1) << bits) : u) : u;
        };
        const int64_t x = lane(a, i), y = lane(b, j);
        bool add;
        switch (op) {
            case 0: case 4: add = true; break;
            case 3: case 5: add = false; break;
            case 1: add = i == 1; break;  // ASX: high lane adds, low lane subtracts
            default: add = i == 0; break;  // SAX
        }
        int64_t e = add ? x + y : x - y;
        bool g = sgn ? e >= 0 : (add ? e > mask : e >= 0);
        if (prefix == 1) e = e > (int64_t(1) << (bits - 1)) - 1 ? (int64_t(1) << (bits - 1)) - 1 : e < -(int64_t(1) << (bits - 1)) ? -(int64_t(1) << (bits - 1)) : e;
        else if (prefix == 4) e = e > mask ? mask : e < 0 ? 0 : e;
        else if (prefix == 2 || prefix == 5) e >>= 1;
        res |= uint32_t(e & mask) << (bits * i);
        if (g) ge |= wide ? 3u << (2 * i) : 1u << i;
    }
    if (prefix == 0 || prefix == 3) c.ge = uint8_t(ge);
    return res;
}

// ---- status register and coprocessor 15 ---------------------------------------------------------------------------------

inline uint32_t cpsr_read(const Cpu& c, bool thumb) {
    return uint32_t(c.nf) << 31 | uint32_t(c.zf) << 30 | uint32_t(c.cf) << 29 | uint32_t(c.vf) << 28 | uint32_t(c.qf) << 27 |
           uint32_t(c.ge) << 16 | (thumb ? 0x20u : 0u) | 0x10u;  // user mode
}
inline void msr_write(Cpu& c, uint32_t v, unsigned mask) {  // field mask f s x c; only the flag fields have an effect in user mode
    if (mask & 8) c.nf = uint8_t(v >> 31 & 1), c.zf = uint8_t(v >> 30 & 1), c.cf = uint8_t(v >> 29 & 1), c.vf = uint8_t(v >> 28 & 1), c.qf = uint8_t(v >> 27 & 1);
    if (mask & 4) c.ge = uint8_t(v >> 16 & 15);
}
[[noreturn]] void unsupported(Cpu& c, uint32_t addr, const char* what);  // privileged or unimplemented instruction
[[noreturn]] void undefined(Cpu& c, uint32_t addr, uint32_t raw);
[[noreturn]] void bkpt(Cpu& c, uint32_t imm);
[[noreturn]] void fell_off(Cpu& c, uint32_t addr, const char* why);
[[noreturn]] void bad_table(Cpu& c, uint32_t addr, uint32_t value);
void barrier();  // DMB / DSB / ISB, cache maintenance
void hint_yield(Cpu& c);  // YIELD / WFE / WFI

// ---- VFP ----------------------------------------------------------------------------------------------------------------

inline float fget32(const Cpu& c, int i) { float f; std::memcpy(&f, &c.s[i], 4); return f; }
inline void fset32(Cpu& c, int i, float f) { std::memcpy(&c.s[i], &f, 4); }
inline double fget64(const Cpu& c, int i) {
    const uint64_t u = uint64_t(c.s[2 * i + 1]) << 32 | c.s[2 * i];
    double d;
    std::memcpy(&d, &u, 8);
    return d;
}
inline void fset64(Cpu& c, int i, double d) {
    uint64_t u;
    std::memcpy(&u, &d, 8);
    c.s[2 * i] = uint32_t(u), c.s[2 * i + 1] = uint32_t(u >> 32);
}
// Arithmetic: IEEE results from the host, with the NaN rules of the VFP (an operand NaN is propagated quieted, signalling first;
// an invalid operation gives the default NaN 0x7FC00000 whatever sign the host produces). Rounding is to nearest; flush-to-zero
// and default-NaN mode (FPSCR FZ, DN) are not emulated.
inline float nan_pick(float r, float a, float b) {
    uint32_t ua, ub, ur;
    std::memcpy(&ua, &a, 4);
    std::memcpy(&ub, &b, 4);
    const bool sa = (ua & 0x7FC00000u) == 0x7F800000u && (ua & 0x7FFFFFu), sb = (ub & 0x7FC00000u) == 0x7F800000u && (ub & 0x7FFFFFu);
    if (sa) ur = ua | 0x400000u;
    else if (sb) ur = ub | 0x400000u;
    else if (a != a) ur = ua;
    else if (b != b) ur = ub;
    else {
        ur = 0x7FC00000u;
        if (ARM11_UNLIKELY(invalid_op_hook != nullptr) && current_cpu) invalid_op_hook(*current_cpu, double(a), double(b));
    }
    std::memcpy(&r, &ur, 4);
    return r;
}
inline double nan_pick(double r, double a, double b) {
    uint64_t ua, ub, ur;
    std::memcpy(&ua, &a, 8);
    std::memcpy(&ub, &b, 8);
    const uint64_t quiet = 0x0008000000000000ull, frac = 0x000FFFFFFFFFFFFFull;
    const bool sa = (ua & 0x7FF8000000000000ull) == 0x7FF0000000000000ull && (ua & frac), sb = (ub & 0x7FF8000000000000ull) == 0x7FF0000000000000ull && (ub & frac);
    if (sa) ur = ua | quiet;
    else if (sb) ur = ub | quiet;
    else if (a != a) ur = ua;
    else if (b != b) ur = ub;
    else {
        ur = 0x7FF8000000000000ull;
        if (ARM11_UNLIKELY(invalid_op_hook != nullptr) && current_cpu) invalid_op_hook(*current_cpu, a, b);
    }
    std::memcpy(&r, &ur, 8);
    return r;
}
template <class T> inline T fp_add(T a, T b) { const T r = a + b; return ARM11_UNLIKELY(r != r) ? nan_pick(r, a, b) : r; }
template <class T> inline T fp_sub(T a, T b) { const T r = a - b; return ARM11_UNLIKELY(r != r) ? nan_pick(r, a, b) : r; }
template <class T> inline T fp_mul(T a, T b) { const T r = a * b; return ARM11_UNLIKELY(r != r) ? nan_pick(r, a, b) : r; }
template <class T> inline T fp_div(T a, T b) { const T r = a / b; return ARM11_UNLIKELY(r != r) ? nan_pick(r, a, b) : r; }
template <class T> inline T fp_sqrt(T a) { const T r = std::sqrt(a); return ARM11_UNLIKELY(r != r) ? nan_pick(r, a, a) : r; }

// The cumulative exception flags (FPSCR IOC DZC OFC UFC IXC) are kept by the host FPU; they are merged into Cpu::fpscr when the
// guest reads FPSCR (and by sync_fpscr). Conversions to integers set them directly.
inline void sync_fpscr(Cpu& c) {
    const int ex = std::fetestexcept(FE_ALL_EXCEPT);
    if (ex) {
        c.fpscr |= (ex & FE_INVALID ? 1u : 0u) | (ex & FE_DIVBYZERO ? 2u : 0u) | (ex & FE_OVERFLOW ? 4u : 0u) | (ex & FE_UNDERFLOW ? 8u : 0u) | (ex & FE_INEXACT ? 16u : 0u);
        std::feclearexcept(FE_ALL_EXCEPT);
    }
}
// VCMP / VCMPE: FPSCR N Z C V
inline void vcmp(Cpu& c, double a, double b, bool signal_nan) {
    uint32_t f;
    if (std::isnan(a) || std::isnan(b)) {
        f = 0x3;
        if (signal_nan) c.fpscr |= 1;  // VCMPE: any NaN is an invalid operation
    } else if (a == b) f = 0x6;
    else if (a < b) f = 0x8;
    else f = 0x2;
    c.fpscr = (c.fpscr & 0x0FFFFFFFu) | f << 28;
}
inline uint32_t vcvt_to_int(Cpu& c, double x, bool is_signed, bool round_zero) {
    if (std::isnan(x)) { c.fpscr |= 1; return 0; }
    double r;
    if (round_zero) r = std::trunc(x);
    else switch ((c.fpscr >> 22) & 3) {
        case 1: r = std::ceil(x); break;
        case 2: r = std::floor(x); break;
        case 3: r = std::trunc(x); break;
        default: r = std::nearbyint(x); break;
    }
    const double lo = is_signed ? -2147483648.0 : 0.0, hi = is_signed ? 2147483647.0 : 4294967295.0;
    if (r > hi) { c.fpscr |= 1; return is_signed ? 0x7FFFFFFFu : 0xFFFFFFFFu; }
    if (r < lo) { c.fpscr |= 1; return is_signed ? 0x80000000u : 0u; }
    if (r != x) c.fpscr |= 16;
    return is_signed ? uint32_t(int32_t(r)) : uint32_t(r);
}
inline uint32_t vmrs(Cpu& c, uint32_t id, uint32_t addr) {
    switch (id) {
        case 1: sync_fpscr(c); return c.fpscr;
        case 8: return c.fpexc;
        default: unsupported(c, addr, "vmrs of a VFP system register other than FPSCR and FPEXC");
    }
}
void vmsr(Cpu& c, uint32_t id, uint32_t v, uint32_t addr);  // FPSCR, FPEXC

// Short vectors: FPSCR LEN (bits 18:16, length LEN + 1) and STRIDE (bits 21:20, 0b00 stride 1, 0b11 stride 2). With LEN = 0 every operation
// is scalar; otherwise the data-processing instructions below run through vfp_vector.
inline bool vlen(const Cpu& c) { return (c.fpscr & 0x00070000u) != 0; }
enum VecOp : unsigned { kVAdd, kVSub, kVMul, kVNmul, kVDiv, kVMla, kVMls, kVNmla, kVNmls, kVAbs, kVNeg, kVSqrt, kVCpy };
// Fd, Fn, Fm are register numbers of the instruction (single: s0-s31, double: d0-d15). A destination in bank 0 (s0-s7, d0-d3) makes the
// operation scalar; a source in bank 0 of a vector operation is the same scalar for every element; the others step through their bank
// (8 singles, 4 doubles) and wrap inside it. The elements are computed in order on the register file.
void vfp_vector(Cpu& c, unsigned op, bool dbl, unsigned d, unsigned n, unsigned m);

}  // namespace arm11rt
