// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstring>
#include <vector>

#include "arm11/sha256.hpp"
#include "check.hpp"

using namespace arm11;

static std::string h(const char* s) { return to_hex(sha256(reinterpret_cast<const uint8_t*>(s), std::strlen(s))); }

int main() {
    // FIPS 180-4 examples
    CHECK_EQ(h(""), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK_EQ(h("abc"), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    CHECK_EQ(h("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"), std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    // 55, 56 and 64 byte messages straddle the padding boundary (one or two final blocks)
    std::vector<uint8_t> a(1000000, 'a');
    CHECK_EQ(to_hex(sha256(a.data(), a.size())), std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
    CHECK_EQ(to_hex(sha256(a.data(), 55)), std::string("9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318"));
    CHECK_EQ(to_hex(sha256(a.data(), 56)), std::string("b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a"));
    CHECK_EQ(to_hex(sha256(a.data(), 64)), std::string("ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"));
    return check_result();
}
