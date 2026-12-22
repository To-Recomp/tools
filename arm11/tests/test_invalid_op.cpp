// SPDX-License-Identifier: GPL-3.0-or-later
// The debugging hook for invalid VFP operations (3ds-run --trap-invalid): it fires exactly when a NaN is made from numbers.
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

#include "arm11rt/cpu.hpp"
#include "arm11rt/ops.hpp"
#include "check.hpp"

namespace {
struct Call {
    arm11rt::Cpu* cpu;
    double a, b;
};
std::vector<Call> calls;
void record(arm11rt::Cpu& c, double a, double b) { calls.push_back({&c, a, b}); }
}  // namespace

int main() {
    using namespace arm11rt;
    const float inf = std::numeric_limits<float>::infinity(), nan = std::numeric_limits<float>::quiet_NaN();
    System sys;
    auto cpu = sys.new_cpu(7);
    current_cpu = cpu.get();

    // no hook: the result is the default NaN and nothing else happens
    uint32_t bits;
    [[maybe_unused]] float r = fp_div(0.0f, 0.0f);
    std::memcpy(&bits, &r, 4);
    CHECK_EQ(bits, 0x7FC00000u);

    invalid_op_hook = record;
    r = fp_div(0.0f, 0.0f);  // 0 / 0
    CHECK_EQ(calls.size(), size_t(1));
    CHECK(calls[0].cpu == cpu.get() && calls[0].a == 0 && calls[0].b == 0);
    r = fp_mul(0.0f, inf);   // 0 * inf
    r = fp_sub(inf, inf);    // inf - inf
    r = fp_sqrt(-1.0f);      // sqrt of a negative number
    double d = fp_div(0.0, 0.0);
    CHECK_EQ(calls.size(), size_t(5));
    CHECK(std::isnan(r) && std::isnan(d));
    CHECK(std::isinf(calls[1].b) && calls[1].a == 0);

    // an operand that already is a NaN propagates and is not "made from numbers"; ordinary results are silent
    calls.clear();
    r = fp_add(nan, 1.0f);
    r = fp_mul(nan, 0.0f);
    r = fp_div(1.0f, 0.0f);  // inf, a divide-by-zero but not an invalid operation
    r = fp_add(1.0f, 2.0f);
    CHECK(calls.empty());

    // no Cpu on this thread (the hook has nobody to report): not called
    current_cpu = nullptr;
    r = fp_div(0.0f, 0.0f);
    CHECK(calls.empty());
    invalid_op_hook = nullptr;
    return check_result();
}
