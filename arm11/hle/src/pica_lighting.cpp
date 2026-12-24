// SPDX-License-Identifier: GPL-3.0-or-later
#include "pica_lighting.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "pica_regs.hpp"

namespace ctrhle::pica {

float pica_float(uint32_t raw, int exp_bits, int mant_bits) {
    const uint32_t sign = raw >> (exp_bits + mant_bits) & 1, exp = raw >> mant_bits & ((1u << exp_bits) - 1), mant = raw & ((1u << mant_bits) - 1);
    if (exp == 0) return 0.0f;
    const int bias = (1 << (exp_bits - 1)) - 1;
    const float v = std::ldexp(1.0f + float(mant) / float(1u << mant_bits), int(exp) - bias);
    return sign ? -v : v;
}

std::shared_ptr<const LightingLuts> LightingLuts::make(const uint32_t* raw) {
    auto l = std::make_shared<LightingLuts>();
    for (uint32_t t = 0; t < kLightLutTables; t++)
        for (uint32_t i = 0; i < kLightLutEntries; i++) {
            const uint32_t e = raw[t * kLightLutEntries + i];
            l->value[t][i] = float(bits(e, 0, 12)) / 4095.0f;
            const float d = float(bits(e, 12, 11)) / 2047.0f;
            l->diff[t][i] = bits(e, 23, 1) ? -d : d;
        }
    return l;
}

namespace {

struct V3 {
    float x = 0, y = 0, z = 0;
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float length(V3 a) { return std::sqrt(dot(a, a)); }
V3 normalized(V3 a) {
    const float l = length(a);
    return l == 0 ? a : a * (1.0f / l);
}
// rotates `v` by the unit quaternion (q.xyz, q.w)
V3 rotate(const float q[4], V3 v) {
    const V3 u{q[0], q[1], q[2]};
    return v + cross(u, cross(u, v) + v * q[3]) * 2.0f;
}
V3 col(const float c[3]) { return {c[0], c[1], c[2]}; }
float clampf(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }

void color10(uint32_t r, float out[3]) {  // 10 bits per channel, 255 = 1.0: b 0-9, g 10-19, r 20-29
    out[0] = float(bits(r, 20, 10)) / 255.0f, out[1] = float(bits(r, 10, 10)) / 255.0f, out[2] = float(bits(r, 0, 10)) / 255.0f;
}
float scale_of(uint32_t s) {
    switch (s) {
        case 0: return 1.0f;
        case 1: return 2.0f;
        case 2: return 4.0f;
        case 3: return 8.0f;
        case 6: return 0.25f;
        case 7: return 0.5f;
        default: return 0.0f;
    }
}

}  // namespace

bool LightingState::supported(uint32_t which) const {
    const uint32_t c = config;
    switch (which) {
        case LUT_D0: return c != 1;
        case LUT_D1: return c != 0 && c != 1 && c != 5;
        case LUT_SP: return c != 2 && c != 3;
        case LUT_FR: return c != 0 && c != 2 && c != 4;
        case LUT_RR: return c != 3;
        case LUT_RG: case LUT_RB: return c == 4 || c == 5 || c == 8;
        default: return false;
    }
}

LightingState LightingState::decode(const uint32_t* R, std::shared_ptr<const LightingLuts> luts) {
    LightingState s;
    s.luts = std::move(luts);
    s.enabled = is_enabled(R);
    s.count = bits(R[R_LIGHT_NUM], 0, 3) + 1;
    for (uint32_t i = 0; i < 8; i++) s.slot[i] = bits(R[R_LIGHT_SLOTS], 4 * i, 3);
    for (uint32_t i = 0; i < 8; i++) {
        const uint32_t* r = &R[R_LIGHT0 + 0x10 * i];
        Light& l = s.light[i];
        color10(r[0], l.specular0), color10(r[1], l.specular1), color10(r[2], l.diffuse), color10(r[3], l.ambient);
        l.position[0] = pica_float(bits(r[4], 0, 16), 5, 10), l.position[1] = pica_float(bits(r[4], 16, 16), 5, 10), l.position[2] = pica_float(bits(r[5], 0, 16), 5, 10);
        auto fix13 = [](uint32_t v) { return float(int32_t(v << 19) >> 19) / 2047.0f; };  // fixed point 1.1.11
        l.spot[0] = fix13(bits(r[6], 0, 13)), l.spot[1] = fix13(bits(r[6], 16, 13)), l.spot[2] = fix13(bits(r[7], 0, 13));
        l.directional = bits(r[9], 0, 1), l.two_sided = bits(r[9], 1, 1), l.geometric0 = bits(r[9], 2, 1), l.geometric1 = bits(r[9], 3, 1);
        l.dist_bias = pica_float(bits(r[10], 0, 20), 7, 12), l.dist_scale = pica_float(bits(r[11], 0, 20), 7, 12);
    }
    for (int k = 0; k < 3; k++) s.global_ambient[k] = 0;
    color10(R[R_LIGHT_AMBIENT], s.global_ambient);
    const uint32_t c0 = R[R_LIGHT_CFG0], c1 = R[R_LIGHT_CFG1];
    s.shadow_enable = bits(c0, 0, 1), s.primary_alpha = bits(c0, 2, 1), s.secondary_alpha = bits(c0, 3, 1), s.config = bits(c0, 4, 4);
    s.shadow_primary = bits(c0, 16, 1), s.shadow_secondary = bits(c0, 17, 1), s.shadow_invert = bits(c0, 18, 1), s.shadow_alpha = bits(c0, 19, 1);
    s.bump_selector = bits(c0, 22, 2), s.shadow_selector = bits(c0, 24, 2), s.clamp_highlights = bits(c0, 27, 1), s.bump_mode = bits(c0, 28, 2);
    s.disable_bump_renorm = bits(c0, 30, 1);
    s.disable_shadow = bits(c1, 0, 8), s.disable_spot = bits(c1, 8, 8), s.disable_dist = bits(c1, 24, 8);
    s.disable_d0 = bits(c1, 16, 1), s.disable_d1 = bits(c1, 17, 1), s.disable_fr = bits(c1, 19, 1), s.disable_rr = bits(c1, 20, 1);
    s.disable_rg = bits(c1, 21, 1), s.disable_rb = bits(c1, 22, 1);
    for (int k = 0; k < 7; k++) {  // d0 d1 sp fr rb rg rr
        s.use_abs[k] = !bits(R[R_LIGHT_ABS], 4 * k + 1, 1);
        s.input[k] = bits(R[R_LIGHT_INPUT], 4 * k, 3);
        s.scale[k] = scale_of(bits(R[R_LIGHT_SCALE], 4 * k, 3));
    }
    return s;
}

void LightingState::evaluate(const float quat[4], const float view_in[3], const uint8_t tex[4][4], float diffuse[4], float specular[4]) const {
    float shadow[4] = {1, 1, 1, 1};
    if (shadow_enable) {
        for (int k = 0; k < 4; k++) shadow[k] = float(tex[shadow_selector][k]) / 255.0f;
        if (shadow_invert)
            for (int k = 0; k < 4; k++) shadow[k] = 1.0f - shadow[k];
    }
    V3 surface_normal{0, 0, 1}, surface_tangent{1, 0, 0};
    if (bump_mode != 0) {
        V3 p{float(tex[bump_selector][0]) / 127.5f - 1.0f, float(tex[bump_selector][1]) / 127.5f - 1.0f, float(tex[bump_selector][2]) / 127.5f - 1.0f};
        if (bump_mode == 1) {
            if (!disable_bump_renorm) p.z = std::sqrt(std::max(1.0f - (p.x * p.x + p.y * p.y), 0.0f));
            surface_normal = p, surface_tangent = {1, 0, 0};
        } else if (bump_mode == 2) {
            surface_normal = {0, 0, 1}, surface_tangent = p;
        }
    }
    const V3 normal = rotate(quat, surface_normal), tangent = rotate(quat, surface_tangent);
    const V3 view{view_in[0], view_in[1], view_in[2]};
    const V3 norm_view = normalized(view);
    float dsum[4] = {0, 0, 0, 1}, ssum[4] = {0, 0, 0, 1};
    const LightingLuts& L = *luts;
    auto lookup = [&](uint32_t table, uint32_t index, float delta) { return L.value[table][index] + L.diff[table][index] * delta; };
    for (uint32_t li = 0; li < count; li++) {
        const uint32_t num = slot[li];
        const Light& lt = light[num];
        const V3 position = col(lt.position);
        V3 light_vector = lt.directional ? position : position + view;
        const float dist = length(light_vector);
        light_vector = normalized(light_vector);
        const V3 half_vector = norm_view + light_vector;
        float dist_atten = 1.0f;
        if (!(disable_dist >> num & 1)) {
            const float loc = clampf(lt.dist_scale * dist + lt.dist_bias, 0.0f, 1.0f);
            const uint32_t idx = uint32_t(clampf(std::floor(loc * 256.0f), 0.0f, 255.0f));
            dist_atten = lookup(LUT_DA + num, idx, loc * 256.0f - float(idx));
        }
        // user: 0 d0, 1 d1, 2 sp, 3 fr, 4 rb, 5 rg, 6 rr
        auto lut_value = [&](int user, uint32_t table) {
            float r = 0;
            switch (input[user]) {
                case 0: r = dot(normal, normalized(half_vector)); break;
                case 1: r = dot(norm_view, normalized(half_vector)); break;
                case 2: r = dot(normal, norm_view); break;
                case 3: r = dot(light_vector, normal); break;
                case 4: r = dot(light_vector, col(lt.spot)); break;
                case 5:
                    if (config == 8) {
                        const V3 nh = normalized(half_vector);
                        r = dot(nh - normal * dot(normal, nh), tangent);
                    }
                    break;
                default: break;
            }
            uint32_t idx;
            float delta;
            if (use_abs[user]) {
                r = lt.two_sided ? std::fabs(r) : std::max(r, 0.0f);
                idx = uint32_t(clampf(std::floor(r * 256.0f), 0.0f, 255.0f));
                delta = r * 256.0f - float(idx);
            } else {
                const float s = clampf(std::floor(r * 128.0f), -128.0f, 127.0f);
                delta = r * 128.0f - s;
                idx = uint8_t(int8_t(s));
            }
            return scale[user] * lookup(table, idx, delta);
        };
        float spot_atten = 1.0f;
        if (!(disable_spot >> num & 1) && supported(LUT_SP)) spot_atten = lut_value(2, LUT_SP + num);
        float d0 = 1.0f;
        if (!disable_d0 && supported(LUT_D0)) d0 = lut_value(0, LUT_D0);
        V3 spec0 = col(lt.specular0) * d0;
        V3 refl;
        refl.x = (!disable_rr && supported(LUT_RR)) ? lut_value(6, LUT_RR) : 1.0f;
        refl.y = (!disable_rg && supported(LUT_RG)) ? lut_value(5, LUT_RG) : refl.x;
        refl.z = (!disable_rb && supported(LUT_RB)) ? lut_value(4, LUT_RB) : refl.x;
        float d1 = 1.0f;
        if (!disable_d1 && supported(LUT_D1)) d1 = lut_value(1, LUT_D1);
        V3 spec1 = V3{refl.x * lt.specular1[0], refl.y * lt.specular1[1], refl.z * lt.specular1[2]} * d1;
        if (li == count - 1 && !disable_fr && supported(LUT_FR)) {  // only the last light slot applies the fresnel factor
            const float f = lut_value(3, LUT_FR);
            if (primary_alpha) dsum[3] = f;
            if (secondary_alpha) ssum[3] = f;
        }
        float dp = dot(light_vector, normal);
        dp = lt.two_sided ? std::fabs(dp) : std::max(dp, 0.0f);
        const float clamp_h = clamp_highlights ? (dp == 0.0f ? 0.0f : 1.0f) : 1.0f;
        if (lt.geometric0 || lt.geometric1) {
            const float h2 = dot(half_vector, half_vector);
            const float geo = h2 == 0.0f ? 0.0f : std::min(dp / h2, 1.0f);
            if (lt.geometric0) spec0 = spec0 * geo;
            if (lt.geometric1) spec1 = spec1 * geo;
        }
        const bool sp = shadow_primary && !(disable_shadow >> num & 1), ss = shadow_secondary && !(disable_shadow >> num & 1);
        const V3 shp = sp ? V3{shadow[0], shadow[1], shadow[2]} : V3{1, 1, 1}, shs = ss ? V3{shadow[0], shadow[1], shadow[2]} : V3{1, 1, 1};
        const V3 d = V3{lt.diffuse[0] * dp * shp.x + lt.ambient[0], lt.diffuse[1] * dp * shp.y + lt.ambient[1], lt.diffuse[2] * dp * shp.z + lt.ambient[2]} *
                     (dist_atten * spot_atten);
        const V3 sp_sum = spec0 + spec1;
        const V3 sc = V3{sp_sum.x * shs.x, sp_sum.y * shs.y, sp_sum.z * shs.z} * (clamp_h * dist_atten * spot_atten);
        dsum[0] += d.x, dsum[1] += d.y, dsum[2] += d.z;
        ssum[0] += sc.x, ssum[1] += sc.y, ssum[2] += sc.z;
    }
    if (shadow_alpha) {
        if (primary_alpha) dsum[3] *= shadow[3];
        if (secondary_alpha) ssum[3] *= shadow[3];
    }
    for (int k = 0; k < 3; k++) dsum[k] += global_ambient[k];
    for (int k = 0; k < 4; k++) diffuse[k] = clampf(dsum[k], 0.0f, 1.0f), specular[k] = clampf(ssum[k], 0.0f, 1.0f);
}

}  // namespace ctrhle::pica
