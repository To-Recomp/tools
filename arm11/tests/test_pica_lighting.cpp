// SPDX-License-Identifier: GPL-3.0-or-later
// Fragment lighting in the software model: the evaluation against hand-worked values (every case says its arithmetic), and the whole path through a
// command list: lookup table writes, the quaternion and view vector from the vertex shader, interpolation, the combiner sources 1 and 2.
#include <cmath>
#include <cstdio>

#include "check.hpp"
#include "pica_light_scene.hpp"
#include "pica_lighting.hpp"

using namespace lightscene;
using namespace ctrhle::pica;

namespace {

struct Rig {
    uint32_t R[0x300] = {};
    uint32_t raw[kLightLutTables * kLightLutEntries] = {};
    LightingState decode() const { return LightingState::decode(R, LightingLuts::make(raw)); }
};

void set_light(Rig& r, int i, const Light& l) {
    // reuse the command list encoding: the registers a Scene would get
    Scene s;
    light(s, i, l);
    // walk the one consecutive-write group the helper emitted
    const uint32_t id = s.w[1] & 0xFFFF, extra = s.w[1] >> 20 & 0x7FF;
    r.R[id] = s.w[0];
    for (uint32_t k = 0; k < extra; k++) r.R[id + 1 + k] = s.w[2 + k];
}

void common_regs(Rig& r, const Common& c) {
    r.R[0x8F] = 1, r.R[0x1C0] = c.global_ambient, r.R[0x1C2] = c.lights - 1, r.R[0x1C3] = c.cfg0_extra | c.config << 4, r.R[0x1C4] = c.cfg1, r.R[0x1C6] = 0;
    r.R[0x1D0] = c.abs, r.R[0x1D1] = c.input, r.R[0x1D2] = c.scale, r.R[0x1D9] = c.slots;
}

uint8_t byte(float x) {  // the model's 8-bit conversion
    return uint8_t(std::floor(std::min(std::max(x, 0.0f), 1.0f) * 255.0f + 0.5f));
}

const uint8_t kNoTex[4][4] = {};
const float kIdentity[4] = {0, 0, 0, 1};
const float kViewZ[3] = {0, 0, 1};

// directional light along +z on a surface facing +z: N.L = 1, the colour is diffuse + ambient, plus the global ambient
void test_diffuse() {
    Rig r;
    Common c;
    c.global_ambient = c10(7, 3, 1);
    common_regs(r, c);
    Light l;
    l.diffuse = c10(100, 200, 50), l.ambient = c10(20, 10, 5);
    set_light(r, 0, l);
    float d[4], s[4];
    r.decode().evaluate(kIdentity, kViewZ, kNoTex, d, s);
    CHECK_EQ(byte(d[0]), byte(127 / 255.0f)); CHECK_EQ(byte(d[1]), byte(213 / 255.0f)); CHECK_EQ(byte(d[2]), byte(56 / 255.0f));  // 100+20+7, 200+10+3, 50+5+1
    CHECK(std::fabs(d[3] - 1.0f) < 1e-6f);                                                                                           // alpha stays 1 without fresnel
    CHECK(s[0] == 0 && s[1] == 0 && s[2] == 0 && std::fabs(s[3] - 1.0f) < 1e-6f);
    // the sum saturates
    l.diffuse = c10(250, 0, 0), l.ambient = c10(250, 0, 0);
    set_light(r, 0, l);
    r.decode().evaluate(kIdentity, kViewZ, kNoTex, d, s);
    CHECK(d[0] == 1.0f);
}

// the quaternion (sin 45, 0, 0, cos 45) turns the normal (0,0,1) into (0,-1,0): a light along -y lights it fully, one along +z not at all
void test_quaternion() {
    const float h = std::sqrt(0.5f), q[4] = {h, 0, 0, h};
    Rig r;
    Common c;
    common_regs(r, c);
    Light l;
    l.diffuse = c10(200, 200, 200), l.position[0] = 0, l.position[1] = -1, l.position[2] = 0;
    set_light(r, 0, l);
    float d[4], s[4];
    r.decode().evaluate(q, kViewZ, kNoTex, d, s);
    CHECK(std::fabs(d[0] - 200 / 255.0f) < 1e-4f);
    l.position[1] = 0, l.position[2] = 1;
    set_light(r, 0, l);
    r.decode().evaluate(q, kViewZ, kNoTex, d, s);
    CHECK(std::fabs(d[0]) < 1e-4f);
    r.decode().evaluate(kIdentity, kViewZ, kNoTex, d, s);
    CHECK(std::fabs(d[0] - 200 / 255.0f) < 1e-4f);
}

// a light behind the surface: nothing, unless the light is two-sided (|N.L|)
void test_two_sided() {
    Rig r;
    Common c;
    common_regs(r, c);
    Light l;
    l.diffuse = c10(255, 255, 255), l.ambient = c10(10, 10, 10), l.position[2] = -1;
    set_light(r, 0, l);
    float d[4], s[4];
    r.decode().evaluate(kIdentity, kViewZ, kNoTex, d, s);
    CHECK(std::fabs(d[0] - 10 / 255.0f) < 1e-4f);
    l.two_sided = true;
    set_light(r, 0, l);
    r.decode().evaluate(kIdentity, kViewZ, kNoTex, d, s);
    CHECK(d[0] == 1.0f);
}

// specular 0 times the distribution table 0 looked up with N.H: here N.H = 1, the last entry (index 255) read with a fraction of 1: value + difference
void test_specular_and_tables() {
    Rig r;
    Common c;
    c.cfg1 = 0xFF00FF00 | 1u << 17 | 1u << 19 | 1u << 20 | 1u << 21 | 1u << 22;  // distribution 0 on
    common_regs(r, c);
    r.raw[LUT_D0 * 256 + 255] = lut_entry(0.5f, 0.25f);  // 0.5 plus 0.25 * the fraction (1.0)
    Light l;
    l.specular0 = c10(255, 100, 0);
    set_light(r, 0, l);
    float d[4], s[4];
    r.decode().evaluate(kIdentity, kViewZ, kNoTex, d, s);
    const float v = (float(uint32_t(0.5f * 4095.0f + 0.5f)) / 4095.0f) + float(uint32_t(0.25f * 2047.0f + 0.5f)) / 2047.0f;
    CHECK(std::fabs(s[0] - v) < 1e-5f);
    CHECK(std::fabs(s[1] - v * 100 / 255.0f) < 1e-5f);
    CHECK(s[2] == 0);
    // scale 2x on d0 doubles it (clamped to 1)
    r.R[0x1D2] = 1;
    r.raw[LUT_D0 * 256 + 255] = lut_entry(0.25f, 0);
    r.decode().evaluate(kIdentity, kViewZ, kNoTex, d, s);
    CHECK(std::fabs(s[0] - 2 * (float(uint32_t(0.25f * 4095.0f + 0.5f)) / 4095.0f)) < 1e-5f);
}

// distance attenuation of a point light: scale 0.25 on a distance of 2 (position (0,0,1) plus the view vector (0,0,1)) looks up entry 128
void test_distance_attenuation() {
    Rig r;
    Common c;
    c.cfg1 = 0xFF00FF00 & ~(1u << 24) | 1u << 16 | 1u << 17 | 1u << 19 | 1u << 20 | 1u << 21 | 1u << 22;  // light 0's distance attenuation on
    common_regs(r, c);
    r.raw[(LUT_DA + 0) * 256 + 128] = lut_entry(0.5f, 0);
    Light l;
    l.diffuse = c10(200, 200, 200), l.directional = false, l.dist_scale = 0.25f, l.dist_bias = 0;
    set_light(r, 0, l);
    float d[4], s[4];
    r.decode().evaluate(kIdentity, kViewZ, kNoTex, d, s);
    CHECK(std::fabs(d[0] - 200 / 255.0f * (float(uint32_t(0.5f * 4095.0f + 0.5f)) / 4095.0f)) < 1e-4f);
}

// two lights add; the slot table picks which light a slot uses
void test_two_lights() {
    Rig r;
    Common c;
    c.lights = 2, c.slots = 0x00000053;  // slot 0 = light 3, slot 1 = light 5
    common_regs(r, c);
    Light a, b;
    a.diffuse = c10(40, 0, 0), b.diffuse = c10(0, 60, 0);
    set_light(r, 3, a), set_light(r, 5, b);
    Light never;  // light 0 is not in any slot
    never.diffuse = c10(255, 255, 255);
    set_light(r, 0, never);
    float d[4], s[4];
    r.decode().evaluate(kIdentity, kViewZ, kNoTex, d, s);
    CHECK(std::fabs(d[0] - 40 / 255.0f) < 1e-5f && std::fabs(d[1] - 60 / 255.0f) < 1e-5f && d[2] == 0);
}

// the fresnel factor goes to the alpha of the colour it is enabled for (only the last slot applies it)
void test_fresnel_alpha() {
    Rig r;
    Common c;
    c.config = 1;  // reflect red, fresnel, spotlight
    c.cfg0_extra = 1u << 2;  // primary alpha
    c.cfg1 = 0xFF00FF00 | 1u << 16 | 1u << 17 | 1u << 20 | 1u << 21 | 1u << 22;  // fresnel table on
    c.input = 3 << 12;  // the fresnel table reads L.N
    common_regs(r, c);
    r.raw[LUT_FR * 256 + 255] = lut_entry(0.75f, 0);
    Light l;
    l.diffuse = c10(10, 10, 10);
    set_light(r, 0, l);
    float d[4], s[4];
    r.decode().evaluate(kIdentity, kViewZ, kNoTex, d, s);
    CHECK(std::fabs(d[3] - float(uint32_t(0.75f * 4095.0f + 0.5f)) / 4095.0f) < 1e-5f);
    CHECK(s[3] == 1.0f);  // the secondary alpha was not asked for
}

// a normal map (bump mode 1) replaces the normal: a texel of (255, 127.5, 127.5)-ish turns the normal to +x
void test_bump() {
    Rig r;
    Common c;
    c.cfg0_extra = 1u << 28 | 1u << 30;  // normal map, no renormalisation
    common_regs(r, c);
    Light l;
    l.diffuse = c10(255, 255, 255), l.position[0] = 1, l.position[1] = 0, l.position[2] = 0;
    set_light(r, 0, l);
    uint8_t tex[4][4] = {};
    tex[0][0] = 255, tex[0][1] = 128, tex[0][2] = 128;  // x = 255/127.5 - 1 = 1, y = z = 128/127.5 - 1 ~ 0.0039 (no renorm: z stays)
    float d[4], s[4];
    r.decode().evaluate(kIdentity, kViewZ, tex, d, s);
    CHECK(d[0] > 0.99f);  // N.L with L = +x and N ~ (1, 0.004, 0.004)
    tex[0][0] = 128;      // a flat map
    r.decode().evaluate(kIdentity, kViewZ, tex, d, s);
    CHECK(d[0] < 0.02f);
}

// ---- through a command list ---------------------------------------------------------------------------------------------------------------

std::vector<Rgba> run(Scene& s) {
    s.finish();
    Gpu gpu(s.mem, [](const std::string&) {});
    gpu.process_command_list(pica_scene::B + pica_scene::kList, uint32_t(s.w.size() * 4));
    return glscene::image(s.mem, s.color_addr, PixelFormat::RGBA8, s.W, s.H);
}

void test_pipeline_diffuse() {
    Scene s;
    s.setup();
    light_outputs(s);
    Common c;
    c.global_ambient = c10(7, 3, 1);
    common(s, c);
    Light l;
    l.diffuse = c10(100, 200, 50), l.ambient = c10(20, 10, 5);
    light(s, 0, l);
    output(s, 1);
    s.put(quad(s, kIdentity, 0, 0));
    s.draw();
    const auto img = run(s);
    const Rgba p = img[size_t(120) * s.W + 200];
    CHECK_EQ(int(p.r), 127); CHECK_EQ(int(p.g), 213); CHECK_EQ(int(p.b), 56); CHECK_EQ(int(p.a), 255);
    CHECK_EQ(int(img[size_t(5) * s.W + 5].r), 0);  // outside the quad
}

// the quaternion reaches the fragment stage interpolated and normalised: a half-length quaternion lights like the unit one
void test_pipeline_quaternion() {
    for (float len : {1.0f, 0.5f}) {
        Scene s;
        s.setup();
        light_outputs(s);
        Common c;
        common(s, c);
        Light l;
        l.diffuse = c10(200, 200, 200), l.position[0] = 0, l.position[1] = -1, l.position[2] = 0;
        light(s, 0, l);
        output(s, 1);
        const float h = std::sqrt(0.5f) * len, q[4] = {h, 0, 0, h};
        s.put(quad(s, q, 0, 0));
        s.draw();
        const Rgba p = run(s)[size_t(120) * s.W + 200];
        CHECK_EQ(int(p.r), 200);
    }
}

// specular through a table, read as combiner source 2, with the table written by the data FIFO
void test_pipeline_specular_table() {
    Scene s;
    s.setup();
    light_outputs(s);
    Common c;
    c.cfg1 = 0xFF00FF00 | 1u << 17 | 1u << 19 | 1u << 20 | 1u << 21 | 1u << 22;
    common(s, c);
    lut(s, LUT_D0, 254, {lut_entry(0.1f, 0), lut_entry(0.5f, 0)});
    Light l;
    l.specular0 = c10(255, 255, 0);
    light(s, 0, l);
    output(s, 2);
    s.put(quad(s, kIdentity, 0, 0));
    s.draw();
    const Rgba p = run(s)[size_t(120) * s.W + 200];
    CHECK_EQ(int(p.r), 128); CHECK_EQ(int(p.g), 128); CHECK_EQ(int(p.b), 0);
}

// a draw whose combiners do not read the lighting colours does not run lighting (and the unused registers are not looked at)
void test_pipeline_off() {
    Scene s;
    s.setup();
    common(s, Common{});
    s.emit(0x1C6, {1});  // lighting disabled
    light_outputs(s);
    output(s, 1);
    s.put(quad(s, kIdentity, 0, 0));
    s.draw();
    const Rgba p = run(s)[size_t(120) * s.W + 200];
    CHECK_EQ(int(p.r), 0);
}

}  // namespace

int main() {
    test_diffuse();
    test_quaternion();
    test_two_sided();
    test_specular_and_tables();
    test_distance_attenuation();
    test_two_lights();
    test_fresnel_alpha();
    test_bump();
    test_pipeline_diffuse();
    test_pipeline_quaternion();
    test_pipeline_specular_table();
    test_pipeline_off();
    return check_result();
}
