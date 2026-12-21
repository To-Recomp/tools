// SPDX-License-Identifier: GPL-3.0-or-later
// Tiny encoders and an image builder for the analysis tests. Encodings are worked out by hand from the ARM ARM; the decoder tests
// check them against an independent assembler.
#pragma once
#include <cstdint>
#include <vector>

#include "arm11/container.hpp"

namespace tasm {

constexpr uint32_t kBase = 0x100000;
constexpr uint32_t kBxLr = 0xE12FFF1E, kPushLr = 0xE92D4010 /* push {r4, lr} */, kPopPc = 0xE8BD8010 /* pop {r4, pc} */;
constexpr uint32_t kNop = 0xE1A00000, kMovPcLr = 0xE1A0F00E, kUndef = 0xE7F000F0;
constexpr uint16_t kTPush = 0xB510 /* push {r4, lr} */, kTPop = 0xBD10 /* pop {r4, pc} */, kTBxLr = 0x4770, kTNop = 0x46C0;

inline uint32_t off24(uint32_t from, uint32_t to) { return ((to - (from + 8)) >> 2) & 0xFFFFFF; }
inline uint32_t b(uint32_t from, uint32_t to, uint32_t cond = 0xE) { return cond << 28 | 0x0A000000 | off24(from, to); }
inline uint32_t bl(uint32_t from, uint32_t to) { return 0xEB000000 | off24(from, to); }
inline uint32_t blx(uint32_t from, uint32_t to) {  // to a Thumb address (halfword aligned)
    uint32_t off = to - (from + 8);
    return 0xFA000000 | (((off >> 2) & 0xFFFFFF)) | ((off >> 1 & 1) << 24);
}
inline uint32_t ldr_lit(uint32_t rd, uint32_t from, uint32_t lit) { return 0xE59F0000 | rd << 12 | (lit - (from + 8)); }
inline uint32_t cmp_imm(uint32_t rn, uint32_t imm) { return 0xE3500000 | rn << 16 | imm; }
inline uint32_t bx(uint32_t rm, uint32_t cond = 0xE) { return cond << 28 | 0x012FFF10 | rm; }
inline uint32_t mov_reg(uint32_t rd, uint32_t rm) { return 0xE1A00000 | rd << 12 | rm; }
constexpr uint32_t kLdrLsPcPc = 0x979FF100;  // ldrls pc, [pc, r0, lsl #2]
constexpr uint32_t kAddLsPcPc = 0x908FF100;  // addls pc, pc, r0, lsl #2

inline uint16_t t_b(uint32_t from, uint32_t to) { return uint16_t(0xE000 | (((to - (from + 4)) >> 1) & 0x7FF)); }
inline void t_bl(uint32_t from, uint32_t to, uint16_t out[2], bool blx = false) {
    // BLX: the target is (from + 4 + off) & ~3 and bit 0 of the offset is zero, so aim from the word-aligned base
    uint32_t off = blx ? to - ((from + 4) & ~3u) : to - (from + 4);
    out[0] = uint16_t(0xF000 | ((off >> 12) & 0x7FF));
    out[1] = uint16_t((blx ? 0xE800 : 0xF800) | ((off >> 1) & 0x7FF));
}

struct Prog {
    arm11::Image img;
    explicit Prog(uint32_t text_size = 0x1000, uint32_t ro_size = 0x100) {
        arm11::Region t;
        t.name = "text";
        t.base = kBase;
        t.exec = true;
        t.bytes.resize(text_size);
        arm11::Region r;
        r.name = "ro";
        r.base = kBase + text_size;
        r.bytes.assign(ro_size, 0);
        img.regions = {t, r};
        img.entry = kBase;
        for (uint32_t i = 0; i + 4 <= text_size; i += 4) put32(kBase + i, kUndef);  // unreached space is undecodable
    }
    uint8_t* at(uint32_t addr) {
        for (auto& r : img.regions)
            if (addr >= r.base && addr - r.base < r.bytes.size()) return &r.bytes[addr - r.base];
        return nullptr;
    }
    void put32(uint32_t addr, uint32_t w) {
        uint8_t* p = at(addr);
        for (int i = 0; i < 4; i++) p[i] = uint8_t(w >> (8 * i));
    }
    void put16(uint32_t addr, uint16_t h) {
        uint8_t* p = at(addr);
        p[0] = uint8_t(h), p[1] = uint8_t(h >> 8);
    }
    // consecutive ARM words
    void code(uint32_t addr, std::initializer_list<uint32_t> words) {
        for (uint32_t w : words) put32(addr, w), addr += 4;
    }
    void tcode(uint32_t addr, std::initializer_list<uint16_t> hws) {
        for (uint16_t h : hws) put16(addr, h), addr += 2;
    }
    uint32_t ro_base() const { return img.regions[1].base; }
};

}  // namespace tasm
