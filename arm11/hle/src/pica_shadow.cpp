// SPDX-License-Identifier: GPL-3.0-or-later
#include "ctrhle/pica_shadow.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>

#include "ctrhle/png.hpp"
#include "pica_blit.hpp"

namespace ctrhle::pica {

// Reads see what the shadow wrote (and, where it did not, the real memory); writes stay in pages of the overlay.
class GpuShadow::Overlay : public PhysicalMemory {
public:
    explicit Overlay(PhysicalMemory& real) : real_(real) {}
    bool read(uint32_t p, void* dst, uint32_t n) override {
        auto* d = static_cast<uint8_t*>(dst);
        if (!real_.read(p, d, n)) return false;
        for (uint32_t a = p & ~kMask; a < p + n; a += kPage) {
            auto it = pages_.find(a);
            if (it == pages_.end()) continue;
            const uint32_t lo = std::max(a, p), hi = std::min<uint64_t>(uint64_t(a) + kPage, uint64_t(p) + n);
            std::memcpy(d + (lo - p), &it->second[lo - a], hi - lo);
        }
        return true;
    }
    bool write(uint32_t p, const void* src, uint32_t n) override {
        const auto* s = static_cast<const uint8_t*>(src);
        for (uint32_t a = p & ~kMask; a < p + n; a += kPage) {
            auto it = pages_.find(a);
            if (it == pages_.end()) {
                std::vector<uint8_t> page(kPage);
                if (!real_.read(a, page.data(), kPage)) return false;
                it = pages_.emplace(a, std::move(page)).first;
            }
            const uint32_t lo = std::max(a, p), hi = std::min<uint64_t>(uint64_t(a) + kPage, uint64_t(p) + n);
            std::memcpy(&it->second[lo - a], s + (lo - p), hi - lo);
        }
        return true;
    }
    // Drops the pages over [p, p + n).
    void forget(uint32_t p, uint32_t n) {
        for (uint32_t a = p & ~kMask; a < p + n; a += kPage) pages_.erase(a);
    }

private:
    static constexpr uint32_t kPage = 4096, kMask = kPage - 1;
    PhysicalMemory& real_;
    std::map<uint32_t, std::vector<uint8_t>> pages_;
};

GpuShadow::GpuShadow(PhysicalMemory& real, const BackendFactoryFn& factory, std::function<void(const std::string&)> log, std::string dump_dir)
    : overlay_(std::make_unique<Overlay>(real)), real_(real), log_(log), dump_dir_(std::move(dump_dir)) {
    gpu_ = std::make_unique<Gpu>(*overlay_, [log](const std::string& l) { log("shadow " + l); }, factory);
}

GpuShadow::~GpuShadow() = default;

void GpuShadow::compare(const DisplayTransfer& t) {
    const Written w = display_transfer_extent(t);
    if (!w.bytes) return;
    gpu_->flush_to_memory(w.addr, w.bytes);
    std::vector<uint8_t> a(w.bytes), b(w.bytes);
    if (!real_.read(w.addr, a.data(), w.bytes) || !overlay_->read(w.addr, b.data(), w.bytes)) return;
    overlay_->forget(w.addr, w.bytes);
    uint64_t equal = 0, w2 = 0, w8 = 0, beyond = 0;
    for (size_t i = 0; i < a.size(); i++) {
        const int d = std::abs(int(a[i]) - int(b[i]));
        d == 0 ? equal++ : d <= 2 ? w2++ : d <= 8 ? w8++ : beyond++;
    }
    totals_.frames++, totals_.bytes += a.size(), totals_.equal += equal, totals_.within2 += w2, totals_.within8 += w8, totals_.beyond += beyond;
    if (beyond) totals_.frames_beyond++;
    if (beyond > totals_.worst_count) totals_.worst_count = beyond, totals_.worst_frame = totals_.frames;
    if (!dump_dir_.empty() && beyond * 200 > a.size() && dumped_ < 24) {  // more than half a percent of the bytes far off: keep both images
        const uint32_t ob = (t.flags >> 12 & 7) == 0 ? 4 : (t.flags >> 12 & 7) == 1 ? 3 : 2;
        const uint32_t hs = (t.flags >> 24 & 3) ? 1 : 0, vs = (t.flags >> 24 & 3) == 2 ? 1 : 0;
        const uint32_t ow = t.out_width >> hs, oh = t.out_height >> vs;
        // the rows of a transfer are the columns of the LCD: write them as they are (ow wide, oh tall), RGBA from RGB8/RGBA8, grey for the 16-bit formats
        for (int which = 0; which < 3; which++) {
            std::vector<uint8_t> px(size_t(ow) * oh * 4, 255);
            for (size_t i = 0; i < size_t(ow) * oh; i++) {
                const uint8_t* sa = &a[i * ob];
                const uint8_t* sb = &b[i * ob];
                const uint8_t* s = which == 0 ? sa : sb;
                if (ob >= 3) {
                    for (int c = 0; c < 3; c++) px[i * 4 + size_t(c)] = which == 2 ? uint8_t(std::min(255, 8 * std::abs(int(sa[ob - 1 - c]) - int(sb[ob - 1 - c])))) : s[ob - 1 - c];
                } else {
                    const uint8_t g = which == 2 ? uint8_t(std::min(255, 8 * std::abs(int(sa[0]) - int(sb[0])))) : s[1];
                    px[i * 4] = px[i * 4 + 1] = px[i * 4 + 2] = g;
                }
            }
            char name[256];
            std::snprintf(name, sizeof name, "%s/frame-%06llu-%s.png", dump_dir_.c_str(), (unsigned long long)totals_.frames, which == 0 ? "software" : which == 1 ? "host" : "difference");
            write_png(name, ow, oh, px.data());
        }
        dumped_++;
    }
}

std::string GpuShadow::summary() const {
    char b[400];
    std::snprintf(b, sizeof b,
                  "compare: %llu display transfers compared, %llu bytes: %.4f%% equal, %.4f%% within 2, %.4f%% within 8, %.4f%% further off; %llu frames with a byte more than 8 off (the worst: frame %llu, %llu bytes)",
                  (unsigned long long)totals_.frames, (unsigned long long)totals_.bytes, totals_.bytes ? 100.0 * double(totals_.equal) / double(totals_.bytes) : 0.0,
                  totals_.bytes ? 100.0 * double(totals_.within2) / double(totals_.bytes) : 0.0, totals_.bytes ? 100.0 * double(totals_.within8) / double(totals_.bytes) : 0.0,
                  totals_.bytes ? 100.0 * double(totals_.beyond) / double(totals_.bytes) : 0.0, (unsigned long long)totals_.frames_beyond, (unsigned long long)totals_.worst_frame,
                  (unsigned long long)totals_.worst_count);
    return b;
}

}  // namespace ctrhle::pica
