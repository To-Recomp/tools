// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200 shader processor, in software: the instruction set of 3dbrew "GPU/Shader Instruction Set" (a vertex program is at most 512
// instructions with up to 128 operand descriptors, 16 input, 16 temporary and 16 output vec4 registers, 96 float constants, 4 integer and 16
// boolean constants, two address registers and a loop counter). Project-agnostic: it knows the instruction encoding, not where a program comes from.
//
// Geometry shaders: EMIT and SETEMIT (3dbrew "GPU/Shader Instruction Set" format 4) write into a `GeometryEmitter` the unit points at; without
// one (a vertex shader) they are no-ops.
//
// Values are host `float`s rounded to the 24-bit register format (`round_f24`) whenever an instruction writes a register; the intermediate
// results inside one instruction (the partial sums of a dot product) are not. Not emulated: the 4/8/4-deep call/if/loop stacks' overflow
// behaviour (control flow is structured recursion with a step limit).
#pragma once
#include <array>
#include <cstdint>
#include <string>

namespace ctrhle::pica {

struct Vec4 {
    float f[4] = {0, 0, 0, 0};
    float& operator[](int i) { return f[i]; }
    const float& operator[](int i) const { return f[i]; }
};

constexpr int kMaxProgram = 512, kMaxSwizzle = 128, kNumFloatUniforms = 96;

// Float formats of the GPU registers: 24-bit (1 sign, 7 exponent bias 63, 16 mantissa) and 16-bit (1, 5 bias 15, 10).
float f24_to_f32(uint32_t raw24);
float f16_to_f32(uint32_t raw16);
// A float rounded to what a shader register can hold: 16 mantissa bits (round to nearest, ties to even), exponent range 2^-62 .. 2^63 (smaller
// magnitudes flush to zero, larger ones become infinity). Infinities and NaNs pass through. The rounding mode is [INFERENCE]: no public source documents it.
float round_f24(float x);

struct ShaderSetup {
    std::array<uint32_t, kMaxProgram> program{};
    std::array<uint32_t, kMaxSwizzle> swizzle{};  // operand descriptors
    std::array<Vec4, kNumFloatUniforms> f{};
    std::array<std::array<uint8_t, 4>, 4> i{};    // integer constants (x, y, z; w unused)
    uint16_t b = 0;                               // boolean constants, bit n = bN
    uint32_t main_offset = 0;
};

// Receives what a geometry shader emits: one call per EMIT with the three-vertex buffer of the primitive being built.
class PrimitiveSink {
public:
    virtual ~PrimitiveSink() = default;
    // `attrs` are the `count` enabled output registers of one vertex, compacted in register order.
    virtual void emit_vertex(const Vec4* attrs, uint32_t count) = 0;
    // The next primitive is assembled with the opposite winding (FLAG_WINDING).
    virtual void flip_winding() = 0;
};

struct GeometryEmitter {
    PrimitiveSink* sink = nullptr;
    uint32_t output_mask = 0;  // enabled output registers (GSH_OUTMAP_MASK)
    Vec4 buffer[3][16];        // the primitive's vertices; kept between primitives
    bool winding = false, prim_emit = false;
    uint32_t vertex_id = 0;
};

struct ShaderUnit {
    Vec4 v[16];  // inputs
    Vec4 o[16];  // outputs
    // Hardware quirk (verified on real hardware per Azahar): the unit has two output banks swapped at every EMIT, so output registers a
    // program does not write between two emits read back the value they had two emits ago. `o_other` is the bank not in use.
    Vec4 o_other[16];
    GeometryEmitter* emitter = nullptr;  // set for the geometry shader unit
    Vec4 r[16];  // temporaries
    int32_t a[2] = {0, 0};
    int32_t al = 0;
    bool cmp[2] = {false, false};
    uint64_t steps = 0;       // instructions executed by the last run
    bool faulted = false;     // the step limit was hit (an endless loop): outputs are whatever was written so far
};

// Runs the program from `setup.main_offset` until END (or the end of the program). Registers not written keep their value in `u`.
void run_shader(const ShaderSetup& setup, ShaderUnit& u);

// Text form of one instruction word (for logs and tests), e.g. "mov o0.xyzw, v0.xyzw".
std::string disassemble(uint32_t word, const ShaderSetup& setup);

// Assembler helpers used by tests: pack the instruction formats of the document above.
namespace enc {
constexpr uint32_t fmt1(uint32_t op, uint32_t dst, uint32_t src1, uint32_t src2, uint32_t desc, uint32_t idx1 = 0) {
    return op << 26 | dst << 21 | idx1 << 19 | src1 << 12 | src2 << 7 | desc;
}
constexpr uint32_t fmt2(uint32_t op, uint32_t dst, uint32_t num, uint32_t condop = 0, uint32_t refx = 0, uint32_t refy = 0) {
    return op << 26 | refx << 25 | refy << 24 | condop << 22 | dst << 10 | num;
}
constexpr uint32_t fmt3(uint32_t op, uint32_t dst, uint32_t num, uint32_t id) { return op << 26 | id << 22 | dst << 10 | num; }
constexpr uint32_t desc(uint32_t mask, uint32_t sel1, bool neg1 = false, uint32_t sel2 = 0x1B, bool neg2 = false, uint32_t sel3 = 0x1B, bool neg3 = false) {
    return mask | uint32_t(neg1) << 4 | sel1 << 5 | uint32_t(neg2) << 13 | sel2 << 14 | uint32_t(neg3) << 22 | sel3 << 23;
}
}  // namespace enc

enum Op : uint32_t {
    OP_ADD = 0x00, OP_DP3 = 0x01, OP_DP4 = 0x02, OP_DPH = 0x03, OP_DST = 0x04, OP_EX2 = 0x05, OP_LG2 = 0x06, OP_LITP = 0x07, OP_MUL = 0x08, OP_SGE = 0x09,
    OP_SLT = 0x0A, OP_FLR = 0x0B, OP_MAX = 0x0C, OP_MIN = 0x0D, OP_RCP = 0x0E, OP_RSQ = 0x0F, OP_MOVA = 0x12, OP_MOV = 0x13, OP_DPHI = 0x18, OP_DSTI = 0x19,
    OP_SGEI = 0x1A, OP_SLTI = 0x1B, OP_BREAK = 0x20, OP_NOP = 0x21, OP_END = 0x22, OP_BREAKC = 0x23, OP_CALL = 0x24, OP_CALLC = 0x25, OP_CALLU = 0x26,
    OP_IFU = 0x27, OP_IFC = 0x28, OP_LOOP = 0x29, OP_EMIT = 0x2A, OP_SETEMIT = 0x2B, OP_JMPC = 0x2C, OP_JMPU = 0x2D, OP_CMP = 0x2E, OP_MADI = 0x30, OP_MAD = 0x38
};

}  // namespace ctrhle::pica
