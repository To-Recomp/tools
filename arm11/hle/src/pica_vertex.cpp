// SPDX-License-Identifier: GPL-3.0-or-later
#include "pica_vertex.hpp"

#include <algorithm>
#include <cstring>

#include "pica_regs.hpp"

namespace ctrhle::pica {

namespace {
struct Loader {
    uint32_t offset = 0, bytes = 0, count = 0;
    uint8_t comp[12] = {};
};
struct AttrSrc {
    int loader = -1;
    uint32_t offset = 0;  // inside the vertex
};
uint32_t fmt_size(uint32_t f) { return f == 3 ? 4 : f == 2 ? 2 : 1; }
}  // namespace

bool load_vertex_inputs(const uint32_t* regs, PhysicalMemory& mem, const Vec4* default_attr, const std::vector<uint32_t>& first, VertexInputs& out, std::string& err) {
    auto attr_format = [&](uint32_t n) { return bits(n < 8 ? regs[R_ATTR_CFG_LO] : regs[R_ATTR_CFG_HI], (n & 7) * 4, 2); };
    auto attr_elems = [&](uint32_t n) { return bits(n < 8 ? regs[R_ATTR_CFG_LO] : regs[R_ATTR_CFG_HI], (n & 7) * 4 + 2, 2) + 1; };
    const uint32_t base = (regs[R_ATTR_BASE] & 0x1FFFFFFE) * 8;
    Loader ld[12];
    AttrSrc src[12];
    for (int i = 0; i < 12; i++) {
        const uint32_t r = R_ATTR_LOADERS + 3 * i;
        ld[i].offset = bits(regs[r], 0, 28);
        const uint32_t lo = regs[r + 1], hi = regs[r + 2];
        for (int c = 0; c < 8; c++) ld[i].comp[c] = uint8_t(bits(lo, 4 * c, 4));
        for (int c = 0; c < 4; c++) ld[i].comp[8 + c] = uint8_t(bits(hi, 4 * c, 4));
        ld[i].bytes = bits(hi, 16, 8);
        ld[i].count = bits(hi, 28, 4);
        uint32_t off = 0;
        for (uint32_t c = 0; c < ld[i].count && c < 12; c++) {
            const uint32_t a = ld[i].comp[c];
            if (a < 12) {
                const uint32_t es = fmt_size(attr_format(a));
                off = (off + es - 1) / es * es;
                src[a] = AttrSrc{i, off};
                off += es * attr_elems(a);
            } else if (a < 16) {
                off = (off + 3) & ~3u;
                off += (a - 11) * 4;
            }
        }
    }
    const uint32_t mask = bits(regs[R_ATTR_CFG_HI], 16, 12);
    out.nattr = std::min(bits(regs[R_ATTR_CFG_HI], 28, 4) + 1, 12u);
    const uint64_t map = uint64_t(regs[R_VS_ATTR_MAP_HI]) << 32 | regs[R_VS_ATTR_MAP_LO];
    for (uint32_t a = 0; a < out.nattr; a++) out.reg[a] = uint8_t(map >> (4 * a) & 0xF);
    out.v.assign(first.size() * out.nattr, Vec4{});
    if (first.empty()) return true;

    // each loader's data for the index range in one read
    uint32_t lo_idx = 0xFFFFFFFF, hi_idx = 0;
    for (uint32_t i : first) lo_idx = std::min(lo_idx, i), hi_idx = std::max(hi_idx, i);
    std::vector<uint8_t> data[12];
    for (int i = 0; i < 12; i++) {
        bool used = false;
        for (uint32_t a = 0; a < out.nattr; a++) used = used || (src[a].loader == i && !(mask >> a & 1));
        if (!used || !ld[i].bytes) continue;
        data[i].resize(size_t(hi_idx - lo_idx + 1) * ld[i].bytes);
        if (!mem.read(base + ld[i].offset + lo_idx * ld[i].bytes, data[i].data(), uint32_t(data[i].size()))) {
            err = "vertex buffer outside physical memory";
            return false;
        }
    }
    for (size_t k = 0; k < first.size(); k++) {
        const uint32_t idx = first[k];
        for (uint32_t a = 0; a < out.nattr; a++) {
            Vec4 v{{0, 0, 0, 1}};
            if (mask >> a & 1) {
                v = default_attr[a];
            } else if (src[a].loader >= 0 && !data[src[a].loader].empty()) {
                const Loader& l = ld[src[a].loader];
                const uint8_t* p = &data[src[a].loader][size_t(idx - lo_idx) * l.bytes + src[a].offset];
                const uint32_t f = attr_format(a), n = attr_elems(a);
                for (uint32_t c = 0; c < n; c++) {
                    switch (f) {
                        case 0: v[c] = float(int8_t(p[c])); break;
                        case 1: v[c] = float(p[c]); break;
                        case 2: v[c] = float(int16_t(p[2 * c] | p[2 * c + 1] << 8)); break;
                        default: {
                            uint32_t b = p[4 * c] | p[4 * c + 1] << 8 | p[4 * c + 2] << 16 | uint32_t(p[4 * c + 3]) << 24;
                            std::memcpy(&v[c], &b, 4);
                        }
                    }
                }
            }
            for (int c = 0; c < 4; c++) v[c] = round_f24(v[c]);  // attribute floats arrive as 32-bit, the unit holds 24
            out.v[k * out.nattr + a] = v;
        }
    }
    return true;
}

}  // namespace ctrhle::pica
