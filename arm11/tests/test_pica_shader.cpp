// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200 shader interpreter: instruction semantics, swizzles, relative addressing, control flow and the float formats.
#include <cmath>
#include <limits>
#include <vector>

#include "check.hpp"
#include "ctrhle/pica_shader.hpp"

using namespace ctrhle::pica;
using namespace ctrhle::pica::enc;

namespace {

constexpr uint32_t xyzw = 0x1B, wzyx = 0xE4, xxxx = 0x00, yyyy = 0x55;
const float kInf = std::numeric_limits<float>::infinity();

constexpr uint32_t fmt5(uint32_t op3, uint32_t dst, uint32_t s1, uint32_t s2, uint32_t s3, uint32_t desc) { return op3 << 29 | dst << 24 | s1 << 17 | s2 << 10 | s3 << 5 | desc; }
constexpr uint32_t cmp(uint32_t cmpx, uint32_t cmpy, uint32_t s1, uint32_t s2, uint32_t d) { return 0x2Eu << 26 | cmpx << 24 | cmpy << 21 | s1 << 12 | s2 << 7 | d; }

struct Rig {
    ShaderSetup s;
    ShaderUnit u;
    void prog(std::initializer_list<uint32_t> words) {
        uint32_t i = 0;
        for (uint32_t w : words) s.program[i++] = w;
    }
    void run() { run_shader(s, u); }
};
Vec4 v4(float x, float y, float z, float w) { return Vec4{{x, y, z, w}}; }

void test_float_formats() {
    CHECK_EQ(f24_to_f32(0x3F0000), 1.0f);
    CHECK_EQ(f24_to_f32(0xC00000), -2.0f);
    CHECK_EQ(f24_to_f32(0x000000), 0.0f);
    CHECK_EQ(f24_to_f32(0x3F8000), 1.5f);  // mantissa 0x8000 = .5
    CHECK(std::isinf(f24_to_f32(0x7F0000)));
    CHECK(std::isnan(f24_to_f32(0x7F0001)));
    CHECK_EQ(f24_to_f32(0x00FFFF), 0.0f);  // subnormals read as zero
    CHECK_EQ(f16_to_f32(0x3C00), 1.0f);
    CHECK_EQ(f16_to_f32(0xC000), -2.0f);
    CHECK_EQ(f16_to_f32(0x3800), 0.5f);
}

void test_round_f24() {
    const float step = std::ldexp(1.0f, -16);  // one unit of the 16-bit mantissa at 1.0
    CHECK_EQ(round_f24(1.0f), 1.0f);
    CHECK_EQ(round_f24(1.0f + step / 4), 1.0f);
    CHECK_EQ(round_f24(1.0f + step * 0.75f), 1.0f + step);
    CHECK_EQ(round_f24(1.0f + step / 2), 1.0f);                // a tie goes to the even mantissa
    CHECK_EQ(round_f24(1.0f + step * 1.5f), 1.0f + 2 * step);  // ... which is the upper one here
    CHECK_EQ(round_f24(-(1.0f + step * 0.75f)), -(1.0f + step));
    CHECK_EQ(round_f24(2.0f - step / 4), 2.0f);                // the carry moves into the exponent
    CHECK(std::isinf(round_f24(std::ldexp(1.0f, 64))));        // 2^64 does not fit
    CHECK(std::isinf(round_f24(std::ldexp(2.0f - step / 2, 63))) );  // rounds up to 2^64
    CHECK_EQ(round_f24(std::ldexp(2.0f - step, 63)), std::ldexp(2.0f - step, 63));  // the largest finite value
    CHECK_EQ(round_f24(std::ldexp(1.0f, -62)), std::ldexp(1.0f, -62));
    CHECK_EQ(round_f24(std::ldexp(1.0f, -63)), 0.0f);          // below the smallest normal: flushed
    CHECK(!std::signbit(round_f24(-std::ldexp(1.0f, -70))));
    CHECK(std::isinf(round_f24(-kInf)) && round_f24(-kInf) < 0);
    CHECK(std::isnan(round_f24(std::numeric_limits<float>::quiet_NaN())));
    // an instruction's result is rounded when it is written: 1 + 2^-20 cannot be kept
    Rig r;
    r.s.swizzle[0] = desc(0xF, xyzw, false, xyzw);
    r.prog({fmt1(OP_ADD, 0, 0, 1, 0), 0x22u << 26});
    r.u.v[0] = v4(1, 1, 1, 1), r.u.v[1] = v4(std::ldexp(1.0f, -20), step, 0.75f * step, 0);
    r.run();
    CHECK_EQ(r.u.o[0][0], 1.0f);
    CHECK_EQ(r.u.o[0][1], 1.0f + step);
    CHECK_EQ(r.u.o[0][2], 1.0f + step);
}

void test_arithmetic() {
    Rig r;
    r.s.swizzle[0] = desc(0xF, xyzw, false, wzyx);  // src2 reversed
    r.prog({fmt1(OP_ADD, 0, 0, 1, 0), 0x22u << 26});
    r.u.v[0] = v4(1, 2, 3, 4), r.u.v[1] = v4(10, 20, 30, 40);
    r.run();
    CHECK_EQ(r.u.o[0][0], 41.0f); CHECK_EQ(r.u.o[0][1], 32.0f); CHECK_EQ(r.u.o[0][2], 23.0f); CHECK_EQ(r.u.o[0][3], 14.0f);

    // destination mask and negation: only y and w written, src1 negated
    Rig m;
    m.s.swizzle[0] = desc(0x5, xyzw, true, xyzw);  // mask 0101: y and w
    m.prog({fmt1(OP_ADD, 0, 0, 1, 0), 0x22u << 26});
    m.u.v[0] = v4(1, 2, 3, 4), m.u.v[1] = v4(10, 20, 30, 40);
    m.u.o[0] = v4(-1, -1, -1, -1);
    m.run();
    CHECK_EQ(m.u.o[0][0], -1.0f); CHECK_EQ(m.u.o[0][1], 18.0f); CHECK_EQ(m.u.o[0][2], -1.0f); CHECK_EQ(m.u.o[0][3], 36.0f);

    // dot products broadcast to the masked components
    Rig d;
    d.s.swizzle[0] = desc(0xF, xyzw);
    d.prog({fmt1(OP_DP4, 0x10, 0, 1, 0), fmt1(OP_DP3, 0x11, 0, 1, 0), fmt1(OP_DPH, 0x12, 0, 1, 0), 0x22u << 26});
    d.u.v[0] = v4(1, 2, 3, 4), d.u.v[1] = v4(5, 6, 7, 8);
    d.run();
    CHECK_EQ(d.u.r[0][0], 70.0f); CHECK_EQ(d.u.r[0][3], 70.0f);
    CHECK_EQ(d.u.r[1][2], 38.0f);
    CHECK_EQ(d.u.r[2][1], 38.0f + 8.0f);  // dph: 1.0 * src2.w replaces src1.w

    // inf * 0 = 0 on this hardware; max/min with NaN follow the GLSL rules the hardware matches
    Rig z;
    z.s.swizzle[0] = desc(0xF, xyzw);
    z.prog({fmt1(OP_MUL, 0x10, 0, 1, 0), fmt1(OP_MAX, 0x11, 0, 1, 0), fmt1(OP_MIN, 0x12, 0, 1, 0), 0x22u << 26});
    const float nan = std::numeric_limits<float>::quiet_NaN();
    z.u.v[0] = v4(kInf, 0, nan, 2), z.u.v[1] = v4(0, nan, 0, 3);
    z.run();
    CHECK_EQ(z.u.r[0][0], 0.0f);
    CHECK(std::isnan(z.u.r[1][1]));  // max(0, NaN) = NaN
    CHECK_EQ(z.u.r[1][2], 0.0f);     // max(NaN, 0) = 0
    CHECK(std::isnan(z.u.r[2][1]));  // min(0, NaN) = NaN
    CHECK_EQ(z.u.r[2][3], 2.0f);

    // scalar functions and comparisons
    Rig f;
    f.s.swizzle[0] = desc(0xF, xyzw);
    f.prog({fmt1(OP_RCP, 0x10, 0, 0, 0), fmt1(OP_RSQ, 0x11, 1, 0, 0), fmt1(OP_FLR, 0x12, 2, 0, 0), fmt1(OP_EX2, 0x13, 3, 0, 0), fmt1(OP_LG2, 0x14, 4, 0, 0),
            fmt1(OP_SGE, 0x15, 0, 1, 0), fmt1(OP_SLT, 0x16, 0, 1, 0), fmt1(OP_RCP, 0x17, 5, 0, 0), fmt1(OP_RSQ, 0x18, 6, 0, 0), 0x22u << 26});
    f.u.v[0] = v4(4, 4, 4, 4), f.u.v[1] = v4(16, 3, 2, 1), f.u.v[2] = v4(-1.5f, 2.5f, 0, 0), f.u.v[3] = v4(3, 0, 0, 0), f.u.v[4] = v4(8, 0, 0, 0);
    f.u.v[5] = v4(0, 0, 0, 0), f.u.v[6] = v4(-2, 0, 0, 0);
    f.run();
    CHECK_EQ(f.u.r[0][0], 0.25f);
    CHECK_EQ(f.u.r[1][2], 0.25f);
    CHECK_EQ(f.u.r[2][0], -2.0f); CHECK_EQ(f.u.r[2][1], 2.0f);
    CHECK_EQ(f.u.r[3][1], 8.0f);
    CHECK_EQ(f.u.r[4][3], 3.0f);
    CHECK_EQ(f.u.r[5][0], 0.0f); CHECK_EQ(f.u.r[5][1], 1.0f);  // 4 >= 16, 4 >= 3
    CHECK_EQ(f.u.r[6][0], 1.0f); CHECK_EQ(f.u.r[6][2], 0.0f);  // 4 < 16, 4 < 2
    CHECK(std::isinf(f.u.r[7][0]));                              // rcp(0) = +inf
    CHECK(std::isnan(f.u.r[8][0]));                              // rsq(-2)

    // mad: src3 + src2 * src1
    Rig a;
    a.s.swizzle[0] = desc(0xF, xyzw);
    a.prog({fmt5(7, 0x10, 0, 1, 2, 0), 0x22u << 26});
    a.u.v[0] = v4(1, 2, 3, 4), a.u.v[1] = v4(10, 10, 10, 10), a.u.v[2] = v4(0.5f, 0.5f, 0.5f, 0.5f);
    a.run();
    CHECK_EQ(a.u.r[0][0], 10.5f); CHECK_EQ(a.u.r[0][3], 40.5f);

    // dst: {1, src1.y * src2.y, src1.z, src2.w}
    Rig t;
    t.s.swizzle[0] = desc(0xF, xyzw);
    t.prog({fmt1(OP_DST, 0x10, 0, 1, 0), 0x22u << 26});
    t.u.v[0] = v4(9, 2, 3, 9), t.u.v[1] = v4(9, 5, 9, 7);
    t.run();
    CHECK_EQ(t.u.r[0][0], 1.0f); CHECK_EQ(t.u.r[0][1], 10.0f); CHECK_EQ(t.u.r[0][2], 3.0f); CHECK_EQ(t.u.r[0][3], 7.0f);
}

void test_registers() {
    // constants and relative addressing: a0.x = 2 (mova from v0.x), then mov r0, c[1 + a0.x]
    Rig r;
    r.s.swizzle[0] = desc(0xF, xyzw);
    r.s.swizzle[1] = desc(0xC, xxxx);  // mova writes a0.x and a0.y: mask xy
    r.prog({fmt1(OP_MOVA, 0, 0, 0, 1), fmt1(OP_MOV, 0x10, 0x21, 0, 0, 1), fmt1(OP_MOV, 0x11, 0x21, 0, 0, 0), fmt1(OP_MOV, 0x12, 0x7E, 0, 0, 1), 0x22u << 26});
    r.s.f[1] = v4(1, 1, 1, 1), r.s.f[3] = v4(3, 3, 3, 3);
    r.u.v[0] = v4(2.9f, 0, 0, 0);
    r.run();
    CHECK_EQ(r.u.a[0], 2);              // truncated
    CHECK_EQ(r.u.r[0][0], 3.0f);        // c3 through a0.x
    CHECK_EQ(r.u.r[1][0], 1.0f);        // c1 without the offset
    CHECK_EQ(r.u.r[2][0], 1.0f);        // c94 + 2 is past the 96 constants: (1, 1, 1, 1)
    // an index register read on a temporary is ignored
    Rig t;
    t.s.swizzle[0] = desc(0xF, xyzw);
    t.u.a[0] = 5;
    t.prog({fmt1(OP_MOV, 0x11, 0x10, 0, 0, 1), 0x22u << 26});
    t.u.r[0] = v4(7, 7, 7, 7);
    t.run();
    CHECK_EQ(t.u.r[1][0], 7.0f);
}

void test_control_flow() {
    // if on a comparison: o0 = (v0.x < v1.x) ? v2 : v3
    for (int taken = 0; taken < 2; taken++) {
        Rig r;
        r.s.swizzle[0] = desc(0xF, xyzw);
        r.prog({cmp(2, 2, 0, 1, 0), fmt2(OP_IFC, 3, 1, 2, 1, 0), fmt1(OP_MOV, 0, 2, 0, 0), fmt1(OP_MOV, 0, 3, 0, 0), 0x22u << 26});
        r.u.v[0] = v4(taken ? 1.0f : 5.0f, 0, 0, 0), r.u.v[1] = v4(2, 0, 0, 0), r.u.v[2] = v4(11, 11, 11, 11), r.u.v[3] = v4(22, 22, 22, 22);
        r.run();
        CHECK_EQ(r.u.o[0][0], taken ? 11.0f : 22.0f);
        CHECK_EQ(r.u.cmp[0], bool(taken));
    }
    // if on a boolean constant
    for (int b = 0; b < 2; b++) {
        Rig r;
        r.s.swizzle[0] = desc(0xF, xyzw);
        r.s.b = uint16_t(b << 3);
        r.prog({fmt3(OP_IFU, 2, 1, 3), fmt1(OP_MOV, 0, 2, 0, 0), fmt1(OP_MOV, 0, 3, 0, 0), 0x22u << 26});
        r.u.v[2] = v4(1, 1, 1, 1), r.u.v[3] = v4(2, 2, 2, 2);
        r.run();
        CHECK_EQ(r.u.o[0][0], b ? 1.0f : 2.0f);
    }
    // loop: i0 = {3, 0, 1}: four iterations, aL counts 0..3
    Rig l;
    l.s.swizzle[0] = desc(0xF, xyzw);
    l.s.i[0] = {3, 0, 1, 0};
    // r0 = r0 + v0 four times: the add reads r0 as SRC1 (a 7-bit register field) and v0 as SRC2
    l.prog({fmt3(OP_LOOP, 1, 0, 0), fmt1(OP_ADD, 0x10, 0x10, 0, 0), fmt1(OP_MOV, 0, 0x10, 0, 0), 0x22u << 26});
    l.u.v[0] = v4(1.5f, 0, 0, 0);
    l.run();
    CHECK_EQ(l.u.o[0][0], 6.0f);
    CHECK_EQ(l.u.al, 3);
    // call: the subroutine at 4 (one instruction) runs twice
    Rig c;
    c.s.swizzle[0] = desc(0xF, xyzw);
    c.prog({fmt2(OP_CALL, 4, 1), fmt2(OP_CALL, 4, 1), fmt1(OP_MOV, 0, 0x10, 0, 0), 0x22u << 26, fmt1(OP_ADD, 0x10, 0x10, 0, 0)});
    c.u.v[0] = v4(2, 0, 0, 0);
    c.run();
    CHECK_EQ(c.u.o[0][0], 4.0f);
    // an endless jump is cut by the step limit
    Rig j;
    j.prog({fmt3(OP_JMPU, 0, 0, 0)});
    j.s.b = 1;
    j.run();
    CHECK(j.u.faulted);
}

// SETEMIT (format 4): winding at bit 22, primitive emit at bit 23, vertex id at bits 24-25
constexpr uint32_t setemit(uint32_t id, bool prim, bool winding = false) { return 0x2Bu << 26 | id << 24 | uint32_t(prim) << 23 | uint32_t(winding) << 22; }
constexpr uint32_t emit_op = 0x2Au << 26;

struct Sink : PrimitiveSink {
    std::vector<Vec4> verts;  // first attribute of every vertex handed over
    std::vector<uint32_t> counts;
    int flips = 0;
    void emit_vertex(const Vec4* a, uint32_t n) override { verts.push_back(a[0]), counts.push_back(n); }
    void flip_winding() override { flips++; }
};

void test_emit() {
    // a quad out of one point: v0 + c0..c3, o0 only; the 4th vertex reuses slot 0 of the previous primitive
    Rig r;
    r.s.swizzle[0] = desc(0xF, xyzw, false, xyzw);
    const Vec4 corners[4] = {v4(0, 0, 0, 0), v4(1, 0, 0, 0), v4(0, 1, 0, 0), v4(1, 1, 0, 0)};
    for (int i = 0; i < 4; i++) r.s.f[i] = corners[i];
    r.prog({setemit(0, false),           fmt1(OP_ADD, 0, 0x20, 0, 0), emit_op,
            setemit(1, false),           fmt1(OP_ADD, 0, 0x21, 0, 0), emit_op,
            setemit(2, true),            fmt1(OP_ADD, 0, 0x22, 0, 0), emit_op,
            setemit(0, true, true),      fmt1(OP_ADD, 0, 0x23, 0, 0), emit_op, 0x22u << 26});
    Sink sink;
    GeometryEmitter em;
    em.sink = &sink;
    em.output_mask = 1;
    r.u.emitter = &em;
    r.u.v[0] = v4(10, 20, 30, 1);
    r.run();
    // two primitives of three vertices each; the second is [corner 3, corner 1, corner 2] and asked for the reversed winding
    CHECK_EQ(sink.verts.size(), size_t(6));
    CHECK_EQ(sink.counts[0], 1u);
    CHECK_EQ(sink.flips, 1);
    const float expect[6][2] = {{10, 20}, {11, 20}, {10, 21}, {11, 21}, {11, 20}, {10, 21}};
    for (int i = 0; i < 6; i++) CHECK(sink.verts[i][0] == expect[i][0] && sink.verts[i][1] == expect[i][1]);

    // only the enabled outputs are handed over, in register order; vertex id 3 is dropped
    Rig m;
    m.s.swizzle[0] = desc(0xF, xyzw, false, xyzw);
    m.prog({setemit(3, true), fmt1(OP_MOV, 0, 0, 0, 0), emit_op, setemit(2, true), fmt1(OP_MOV, 5, 0, 0, 0), fmt1(OP_MOV, 2, 0, 0, 0), emit_op, 0x22u << 26});
    Sink s2;
    GeometryEmitter e2;
    e2.sink = &s2;
    e2.output_mask = 1 << 2 | 1 << 5;
    m.u.emitter = &e2;
    m.u.v[0] = v4(7, 8, 9, 1);
    m.run();
    CHECK_EQ(s2.verts.size(), size_t(3));
    CHECK_EQ(s2.counts[0], 2u);

    // without an emitter (a vertex shader) both instructions do nothing
    Rig v;
    v.prog({setemit(0, true), emit_op, fmt1(OP_MOV, 0, 0, 0, 0), 0x22u << 26});
    v.s.swizzle[0] = desc(0xF, xyzw);
    v.u.v[0] = v4(1, 2, 3, 4);
    v.run();
    CHECK_EQ(v.u.o[0][2], 3.0f);
    CHECK(!v.u.faulted);
}

void test_emit_banks() {
    // two output banks swap at every EMIT: a register not written between two emits reads back its value from two emits ago
    Rig r;
    r.s.swizzle[0] = desc(0xF, xyzw);
    r.prog({setemit(0, false), fmt1(OP_MOV, 0, 0, 0, 0), emit_op,  // writes 5 in bank A, emits it
            setemit(1, false), emit_op,                            // nothing written: bank B, still 0
            setemit(2, true), fmt1(OP_MOV, 0, 1, 0, 0), emit_op,   // writes 7 in bank A, emits it
            0x22u << 26});
    Sink sink;
    GeometryEmitter em;
    em.sink = &sink;
    em.output_mask = 1;
    r.u.emitter = &em;
    r.u.v[0] = v4(5, 0, 0, 0), r.u.v[1] = v4(7, 0, 0, 0);
    r.run();
    CHECK_EQ(sink.verts.size(), size_t(3));
    CHECK_EQ(sink.verts[0][0], 5.0f);
    CHECK_EQ(sink.verts[1][0], 0.0f);
    CHECK_EQ(sink.verts[2][0], 7.0f);
}

}  // namespace

int main() {
    test_emit();
    test_emit_banks();
    test_round_f24();
    test_float_formats();
    test_arithmetic();
    test_registers();
    test_control_flow();
    return check_result();
}
