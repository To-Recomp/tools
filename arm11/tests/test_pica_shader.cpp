// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200 shader interpreter: instruction semantics, swizzles, relative addressing, control flow and the float formats.
#include <cmath>
#include <limits>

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

}  // namespace

int main() {
    test_float_formats();
    test_arithmetic();
    test_registers();
    test_control_flow();
    return check_result();
}
