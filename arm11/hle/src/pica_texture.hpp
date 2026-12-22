// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200 texture formats (internal to the GPU model).
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "ctrhle/pica.hpp"

namespace ctrhle::pica {

// bytes of a 2D texture of the format (0 RGBA8, 1 RGB8, 2 RGB5A1, 3 RGB565, 4 RGBA4, 5 IA8, 6 RG8, 7 I8, 8 A8, 9 IA4, 10 I4, 11 A4, 12 ETC1, 13 ETC1A4)
uint32_t texture_bytes(uint32_t fmt, uint32_t w, uint32_t h);
// texel (x, y) of a texture in 8x8 tiles; y counts from the top row of the stored data
Rgba decode_texel(uint32_t fmt, const uint8_t* data, uint32_t size, uint32_t w, uint32_t x, uint32_t y);
// texture coordinate wrap modes of the unit's config word
int32_t wrap_coord(uint32_t mode, int32_t c, int32_t size);

// A texture chain decoded to RGBA8 on demand, one 8x8 tile at a time, shared by every fragment (and thread) that samples it. A texel is decoded
// from the tiled data once instead of for every sample that touches it. `data` must outlive the object.
class DecodedTexture {
public:
    DecodedTexture(uint32_t fmt, uint32_t w, uint32_t h, uint32_t levels, const uint8_t* data, uint32_t size);
    uint32_t level_offset(uint32_t level) const { return levels_[level].offset; }
    // texel (x, y) of `level`, y counting from the top row of the stored data (the arguments of decode_texel); both inside the level
    Rgba texel(uint32_t level, uint32_t x, uint32_t y);

private:
    struct Level {
        uint32_t w = 0, h = 0, offset = 0, tiles_x = 0;
        std::vector<Rgba> px;
        std::unique_ptr<std::atomic<uint8_t>[]> done;  // per tile
    };
    void decode_tile(Level& l, uint32_t level, uint32_t tile);
    uint32_t fmt_;
    const uint8_t* data_;
    uint32_t size_;
    std::vector<Level> levels_;
    std::mutex mu_;
};

// One texture unit's sampling state. `data` holds the base level followed by the mip levels (`max_level` + 1 levels in all, each level
// half the size of the previous one, tiled like the base level).
struct TextureSampler {
    uint32_t fmt = 0, w = 0, h = 0;
    uint32_t wrap_s = 0, wrap_t = 0;
    Rgba border{};
    bool mag_linear = false, min_linear = false, mip_linear = false;
    uint32_t min_level = 0, max_level = 0;
    float lod_bias = 0.0f;
    const uint8_t* data = nullptr;
    uint32_t size = 0;
    DecodedTexture* cache = nullptr;  // optional: decoded texels of `data` (the sampler then never decodes itself)
};
// Bytes of the base level and `levels` - 1 mip levels below it.
uint32_t texture_chain_bytes(uint32_t fmt, uint32_t w, uint32_t h, uint32_t levels);
// The filtered texel at (u, v) in normalised coordinates (v up, 0 at the bottom row). `grad` is the screen-space derivative of the coordinates
// {du/dx, dv/dx, du/dy, dv/dy}, or null when the level of detail is not needed (the filter then is the magnification one on the base level).
// Level of detail = log2 of the larger texel-space gradient length + bias; at 0 or below the magnification filter applies, above it the
// minification one, and the mip level follows the level of detail between `min_level` and `max_level` (nearest or linearly blended).
Rgba sample_texture(const TextureSampler& s, float u, float v, const float* grad);

}  // namespace ctrhle::pica
