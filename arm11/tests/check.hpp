// SPDX-License-Identifier: GPL-3.0-or-later
// Minimal test harness: CHECK records a failure and continues, main returns non-zero when any failed.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <string>

inline int& check_failures() {
    static int n = 0;
    return n;
}

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            check_failures()++;                                                    \
        }                                                                          \
    } while (0)

#define CHECK_EQ(a, b)                                                                                    \
    do {                                                                                                  \
        auto va_ = (a);                                                                                   \
        auto vb_ = (b);                                                                                   \
        if (!(va_ == vb_)) {                                                                              \
            std::fprintf(stderr, "%s:%d: CHECK_EQ failed: %s == %s\n", __FILE__, __LINE__, #a, #b);       \
            check_failures()++;                                                                           \
        }                                                                                                 \
    } while (0)

#define CHECK_STR(insn, expect)                                                                                         \
    do {                                                                                                                \
        std::string got_ = arm11::format(insn);                                                                         \
        if (got_ != (expect)) {                                                                                         \
            std::fprintf(stderr, "%s:%d: disassembly '%s', expected '%s'\n", __FILE__, __LINE__, got_.c_str(), (expect)); \
            check_failures()++;                                                                                         \
        }                                                                                                               \
    } while (0)

inline int check_result() {
    if (check_failures()) {
        std::fprintf(stderr, "%d check(s) failed\n", check_failures());
        return 1;
    }
    return 0;
}
