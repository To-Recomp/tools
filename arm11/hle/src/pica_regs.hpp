// SPDX-License-Identifier: GPL-3.0-or-later
// Register indices of the PICA200 (3dbrew "GPU/Internal Registers") the GPU model and its backends read, and a bit-field helper.
#pragma once
#include <cstdint>

namespace ctrhle::pica {

enum : uint32_t {
    R_CULL = 0x40, R_VP_X = 0x41, R_VP_Y = 0x43, R_VP_DEPTH_RANGE = 0x4D, R_VP_DEPTH_NEAR = 0x4E, R_VS_OUT_TOTAL = 0x4F, R_VS_OUT_ATTR = 0x50,
    R_SCISSOR = 0x65, R_VP_CORNER = 0x68, R_DEPTHMAP = 0x6D,
    R_TEX_MAIN = 0x80, R_TEX0 = 0x81, R_TEX0_FMT = 0x8E, R_LIGHTING_ENABLE = 0x8F, R_TEX1 = 0x91, R_TEX1_FMT = 0x96, R_TEX2 = 0x99, R_TEX2_FMT = 0x9E,
    R_TEV0 = 0xC0, R_TEV1 = 0xC8, R_TEV2 = 0xD0, R_TEV3 = 0xD8, R_FOG_MODE = 0xE0, R_FOG_COLOR = 0xE1, R_FOG_SLOPE = 0xE2, R_FOG_OFFSET = 0xE3,
    R_FOG_LUT_INDEX = 0xE6, R_FOG_LUT_DATA = 0xE8, R_TEV4 = 0xF0, R_TEV5 = 0xF8, R_TEV_BUF_COLOR = 0xFD,
    R_OM = 0x100, R_FB_ALLOW_COLOR = 0x113, R_FB_ALLOW_DEPTH = 0x115, R_FB_DEPTH_FMT = 0x116, R_FB_COLOR_FMT = 0x117, R_FB_DEPTH_ADDR = 0x11C,
    R_FB_COLOR_ADDR = 0x11D, R_FB_DIM = 0x11E,
    R_ATTR_BASE = 0x200, R_ATTR_CFG_LO = 0x201, R_ATTR_CFG_HI = 0x202, R_ATTR_LOADERS = 0x203, R_INDEX_ARRAY = 0x227, R_NUM_VERTICES = 0x228, R_USE_GS = 0x229,
    R_VERTEX_OFFSET = 0x22A, R_TRIGGER_DRAW = 0x22E, R_TRIGGER_DRAW_INDEXED = 0x22F, R_DEFAULT_ATTR_INDEX = 0x232, R_DEFAULT_ATTR_DATA = 0x233,
    R_CMDBUF_SIZE = 0x238, R_CMDBUF_ADDR = 0x23A, R_CMDBUF_TRIGGER = 0x23C, R_TOPOLOGY = 0x25E,
    R_VSH_COM_MODE = 0x244, R_VS_OUT_TOTAL_A = 0x24A, R_GSH_MISC0 = 0x252, R_GSH_MISC1 = 0x254,
    // the vertex shader unit (0x2B0) and the geometry shader unit (0x280) share one layout, `S_*` are offsets from the unit's base
    R_VS_BASE = 0x2B0, R_GS_BASE = 0x280,
    S_BOOL = 0x0, S_INT = 0x1, S_INPUT_CFG = 0x9, S_MAIN = 0xA, S_ATTR_MAP_LO = 0xB, S_ATTR_MAP_HI = 0xC, S_OUTPUT_MASK = 0xD, S_UNIFORM_INDEX = 0x10,
    S_UNIFORM_DATA = 0x11, S_PROGRAM_OFFSET = 0x1B, S_PROGRAM_DATA = 0x1C, S_SWIZZLE_OFFSET = 0x25, S_SWIZZLE_DATA = 0x26, S_END = 0x30,
    R_VS_INPUT_CFG = R_VS_BASE + S_INPUT_CFG, R_VS_ATTR_MAP_LO = R_VS_BASE + S_ATTR_MAP_LO, R_VS_ATTR_MAP_HI = R_VS_BASE + S_ATTR_MAP_HI,
    R_VS_OUTPUT_MASK = R_VS_BASE + S_OUTPUT_MASK, R_GS_INPUT_CFG = R_GS_BASE + S_INPUT_CFG, R_GS_ATTR_MAP_LO = R_GS_BASE + S_ATTR_MAP_LO,
    R_GS_ATTR_MAP_HI = R_GS_BASE + S_ATTR_MAP_HI, R_GS_OUTPUT_MASK = R_GS_BASE + S_OUTPUT_MASK,
};


inline uint32_t bits(uint32_t v, int lo, int n) { return v >> lo & ((1u << n) - 1); }

}  // namespace ctrhle::pica
