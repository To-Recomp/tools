// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdexcept>
#include <string>

namespace arm11 {

// Thrown for malformed or unsupported input (bad container, encrypted NCCH, corrupt compressed code).
struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

}  // namespace arm11
