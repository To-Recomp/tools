// SPDX-License-Identifier: GPL-3.0-or-later
// Backward LZ77 decompression checked against a reference compressor written in the test (lz_ref.hpp), plus corrupt inputs.
#include <random>

#include "arm11/error.hpp"
#include "arm11/lzback.hpp"
#include "check.hpp"
#include "lz_ref.hpp"

using namespace arm11;

static int g_compressed = 0, g_skipped = 0;

static bool round_trip(const std::vector<uint8_t>& raw, const std::vector<uint8_t>& plain = {}, unsigned pad = 0) {
    std::vector<uint8_t> file = lzref::compress(raw, plain, pad);
    if (file.empty()) {  // not representable (did not shrink)
        g_skipped++;
        return true;
    }
    g_compressed++;
    std::vector<uint8_t> expect(plain);
    expect.insert(expect.end(), raw.begin(), raw.end());
    return lz_back_decompress(file.data(), file.size()) == expect;
}

template <class F>
static bool throws(F f) {
    try {
        f();
    } catch (const Error&) {
        return true;
    }
    return false;
}

int main() {
    std::mt19937 rng(7);
    // mostly literals: incompressible noise followed by a compressible tail
    std::vector<uint8_t> noise(3600, 0x11);
    for (size_t i = 0; i < 3000; i++) noise[i] = uint8_t(rng());
    CHECK(round_trip(noise));
    // long runs: matches overlap their own output (distance 3, maximum length 18)
    CHECK(round_trip(std::vector<uint8_t>(5000, 0)));
    CHECK(round_trip(std::vector<uint8_t>{1, 2, 3, 1, 2, 3, 1, 2, 3, 1, 2, 3, 1, 2, 3, 1, 2, 3, 1, 2, 3, 9}));
    // mixed: phrases repeated at distances up to the 12-bit limit
    std::vector<uint8_t> mixed;
    std::vector<uint8_t> phrase(40);
    for (auto& b : phrase) b = uint8_t(rng());
    for (int i = 0; i < 300; i++) {
        if (rng() % 3 == 0) mixed.insert(mixed.end(), phrase.begin(), phrase.begin() + 3 + rng() % 37);
        else mixed.push_back(uint8_t(rng() % 7));
    }
    CHECK(round_trip(mixed));
    // sizes around the flag-group boundary (8 items per flag byte)
    for (size_t n = 1; n < 40; n++) {
        std::vector<uint8_t> v(n);
        for (auto& b : v) b = uint8_t(rng() % 3);
        CHECK(round_trip(v));
    }
    // a stored prefix and extra header padding (hdr_len > 8)
    CHECK(round_trip(mixed, std::vector<uint8_t>{0xAA, 0xBB, 0xCC, 0xDD, 0xEE}));
    CHECK(round_trip(mixed, {}, 3));
    CHECK(round_trip(noise, std::vector<uint8_t>(100, 0x5A), 1));

    CHECK(g_compressed >= 8);  // the cases above must not be skipped wholesale
    CHECK(g_skipped > 0);
    // the compressor really compresses repetitive data (otherwise the match path would be untested)
    CHECK(lzref::compress(std::vector<uint8_t>(5000, 0)).size() < 700);

    // inc_len == 0 means stored
    std::vector<uint8_t> stored = {1, 2, 3, 4, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(lz_back_decompress(stored.data(), stored.size()) == stored);

    // corrupt input
    std::vector<uint8_t> good = lzref::compress(mixed);
    CHECK(throws([&] { lz_back_decompress(good.data(), 7); }));
    std::vector<uint8_t> bad = good;
    bad[bad.size() - 5] = 4;  // hdr_len < 8
    CHECK(throws([&] { lz_back_decompress(bad.data(), bad.size()); }));
    bad = good;
    bad[bad.size() - 6] = 0xFF;  // enc_len larger than the file
    bad[bad.size() - 7] = 0xFF;
    bad[bad.size() - 8] = 0xFF;
    CHECK(throws([&] { lz_back_decompress(bad.data(), bad.size()); }));
    bad = good;
    bad[bad.size() - 4] ^= 0x01;  // inc_len off by one: output size no longer matches the stream
    CHECK(throws([&] { lz_back_decompress(bad.data(), bad.size()); }));
    bad = good;
    bad[bad.size() - 4] = 0;
    bad[bad.size() - 3] = 0;
    bad[bad.size() - 2] = 0;
    bad[bad.size() - 1] = 0x40;  // implausibly large output
    CHECK(throws([&] { lz_back_decompress(bad.data(), bad.size()); }));
    return check_result();
}
