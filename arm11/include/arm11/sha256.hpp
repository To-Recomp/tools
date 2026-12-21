// SPDX-License-Identifier: GPL-3.0-or-later
// SHA-256 (FIPS 180-4), used to check ExeFS file hashes and to compare executables by hash. Not a key or cipher.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace arm11 {

using Sha256Digest = std::array<uint8_t, 32>;

Sha256Digest sha256(const uint8_t* data, size_t n);
std::string to_hex(const Sha256Digest& d);

}  // namespace arm11
