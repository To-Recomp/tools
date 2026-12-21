// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200 texture formats (internal to the GPU model).
#pragma once
#include <cstdint>

#include "ctrhle/pica.hpp"

namespace ctrhle::pica {

// bytes of a 2D texture of the format (0 RGBA8, 1 RGB8, 2 RGB5A1, 3 RGB565, 4 RGBA4, 5 IA8, 6 RG8, 7 I8, 8 A8, 9 IA4, 10 I4, 11 A4, 12 ETC1, 13 ETC1A4)
uint32_t texture_bytes(uint32_t fmt, uint32_t w, uint32_t h);
// texel (x, y) of a texture in 8x8 tiles; y counts from the top row of the stored data
Rgba decode_texel(uint32_t fmt, const uint8_t* data, uint32_t size, uint32_t w, uint32_t x, uint32_t y);
// texture coordinate wrap modes of the unit's config word
int32_t wrap_coord(uint32_t mode, int32_t c, int32_t size);

}  // namespace ctrhle::pica
