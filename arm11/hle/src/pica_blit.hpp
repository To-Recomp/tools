// SPDX-License-Identifier: GPL-3.0-or-later
// The GX memory fill, texture copy and display transfer as plain memory operations (what every backend does when no host surface is involved).
// Each returns the range of physical memory it wrote ({0, 0}: nothing), for the caller to tell its caches.
#pragma once
#include <cstdint>
#include <functional>
#include <string>

#include "ctrhle/pica.hpp"

namespace ctrhle::pica {

struct Written {
    uint32_t addr = 0, bytes = 0;
};
using LogFn = std::function<void(const std::string&)>;

Written blit_memory_fill(PhysicalMemory& mem, const LogFn& log, const MemoryFill& f);
Written blit_texture_copy(PhysicalMemory& mem, const LogFn& log, const TextureCopy& t);
Written blit_display_transfer(PhysicalMemory& mem, const LogFn& log, const DisplayTransfer& d);
// The memory a display transfer writes ({0, 0}: the parameters are refused).
Written display_transfer_extent(const DisplayTransfer& d);

}  // namespace ctrhle::pica
