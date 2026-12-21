// SPDX-License-Identifier: GPL-3.0-or-later
#include "arm11/lzback.hpp"

#include <algorithm>
#include <cstring>

#include "arm11/error.hpp"

namespace arm11 {

std::vector<uint8_t> lz_back_decompress(const uint8_t* data, size_t n) {
    if (n < 8) throw Error("compressed code is shorter than its 8-byte footer");
    auto le32 = [&](size_t o) { return data[o] | data[o + 1] << 8 | data[o + 2] << 16 | uint32_t(data[o + 3]) << 24; };
    const uint32_t inc_len = le32(n - 4);
    if (inc_len == 0) return std::vector<uint8_t>(data, data + n);  // stored

    const uint32_t word = le32(n - 8);
    const size_t hdr_len = word >> 24, enc_len = word & 0xFFFFFF;
    if (hdr_len < 8 || hdr_len > enc_len || enc_len > n) throw Error("corrupt footer of the compressed code");
    const size_t out_size = n + inc_len;
    if (out_size > (size_t(1) << 28)) throw Error("implausible decompressed size of the code");

    const size_t stop = n - enc_len;  // bytes before this are stored as they are
    std::vector<uint8_t> out(out_size);
    std::copy(data, data + stop, out.begin());

    size_t in = n - hdr_len, o = out_size;
    while (in > stop) {
        uint8_t flags = data[--in];
        for (int bit = 0; bit < 8 && in > stop; bit++, flags <<= 1) {
            if (!(flags & 0x80)) {
                if (o <= stop) throw Error("compressed code overruns its output");
                out[--o] = data[--in];
                continue;
            }
            if (in < stop + 2) throw Error("compressed code ends inside a match");
            const unsigned hi = data[--in], lo = data[--in];
            const size_t len = (hi >> 4) + 3, dist = (((hi & 15u) << 8) | lo) + 3;
            if (o < stop + len) throw Error("compressed code overruns its output");
            if (o + dist > out_size) throw Error("compressed code refers before the start of its output");
            for (size_t i = 0; i < len; i++, o--) out[o - 1] = out[o - 1 + dist];
        }
    }
    if (o != stop) throw Error("compressed code does not fill its output");
    return out;
}

}  // namespace arm11
