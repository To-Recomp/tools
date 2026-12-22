// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200 vertex input: the attribute loaders (3dbrew "GPU/Internal Registers" 0x200-0x226) read and decoded to the vertex shader's input registers.
// Shared by every backend, so that all of them see the same inputs.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "ctrhle/pica.hpp"

namespace ctrhle::pica {

struct VertexInputs {
    uint32_t nattr = 0;     // attributes the shader reads (at most 12)
    uint8_t reg[12] = {};   // input register of attribute a (the shader's attribute map)
    std::vector<Vec4> v;    // [k * nattr + a]: attribute a of the k-th vertex asked for, rounded to a 24-bit float
};

// Reads and decodes the vertices `first` (distinct indices into the attribute arrays). False when an array lies outside physical memory (`err` says which).
bool load_vertex_inputs(const uint32_t* regs, PhysicalMemory& mem, const Vec4* default_attr, const std::vector<uint32_t>& first, VertexInputs& out, std::string& err);

}  // namespace ctrhle::pica
