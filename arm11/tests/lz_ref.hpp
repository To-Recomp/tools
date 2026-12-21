// SPDX-License-Identifier: GPL-3.0-or-later
// Reference compressor for the backward LZ77 format of ExeFS `.code`, written from the format description only (see lzback.hpp).
// Greedy, quadratic: for test inputs. Returns an empty vector when the result would not be smaller than the input. It works from the end of the data towards the start, exactly as the decoder reconstructs it.
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

namespace lzref {

// `plain` bytes are stored in front unchanged; `raw` is compressed. `pad` extra header bytes sit before the 8-byte footer.
inline std::vector<uint8_t> compress(const std::vector<uint8_t>& raw, const std::vector<uint8_t>& plain = {}, unsigned pad = 0) {
    const size_t n = raw.size();
    // stream in decoder read order: flag byte first, then its (up to eight) items; the decoder walks the file from the end
    std::vector<uint8_t> read_order;
    size_t pos = n;
    while (pos > 0) {
        size_t flag_at = read_order.size();
        read_order.push_back(0);
        for (int bit = 0; bit < 8 && pos > 0; bit++) {
            size_t best_len = 0, best_dist = 0;
            for (size_t dist = 3; dist <= 0x1002 && pos - 1 + dist < n; dist++) {
                size_t len = 0;
                while (len < 18 && len < pos && raw[pos - 1 - len + dist] == raw[pos - 1 - len]) len++;
                if (len > best_len) best_len = len, best_dist = dist;
            }
            if (best_len >= 3) {
                size_t disp = best_dist - 3;
                read_order[flag_at] |= uint8_t(0x80 >> bit);
                read_order.push_back(uint8_t(((best_len - 3) << 4) | (disp >> 8)));  // read first: the byte at the higher address
                read_order.push_back(uint8_t(disp & 0xFF));
                pos -= best_len;
            } else {
                read_order.push_back(raw[pos - 1]);
                pos--;
            }
        }
    }
    // the format stores "decompressed minus compressed" unsigned: data that does not shrink cannot be represented
    if (plain.size() + read_order.size() + 8 + pad >= plain.size() + n) return {};
    std::vector<uint8_t> file(plain);
    file.insert(file.end(), read_order.rbegin(), read_order.rend());
    const uint32_t hdr_len = 8 + pad;
    file.insert(file.end(), pad, 0);
    const uint32_t enc_len = uint32_t(read_order.size()) + hdr_len;
    const uint32_t word = hdr_len << 24 | enc_len;
    for (int i = 0; i < 4; i++) file.push_back(uint8_t(word >> (8 * i)));
    const uint32_t inc_len = uint32_t(plain.size() + n) - uint32_t(file.size() + 4);
    for (int i = 0; i < 4; i++) file.push_back(uint8_t(inc_len >> (8 * i)));
    return file;
}

}  // namespace lzref
