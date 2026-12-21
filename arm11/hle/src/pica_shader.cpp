// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200 shader interpreter: see ctrhle/pica_shader.hpp.
#include "ctrhle/pica_shader.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

namespace ctrhle::pica {

float f24_to_f32(uint32_t raw) {
    raw &= 0xFFFFFF;
    const uint32_t sign = raw >> 23, exp = raw >> 16 & 0x7F, mant = raw & 0xFFFF;
    uint32_t bits;
    if (exp == 0) return 0.0f;  // zero and subnormals: there is no negative zero
    if (exp == 0x7F) bits = sign << 31 | 0xFFu << 23 | (mant ? 1u << 22 | mant << 7 : 0);
    else bits = sign << 31 | (exp - 63 + 127) << 23 | mant << 7;
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

float round_f24(float x) {
    uint32_t b;
    std::memcpy(&b, &x, 4);
    const uint32_t exp = b >> 23 & 0xFF;
    if (exp == 0xFF) return x;
    if (exp < 127 - 62) {  // below the smallest normal 24-bit float
        b = 0;  // there is no negative zero
    } else {
        const uint32_t sign = b & 0x80000000u;
        uint32_t mag = (b & 0x7FFFFFFFu);
        mag += 0x3F + (mag >> 7 & 1);  // 7 low mantissa bits go; the carry may bump the exponent
        mag &= ~0x7Fu;
        b = mag >= (127u + 64) << 23 ? sign | 0x7F800000u : sign | mag;
    }
    std::memcpy(&x, &b, 4);
    return x;
}

float f16_to_f32(uint32_t raw) {
    raw &= 0xFFFF;
    const uint32_t sign = raw >> 15, exp = raw >> 10 & 0x1F, mant = raw & 0x3FF;
    uint32_t bits;
    if (exp == 0) return 0.0f;
    if (exp == 0x1F) bits = sign << 31 | 0xFFu << 23 | (mant ? 1u << 22 | mant << 13 : 0);
    else bits = sign << 31 | (exp - 15 + 127) << 23 | mant << 13;
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

namespace {

constexpr uint64_t kStepLimit = 1u << 22;
const float kInf = std::numeric_limits<float>::infinity();
const float kNaN = std::numeric_limits<float>::quiet_NaN();

// results below the smallest normal 24-bit float (2^-62) are flushed to zero
inline float flush(float x) { return std::fabs(x) < 2.168404344971009e-19f ? 0.0f : x; }
inline float fmul(float a, float b) {  // inf * 0 = 0 on this hardware
    if (a == 0.0f || b == 0.0f) return 0.0f;
    return flush(a * b);
}
inline float fadd(float a, float b) { return flush(a + b); }

enum class Flow { Next, Break, End };

struct Interp {
    const ShaderSetup& s;
    ShaderUnit& u;
    uint64_t steps = 0;

    static constexpr Vec4 kOnes() { return Vec4{{1, 1, 1, 1}}; }

    // operand access ---------------------------------------------------------------------------------------------------------
    Vec4 read(uint32_t raw, uint32_t idx, bool allow_rel) const {
        if (raw < 0x10) return u.v[raw];
        if (raw < 0x20) return u.r[raw - 0x10];
        int32_t off = 0;
        if (allow_rel) off = idx == 1 ? u.a[0] : idx == 2 ? u.a[1] : idx == 3 ? u.al : 0;
        if (off < -128 || off > 127) off = 0;
        const uint32_t i = uint32_t(int32_t(raw - 0x20) + off) & 0x7F;
        return i > 95 ? kOnes() : s.f[i];
    }
    static Vec4 swizzle(const Vec4& v, uint32_t sel, bool neg) {
        Vec4 r;
        for (int i = 0; i < 4; i++) {
            r[i] = v[sel >> (6 - 2 * i) & 3];
            if (neg) r[i] = -r[i];
        }
        return r;
    }
    void write(uint32_t dst, uint32_t mask, const Vec4& v) {
        Vec4& d = dst < 0x10 ? u.o[dst] : u.r[dst & 0xF];
        for (int i = 0; i < 4; i++)
            if (mask & (8 >> i)) d[i] = round_f24(v[i]);
    }
    bool cond(uint32_t op, bool refx, bool refy) const {
        const bool x = u.cmp[0] == refx, y = u.cmp[1] == refy;
        switch (op) {
            case 0: return x || y;
            case 1: return x && y;
            case 2: return x;
            default: return y;
        }
    }

    // arithmetic -------------------------------------------------------------------------------------------------------------
    static float dot(const Vec4& a, const Vec4& b, int n) {
        float r = 0;
        for (int i = 0; i < n; i++) r = fadd(r, fmul(a[i], b[i]));
        return r;
    }
    static float rcp(float x) { return x == 0.0f ? kInf : flush(1.0f / x); }
    static float rsq(float x) { return x == 0.0f ? kInf : x < 0.0f ? kNaN : flush(1.0f / std::sqrt(x)); }
    static bool compare(uint32_t op, float a, float b) {
        switch (op) {
            case 0: return a == b;
            case 1: return a != b;
            case 2: return a < b;
            case 3: return a <= b;
            case 4: return a > b;
            case 5: return a >= b;
            case 6: return a < b || a > b;
            default: return a <= b || a >= b;
        }
    }

    void alu(uint32_t w, uint32_t op) {
        const bool inverted = op == OP_DPHI || op == OP_DSTI || op == OP_SGEI || op == OP_SLTI;
        const uint32_t dst = w >> 21 & 0x1F, desc = s.swizzle[w & 0x7F];
        const uint32_t mask = desc & 0xF;
        const bool unary = op == OP_EX2 || op == OP_LG2 || op == OP_LITP || op == OP_FLR || op == OP_RCP || op == OP_RSQ || op == OP_MOVA || op == OP_MOV;
        Vec4 a, b;
        if (inverted) {  // 5-bit first operand, 7-bit second operand with the index register
            a = swizzle(read(w >> 14 & 0x1F, 0, false), desc >> 5 & 0xFF, desc >> 4 & 1);
            b = swizzle(read(w >> 7 & 0x7F, w >> 19 & 3, true), desc >> 14 & 0xFF, desc >> 13 & 1);
        } else {
            a = swizzle(read(w >> 12 & 0x7F, w >> 19 & 3, true), desc >> 5 & 0xFF, desc >> 4 & 1);
            if (!unary) b = swizzle(read(w >> 7 & 0x1F, 0, false), desc >> 14 & 0xFF, desc >> 13 & 1);
        }
        Vec4 r;
        switch (op) {
            case OP_ADD:
                for (int i = 0; i < 4; i++) r[i] = fadd(a[i], b[i]);
                break;
            case OP_DP3: r[0] = r[1] = r[2] = r[3] = dot(a, b, 3); break;
            case OP_DP4: r[0] = r[1] = r[2] = r[3] = dot(a, b, 4); break;
            case OP_DPH:
            case OP_DPHI: {
                Vec4 h = a;
                h[3] = 1.0f;
                r[0] = r[1] = r[2] = r[3] = dot(h, b, 4);
                break;
            }
            case OP_DST:
            case OP_DSTI: r = Vec4{{1.0f, fmul(a[1], b[1]), a[2], b[3]}}; break;
            case OP_EX2: r[0] = r[1] = r[2] = r[3] = std::exp2(a[0]); break;
            case OP_LG2: r[0] = r[1] = r[2] = r[3] = std::log2(a[0]); break;
            case OP_LITP:
                r = Vec4{{std::fmax(a[0], 0.0f), std::fmax(std::fmin(a[1], 127.9961f), -127.9961f), 0.0f, std::fmax(a[3], 0.0f)}};
                u.cmp[0] = a[0] >= 0.0f, u.cmp[1] = a[3] >= 0.0f;
                break;
            case OP_MUL:
                for (int i = 0; i < 4; i++) r[i] = fmul(a[i], b[i]);
                break;
            case OP_SGE:
            case OP_SGEI:
                for (int i = 0; i < 4; i++) r[i] = a[i] >= b[i] ? 1.0f : 0.0f;
                break;
            case OP_SLT:
            case OP_SLTI:
                for (int i = 0; i < 4; i++) r[i] = a[i] < b[i] ? 1.0f : 0.0f;
                break;
            case OP_FLR:
                for (int i = 0; i < 4; i++) r[i] = std::floor(a[i]);
                break;
            case OP_MAX:
                for (int i = 0; i < 4; i++) r[i] = a[i] > b[i] ? a[i] : b[i];
                break;
            case OP_MIN:
                for (int i = 0; i < 4; i++) r[i] = a[i] < b[i] ? a[i] : b[i];
                break;
            case OP_RCP: r[0] = r[1] = r[2] = r[3] = rcp(a[0]); break;
            case OP_RSQ: r[0] = r[1] = r[2] = r[3] = rsq(a[0]); break;
            case OP_MOVA:
                for (int i = 0; i < 2; i++)
                    if (mask & (8 >> i)) u.a[i] = std::isfinite(a[i]) ? int32_t(a[i]) : 0;
                return;
            case OP_MOV: r = a; break;
            default: break;
        }
        write(dst, mask, r);
    }

    void mad(uint32_t w) {
        const bool inverted = (w >> 29) == 6;
        const uint32_t dst = w >> 24 & 0x1F, desc = s.swizzle[w & 0x1F], mask = desc & 0xF;
        Vec4 a = swizzle(read(w >> 17 & 0x1F, 0, false), desc >> 5 & 0xFF, desc >> 4 & 1), b, c;
        if (inverted) {
            b = swizzle(read(w >> 12 & 0x1F, 0, false), desc >> 14 & 0xFF, desc >> 13 & 1);
            c = swizzle(read(w >> 5 & 0x7F, w >> 22 & 3, true), desc >> 23 & 0xFF, desc >> 22 & 1);
        } else {
            b = swizzle(read(w >> 10 & 0x7F, w >> 22 & 3, true), desc >> 14 & 0xFF, desc >> 13 & 1);
            c = swizzle(read(w >> 5 & 0x1F, 0, false), desc >> 23 & 0xFF, desc >> 22 & 1);
        }
        Vec4 r;
        for (int i = 0; i < 4; i++) r[i] = fadd(fmul(a[i], b[i]), c[i]);
        write(dst, mask, r);
    }

    void cmp_insn(uint32_t w) {
        const uint32_t desc = s.swizzle[w & 0x7F];
        const Vec4 a = swizzle(read(w >> 12 & 0x7F, w >> 19 & 3, true), desc >> 5 & 0xFF, desc >> 4 & 1);
        const Vec4 b = swizzle(read(w >> 7 & 0x1F, 0, false), desc >> 14 & 0xFF, desc >> 13 & 1);
        u.cmp[0] = compare(w >> 24 & 7, a[0], b[0]);
        u.cmp[1] = compare(w >> 21 & 7, a[1], b[1]);
    }

    // geometry shader output ---------------------------------------------------------------------------------------------------
    void emit() {
        GeometryEmitter& e = *u.emitter;
        if (e.vertex_id >= 3) return;  // the three-vertex buffer has no fourth slot
        uint32_t n = 0;
        for (uint32_t r = 0; r < 16; r++)
            if (e.output_mask >> r & 1) e.buffer[e.vertex_id][n++] = u.o[r];
        if (e.prim_emit && e.sink) {
            if (e.winding) e.sink->flip_winding();
            for (int i = 0; i < 3; i++) e.sink->emit_vertex(e.buffer[i], n);
        }
        for (int i = 0; i < 16; i++) std::swap(u.o[i], u.o_other[i]);
    }

    // control flow: structured recursion over [pc, end) -------------------------------------------------------------------------
    Flow block(uint32_t pc, uint32_t end) {
        while (pc < end && pc < kMaxProgram) {
            if (++steps > kStepLimit) {
                u.faulted = true;
                return Flow::End;
            }
            const uint32_t w = s.program[pc];
            const uint32_t op = w >> 26;
            const uint32_t num = w & 0xFF, dst = w >> 10 & 0xFFF, id = w >> 22 & 0xF;
            const bool refx = w >> 25 & 1, refy = w >> 24 & 1;
            const uint32_t condop = w >> 22 & 3;
            switch (op) {
                case OP_NOP: pc++; continue;
                case OP_SETEMIT:
                    if (GeometryEmitter* e = u.emitter) {
                        e->winding = w >> 22 & 1;
                        e->prim_emit = w >> 23 & 1;
                        e->vertex_id = w >> 24 & 3;
                    }
                    pc++;
                    continue;
                case OP_EMIT:
                    if (u.emitter) emit();
                    pc++;
                    continue;
                case OP_END: return Flow::End;
                case OP_BREAK: return Flow::Break;
                case OP_BREAKC:
                    if (cond(condop, refx, refy)) return Flow::Break;
                    pc++;
                    continue;
                case OP_CALL:
                case OP_CALLC:
                case OP_CALLU: {
                    const bool take = op == OP_CALL || (op == OP_CALLC ? cond(condop, refx, refy) : (s.b >> id & 1));
                    if (take) {
                        const Flow f = block(dst, dst + num);
                        if (f == Flow::End) return f;
                    }
                    pc++;
                    continue;
                }
                case OP_IFU:
                case OP_IFC: {
                    const bool take = op == OP_IFC ? cond(condop, refx, refy) : (s.b >> id & 1);
                    const Flow f = take ? block(pc + 1, dst) : block(dst, dst + num);
                    if (f != Flow::Next) return f;
                    pc = dst + num;
                    continue;
                }
                case OP_LOOP: {
                    const auto& n = s.i[id & 3];
                    int32_t al = n[1];
                    for (uint32_t it = 0; it <= n[0]; it++, al = (al + n[2]) & 0xFF) {
                        u.al = al;
                        const Flow f = block(pc + 1, dst + 1);
                        if (f == Flow::End) return f;
                        if (f == Flow::Break) break;
                    }
                    pc = dst + 1;
                    continue;
                }
                case OP_JMPC: if (cond(condop, refx, refy)) pc = dst; else pc++; continue;
                case OP_JMPU: {
                    const bool b = s.b >> id & 1;
                    if (num & 1 ? !b : b) pc = dst; else pc++;
                    continue;
                }
                case OP_CMP: case OP_CMP + 1: cmp_insn(w); pc++; continue;
                default: break;
            }
            if ((w >> 29) >= 6) {
                mad(w);
            } else {
                alu(w, op);
            }
            pc++;
        }
        return Flow::Next;
    }
};

}  // namespace

void run_shader(const ShaderSetup& setup, ShaderUnit& u) {
    Interp in{setup, u};
    u.faulted = false;
    in.block(setup.main_offset, kMaxProgram);
    u.steps = in.steps;
}

std::string disassemble(uint32_t w, const ShaderSetup& s) {
    static const char* names[] = {"add", "dp3", "dp4", "dph", "dst", "ex2", "lg2", "litp", "mul", "sge", "slt", "flr", "max", "min", "rcp", "rsq"};
    const uint32_t op = w >> 26;
    char b[96];
    auto reg = [](uint32_t r) {
        char t[8];
        std::snprintf(t, sizeof t, r < 0x10 ? "v%u" : r < 0x20 ? "r%u" : "c%u", r < 0x10 ? r : r < 0x20 ? r - 0x10 : r - 0x20);
        return std::string(t);
    };
    auto mask = [](uint32_t m) {
        std::string r;
        for (int i = 0; i < 4; i++)
            if (m & (8 >> i)) r += "xyzw"[i];
        return r.empty() ? std::string("-") : r;
    };
    if (op < 0x10 || op == OP_MOV || op == OP_MOVA) {
        const uint32_t desc = s.swizzle[w & 0x7F];
        const uint32_t dst = w >> 21 & 0x1F;
        const std::string d = dst < 0x10 ? "o" + std::to_string(dst) : "r" + std::to_string(dst - 0x10);
        std::snprintf(b, sizeof b, "%s %s.%s, %s%s, %s", op == OP_MOV ? "mov" : op == OP_MOVA ? "mova" : names[op], d.c_str(), mask(desc & 0xF).c_str(), (desc >> 4 & 1) ? "-" : "",
                      reg(w >> 12 & 0x7F).c_str(), reg(w >> 7 & 0x1F).c_str());
        return b;
    }
    switch (op) {
        case OP_NOP: return "nop";
        case OP_END: return "end";
        case OP_CALL: return "call";
        case OP_IFU: case OP_IFC: return "if";
        case OP_LOOP: return "loop";
        case OP_CMP: case OP_CMP + 1: return "cmp";
        default: break;
    }
    if ((w >> 29) >= 6) return (w >> 29) == 7 ? "mad" : "madi";
    std::snprintf(b, sizeof b, "op%02x", op);
    return b;
}

}  // namespace ctrhle::pica
