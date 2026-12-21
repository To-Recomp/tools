// SPDX-License-Identifier: GPL-3.0-or-later
// The backward ("reverse") LZ77 compression of the ExeFS `.code` file (3dbrew: ExeFS, "reverse-LZSS compressed via an exheader flag").
//
// Layout of the compressed file, read from its end:
//   [ plain prefix | compressed stream ... | header padding | 8-byte footer ]
//   footer: u32 word = (hdr_len << 24) | enc_len, u32 inc_len
//   enc_len  bytes at the end (footer included) form the compressed part; the bytes before it are copied unchanged
//   hdr_len  size of the footer plus padding inside enc_len
//   inc_len  decompressed size minus compressed size
// The stream is consumed from its end towards its start and the output is produced from its end towards its start.
// Each group is a flag byte (bit 7 first); a clear bit is one literal byte; a set bit is two bytes b1 b0 read in that order,
// length = (b1 >> 4) + 3, distance = (((b1 & 15) << 8) | b0) + 3, copied byte by byte from the already produced output.
#pragma once
#include <cstdint>
#include <vector>

namespace arm11 {

// Throws Error on a corrupt stream. A footer with inc_len == 0 means the data is stored uncompressed.
std::vector<uint8_t> lz_back_decompress(const uint8_t* data, size_t n);

}  // namespace arm11
