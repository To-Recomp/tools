// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200 fragment lighting (3dbrew "GPU/Internal Registers" 0x140-0x1FF, the register layout and the model of the Citra family): the state the
// registers describe, decoded once per draw, and the per-fragment evaluation the software model runs. The OpenGL backend generates the same
// arithmetic as GLSL (pica_glsl.cpp) from the same decoded state.
#pragma once
#include <cstdint>
#include <memory>

namespace ctrhle::pica {

// register numbers
enum : uint32_t {
    R_LIGHT0 = 0x140,  // eight lights of 0x10 registers
    R_LIGHT_AMBIENT = 0x1C0, R_LIGHT_NUM = 0x1C2, R_LIGHT_CFG0 = 0x1C3, R_LIGHT_CFG1 = 0x1C4, R_LIGHT_LUT_INDEX = 0x1C5, R_LIGHT_DISABLE = 0x1C6,
    R_LIGHT_LUT_DATA = 0x1C8, R_LIGHT_ABS = 0x1D0, R_LIGHT_INPUT = 0x1D1, R_LIGHT_SCALE = 0x1D2, R_LIGHT_SLOTS = 0x1D9,
};

constexpr uint32_t kLightLutTables = 24, kLightLutEntries = 256;
// the table numbers of the lookup table writes (register 0x1C5 bits 8-12): 0 distribution 0, 1 distribution 1, 3 fresnel, 4-6 reflect blue, green, red,
// 8-15 spotlight attenuation of light 0-7, 16-23 distance attenuation of light 0-7
enum : uint32_t { LUT_D0 = 0, LUT_D1 = 1, LUT_FR = 3, LUT_RB = 4, LUT_RG = 5, LUT_RR = 6, LUT_SP = 8, LUT_DA = 16 };

// A PICA minifloat: 1 sign bit, `exp_bits` of exponent (bias 2^(exp_bits-1) - 1), `mant_bits` of mantissa; zero and subnormals are 0.
float pica_float(uint32_t raw, int exp_bits, int mant_bits);

// The lookup tables as the evaluation reads them: a value and the difference to the next entry (the tables interpolate linearly).
struct LightingLuts {
    float value[kLightLutTables][kLightLutEntries];
    float diff[kLightLutTables][kLightLutEntries];
    // `raw`: kLightLutTables * kLightLutEntries words as written: bits 0-11 value (0.12 fixed point, 4095 = 1.0), bits 12-22 magnitude of the difference
    // (0.11, 2047 = 1.0), bit 23 its sign
    static std::shared_ptr<const LightingLuts> make(const uint32_t* raw);
};

struct LightingState {
    struct Light {
        float specular0[3], specular1[3], diffuse[3], ambient[3];
        float position[3], spot[3];
        float dist_scale = 0, dist_bias = 0;
        bool directional = false, two_sided = false, geometric0 = false, geometric1 = false;
    };
    bool enabled = false;
    uint32_t count = 0;   // enabled lights (register 0x1C2 + 1)
    uint32_t slot[8] = {};  // the light of each enabled slot
    Light light[8];
    float global_ambient[3] = {};
    uint32_t config = 0;  // 0-6, 8: which lookup tables exist (LightingConfig)
    bool shadow_enable = false, primary_alpha = false, secondary_alpha = false, shadow_primary = false, shadow_secondary = false, shadow_invert = false;
    bool shadow_alpha = false, clamp_highlights = false, disable_bump_renorm = false;
    uint32_t shadow_selector = 0, bump_selector = 0, bump_mode = 0;  // bump mode: 0 none, 1 normal map, 2 tangent map
    uint32_t disable_shadow = 0, disable_spot = 0, disable_dist = 0;  // bit per light
    bool disable_d0 = false, disable_d1 = false, disable_fr = false, disable_rr = false, disable_rg = false, disable_rb = false;
    // per table user: d0 d1 sp fr rb rg rr (index 0-6)
    uint32_t input[7] = {};  // 0 N.H, 1 V.H, 2 N.V, 3 L.N, 4 spotlight, 5 tangent
    float scale[7] = {};
    bool use_abs[7] = {};  // the input is clamped to 0..1 (or its absolute value with two-sided diffuse); else it is -1..1
    std::shared_ptr<const LightingLuts> luts;

    // The registers of a draw (`R` = the register file). Lighting is on when register 0x8F bit 0 is set and 0x1C6 bit 0 is not.
    static LightingState decode(const uint32_t* R, std::shared_ptr<const LightingLuts> luts);
    static bool is_enabled(const uint32_t* R) { return (R[0x8F] & 1) && !(R[R_LIGHT_DISABLE] & 1); }
    // Whether table `which` (LUT_D0, ...) exists in this configuration.
    bool supported(uint32_t which) const;

    // `quat`: the interpolated, normalised quaternion x y z w; `view`: the interpolated view vector; `tex`: the four texture colours (RGBA bytes, unit 3
    // is the procedural texture) read by the shadow and bump selectors. Results: diffuse and specular, RGBA in 0..1 before the 8-bit conversion.
    void evaluate(const float quat[4], const float view[3], const uint8_t tex[4][4], float diffuse[4], float specular[4]) const;
};

}  // namespace ctrhle::pica
