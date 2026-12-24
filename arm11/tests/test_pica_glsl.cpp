// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200 to GLSL translation as text, no GPU needed: hand-assembled vertex programs against the GLSL they must become (golden text of the program body),
// refusals of what cannot be translated, and the fragment pipeline generated from a key (golden text) and decoded from registers. The numeric comparison of
// the translated shaders with the interpreter runs where an OpenGL context exists: test_pica_gl.
#include <cstring>
#include <string>
#include <vector>

#include "check.hpp"
#include "ctrhle/pica.hpp"
#include "ctrhle/pica_glsl.hpp"
#include "pica_regs.hpp"

using namespace ctrhle::pica;
using namespace ctrhle::pica::enc;
namespace gl = ctrhle::pica::glsl;

namespace {

// the part of the source from the declarations of the inputs on: what depends on the program (the helper functions before it do not)
std::string body(const std::string& src) {
    const size_t a = src.find("in vec4 v");
    const size_t b = src.find("void run()");
    const size_t from = (a != std::string::npos && a < b) ? a : b;
    return src.substr(from);
}

// the program of the instructions `words` with output map: o0 position, o1 colour
gl::VertexShader translate(const std::vector<uint32_t>& words, const std::vector<uint32_t>& swizzles, uint32_t main = 0, bool raw = false) {
    static ShaderSetup s;
    s = ShaderSetup{};
    for (size_t i = 0; i < words.size(); i++) s.program[i] = words[i];
    for (size_t i = 0; i < swizzles.size(); i++) s.swizzle[i] = swizzles[i];
    s.main_offset = main;
    gl::VertexShaderSpec spec;
    spec.setup = &s;
    spec.output_mask = 3, spec.out_total = 2, spec.raw_outputs = raw;
    spec.out_map[0] = 0 | 1 << 8 | 2 << 16 | 3 << 24;
    spec.out_map[1] = 8 | 9 << 8 | 10 << 16 | 11 << 24;
    return gl::translate_vertex_shader(spec);
}

const uint32_t kEnd = 0x22u << 26;

void test_straight_line() {
    // dp4 o0.x, c0, v0 ; mov o1, v1 ; add r0, r0, v2 ; end
    const auto r = translate({fmt1(OP_DP4, 0, 0x20, 0, 0), fmt1(OP_MOV, 1, 1, 0, 1), fmt1(OP_ADD, 0x10, 0x10, 2, 1), kEnd}, {desc(0x8, 0x1B), desc(0xF, 0x1B)});
    CHECK(r.ok);
    CHECK_EQ(r.inputs, 0x7u);
    const std::string expect =
        "in vec4 v0;\n"
        "in vec4 v1;\n"
        "in vec4 v2;\n"
        "out vec4 f_color;\n"
        "out vec2 f_tc0;\n"
        "out vec2 f_tc1;\n"
        "out vec2 f_tc2;\n"
        "out vec4 f_quat;\n"
        "out vec3 f_view;\n"
        "noperspective out float f_zn;\n"
        "void run() {\n"
        "  for (int i = 0; i < 16; i++) { r[i] = vec4(0.0); o[i] = vec4(0.0); }\n"
        "  { vec4 a = (u_c[0]); vec4 b = (v0); o[0].x = (vec4(pdot4(a, b))).x; }\n"
        "  { vec4 a = (v1); vec4 b = vec4(0.0); o[1] = a; }\n"
        "  { vec4 a = (r[0]); vec4 b = (v2); r[0] = a + b; }\n"
        "  return;\n"
        "}\n"
        "void main() {\n"
        "  run();\n"
        "  vec4 pos = vec4(0.0), col = vec4(0.0), quat = vec4(0.0);\n"
        "  vec3 view = vec3(0.0);\n"
        "  vec2 tc0 = vec2(0.0), tc1 = vec2(0.0), tc2 = vec2(0.0);\n"
        "  pos.x = o[0].x;\n  pos.y = o[0].y;\n  pos.z = o[0].z;\n  pos.w = o[0].w;\n"
        "  col.x = o[1].x;\n  col.y = o[1].y;\n  col.z = o[1].z;\n  col.w = o[1].w;\n"
        "  f_color = clamp(col, 0.0, 1.0);\n  f_tc0 = tc0;\n  f_tc1 = tc1;\n  f_tc2 = tc2;\n  f_quat = quat;\n  f_view = view;\n  f_zn = pos.z / pos.w;\n"
        "  gl_Position = vec4(pos.x * u_vp.x + pos.w * u_vp.y, pos.y * u_vp.z + pos.w * u_vp.w, pos.z * u_z.x + pos.w * u_z.y, pos.w);\n"
        "  gl_ClipDistance[0] = pos.z + pos.w;\n"
        "}\n";
    CHECK_EQ(body(r.source), expect);
}

void test_operands() {
    // swizzle, negation, write mask, a relative operand through a0, an inverted-operand instruction and a MAD
    // mul r1.yz, -v0.wzyx, c4[a0.x]   -- fmt1 with idx1 = 1
    const uint32_t d0 = desc(0x6, 0x00 | 3 << 6 | 2 << 4 | 1 << 2 | 0, true);  // swizzle wzyx = 3 2 1 0, negated first operand
    // dphi r0, v1, c5[aL] -- the first operand of the inverted formats is 5 bits wide, the second has the index
    const uint32_t dphi = OP_DPHI << 26 | 0x10u << 21 | 3u << 19 | 1u << 14 | (0x20u + 5) << 7 | 1;
    const auto r = translate({fmt1(OP_MUL, 0x11, 0x24, 0, 0, 1), dphi, kEnd}, {d0, desc(0xF, 0x1B)});
    CHECK(r.ok);
    CHECK(r.source.find("{ vec4 a = -(rdc(4, ar.x)).wzyx; vec4 b = (v0); r[1].yz = (pmul(a, b)).yz; }") != std::string::npos);
    CHECK(r.source.find("r[1].yz = (pmul(a, b)).yz;") != std::string::npos);
    CHECK(r.source.find("rdc(5, al)") != std::string::npos);      // idx 3: the loop counter
    CHECK(r.source.find("vec4(pdot4(vec4(a.xyz, 1.0), b))") != std::string::npos);  // DPHI
    // a MAD: dst r2, src1 v0, src2 c1, src3 v1 (not inverted)
    const uint32_t mad = 7u << 29 | 0x12u << 24 | 0u << 22 | 0u << 17 | 0x21u << 10 | 1u << 5 | 0;
    const auto m = translate({mad, kEnd}, {desc(0xF, 0x1B)});
    CHECK(m.ok);
    CHECK(m.source.find("r[2] = pmul((v0), (u_c[1])) + (v1);") != std::string::npos);
}

void test_control_flow() {
    // 0: ifu b3 (else at 3, 1 instruction) ; 1: add r0 ; 2: mov r1 ; 3: mul r0 (else) ; 4: end
    const auto a = translate({fmt3(OP_IFU, 3, 1, 3), fmt1(OP_ADD, 0x10, 0, 1, 0), fmt1(OP_MOV, 0x11, 2, 0, 1), fmt1(OP_MUL, 0x10, 0, 1, 0), kEnd}, {desc(0xF, 0x1B), desc(0xF, 0x1B)});
    CHECK(a.ok);
    CHECK(a.source.find("if (((u_b >> 3 & 1) != 0)) {\n    { vec4 a = (v0); vec4 b = (v1); r[0] = a + b; }\n    { vec4 a = (v2); vec4 b = vec4(0.0); r[1] = a; }\n  } else {\n"
                        "    { vec4 a = (v0); vec4 b = (v1); r[0] = pmul(a, b); }\n  }\n") != std::string::npos);
    // a loop: 0: loop i1 (last instruction 2) ; 1: add r0, r0, c[aL] ; 2: breakc ; 3: end   (body 1..2)
    const uint32_t breakc = OP_BREAKC << 26 | 1u << 25 | 1u << 24 | 2u << 22;  // condition: cmp.x == 1
    const auto l = translate({fmt3(OP_LOOP, 2, 0, 1), fmt1(OP_ADD, 0x10, 0x20, 0x10, 0, 3), breakc, kEnd}, {desc(0xF, 0x1B)});
    CHECK(l.ok);
    CHECK(l.source.find("for (int it0 = 0, al0 = u_i[1].y; it0 <= u_i[1].x; it0++, al0 = (al0 + u_i[1].z) & 0xFF) {\n    al = al0;\n") != std::string::npos);
    CHECK(l.source.find("if (cmp.x) { break; }") != std::string::npos);
    // a call with an END inside the subroutine ends the whole shader: 0: call 3 (2 instructions) ; 1: mov r0 ; 2: end ; 3: add ; 4: end
    const auto c = translate({fmt2(OP_CALL, 3, 2), fmt1(OP_MOV, 0x10, 0, 0, 0), kEnd, fmt1(OP_ADD, 0x11, 0, 1, 0), kEnd}, {desc(0xF, 0x1B)});
    CHECK(c.ok);
    CHECK(c.source.find("void sub_3_2() {\n  { vec4 a = (v0); vec4 b = (v1); r[1] = a + b; }\n  g_end = true; return;\n}\n") != std::string::npos);
    CHECK(c.source.find("  sub_3_2(); if (g_end) return;\n") != std::string::npos);
    // a conditional call, a break outside any loop leaves the subroutine (or the shader)
    const auto d = translate({fmt2(OP_CALLC, 2, 1, 2, 1, 0), kEnd, OP_BREAK << 26, kEnd}, {});
    CHECK(d.ok);
    CHECK(d.source.find("if (cmp.x) { sub_2_1(); if (g_end) return; }") != std::string::npos);
    CHECK(d.source.find("void sub_2_1() {\n  return;\n}\n") != std::string::npos);
    // a forward jump skips instructions: they run when it is not taken
    const auto j = translate({fmt2(OP_JMPC, 3, 0, 2, 1, 0), fmt1(OP_MOV, 0x10, 0, 0, 0), fmt1(OP_MOV, 0x11, 0, 0, 0), kEnd}, {desc(0xF, 0x1B)});
    CHECK(j.ok);
    CHECK(j.source.find("if (!(cmp.x)) {\n    { vec4 a = (v0); vec4 b = vec4(0.0); r[0] = a; }\n    { vec4 a = (v0); vec4 b = vec4(0.0); r[1] = a; }\n  }\n") != std::string::npos);
}

void test_refusals() {
    // a jump backwards
    const auto a = translate({fmt1(OP_MOV, 0x10, 0, 0, 0), fmt2(OP_JMPC, 0, 0, 2, 1, 0), kEnd}, {desc(0xF, 0x1B)});
    CHECK(!a.ok);
    CHECK(a.error.find("jump") != std::string::npos);
    // recursion: sub at 1 calls itself
    const auto b = translate({fmt2(OP_CALL, 1, 1), fmt2(OP_CALL, 1, 1), kEnd}, {});
    CHECK(!b.ok);
    CHECK(b.error.find("recursive") != std::string::npos);
    // an if that reaches past the end of the block it is in
    const auto c = translate({fmt3(OP_IFU, 2, 40, 0), kEnd, kEnd}, {});
    CHECK(c.ok);  // reaching the end of the program is fine: the block is the whole program
    // an empty program is a program that ends at once
    const auto d = translate({}, {});
    CHECK(d.ok);
}

void test_raw_outputs() {
    const auto r = translate({fmt1(OP_MOV, 0, 0, 0, 0), kEnd}, {desc(0xF, 0x1B)}, 0, true);
    CHECK(r.ok);
    CHECK_EQ(r.outputs, 3u);
    CHECK(r.source.find("out vec4 o0;\nout vec4 o1;\n") != std::string::npos);
    CHECK(r.source.find("  o0 = o[0];\n  o1 = o[1];\n") != std::string::npos);
    CHECK(r.source.find("f_color") == std::string::npos);
}

void test_fragment() {
    gl::FragmentKey k;
    k.unit_samples[0] = 1, k.units_needed = 1, k.tev_count = 1;
    k.stage[0].csrc[0] = 0, k.stage[0].csrc[1] = 3, k.stage[0].cop = 1, k.stage[0].aop = 1, k.stage[0].asrc[0] = 0, k.stage[0].asrc[1] = 3;
    k.stage[0].cscale = k.stage[0].ascale = 1;
    k.alpha_test = 1, k.alpha_func = 6;
    const std::string s = gl::generate_fragment_shader(k);
    const std::string expect =
        "void main() {\n"
        "  ivec4 primary = ivec4(clamp(f_color, 0.0, 1.0) * 255.0 + 0.5);\n"
        "  ivec4 tex0 = ivec4(texture(u_tex0, f_tc0) * 255.0 + 0.5);\n"
        "  ivec4 outv = ivec4(0), bufv = ivec4(0), nextv = u_tevbuf;\n"
        "  // stage 0\n"
        "  {\n"
        "    ivec3 c0 = primary.rgb;\n    int a0 = primary.a;\n    ivec3 c1 = tex0.rgb;\n    int a1 = tex0.a;\n"
        "    ivec3 cr = (c0 * c1 / 255);\n"
        "    int ar = (a0 * a1 / 255);\n"
        "    outv = ivec4(clamp(cr * 1, 0, 255), clamp(ar * 1, 0, 255));\n"
        "  }\n"
        "  bufv = nextv;\n"
        "  if (!(outv.a > u_aref)) discard;\n"
        "  fragColor = vec4(outv) / 255.0;\n"
        "}\n";
    CHECK_EQ(s.substr(s.find("void main()")), expect);

    // two stages with the combiner buffer: stage 0 writes its colour to the buffer, stage 1 interpolates with the constant and the buffer; fog table; w-buffer
    gl::FragmentKey m;
    m.tev_count = 2, m.tev_update = 0x1;
    m.stage[0].csrc[0] = 14, m.stage[0].cop = 0, m.stage[0].asrc[0] = 0, m.stage[0].aop = 0, m.stage[0].cscale = m.stage[0].ascale = 1;
    m.stage[1].csrc[0] = 0, m.stage[1].csrc[1] = 13, m.stage[1].csrc[2] = 14, m.stage[1].cop = 4, m.stage[1].asrc[0] = 0, m.stage[1].cscale = 2, m.stage[1].ascale = 1;
    m.fog_mode = 2, m.fog_flip = 1, m.wbuffer = 1, m.scissor_exclude = 1;
    const std::string t = gl::generate_fragment_shader(m);
    CHECK(t.find("ivec3 c0 = u_tevc[0].rgb;") != std::string::npos);
    CHECK(t.find("  bufv = nextv;\n  nextv.rgb = outv.rgb;\n") != std::string::npos);
    CHECK(t.find("ivec3 c1 = bufv.rgb;") != std::string::npos);  // stage 1 reads the buffer as it was before the stage
    CHECK(t.find("ivec3 cr = ((c0 * c2 + c1 * (ivec3(255) - c2)) / 255);") != std::string::npos);
    CHECK(t.find("outv = ivec4(clamp(cr * 2, 0, 255)") != std::string::npos);
    CHECK(t.find("float depthv = clamp((f_zn * u_zs.x + u_zs.y) / gl_FragCoord.w, 0.0, 1.0);\n  gl_FragDepth = depthv;\n") != std::string::npos);
    CHECK(t.find("float fd = 1.0 - depthv;") != std::string::npos);
    CHECK(t.find("u_fogtab[fi]") != std::string::npos);
    CHECK(t.find("discard;\n  fragColor") != std::string::npos);  // the scissor exclusion is the last thing before the output

    // a dot product stage: alpha is the dot product too for operation 7; the unused inputs do not appear
    gl::FragmentKey dp;
    dp.tev_count = 1, dp.units_needed = 3, dp.unit_samples[0] = 1, dp.unit_samples[1] = 0;
    dp.stage[0].csrc[0] = 3, dp.stage[0].csrc[1] = 4, dp.stage[0].cop = 7, dp.stage[0].cscale = dp.stage[0].ascale = 1;
    const std::string u = gl::generate_fragment_shader(dp);
    CHECK(u.find("ivec4 tex1 = ivec4(0, 0, 0, 255);") != std::string::npos);  // an enabled unit without a texture reads opaque black
    CHECK(u.find("int ar = cr.x;") != std::string::npos);
    CHECK(u.find("int a0") == std::string::npos);

    // alpha test functions 0 (never) and 1 (always) are not comparisons
    gl::FragmentKey never = k, always = k;
    never.alpha_func = 0, always.alpha_func = 1;
    CHECK(gl::generate_fragment_shader(never).find("  discard;\n") != std::string::npos);
    CHECK(gl::generate_fragment_shader(always).find("discard") == std::string::npos);

    // keys that differ produce different cache strings, equal keys the same
    gl::FragmentKey x = k, y = k;
    CHECK_EQ(x.serialize(), y.serialize());
    y.stage[0].cscale = 2;
    CHECK(x.serialize() != y.serialize());
    y = k;
    y.fog_mode = 1;
    CHECK(x.serialize() != y.serialize());
}

void test_key_from_registers() {
    uint32_t R[Gpu::kNumRegs] = {};
    R[R_TEX_MAIN] = 1 | 1 << 2 | 1 << 13;  // units 0 and 2 on, unit 2 reads the second coordinate set
    // stage 0: colour = texture 0 * primary, alpha = texture 2 alpha; stage 1 passes; stage 2: replace with the constant
    R[R_TEV0] = 3 | 0 << 4 | 5u << 16 | 0u << 20, R[R_TEV0 + 1] = 0, R[R_TEV0 + 2] = 1 | 0u << 16, R[R_TEV0 + 4] = 1 | 0u << 16;
    R[R_TEV1] = 0xF | 0xF0000, R[R_TEV1 + 1] = 0, R[R_TEV1 + 2] = 0, R[R_TEV1 + 4] = 0;
    R[R_TEV2] = 14 | 14u << 16;
    for (uint32_t r : {R_TEV3, R_TEV4, R_TEV5}) R[r] = 0xF | 0xF0000;
    R[R_FOG_MODE] = 5 | 1u << 16 | 0x3u << 8 | 0x1u << 12;
    R[R_OM + 4] = 1 | 5u << 4;
    R[R_DEPTHMAP] = 1;
    R[R_SCISSOR] = 1;
    const uint8_t samples[3] = {1, 1, 0};
    const gl::FragmentKey k = gl::decode_fragment_key(R, samples);
    CHECK_EQ(int(k.unit_samples[0]), 1);
    CHECK_EQ(int(k.unit_samples[1]), 0);  // not enabled
    CHECK_EQ(int(k.unit_samples[2]), 0);  // enabled, no texture
    CHECK_EQ(int(k.unit_coord[2]), 1);
    CHECK_EQ(int(k.units_needed), 1 | 4);
    CHECK_EQ(int(k.tev_count), 3);
    CHECK(!k.stage[0].pass && k.stage[1].pass && !k.stage[2].pass);
    CHECK_EQ(int(k.stage[0].cop), 1);
    CHECK_EQ(int(k.fog_mode), 2);
    CHECK_EQ(int(k.fog_flip), 1);
    CHECK_EQ(int(k.tev_update), 0x13);
    CHECK_EQ(int(k.alpha_test), 1);
    CHECK_EQ(int(k.alpha_func), 5);
    CHECK_EQ(int(k.wbuffer), 0);  // depth map register 1: z-buffer
    CHECK_EQ(int(k.scissor_exclude), 1);
    R[R_DEPTHMAP] = 0;
    CHECK_EQ(int(gl::decode_fragment_key(R, samples).wbuffer), 1);
}

}  // namespace

int main() {
    test_straight_line();
    test_operands();
    test_control_flow();
    test_refusals();
    test_raw_outputs();
    test_fragment();
    test_key_from_registers();
    return check_result();
}
