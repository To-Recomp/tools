// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200 to GLSL 3.30: a vertex shader program translated to a GLSL vertex shader, and the fragment pipeline (texture combiners, alpha test, fog, depth
// from the w-buffer, scissor exclusion) generated as a GLSL fragment shader. Pure functions of their inputs: no GL, no guest memory, so the text is tested
// without a GPU (the numeric comparison against the interpreter runs where a GL context exists, see test_pica_gl).
//
// The contract with the code that runs the shaders (pica_gl.cpp) is the set of names below.
//
// Vertex shader   in:  v0..v15 (vec4, only those the program reads)
//                 uniforms: u_c[96] (vec4 float constants), u_i[4] (ivec4 integer constants x y z), u_b (int, bit n = bool constant bn),
//                           u_vp (vec4: x scale, x offset, y scale, y offset applied to the clip position: the viewport transform),
//                           u_z (vec2: depth scale and offset applied to clip z and w: the depth range)
//                 out: f_color (vec4, clamped), f_tc0, f_tc1, f_tc2 (vec2), f_quat (vec4), f_view (vec3), f_zn (float, z / w, noperspective); gl_Position,
//                 gl_ClipDistance[0] (near plane)
//                 With `raw_outputs` the semantic varyings are replaced by `o0..oN` (one vec4 per enabled output register, in register order): the
//                 interpreter's outputs, for tests (transform feedback).
// Fragment shader in:  f_color, f_tc0..2, f_zn; uniforms: u_tex0..u_tex2 (sampler2D), u_tevc[6] (ivec4 constant colours), u_tevbuf (ivec4 initial buffer
//                 colour), u_aref (int alpha reference), u_fogc (ivec3 fog colour), u_fogls (vec2 slope, offset), u_fogtab[128] (vec2 value, difference),
//                 u_zs (vec2 depth scale and offset of the w-buffer), u_sc (ivec4 scissor rectangle x1 y1 x2+1 y2+1 to exclude)
//                 With fragment lighting also f_quat (vec4), f_view (vec3), u_lut (sampler2D, RG32F, 256 x 24: value and difference of every lookup table
//                 entry), u_lc[32] (vec4: per light specular 0, specular 1, diffuse, ambient), u_lp[8] and u_ls[8] (vec4: position, spot direction),
//                 u_ld[8] (vec2: distance attenuation scale, bias), u_lamb (vec4 global ambient)
//                 out: fragColor (vec4), gl_FragDepth only with `wbuffer`.
// The combiner arithmetic is integer (ivec4, 0..255) like the software model's; the texture filter, the interpolation, blending and the depth test are the
// GPU's.
//
// Not reproduced in the vertex shader: the rounding of every result to a 24-bit float (the GPU computes in 32 bits), the flush of tiny results to zero,
// the step limit of an endless loop. `0 * infinity = 0` is.
#pragma once
#include <cstdint>
#include <string>

#include "ctrhle/pica_shader.hpp"

namespace ctrhle::pica::glsl {

struct VertexShaderSpec {
    const ShaderSetup* setup = nullptr;  // program, operand descriptors, entry point
    uint32_t output_mask = 0;            // enabled output registers (bit n = o<n>), as GPUREG_VSH_OUTMAP_MASK
    uint32_t out_total = 0;              // GPUREG_VS_OUT_REG_NUM (outputs used by the output map)
    uint32_t out_map[7] = {};            // GPUREG_VS_OUT_ATTR0..6: per compacted output, 4 semantic numbers (5 bits each, bytes)
    bool raw_outputs = false;
};

struct VertexShader {
    bool ok = false;
    std::string error;       // why not (an unstructured jump, a recursive call, a program that cannot be followed)
    std::string source;
    uint32_t inputs = 0;     // bit n: the program reads v<n>
    uint32_t outputs = 0;    // raw_outputs: the output registers declared (bit n = o<n>)
};
VertexShader translate_vertex_shader(const VertexShaderSpec& spec);

struct FragmentKey {
    // texture unit n: 0 reads nothing (opaque black when a stage asks for it), 1 samples u_texN with the coordinates of set `coord`
    uint8_t unit_samples[3] = {};
    uint8_t unit_coord[3] = {};
    uint8_t units_needed = 0;  // units a combiner stage reads (and that are enabled): bit n
    struct Stage {
        uint8_t csrc[3] = {}, cmod[3] = {}, asrc[3] = {}, amod[3] = {};
        uint8_t cop = 0, aop = 0, cscale = 1, ascale = 1;
        uint8_t pass = 0;
    } stage[6];
    uint8_t tev_count = 0;       // stages up to the last one that changes the result
    uint16_t tev_update = 0;     // GPUREG_TEXENV_UPDATE_BUFFER bits 8-15
    uint8_t alpha_test = 0, alpha_func = 0;
    uint8_t fog_mode = 0;        // 0 off, 1 linear, 2 table
    uint8_t fog_flip = 0;
    uint8_t wbuffer = 0;         // depth = (z / w interpolated linearly) * w: written by the shader
    uint8_t scissor_exclude = 0;
    // fragment lighting (pica_lighting.hpp), only when a combiner stage reads source 1 or 2 and lighting is on: the registers that decide the shader's
    // structure (the colours, positions and attenuation constants are uniforms)
    uint8_t lighting = 0;
    uint8_t light_count = 0;
    uint32_t light_slots = 0;      // GPUREG 0x1D9: the light of each enabled slot
    uint32_t light_cfg[5] = {};    // 0x1C3, 0x1C4, 0x1D0, 0x1D1, 0x1D2
    uint32_t light_flags[8] = {};  // each light's configuration register (directional, two-sided, geometric factors)
    // The key as bytes (equal keys, equal strings): what the shader cache is indexed by.
    std::string serialize() const;
};
std::string generate_fragment_shader(const FragmentKey& key);
// The key a draw's registers (the register file as `Gpu::regs`) ask for; `unit_samples[n]` says that texture unit n is enabled and has a texture to read.
FragmentKey decode_fragment_key(const uint32_t* regs, const uint8_t unit_samples[3]);

}  // namespace ctrhle::pica::glsl
