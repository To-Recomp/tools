// SPDX-License-Identifier: GPL-3.0-or-later
// NCSD / NCCH / ExHeader / ExeFS parsing and `.code` loading on synthetic images.
#include <string>

#include "arm11/container.hpp"
#include "check.hpp"
#include "synth.hpp"

using namespace arm11;

namespace {

std::vector<uint8_t> pattern(size_t n, uint8_t seed) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; i++) v[i] = uint8_t(seed + i * 7 + (i >> 6));
    return v;
}

synth::Spec spec() {
    synth::Spec s;
    s.text = pattern(0x2345, 1);   // 3 pages, last one partial
    s.ro = pattern(0x1000, 2);     // exactly one page
    s.data = pattern(0x1800, 3);   // 2 pages
    // make it compressible: long repeats
    for (size_t i = 0x400; i < 0x1400; i++) s.text[i] = 0;
    return s;
}

std::string error_of(const std::vector<uint8_t>& image, int partition = -1) {
    try {
        MemorySource src(image);
        load_executable(src, partition);
    } catch (const Error& e) {
        return e.what();
    }
    return "";
}

}  // namespace

int main() {
    const synth::Spec s = spec();

    // NCSD -> NCCH -> ExHeader -> ExeFS -> compressed .code -> image
    {
        auto img = synth::build_ncsd({synth::build_ncch(s)});
        MemorySource src(img);
        Executable x = load_executable(src);
        CHECK_EQ(x.partition, 0);
        CHECK_EQ(x.partitions.size(), size_t(8));
        CHECK_EQ(x.partitions[0].offset, uint64_t(0x4000));
        CHECK(x.ncch.no_crypto && x.ncch.executable);
        CHECK_EQ(x.ncch.product_code, std::string("CTR-P-TEST"));
        CHECK_EQ(x.ncch.program_id, uint64_t(0x0004000000012300ull));
        CHECK_EQ(x.exheader.title, std::string("SYNTH"));
        CHECK(x.exheader.compress_code);
        CHECK_EQ(x.exheader.text.address, uint32_t(0x100000));
        CHECK_EQ(x.exheader.text.pages, uint32_t(3));
        CHECK_EQ(x.exheader.text.size, uint32_t(0x2345));
        CHECK_EQ(x.exheader.ro.address, uint32_t(0x103000));
        CHECK_EQ(x.exheader.ro.pages, uint32_t(1));
        CHECK_EQ(x.exheader.data.address, uint32_t(0x104000));
        CHECK_EQ(x.exheader.data.size, uint32_t(0x1800));
        CHECK_EQ(x.exheader.bss_size, uint32_t(0x2345));
        CHECK_EQ(x.exheader.save_data_size, uint64_t(0x80000));
        CHECK_EQ(x.exefs.size(), size_t(2));
        CHECK_EQ(x.exefs[0].name, std::string(".code"));
        CHECK_EQ(x.exefs[1].name, std::string("icon"));
        CHECK(x.exefs[0].hash_ok && x.exefs[1].hash_ok);
        CHECK(x.code_stored.size() < x.code.size());  // the stored file really was compressed
        CHECK(x.code == synth::code_of(s));
        CHECK(x.code_sha256 == sha256(x.code.data(), x.code.size()));
        CHECK(x.stored_sha256 == sha256(x.code_stored.data(), x.code_stored.size()));

        // process image: segments at the ExHeader addresses, bss zero filled after the data pages
        CHECK_EQ(x.image.entry, uint32_t(0x100000));
        CHECK_EQ(x.image.regions.size(), size_t(3));
        const Region& text = x.image.regions[0];
        const Region& ro = x.image.regions[1];
        const Region& data = x.image.regions[2];
        CHECK(text.name == "text" && text.exec && !text.write && text.base == 0x100000 && text.bytes.size() == 0x3000);
        CHECK(ro.name == "ro" && !ro.exec && ro.base == 0x103000 && ro.bytes.size() == 0x1000);
        CHECK(data.name == "data" && data.write && data.base == 0x104000 && data.bytes.size() == 0x2000 + 0x3000);  // 2 pages + bss rounded to 3 pages
        CHECK(std::equal(s.text.begin(), s.text.end(), text.bytes.begin()));
        CHECK(text.bytes[0x2345] == 0 && text.bytes[0x2FFF] == 0);  // page padding
        CHECK(std::equal(s.ro.begin(), s.ro.end(), ro.bytes.begin()));
        CHECK(std::equal(s.data.begin(), s.data.end(), data.bytes.begin()));
        CHECK(data.bytes[0x1800] == 0 && data.bytes.back() == 0);
        uint32_t w = 0;
        CHECK(x.image.read32(0x100000, w) && w == (s.text[0] | s.text[1] << 8 | s.text[2] << 16 | uint32_t(s.text[3]) << 24));
        uint16_t h = 0;
        CHECK(x.image.read16(0x103000, h) && h == uint16_t(s.ro[0] | s.ro[1] << 8));
        CHECK(!x.image.read32(0x0FFFFC, w) && !x.image.read32(0x300000, w));
        CHECK(x.image.executable(0x100004) && !x.image.executable(0x103000));
    }

    // uncompressed .code, a bare NCCH, and data stored without page padding
    {
        synth::Spec t = s;
        t.compress = false;
        MemorySource src(synth::build_ncch(t));
        Executable x = load_executable(src);
        CHECK_EQ(x.partition, -1);
        CHECK(!x.exheader.compress_code);
        CHECK(x.code == x.code_stored && x.code == synth::code_of(t));

        t.pad_data = false;
        MemorySource src2(synth::build_ncch(t));
        Executable y = load_executable(src2);
        CHECK_EQ(y.code.size(), size_t(0x3000 + 0x1000 + 0x1800));
        CHECK_EQ(y.image.regions[2].bytes.size(), size_t(0x2000 + 0x3000));
        CHECK(y.image.regions[2].bytes[0x17FF] == s.data[0x17FF]);
    }

    // partition selection: skip a data-only NCCH, honour an explicit index
    {
        synth::Spec d = s;
        d.executable = false;
        synth::Spec e = s;
        e.title = "SECOND";
        auto img = synth::build_ncsd({synth::build_ncch(d), synth::build_ncch(e)});
        MemorySource src(img);
        Executable x = load_executable(src);
        CHECK_EQ(x.partition, 1);
        CHECK_EQ(x.exheader.title, std::string("SECOND"));
        CHECK(error_of(img, 0).find("no executable") != std::string::npos);
        CHECK(error_of(img, 3).find("empty") != std::string::npos);
        CHECK(error_of(synth::build_ncsd({synth::build_ncch(d)})).find("no executable NCCH") != std::string::npos);
    }

    // refusals
    {
        synth::Spec enc = s;
        enc.no_crypto = false;
        std::string msg = error_of(synth::build_ncsd({synth::build_ncch(enc)}));
        CHECK(msg.find("NoCrypto") != std::string::npos && msg.find("third-party") != std::string::npos);
        CHECK(error_of(std::vector<uint8_t>(0x400, 0)).find("not an NCSD or NCCH") != std::string::npos);
        CHECK(error_of(std::vector<uint8_t>(0x10, 0)).find("too small") != std::string::npos);
        synth::Spec bad = s;
        bad.tamper_text_pages = 2;  // text bytes do not fit the declared pages
        CHECK(error_of(synth::build_ncch(bad)).find("page count") != std::string::npos);
        bad = s;
        bad.tamper_text_pages = 5;  // decompressed .code is smaller than the segments need
        CHECK(error_of(synth::build_ncch(bad)).find("segments need") != std::string::npos);
        // truncated image: the ExeFS cannot be read
        auto img = synth::build_ncch(s);
        img.resize(0x1100);
        CHECK(!error_of(img).empty());
        // ExeFS hash mismatch is reported, not fatal
        synth::Spec h = s;
        h.corrupt_code_hash = true;
        MemorySource src(synth::build_ncch(h));
        CHECK(!load_executable(src).exefs[0].hash_ok);
    }
    return check_result();
}
