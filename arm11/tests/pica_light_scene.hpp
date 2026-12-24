// SPDX-License-Identifier: GPL-3.0-or-later
// Fragment lighting scenes built on the `glscene::Scene` of the host backend tests: the vertex colour attribute carries the surface quaternion and the
// texture coordinate attribute the view vector (u, v, 1), a few lights and lookup table entries, and a combiner stage that outputs a lighting colour.
// Synthetic data only.
#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

#include "pica_gl_scene.hpp"

namespace lightscene {

using glscene::Scene;
using glscene::Vtx;

inline uint32_t c10(uint32_t r, uint32_t g, uint32_t b) { return b | g << 10 | r << 20; }  // 255 = 1.0

// IEEE half to the PICA's 16-bit float (the same layout) for the values the tests use
inline uint32_t f16(float f) {
    uint32_t b;
    std::memcpy(&b, &f, 4);
    if (!(b << 1)) return 0;
    return (b >> 16 & 0x8000) | (((b >> 23 & 0xFF) - 127 + 15) & 0x1F) << 10 | (b >> 13 & 0x3FF);
}
// the 20-bit float of the distance attenuation registers: 7 bits of exponent (bias 63), 12 of mantissa
inline uint32_t f20(float f) {
    uint32_t b;
    std::memcpy(&b, &f, 4);
    if (!(b << 1)) return 0;
    return (b >> 31) << 19 | (((b >> 23 & 0xFF) - 127 + 63) & 0x7F) << 12 | (b >> 11 & 0xFFF);
}
inline uint32_t fix13(float f) { return uint32_t(int32_t(f * 2047.0f)) & 0x1FFF; }

struct Light {
    uint32_t specular0 = 0, specular1 = 0, diffuse = 0, ambient = 0;
    float position[3] = {0, 0, 1};
    float spot[3] = {0, 0, 0};
    bool directional = true, two_sided = false, geometric0 = false, geometric1 = false;
    float dist_scale = 0, dist_bias = 0;
};

inline void light(Scene& s, int i, const Light& l) {
    s.emit(0x140 + 0x10 * i, {l.specular0, l.specular1, l.diffuse, l.ambient, f16(l.position[0]) | f16(l.position[1]) << 16, f16(l.position[2]),
                              fix13(l.spot[0]) | fix13(l.spot[1]) << 16, fix13(l.spot[2]), 0,
                              uint32_t(l.directional) | uint32_t(l.two_sided) << 1 | uint32_t(l.geometric0) << 2 | uint32_t(l.geometric1) << 3, f20(l.dist_bias),
                              f20(l.dist_scale)});
}

struct Common {
    uint32_t lights = 1;            // enabled slots
    uint32_t slots = 0x76543210;    // slot n -> light (nibbles)
    uint32_t global_ambient = 0;
    uint32_t config = 0;            // lighting configuration (register 0x1C3 bits 4-7)
    uint32_t cfg0_extra = 0;        // other bits of register 0x1C3
    uint32_t cfg1 = 0xFF00FF00 | 1u << 16 | 1u << 17 | 1u << 19 | 1u << 20 | 1u << 21 | 1u << 22;  // distance and spot attenuation and every table off
    uint32_t abs = 0, input = 0, scale = 0;
};

inline void common(Scene& s, const Common& c) {
    s.emit(0x8F, {1});
    s.emit(0x1C0, {c.global_ambient});
    s.emit(0x1C2, {c.lights - 1});
    s.emit(0x1C3, {c.cfg0_extra | c.config << 4});
    s.emit(0x1C4, {c.cfg1});
    s.emit(0x1C6, {0});
    s.emit(0x1D0, {c.abs});
    s.emit(0x1D1, {c.input});
    s.emit(0x1D2, {c.scale});
    s.emit(0x1D9, {c.slots});
}

// entries `first` .. of table `type`, as the title writes them (a data register is a FIFO: the same register again for every word)
inline void lut(Scene& s, uint32_t type, uint32_t first, const std::vector<uint32_t>& raw) {
    s.emit(0x1C5, {type << 8 | first});
    for (uint32_t v : raw) s.w.push_back(v), s.w.push_back(0x1C8u | 0xF0000u);  // one word to register 0x1C8, no extra words
}
inline uint32_t lut_entry(float value, float diff = 0) {
    const uint32_t v = uint32_t(value * 4095.0f + 0.5f), d = uint32_t(std::fabs(diff) * 2047.0f + 0.5f);
    return v | d << 12 | (diff < 0 ? 1u << 23 : 0u);
}

// The vertex outputs: position, o1 -> quaternion x y z w, o2 -> view (x y from the coordinates, z from the implicit 1).
inline void light_outputs(Scene& s) { s.emit(0x50, {0 | 1 << 8 | 2 << 16 | 3 << 24, 4 | 5 << 8 | 6 << 16 | 7 << 24, 18 | 19 << 8 | 0x1F << 16 | 20 << 24, 0x1F1F1F1F}); }

// A rectangle whose every vertex has surface quaternion `q` and view vector (vx, vy, 1).
inline std::vector<Vtx> quad(const Scene& s, const float q[4], float vx, float vy, float z = -0.5f) {
    std::vector<Vtx> v = s.rect(20, 20, 380, 220, z, ctrhle::pica::Rgba{0, 0, 0, 255}, vx, vy, vx, vy);
    for (Vtx& t : v) t.r = q[0], t.g = q[1], t.b = q[2], t.a = q[3];
    return v;
}

// stage 0 outputs a lighting colour: source 1 (diffuse) or 2 (specular), as colour and as alpha
inline void output(Scene& s, uint32_t source) { s.tev(0, source, 0, 0, 0, 0, 0, source, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1); }

}  // namespace lightscene
