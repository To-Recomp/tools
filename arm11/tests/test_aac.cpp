// SPDX-License-Identifier: GPL-3.0-or-later
// AAC-LC decoder (ctrhle/aac.hpp): streams built here by a small bit-exact encoder (ADTS, sections, scalefactors, Huffman spectra, pulses, TNS, M/S,
// intensity) are decoded and compared with a straightforward reference of the standard's formulas (direct O(N^2) IMDCT, windows computed from their
// definitions, a lattice form of the TNS filter). No audio files: every spectrum is a synthetic one.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>

#include "aac_tables.hpp"
#include "check.hpp"
#include "ctrhle/aac.hpp"
#include "ctrhle/dsp_model.hpp"

using namespace ctrhle::aac;

namespace {

constexpr double kPi = 3.14159265358979323846;

// ---- encoder -------------------------------------------------------------------------------------------------------------------------------

struct BitWriter {
    std::vector<uint8_t> d;
    size_t nbits = 0;
    void put(uint32_t v, unsigned n) {
        for (unsigned i = n; i-- > 0;) {
            if (nbits % 8 == 0) d.push_back(0);
            if (v >> i & 1) d.back() |= uint8_t(0x80 >> (nbits % 8));
            nbits++;
        }
    }
};

struct BookInfo {
    int dim, mod, off;
    bool is_unsigned;
};
constexpr BookInfo kBooks[11] = {{4, 3, -1, false}, {4, 3, -1, false}, {4, 3, 0, true}, {4, 3, 0, true}, {2, 9, -4, false}, {2, 9, -4, false},
                                 {2, 8, 0, true},   {2, 8, 0, true},   {2, 13, 0, true}, {2, 13, 0, true}, {2, 17, 0, true}};

void put_spectral(BitWriter& w, int cb, const int* v) {
    const BookInfo& b = kBooks[cb - 1];
    int idx = 0, mag[4];
    for (int i = 0; i < b.dim; i++) {
        mag[i] = b.is_unsigned ? std::min(std::abs(v[i]), cb == 11 ? 16 : 1 << 30) : v[i];
        idx = idx * b.mod + (mag[i] - b.off);
    }
    const CodeBook& book = kSpectralBooks[cb - 1];
    w.put(book.codes[idx], book.bits[idx]);
    if (b.is_unsigned)
        for (int i = 0; i < b.dim; i++)
            if (v[i]) w.put(v[i] < 0, 1);
    if (cb == 11)
        for (int i = 0; i < 2; i++)
            if (std::abs(v[i]) >= 16) {
                const int a = std::abs(v[i]);
                int n = 4;
                while ((2 << n) <= a) n++;
                for (int k = 4; k < n; k++) w.put(1, 1);
                w.put(0, 1);
                w.put(uint32_t(a - (1 << n)), unsigned(n));
            }
}

struct Tns {
    int coef_res = 0;  // 0: 3 bits, 1: 4 bits
    struct Filter {
        int length, direction, compress;
        std::vector<int> coef;  // raw values
    };
    std::vector<Filter> filters;  // of window 0 (long) or applied to every window (short)
};

// One channel's worth of syntax. `bands` and `sf` are indexed [group][sfb]; `q` holds the quantised values per window.
struct Ch {
    int seq = 0, shape = 0, max_sfb = 0, global_gain = 120;
    uint32_t grouping = 0;  // scale_factor_grouping bits of an eight-short window
    std::vector<std::vector<int>> cb, sf;
    std::vector<std::vector<int>> q;  // [window][coefficient]
    std::vector<std::pair<int, int>> pulses;  // (offset, amplitude)
    int pulse_start = 0;
    Tns tns;
    bool short_win() const { return seq == 2; }
    std::vector<int> group_len() const {
        std::vector<int> g = {1};
        if (!short_win()) return g;
        for (int i = 0; i < 7; i++) {
            if (grouping >> (6 - i) & 1) g.back()++;
            else g.push_back(1);
        }
        return g;
    }
};

void put_ics_info(BitWriter& w, const Ch& c) {
    w.put(0, 1), w.put(uint32_t(c.seq), 2), w.put(uint32_t(c.shape), 1);
    if (c.short_win()) w.put(uint32_t(c.max_sfb), 4), w.put(c.grouping, 7);
    else w.put(uint32_t(c.max_sfb), 6), w.put(0, 1);
}

void put_channel(BitWriter& w, const Ch& c, int sf_index, bool common) {
    const SwbTable& swb = c.short_win() ? kSwbShort[sf_index] : kSwbLong[sf_index];
    const std::vector<int> gl = c.group_len();
    w.put(uint32_t(c.global_gain), 8);
    if (!common) put_ics_info(w, c);
    const unsigned lb = c.short_win() ? 3 : 5, esc = (1u << lb) - 1;
    for (size_t g = 0; g < gl.size(); g++)
        for (int s = 0; s < c.max_sfb;) {
            int e = s;
            while (e < c.max_sfb && c.cb[g][e] == c.cb[g][s]) e++;
            w.put(uint32_t(c.cb[g][s]), 4);
            int len = e - s;
            while (len >= int(esc)) w.put(esc, lb), len -= int(esc);
            w.put(uint32_t(len), lb);
            s = e;
        }
    int sf = c.global_gain, noise = c.global_gain - 90, is_pos = 0;
    bool first_noise = true;
    for (size_t g = 0; g < gl.size(); g++)
        for (int s = 0; s < c.max_sfb; s++) {
            const int cb = c.cb[g][s], v = c.sf[g][s];
            if (cb == 0) continue;
            if (cb == 14 || cb == 15) {
                w.put(kScalefactorCode[v - is_pos + 60], kScalefactorBits[v - is_pos + 60]);
                is_pos = v;
            } else if (cb == 13) {
                if (first_noise) w.put(uint32_t(v - noise + 256), 9), first_noise = false;
                else w.put(kScalefactorCode[v - noise + 60], kScalefactorBits[v - noise + 60]);
                noise = v;
            } else {
                w.put(kScalefactorCode[v - sf + 60], kScalefactorBits[v - sf + 60]);
                sf = v;
            }
        }
    w.put(!c.pulses.empty(), 1);
    if (!c.pulses.empty()) {
        w.put(uint32_t(c.pulses.size() - 1), 2), w.put(uint32_t(c.pulse_start), 6);
        for (auto& p : c.pulses) w.put(uint32_t(p.first), 5), w.put(uint32_t(p.second), 4);
    }
    w.put(!c.tns.filters.empty(), 1);
    if (!c.tns.filters.empty()) {
        const int windows = c.short_win() ? 8 : 1;
        for (int win = 0; win < windows; win++) {
            w.put(uint32_t(c.tns.filters.size()), c.short_win() ? 1 : 2);
            w.put(uint32_t(c.tns.coef_res), 1);
            for (auto& f : c.tns.filters) {
                w.put(uint32_t(f.length), c.short_win() ? 4 : 6);
                w.put(uint32_t(f.coef.size()), c.short_win() ? 3 : 5);
                if (f.coef.empty()) continue;
                w.put(uint32_t(f.direction), 1), w.put(uint32_t(f.compress), 1);
                for (int v : f.coef) w.put(uint32_t(v), unsigned(c.tns.coef_res + 3 - f.compress));
            }
        }
    }
    w.put(0, 1);  // gain control
    int win0 = 0;
    for (size_t g = 0; g < gl.size(); g++) {
        for (int s = 0; s < c.max_sfb; s++) {
            const int cb = c.cb[g][s];
            if (cb == 0 || cb >= 12) continue;
            const int width = swb.offsets[s + 1] - swb.offsets[s], n = width * gl[g], dim = kBooks[cb - 1].dim;
            for (int k = 0; k < n; k += dim) {
                int v[4];
                for (int i = 0; i < dim; i++) v[i] = c.q[size_t(win0 + (k + i) / width)][size_t(swb.offsets[s] + (k + i) % width)];
                put_spectral(w, cb, v);
            }
        }
        win0 += gl[g];
    }
}

std::vector<uint8_t> adts(const BitWriter& body, int sf_index, int channels, bool crc = false, int profile = 1, int blocks = 0) {
    const size_t header = crc ? 9 : 7, len = header + body.d.size();
    std::vector<uint8_t> f = {0xFF, uint8_t(crc ? 0xF0 : 0xF1), uint8_t(profile << 6 | sf_index << 2 | channels >> 2), uint8_t((channels & 3) << 6 | len >> 11),
                              uint8_t(len >> 3), uint8_t((len & 7) << 5 | 0x1F), uint8_t(0xFC | blocks)};
    if (crc) f.push_back(0x12), f.push_back(0x34);
    f.insert(f.end(), body.d.begin(), body.d.end());
    return f;
}

std::vector<uint8_t> sce_frame(const Ch& c, int sf_index) {
    BitWriter w;
    w.put(0, 3), w.put(0, 4);
    put_channel(w, c, sf_index, false);
    w.put(7, 3);
    return adts(w, sf_index, 1);
}

// ms: 0 none, 1 per band (`ms_used[group][sfb]`), 2 all
std::vector<uint8_t> cpe_frame(const Ch& l, const Ch& r, int sf_index, int ms, const std::vector<std::vector<int>>& ms_used = {}) {
    BitWriter w;
    w.put(1, 3), w.put(0, 4), w.put(1, 1);
    put_ics_info(w, l);
    w.put(uint32_t(ms), 2);
    if (ms == 1)
        for (auto& g : ms_used)
            for (int s = 0; s < l.max_sfb; s++) w.put(uint32_t(g[size_t(s)]), 1);
    put_channel(w, l, sf_index, true);
    put_channel(w, r, sf_index, true);
    w.put(7, 3);
    return adts(w, sf_index, 2);
}

// ---- reference ------------------------------------------------------------------------------------------------------------------------------

// Modified Bessel function of the first kind, order 0 (std::cyl_bessel_i is missing from libc++): its power series.
double bessel_i0(double x) {
    const double q = x * x / 4;
    double term = 1, sum = 1;
    for (int k = 1; k < 200 && term > sum * 1e-17; k++) sum += term *= q / (double(k) * k);
    return sum;
}

std::vector<double> window_def(int shape, int n) {  // the full window of 2n samples
    std::vector<double> w(size_t(2 * n));
    if (shape == 0) {
        for (int i = 0; i < 2 * n; i++) w[size_t(i)] = std::sin(kPi / (2 * n) * (i + 0.5));
    } else {
        const double alpha = n == 1024 ? 4 : 6;
        std::vector<double> k(size_t(n + 1));
        for (int i = 0; i <= n; i++) k[size_t(i)] = bessel_i0(kPi * alpha * std::sqrt(1.0 - std::pow(2.0 * i / n - 1, 2)));
        double total = 0;
        for (double v : k) total += v;
        double acc = 0;
        for (int i = 0; i < n; i++) {
            acc += k[size_t(i)];
            w[size_t(i)] = w[size_t(2 * n - 1 - i)] = std::sqrt(acc / total);
        }
    }
    return w;
}

std::vector<double> imdct_def(const double* x, int m) {
    std::vector<double> y(size_t(2 * m));
    for (int n = 0; n < 2 * m; n++) {
        double s = 0;
        for (int k = 0; k < m; k++) s += x[k] * std::cos(kPi / m * (n + (m / 2 + 0.5)) * (k + 0.5));
        y[size_t(n)] = s / m;
    }
    return y;
}

// Per channel: windowing, overlap-add, with the previous window shape.
struct RefChannel {
    std::vector<double> overlap = std::vector<double>(1024, 0.0);
    int prev_shape = 0;
    std::vector<double> frame(const std::vector<double>& spec, int seq, int shape) {  // spec: 1024 values (8 x 128 for short windows)
        const int sp = prev_shape;
        std::vector<double> buf(2048, 0.0);
        auto wl = [](int s) { return window_def(s, 1024); };
        auto ws = [](int s) { return window_def(s, 128); };
        if (seq == 2) {
            for (int w = 0; w < 8; w++) {
                auto x = imdct_def(&spec[size_t(w * 128)], 128);
                const auto a = ws(w == 0 ? sp : shape), b = ws(shape);
                for (int n = 0; n < 256; n++) buf[size_t(448 + 128 * w + n)] += x[size_t(n)] * (n < 128 ? a[size_t(n)] : b[size_t(n)]);
            }
        } else {
            auto x = imdct_def(spec.data(), 1024);
            const auto lp = wl(sp), lc = wl(shape), sc = ws(shape), spv = ws(sp);
            for (int n = 0; n < 2048; n++) {
                double w;
                if (seq == 0) w = n < 1024 ? lp[size_t(n)] : lc[size_t(n)];
                else if (seq == 1) w = n < 1024 ? lp[size_t(n)] : n < 1472 ? 1.0 : n < 1600 ? sc[size_t(n - 1472 + 128)] : 0.0;
                else w = n < 448 ? 0.0 : n < 576 ? spv[size_t(n - 448)] : n < 1024 ? 1.0 : lc[size_t(n)];
                buf[size_t(n)] = x[size_t(n)] * w;
            }
        }
        std::vector<double> out(1024);
        for (int i = 0; i < 1024; i++) out[size_t(i)] = buf[size_t(i)] + overlap[size_t(i)], overlap[size_t(i)] = buf[size_t(1024 + i)];
        prev_shape = shape;
        return out;
    }
};

double dequant(int q, int sf) { return (q < 0 ? -1.0 : 1.0) * std::pow(std::abs(double(q)), 4.0 / 3.0) * std::exp2(0.25 * (sf - 100)); }

// The spectrum a channel describes before stereo tools and TNS, in decoder layout (window w at 128 * w for short windows).
std::vector<double> spectrum_of(const Ch& c, int sf_index) {
    const SwbTable& swb = c.short_win() ? kSwbShort[sf_index] : kSwbLong[sf_index];
    const std::vector<int> gl = c.group_len();
    std::vector<double> sp(1024, 0.0);
    int win0 = 0;
    for (size_t g = 0; g < gl.size(); g++) {
        for (int s = 0; s < c.max_sfb; s++) {
            if (c.cb[g][s] == 0 || c.cb[g][s] >= 13) continue;
            for (int w = win0; w < win0 + gl[g]; w++)
                for (int k = swb.offsets[s]; k < swb.offsets[s + 1]; k++) {
                    int q = c.q[size_t(w)][size_t(k)];
                    sp[size_t((c.short_win() ? w * 128 : 0) + k)] = dequant(q, c.sf[g][s]);
                }
        }
        win0 += gl[g];
    }
    return sp;
}

// All-pole lattice form of the TNS filter with reflection coefficients sin(v / q), over [start, end).
void tns_lattice(std::vector<double>& x, size_t start, size_t end, bool down, const Tns::Filter& f, int coef_res) {
    const int res_bits = coef_res + 3, bits = res_bits - f.compress;
    const double iq = ((1 << (res_bits - 1)) - 0.5) / (kPi / 2), iqm = ((1 << (res_bits - 1)) + 0.5) / (kPi / 2);
    std::vector<double> k;
    for (int raw : f.coef) {
        const int v = raw >= (1 << (bits - 1)) ? raw - (1 << bits) : raw;
        k.push_back(std::sin(v / (v >= 0 ? iq : iqm)));
    }
    const size_t order = k.size();
    std::vector<double> b(order + 1, 0.0);  // b[m] = backward error of stage m at the previous sample
    for (size_t i = 0; i < end - start; i++) {
        const size_t pos = down ? end - 1 - i : start + i;
        double fwd = x[pos];
        std::vector<double> nb(order + 1);
        for (size_t m = order; m >= 1; m--) {
            fwd = fwd - k[m - 1] * b[m - 1];
            nb[m] = k[m - 1] * fwd + b[m - 1];
        }
        nb[0] = fwd;
        x[pos] = fwd;
        b = nb;
    }
}

struct Decoded {
    bool ok = false;
    Frame f;
};
Decoded decode_one(Decoder& d, const std::vector<uint8_t>& data) {
    Decoded r;
    r.ok = d.decode(data.data(), data.size(), r.f);
    return r;
}

// max |decoded - reference|, the reference unrounded (the decoder rounds to the nearest integer, so 0.5 is perfect)
double max_diff(const Frame& f, int ch, const std::vector<double>& ref) {
    double m = 0;
    for (size_t i = 0; i < ref.size(); i++) m = std::max(m, std::abs(f.pcm[i * f.channels + size_t(ch)] - std::clamp(ref[i], -32768.0, 32767.0)));
    return m;
}
double max_abs(const std::vector<double>& v) {
    double m = 0;
    for (double x : v) m = std::max(m, std::abs(x));
    return m;
}

std::mt19937 rng(12345);

// A long-window channel with one codebook over `bands` bands and random values within the codebook's range.
Ch random_long(int cb, int bands, int sf, int sf_index) {
    Ch c;
    c.max_sfb = bands, c.global_gain = sf;
    c.cb = {std::vector<int>(size_t(bands), cb)};
    c.sf = {std::vector<int>(size_t(bands), sf)};
    c.q = {std::vector<int>(1024, 0)};
    const int range[11] = {1, 1, 2, 2, 4, 4, 7, 7, 12, 12, 40};
    const SwbTable& swb = kSwbLong[sf_index];
    for (int k = 0; k < swb.offsets[bands]; k++) {
        const int a = int(rng() % uint32_t(range[cb - 1] + 1));
        c.q[0][size_t(k)] = rng() & 1 ? -a : a;
    }
    if (cb == 11) c.q[0][5] = 16, c.q[0][6] = -17, c.q[0][7] = 100, c.q[0][8] = -2047, c.q[0][9] = 4095;  // escape sequences of growing length
    return c;
}

// ---- tests ----------------------------------------------------------------------------------------------------------------------------------

void test_tables() {
    for (int i = 0; i < 11; i++) {
        double kraft = 0;
        for (int s = 0; s < kSpectralBooks[i].size; s++) kraft += std::ldexp(1.0, -kSpectralBooks[i].bits[s]);
        CHECK(kraft == 1.0);  // a complete prefix code (equality with 1 is only possible when no code is missing or ambiguous)
    }
    double kraft = 0;
    for (int s = 0; s < 121; s++) kraft += std::ldexp(1.0, -kScalefactorBits[s]);
    CHECK(kraft == 1.0);
    for (int i = 0; i < 13; i++) {
        for (const SwbTable* t : {&kSwbLong[i], &kSwbShort[i]}) {
            const uint32_t size = t == &kSwbLong[i] ? 1024 : 128;
            CHECK_EQ(t->offsets[0], 0);
            CHECK_EQ(t->offsets[t->bands], size);
            for (int b = 0; b < t->bands; b++) CHECK((t->offsets[b + 1] - t->offsets[b]) % 4 == 0 && t->offsets[b + 1] > t->offsets[b]);
        }
        CHECK(kTnsMaxBandsLong[i] > 0 && kTnsMaxBandsShort[i] > 0);
    }
}

void test_imdct() {
    for (uint32_t m : {1024u, 128u}) {
        std::vector<float> x(m), y(2 * m);
        std::vector<double> xd(m);
        for (uint32_t k = 0; k < m; k++) xd[k] = x[k] = float(std::sin(k * 0.37 + 1) * 100 + double(k % 7));
        imdct(x.data(), m, y.data());
        const auto ref = imdct_def(xd.data(), int(m));
        double err = 0;
        for (uint32_t n = 0; n < 2 * m; n++) err = std::max(err, std::abs(y[n] - ref[n]));
        CHECK(err < 1e-4);
    }
}

// Every spectral codebook, escapes of 11, both window shapes, two frames to check the overlap.
void test_codebooks_and_overlap() {
    for (int shape = 0; shape < 2; shape++)
        for (int cb = 1; cb <= 11; cb++) {
            const int sfi = 4;  // 44100 Hz
            Ch c = random_long(cb, 49, cb == 11 ? 108 : 150, sfi);
            c.shape = shape;
            Ch zero;  // silent second frame (all bands zero codebook) with the same shape
            zero.shape = shape, zero.max_sfb = 49, zero.cb = {std::vector<int>(49, 0)}, zero.sf = {std::vector<int>(49, 0)}, zero.q = {std::vector<int>(1024, 0)};
            Decoder d;
            RefChannel ref;
            auto e = ref.frame(spectrum_of(c, sfi), 0, shape);
            auto r = decode_one(d, sce_frame(c, sfi));
            CHECK(r.ok);
            if (!r.ok) continue;
            CHECK_EQ(r.f.channels, 1u);
            CHECK_EQ(r.f.sample_rate, 44100u);
            CHECK_EQ(r.f.samples, 1024u);
            CHECK_EQ(r.f.consumed, sce_frame(c, sfi).size());
            CHECK(max_abs(e) > 50 && max_abs(e) < 30000);
            CHECK(max_diff(r.f, 0, e) <= 0.52);
            e = ref.frame(std::vector<double>(1024, 0.0), 0, shape);
            r = decode_one(d, sce_frame(zero, sfi));
            CHECK(r.ok);
            if (r.ok) CHECK(max_abs(e) > 50 && max_diff(r.f, 0, e) <= 0.52);
        }
}

void test_sampling_rates() {
    for (int sfi = 0; sfi < 13; sfi++) {
        const int bands = kSwbLong[sfi].bands;
        const int cbk = 1 + sfi % 11;
        Ch c = random_long(cbk, bands, cbk == 11 ? 108 : 150, sfi);
        Decoder d;
        RefChannel ref;
        const auto e = ref.frame(spectrum_of(c, sfi), 0, 0);
        const auto r = decode_one(d, sce_frame(c, sfi));
        CHECK(r.ok);
        if (r.ok) CHECK(r.f.sample_rate == kSampleRates[sfi] && max_diff(r.f, 0, e) <= 0.52);
    }
}

Ch short_channel(int sfi, uint32_t grouping, int shape) {
    Ch c;
    c.seq = 2, c.shape = shape, c.grouping = grouping, c.max_sfb = kSwbShort[sfi].bands;
    const auto gl = c.group_len();
    c.cb.assign(gl.size(), std::vector<int>(size_t(c.max_sfb)));
    c.sf = c.cb;
    c.q.assign(8, std::vector<int>(128, 0));
    int win0 = 0;
    for (size_t g = 0; g < gl.size(); g++) {
        for (int s = 0; s < c.max_sfb; s++) c.cb[g][size_t(s)] = 1 + int((g + size_t(s)) % 4), c.sf[g][size_t(s)] = 150 + int(g) * 2 - s;
        for (int w = win0; w < win0 + gl[g]; w++)
            for (int k = 0; k < kSwbShort[sfi].offsets[c.max_sfb]; k++) {
                const int range = c.cb[g][size_t(std::upper_bound(kSwbShort[sfi].offsets, kSwbShort[sfi].offsets + c.max_sfb + 1, k) - kSwbShort[sfi].offsets - 1)] < 3 ? 1 : 2;
                c.q[size_t(w)][size_t(k)] = int(rng() % uint32_t(2 * range + 1)) - range;
            }
        win0 += gl[g];
    }
    return c;
}

// long start, eight short windows (several groupings), long stop, long: the window sequence of a transient
void test_window_sequences() {
    for (uint32_t grouping : {0u, 0x7Fu, 0x55u, 0x0Cu}) {
        for (int shape = 0; shape < 2; shape++) {
            const int sfi = 3;  // 48000 Hz
            Decoder d;
            RefChannel ref;
            Ch start = random_long(2, 40, 150, sfi), shorts = short_channel(sfi, grouping, shape), stop = random_long(3, 40, 150, sfi), after = random_long(4, 40, 150, sfi);
            start.seq = 1, start.shape = shape, stop.seq = 3, stop.shape = shape, after.shape = shape;
            const Ch* seq[] = {&start, &shorts, &stop, &after};
            for (const Ch* c : seq) {
                const auto e = ref.frame(spectrum_of(*c, sfi), c->seq, c->shape);
                const auto r = decode_one(d, sce_frame(*c, sfi));
                CHECK(r.ok);
                if (r.ok) CHECK(max_diff(r.f, 0, e) <= 0.52);
                CHECK(max_abs(e) > 20);
            }
        }
    }
    // a window shape change between frames: the left half of a frame uses the previous frame's shape
    Decoder d;
    RefChannel ref;
    Ch a = random_long(1, 30, 150, 4), b = random_long(1, 30, 150, 4);
    a.shape = 1, b.shape = 0;
    for (Ch* c : {&a, &b, &a}) {
        const auto e = ref.frame(spectrum_of(*c, 4), 0, c->shape);
        const auto r = decode_one(d, sce_frame(*c, 4));
        CHECK(r.ok && max_diff(r.f, 0, e) <= 0.52);
    }
}

void test_sections_with_escape_lengths() {
    // 49 bands in one section of codebook 1 need a section length of 49 = 31 + 18 (escape of the 5-bit length), and in a short window a length of
    // 14 bands with 3-bit lengths = 7 + 7 + 0
    const int sfi = 4;
    Decoder d;
    RefChannel ref;
    Ch c = random_long(1, 49, 150, sfi);
    // alternate the codebook per band group to also get several sections
    for (int s = 0; s < 49; s++) c.cb[0][size_t(s)] = s < 33 ? 1 : (s < 40 ? 0 : 5);
    for (int k = kSwbLong[sfi].offsets[33]; k < kSwbLong[sfi].offsets[40]; k++) c.q[0][size_t(k)] = 0;
    for (int k = kSwbLong[sfi].offsets[40]; k < kSwbLong[sfi].offsets[49]; k++) c.q[0][size_t(k)] = int(rng() % 9) - 4;
    auto e = ref.frame(spectrum_of(c, sfi), 0, 0);
    auto r = decode_one(d, sce_frame(c, sfi));
    CHECK(r.ok && max_diff(r.f, 0, e) <= 0.52);
    Ch s = short_channel(sfi, 0, 0);
    for (auto& g : s.cb)
        for (int& v : g) v = 1;
    for (auto& w : s.q)
        for (int& v : w) v = std::clamp(v, -1, 1);
    e = ref.frame(spectrum_of(s, sfi), 2, 0);
    r = decode_one(d, sce_frame(s, sfi));
    CHECK(r.ok && max_diff(r.f, 0, e) <= 0.52);
}

void test_pulse() {
    const int sfi = 4;
    Ch c = random_long(5, 40, 150, sfi);
    c.pulse_start = 10;
    c.pulses = {{3, 5}, {9, 15}, {0, 1}};
    Decoder d;
    RefChannel ref;
    // the reference applies the pulses to the quantised values: add the amplitude away from zero at start offset + cumulative offsets
    Ch applied = c;
    int k = kSwbLong[sfi].offsets[10];
    for (auto& p : c.pulses) {
        k += p.first;
        applied.q[0][size_t(k)] += applied.q[0][size_t(k)] > 0 ? p.second : -p.second;
    }
    // sanity: the pulse positions lie inside bands that have a codebook, otherwise they would be dequantised with no scalefactor
    CHECK(k < kSwbLong[sfi].offsets[40]);
    // the encoder sends the unpulsed values: build the stream from `c` but compare with the pulsed spectrum
    const auto e = ref.frame(spectrum_of(applied, sfi), 0, 0);
    const auto r = decode_one(d, sce_frame(c, sfi));
    CHECK(r.ok && max_diff(r.f, 0, e) <= 0.52);
}

void test_tns() {
    for (int short_w = 0; short_w < 2; short_w++)
        for (int res = 0; res < 2; res++)
            for (int compress = 0; compress < 2; compress++)
                for (int dir = 0; dir < 2; dir++) {
                    const int sfi = 4;
                    Ch c = short_w ? short_channel(sfi, 0x2A, 0) : random_long(2, 45, 150, sfi);
                    c.tns.coef_res = res;
                    const int bits = res + 3 - compress;
                    Tns::Filter f1, f2;
                    f1.length = short_w ? 6 : 20, f1.direction = dir, f1.compress = compress;
                    f2.length = short_w ? 4 : 30, f2.direction = !dir, f2.compress = compress;
                    // small magnitudes keep the filter's gain moderate: raw values 0, 1, -1, -2
                    const int pick[4] = {0, 1, (1 << bits) - 1, (1 << bits) - 2};
                    for (int i = 0; i < (short_w ? 4 : 12); i++) f1.coef.push_back(pick[rng() % 4]);
                    for (int i = 0; i < 5; i++) f2.coef.push_back(pick[rng() % 4]);
                    c.tns.filters = short_w ? std::vector<Tns::Filter>{f1} : std::vector<Tns::Filter>{f1, f2};  // a short window has room for one filter
                    Decoder d;
                    RefChannel ref;
                    auto sp = spectrum_of(c, sfi);
                    // the filters cover the top bands first: f1 the top `length` bands, f2 the ones below
                    const SwbTable& swb = short_w ? kSwbShort[sfi] : kSwbLong[sfi];
                    const int nb = swb.bands, tmax = short_w ? kTnsMaxBandsShort[sfi] : kTnsMaxBandsLong[sfi];
                    for (int w = 0; w < (short_w ? 8 : 1); w++) {
                        int bottom = nb;
                        for (const Tns::Filter& fl : c.tns.filters) {
                            const Tns::Filter* f = &fl;
                            const int top = bottom;
                            bottom = std::max(top - f->length, 0);
                            const int lo = swb.offsets[std::min({bottom, tmax, c.max_sfb})], hi = swb.offsets[std::min({top, tmax, c.max_sfb})];
                            std::vector<double> win(sp.begin() + w * 128 * short_w, sp.begin() + w * 128 * short_w + (short_w ? 128 : 1024));
                            if (hi > lo) tns_lattice(win, size_t(lo), size_t(hi), f->direction, *f, res);
                            std::copy(win.begin(), win.end(), sp.begin() + w * 128 * short_w);
                        }
                    }
                    const auto e = ref.frame(sp, c.seq, 0);
                    const auto r = decode_one(d, sce_frame(c, sfi));
                    CHECK(r.ok);
                    if (r.ok) CHECK(max_diff(r.f, 0, e) <= 0.55);
                    // the filter does something: without it the output differs
                    Ch plain = c;
                    plain.tns.filters.clear();
                    RefChannel ref2;
                    CHECK(max_diff(r.f, 0, ref2.frame(spectrum_of(plain, sfi), c.seq, 0)) > 2);
                }
}

void test_stereo() {
    const int sfi = 4, bands = 42;
    // M/S in alternate bands, intensity (both phases, with and without the M/S flag inverting it) in the top bands of the right channel
    for (int mode = 0; mode < 3; mode++) {
        Ch l = random_long(2, bands, 150, sfi), r = random_long(3, bands, 148, sfi);
        std::vector<std::vector<int>> used(1, std::vector<int>(size_t(bands), 0));
        for (int s = 0; s < bands; s++) used[0][size_t(s)] = mode == 2 ? 1 : (s & 1 && mode == 1);
        if (mode > 0)
            for (int s = 34; s < bands; s++) {
                r.cb[0][size_t(s)] = s % 2 ? 14 : 15;
                r.sf[0][size_t(s)] = (s * 5) % 17 - 8;
            }
        // zero the right channel's data where it is intensity coded
        for (int s = 34; s < bands && mode > 0; s++)
            for (int k = kSwbLong[sfi].offsets[s]; k < kSwbLong[sfi].offsets[s + 1]; k++) r.q[0][size_t(k)] = 0;
        Decoder d;
        RefChannel rl, rr;
        auto sl = spectrum_of(l, sfi), sr = spectrum_of(r, sfi);
        for (int s = 0; s < bands; s++) {
            const bool ms = used[0][size_t(s)];
            for (int k = kSwbLong[sfi].offsets[s]; k < kSwbLong[sfi].offsets[s + 1]; k++) {
                const size_t i = size_t(k);
                if (r.cb[0][size_t(s)] >= 14) {
                    double scale = std::pow(0.5, 0.25 * r.sf[0][size_t(s)]);
                    if (r.cb[0][size_t(s)] == 14) scale = -scale;
                    if (ms) scale = -scale;
                    sr[i] = sl[i] * scale;
                } else if (ms) {
                    const double m = sl[i], sd = sr[i];
                    sl[i] = m + sd, sr[i] = m - sd;
                }
            }
        }
        const auto el = rl.frame(sl, 0, 0), er = rr.frame(sr, 0, 0);
        const auto out = decode_one(d, cpe_frame(l, r, sfi, mode == 0 ? 0 : mode == 1 ? 1 : 2, used));
        CHECK(out.ok);
        if (!out.ok) continue;
        CHECK_EQ(out.f.channels, 2u);
        CHECK(max_diff(out.f, 0, el) <= 0.52);
        CHECK(max_diff(out.f, 1, er) <= 0.52);
    }
}

void test_noise_substitution() {
    const int sfi = 4;
    Ch c = random_long(1, 20, 150, sfi);
    for (int s = 8; s < 14; s++) c.cb[0][size_t(s)] = 13, c.sf[0][size_t(s)] = 60 + s;  // noise energy per band
    for (int k = kSwbLong[sfi].offsets[8]; k < kSwbLong[sfi].offsets[14]; k++) c.q[0][size_t(k)] = 0;
    Decoder d;
    Ch zero;
    zero.max_sfb = 20, zero.cb = {std::vector<int>(20, 0)}, zero.sf = {std::vector<int>(20, 0)}, zero.q = {std::vector<int>(1024, 0)};
    const auto a = decode_one(d, sce_frame(c, sfi));
    CHECK(a.ok);
    // without the noise bands the same spectrum decodes to the reference; with them the difference is the substituted noise
    Ch plain = c;
    for (int s = 8; s < 14; s++) plain.cb[0][size_t(s)] = 0;
    RefChannel ref;
    const auto e = ref.frame(spectrum_of(plain, sfi), 0, 0);
    double energy = 0;
    for (size_t i = 0; i < 1024; i++) energy += std::pow(a.f.pcm[i] - e[i], 2);
    CHECK(energy > 1e4);
    // deterministic after a reset
    d.reset();
    const auto b = decode_one(d, sce_frame(c, sfi));
    CHECK(a.f.pcm == b.f.pcm);
    // the noise decoded by the standard's energy rule: the sum of squares of the band's coefficients is 2^(noise_nrg / 2). Use a frame with only noise in
    // one band and measure the energy of the MDCT of the result through Parseval on two consecutive frames (the TDAC aliasing cancels in the sum)
    Ch n = zero;
    n.global_gain = 150, n.cb[0][10] = 13, n.sf[0][10] = 70;
    Decoder dn;
    const auto f0 = decode_one(dn, sce_frame(n, sfi)), f1 = decode_one(dn, sce_frame(zero, sfi));
    double e0 = 0;
    for (size_t i = 0; i < 1024; i++) e0 += std::pow(double(f0.f.pcm[i]), 2) + std::pow(double(f1.f.pcm[i]), 2);
    // The lapped transform with the 1 / m scaling of the standard is orthogonal up to a factor 2 m: the output energy is the coefficient energy
    // 2^(noise_nrg / 2) divided by 2 m.
    const double expected = std::exp2(0.5 * 70) / 2048.0;
    CHECK(e0 > expected * 0.9 && e0 < expected * 1.1);
}

void test_errors() {
    const int sfi = 4;
    Ch c = random_long(1, 20, 150, sfi);
    auto good = sce_frame(c, sfi);
    Decoder d;
    Frame f;
    CHECK(d.decode(good.data(), good.size(), f));
    // two frames back to back: `consumed` splits them
    std::vector<uint8_t> two = good;
    two.insert(two.end(), good.begin(), good.end());
    d.reset();
    CHECK(d.decode(two.data(), two.size(), f) && f.consumed == good.size());
    CHECK(d.decode(two.data() + f.consumed, two.size() - f.consumed, f) && f.consumed == good.size());
    // a CRC-protected header is 9 bytes
    BitWriter w;
    w.put(0, 3), w.put(0, 4);
    put_channel(w, c, sfi, false);
    w.put(7, 3);
    const auto crc = adts(w, sfi, 1, true);
    CHECK(crc.size() == good.size() + 2 && d.decode(crc.data(), crc.size(), f) && f.channels == 1);
    // refusals
    auto bad = good;
    bad[0] = 0;
    CHECK(!d.decode(bad.data(), bad.size(), f));
    CHECK(!d.decode(good.data(), 5, f));
    CHECK(!d.decode(good.data(), good.size() - 1, f));  // the frame length says more than is there
    CHECK(!d.decode(adts(w, sfi, 1, false, 3).data(), good.size(), f));  // long-term prediction object type
    CHECK(!d.decode(adts(w, sfi, 1, false, 1, 1).data(), good.size(), f));
    CHECK(!d.decode(adts(w, 13, 1).data(), good.size(), f));
    CHECK(std::strlen(d.error()) > 0);
    // a truncated element body fails and the decoder keeps working
    auto cut = good;
    cut.resize(12);
    cut[3] = uint8_t(cut[3] & ~3), cut[4] = 1, cut[5] = uint8_t(4 << 5 | 0x1F);  // frame length 12
    CHECK(!d.decode(cut.data(), cut.size(), f));
    CHECK(d.decode(good.data(), good.size(), f));
    // predictor_data_present in ics_info
    BitWriter p;
    p.put(0, 3), p.put(0, 4), p.put(120, 8), p.put(0, 1), p.put(0, 2), p.put(0, 1), p.put(20, 6), p.put(1, 1);
    CHECK(!d.decode(adts(p, sfi, 1).data(), adts(p, sfi, 1).size(), f));
    // codebook 12 is reserved, coupling channels are not decoded, a third channel is refused
    Ch r12 = c;
    r12.cb[0][0] = 12;
    CHECK(!decode_one(d, sce_frame(r12, sfi)).ok);
    BitWriter cc;
    cc.put(2, 3), cc.put(0, 4), cc.put(0, 20);
    CHECK(!d.decode(adts(cc, sfi, 1).data(), adts(cc, sfi, 1).size(), f));
    BitWriter three;
    for (int i = 0; i < 3; i++) {
        three.put(0, 3), three.put(uint32_t(i), 4);
        put_channel(three, c, sfi, false);
    }
    three.put(7, 3);
    CHECK(!d.decode(adts(three, sfi, 1).data(), adts(three, sfi, 1).size(), f));
}

void test_skipped_elements() {
    // data stream, fill and program config elements before the audio are skipped
    const int sfi = 4;
    Ch c = random_long(1, 20, 150, sfi);
    BitWriter w;
    w.put(4, 3), w.put(0, 4), w.put(0, 1), w.put(3, 8), w.put(0xAB, 8), w.put(0xCD, 8), w.put(0xEF, 8);  // DSE with 3 bytes
    w.put(6, 3), w.put(15, 4), w.put(3, 8);                                                               // FIL: 15 + 3 - 1 = 17 bytes
    for (int i = 0; i < 17; i++) w.put(0xA5, 8);
    w.put(5, 3), w.put(0, 4), w.put(1, 2), w.put(uint32_t(sfi), 4), w.put(1, 4), w.put(0, 4), w.put(0, 4), w.put(0, 2), w.put(0, 3), w.put(0, 4), w.put(0, 3);
    w.put(1, 1), w.put(0, 4);  // front element: cpe flag + tag
    // byte align, then a 3 byte comment
    while (w.nbits % 8) w.put(0, 1);
    w.put(3, 8), w.put('a', 8), w.put('b', 8), w.put('c', 8);
    w.put(0, 3), w.put(0, 4);
    put_channel(w, c, sfi, false);
    w.put(7, 3);
    Decoder d;
    const auto r = decode_one(d, adts(w, sfi, 1));
    RefChannel ref;
    CHECK(r.ok);
    if (r.ok) CHECK(max_diff(r.f, 0, ref.frame(spectrum_of(c, sfi), 0, 0)) <= 0.52);
}

void test_clipping() {
    const int sfi = 4;
    Ch c = random_long(1, 20, 210, sfi);  // far too loud
    Decoder d;
    const auto r = decode_one(d, sce_frame(c, sfi));
    CHECK(r.ok);
    int hi = 0, lo = 0;
    for (int16_t v : r.f.pcm) hi += v == 32767, lo += v == -32768;
    CHECK(hi > 0 && lo > 0);
}


// ---- the DSP binary pipe ---------------------------------------------------------------------------------------------------------------------

struct NoDspMemory : ctrhle::DspMemory {
    bool read(uint32_t, void*, uint32_t) override { return false; }
    bool write(uint32_t, const void*, uint32_t) override { return false; }
};

struct PipeRig {
    NoDspMemory mem;
    ctrhle::DspModel dsp{mem};
    std::vector<uint8_t> fcram = std::vector<uint8_t>(0x100000);
    size_t interrupts = 0;
    PipeRig() {
        dsp.read_physical = [this](uint32_t p, void* d, uint32_t n) { return p >= 0x20000000 && uint64_t(p) - 0x20000000 + n <= fcram.size() && (std::memcpy(d, &fcram[p - 0x20000000], n), true); };
        dsp.write_physical = [this](uint32_t p, const void* s, uint32_t n) { return p >= 0x20000000 && uint64_t(p) - 0x20000000 + n <= fcram.size() && (std::memcpy(&fcram[p - 0x20000000], s, n), true); };
        dsp.on_interrupt = [this](ctrhle::dsp::InterruptType, ctrhle::dsp::PipeId p) { interrupts += p == ctrhle::dsp::PipeId::Binary; };
    }
    static void p32(uint8_t* b, uint32_t v) { std::memcpy(b, &v, 4); }  // little endian host assumed by the test, as elsewhere
    // sends a 32-byte message and returns the DSP's reply
    std::vector<uint8_t> send(uint16_t codec, uint16_t cmd, uint32_t src = 0, uint32_t size = 0, uint32_t d0 = 0, uint32_t d1 = 0) {
        uint8_t m[32] = {};
        m[0] = uint8_t(codec), m[2] = uint8_t(cmd);
        p32(m + 8, src), p32(m + 12, size), p32(m + 16, d0), p32(m + 20, d1);
        dsp.pipe_write(ctrhle::dsp::PipeId::Binary, m, 32);
        return dsp.pipe_read(3, 32);
    }
    static uint32_t u32(const std::vector<uint8_t>& v, size_t at) { uint32_t x; std::memcpy(&x, &v[at], 4); return x; }
    std::vector<int16_t> pcm(uint32_t paddr, size_t n) const {
        std::vector<int16_t> v(n);
        std::memcpy(v.data(), &fcram[paddr - 0x20000000], n * 2);
        return v;
    }
};

void test_binary_pipe_decode() {
    const int sfi = 4;  // 44100 Hz
    const uint32_t kSrc = 0x20001000, kD0 = 0x20010000, kD1 = 0x20020000;
    Ch a = random_long(2, 40, 150, sfi), b = random_long(3, 40, 150, sfi);
    const auto fa = sce_frame(a, sfi), fb = sce_frame(b, sfi);
    // the same two frames through a decoder of our own
    Decoder ref;
    Frame ra, rb, ra2;
    CHECK(ref.decode(fa.data(), fa.size(), ra) && ref.decode(fb.data(), fb.size(), rb));
    CHECK(ref.decode(fa.data(), fa.size(), ra2));

    PipeRig r;
    std::vector<uint8_t> tapped;
    r.dsp.on_aac_request = [&tapped](const uint8_t* d, uint32_t n) { tapped.insert(tapped.end(), d, d + n); };
    auto init = r.send(1, 0);
    CHECK_EQ(init.size(), size_t(32));
    CHECK_EQ(init[4], 0);
    CHECK_EQ(r.interrupts, size_t(1));
    // both frames in one request: 2048 samples on channel 0, the response says rate enum 1 (44100), one channel, the request's size, 2048 samples
    std::vector<uint8_t> two = fa;
    two.insert(two.end(), fb.begin(), fb.end());
    std::memcpy(&r.fcram[0x1000], two.data(), two.size());
    auto resp = r.send(1, 1, kSrc, uint32_t(two.size()), kD0, kD1);
    CHECK_EQ(resp.size(), size_t(32));
    CHECK_EQ(resp[0], 1);
    CHECK_EQ(resp[2], 1);
    CHECK_EQ(resp[4], 0);
    CHECK_EQ(PipeRig::u32(resp, 8), 1u);
    CHECK_EQ(PipeRig::u32(resp, 12), 1u);
    CHECK_EQ(PipeRig::u32(resp, 16), uint32_t(two.size()));
    CHECK_EQ(PipeRig::u32(resp, 28), 2048u);
    auto out = r.pcm(kD0, 2048);
    CHECK(std::equal(ra.pcm.begin(), ra.pcm.end(), out.begin()) && std::equal(rb.pcm.begin(), rb.pcm.end(), out.begin() + 1024));
    CHECK_EQ(r.dsp.aac_frames(), uint64_t(2));
    CHECK(tapped == two);  // the debugging tap saw the request's data
    // the next request continues the overlap (a third frame) ...
    std::memcpy(&r.fcram[0x1000], fa.data(), fa.size());
    resp = r.send(1, 1, kSrc, uint32_t(fa.size()), kD0, kD1);
    CHECK_EQ(resp[4], 0);
    out = r.pcm(kD0, 1024);
    CHECK(std::equal(ra2.pcm.begin(), ra2.pcm.end(), out.begin()));
    // ... until an init request makes the decoder start over
    r.send(1, 0);
    r.send(1, 1, kSrc, uint32_t(fa.size()), kD0, kD1);
    out = r.pcm(kD0, 1024);
    CHECK(std::equal(ra.pcm.begin(), ra.pcm.end(), out.begin()));
    // shutdown and the state commands are echoed with success
    for (uint16_t cmd : {2, 3, 4}) CHECK_EQ(r.send(1, cmd)[4], 0);

    // a stereo frame: left to the first destination, right to the second; the sampling rate enum of 8000 Hz is 8
    Ch l = random_long(2, 30, 150, 11), rr = random_long(3, 30, 148, 11);
    const auto st = cpe_frame(l, rr, 11, 0);
    Decoder sref;
    Frame rs;
    CHECK(sref.decode(st.data(), st.size(), rs));
    std::memcpy(&r.fcram[0x1000], st.data(), st.size());
    r.send(1, 0);
    resp = r.send(1, 1, kSrc, uint32_t(st.size()), kD0, kD1);
    CHECK_EQ(resp[4], 0);
    CHECK_EQ(PipeRig::u32(resp, 8), 8u);
    CHECK_EQ(PipeRig::u32(resp, 12), 2u);
    CHECK_EQ(PipeRig::u32(resp, 28), 1024u);
    auto left = r.pcm(kD0, 1024), right = r.pcm(kD1, 1024);
    bool same = true;
    for (size_t i = 0; i < 1024; i++) same = same && left[i] == rs.pcm[2 * i] && right[i] == rs.pcm[2 * i + 1];
    CHECK(same);
}

void test_binary_pipe_failures() {
    const int sfi = 4;
    Ch a = random_long(2, 40, 150, sfi);
    const auto fa = sce_frame(a, sfi);
    PipeRig r;
    r.send(1, 0);
    std::memcpy(&r.fcram[0x1000], fa.data(), fa.size());
    // data that is not ADTS
    std::vector<uint8_t> junk(100, 0x55);
    std::memcpy(&r.fcram[0x3000], junk.data(), junk.size());
    auto resp = r.send(1, 1, 0x20003000, 100, 0x20010000, 0x20020000);
    CHECK_EQ(resp[4], 1);
    CHECK_EQ(r.dsp.aac_errors(), uint64_t(1));
    CHECK(r.dsp.aac_last_error().size() > 0);
    // addresses outside of memory
    CHECK_EQ(r.send(1, 1, 0x10000000, 100, 0x20010000, 0x20020000)[4], 1);
    CHECK_EQ(r.send(1, 1, 0x20001000, uint32_t(fa.size()), 0x30000000, 0)[4], 1);
    CHECK_EQ(r.send(1, 1, 0x20001000, 0, 0x20010000, 0)[4], 1);
    // a sampling rate the DSP has no enum for (96000 Hz)
    Ch hi = random_long(2, 40, 150, 0);
    const auto f96 = sce_frame(hi, 0);
    std::memcpy(&r.fcram[0x2000], f96.data(), f96.size());
    CHECK_EQ(r.send(1, 1, 0x20002000, uint32_t(f96.size()), 0x20010000, 0)[4], 1);
    // a good frame followed by padding that is not a frame decodes the frame
    std::vector<uint8_t> padded = fa;
    padded.resize(fa.size() + 40, 0);
    std::memcpy(&r.fcram[0x4000], padded.data(), padded.size());
    resp = r.send(1, 1, 0x20004000, uint32_t(padded.size()), 0x20010000, 0);
    CHECK_EQ(resp[4], 0);
    CHECK_EQ(PipeRig::u32(resp, 28), 1024u);
    // AAC encoding and unknown codecs or commands are answered with an error
    CHECK_EQ(r.send(2, 1)[4], 1);
    CHECK_EQ(r.send(3, 0)[4], 1);
    CHECK_EQ(r.send(1, 9)[4], 1);
    // without access to memory every decode request is an error
    ctrhle::DspModel bare(r.mem);
    uint8_t m[32] = {1, 0, 1, 0};
    bare.pipe_write(ctrhle::dsp::PipeId::Binary, m, 32);
    CHECK_EQ(bare.pipe_read(3, 32)[4], 1);
}

}  // namespace

int main() {
    test_tables();
    test_imdct();
    test_codebooks_and_overlap();
    test_sampling_rates();
    test_window_sequences();
    test_sections_with_escape_lengths();
    test_pulse();
    test_tns();
    test_stereo();
    test_noise_substitution();
    test_errors();
    test_skipped_elements();
    test_clipping();
    test_binary_pipe_decode();
    test_binary_pipe_failures();
    return check_result();
}
