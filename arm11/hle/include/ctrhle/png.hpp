// SPDX-License-Identifier: GPL-3.0-or-later
// A minimal PNG writer (8-bit RGBA, stored deflate blocks: no compression, no dependency) for screenshots.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace ctrhle {

std::vector<uint8_t> encode_png(uint32_t width, uint32_t height, const uint8_t* rgba);
bool write_png(const std::string& path, uint32_t width, uint32_t height, const uint8_t* rgba);

}  // namespace ctrhle
