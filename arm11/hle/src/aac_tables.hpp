// SPDX-License-Identifier: GPL-3.0-or-later
// Constant tables of the AAC decoder (see aac_tables.cpp).
#pragma once
#include <cstdint>

namespace ctrhle::aac {

struct CodeBook {
    const uint16_t* codes;  // codeword of entry i
    const uint8_t* bits;    // its length in bits
    uint16_t size;
};
struct SwbTable {
    const uint16_t* offsets;  // band start offsets, `bands` + 1 entries, the last is the frame size
    uint8_t bands;
};

extern const CodeBook kSpectralBooks[11];  // codebooks 1 to 11
extern const uint32_t kScalefactorCode[121];
extern const uint8_t kScalefactorBits[121];
extern const uint32_t kSampleRates[13];
extern const SwbTable kSwbLong[13];
extern const SwbTable kSwbShort[13];
extern const uint8_t kTnsMaxBandsLong[13];
extern const uint8_t kTnsMaxBandsShort[13];

}  // namespace ctrhle::aac
