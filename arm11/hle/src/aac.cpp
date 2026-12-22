// SPDX-License-Identifier: GPL-3.0-or-later
// AAC-LC decoder, see ctrhle/aac.hpp. Clause numbers refer to ISO/IEC 14496-3 subpart 4 (general audio).
#include "ctrhle/aac.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <string>

#include "aac_tables.hpp"

namespace ctrhle::aac {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kLong = 1024, kShort = 128;
constexpr int kMaxChannels = 2;
constexpr int kMaxSfb = 64;
enum Window { OnlyLong = 0, LongStart = 1, EightShort = 2, LongStop = 3 };
enum { ID_SCE, ID_CPE, ID_CCE, ID_LFE, ID_DSE, ID_PCE, ID_FIL, ID_END };
constexpr int ZERO_HCB = 0, NOISE_HCB = 13, INTENSITY_HCB2 = 14, INTENSITY_HCB = 15;

struct Error {
    const char* what;
};
[[noreturn]] void fail(const char* what) { throw Error{what}; }

// ---- bit reader ---------------------------------------------------------------------------------------------------------------------------

struct Bits {
    const uint8_t* d;
    size_t nbits, pos = 0;
    Bits(const uint8_t* data, size_t bytes) : d(data), nbits(bytes * 8) {}
    uint32_t get(unsigned n) {
        if (n == 0) return 0;
        if (pos + n > nbits) fail("bitstream ends inside an element");
        uint32_t v = 0;
        while (n) {
            const unsigned off = unsigned(pos & 7), take = std::min(8 - off, n);
            v = v << take | ((d[pos >> 3] >> (8 - off - take)) & ((1u << take) - 1));
            pos += take, n -= take;
        }
        return v;
    }
    bool bit() { return get(1) != 0; }
    void align() { pos = (pos + 7) & ~size_t(7); }
};

// ---- Huffman ------------------------------------------------------------------------------------------------------------------------------

// A binary trie: child[2 * node + bit] is 0 (no code), a node index > 0 or -(symbol + 1).
struct Trie {
    std::vector<int32_t> child = std::vector<int32_t>(2, 0);
    void add(uint32_t code, unsigned len, int sym) {
        uint32_t node = 0;
        for (unsigned i = len; i-- > 0;) {
            const uint32_t b = code >> i & 1, slot = node * 2 + b;
            if (i == 0) {
                child[slot] = -(sym + 1);
            } else {
                if (child[slot] <= 0) {
                    child[slot] = int32_t(child.size() / 2);
                    child.resize(child.size() + 2, 0);
                }
                node = uint32_t(child[slot]);
            }
        }
    }
    int decode(Bits& b) const {
        uint32_t node = 0;
        for (;;) {
            const int32_t c = child[node * 2 + b.get(1)];
            if (c < 0) return -c - 1;
            if (c == 0) fail("invalid Huffman code");
            node = uint32_t(c);
        }
    }
};

struct BookShape {
    int dim, mod, off;
    bool is_unsigned;
};
// Codebooks 1 to 11: the tuple of entry i is its digits in base `mod`, first value most significant, plus `off`.
constexpr BookShape kShapes[11] = {{4, 3, -1, false}, {4, 3, -1, false}, {4, 3, 0, true}, {4, 3, 0, true}, {2, 9, -4, false}, {2, 9, -4, false},
                                   {2, 8, 0, true},   {2, 8, 0, true},   {2, 13, 0, true}, {2, 13, 0, true}, {2, 17, 0, true}};

struct Tables {
    Trie spectral[11], scalefactor;
    float pow43[8192];
    float sfgain[256];  // 2^((sf - 100) / 4)
    std::vector<float> sine_long, sine_short, kbd_long, kbd_short;
    Tables() {
        for (int i = 0; i < 11; i++)
            for (int s = 0; s < kSpectralBooks[i].size; s++) spectral[i].add(kSpectralBooks[i].codes[s], kSpectralBooks[i].bits[s], s);
        for (int s = 0; s < 121; s++) scalefactor.add(kScalefactorCode[s], kScalefactorBits[s], s);
        for (int i = 0; i < 8192; i++) pow43[i] = float(std::pow(double(i), 4.0 / 3.0));
        for (int i = 0; i < 256; i++) sfgain[i] = float(std::exp2(0.25 * (i - 100)));
        sine_long = sine(2 * kLong), sine_short = sine(2 * kShort);
        kbd_long = kbd(2 * kLong, 4), kbd_short = kbd(2 * kShort, 6);
    }
    static std::vector<float> sine(uint32_t n) {
        std::vector<float> w(n);
        for (uint32_t i = 0; i < n; i++) w[i] = float(std::sin(kPi / n * (i + 0.5)));
        return w;
    }
    static double bessel_i0(double x) {
        double sum = 1, term = 1;
        for (int k = 1; k < 60; k++) term *= (x / (2 * k)) * (x / (2 * k)), sum += term;
        return sum;
    }
    // 4.6.11.3.2: kernel W'[n] = I0(pi alpha sqrt(1 - (2n / (N / 2) - 1)^2)), 0 <= n <= N / 2
    static std::vector<float> kbd(uint32_t n, double alpha) {
        const uint32_t h = n / 2;
        std::vector<double> k(h + 1), cum(h + 1);
        double acc = 0;
        for (uint32_t i = 0; i <= h; i++) {
            const double r = 2.0 * i / h - 1;
            k[i] = bessel_i0(kPi * alpha * std::sqrt(std::max(0.0, 1 - r * r)));
            acc += k[i], cum[i] = acc;
        }
        std::vector<float> w(n);
        for (uint32_t i = 0; i < h; i++) w[i] = float(std::sqrt(cum[i] / acc)), w[n - 1 - i] = w[i];
        return w;
    }
};
const Tables& tables() {
    static const Tables t;
    return t;
}

// ---- IMDCT --------------------------------------------------------------------------------------------------------------------------------

struct Fft {
    uint32_t n;
    std::vector<std::complex<float>> tw, pre;
    std::vector<uint32_t> rev;
    explicit Fft(uint32_t m) : n(m / 2), tw(n / 2), pre(n), rev(n) {
        for (uint32_t i = 0; i < n / 2; i++) tw[i] = std::polar(1.0f, float(-2 * kPi * i / n));
        for (uint32_t i = 0; i < n; i++) pre[i] = std::polar(1.0f, float(-kPi * (8.0 * i + 1) / (8.0 * m)));
        unsigned bits = 0;
        while ((1u << bits) < n) bits++;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t r = 0;
            for (unsigned b = 0; b < bits; b++) r |= (i >> b & 1u) << (bits - 1 - b);
            rev[i] = r;
        }
    }
    void run(std::complex<float>* a) const {
        for (uint32_t i = 0; i < n; i++)
            if (i < rev[i]) std::swap(a[i], a[rev[i]]);
        for (uint32_t len = 2; len <= n; len <<= 1) {
            const uint32_t step = n / len;
            for (uint32_t i = 0; i < n; i += len)
                for (uint32_t j = 0; j < len / 2; j++) {
                    const std::complex<float> u = a[i + j], v = a[i + j + len / 2] * tw[j * step];
                    a[i + j] = u + v, a[i + j + len / 2] = u - v;
                }
        }
    }
};

}  // namespace

void imdct(const float* spec, uint32_t m, float* out) {
    static const Fft fft_long(kLong), fft_short(kShort);
    const Fft& f = m == kLong ? fft_long : fft_short;
    const uint32_t h = m / 2;
    std::complex<float> c[kLong / 2];
    // DCT-IV of the m coefficients through an m / 2 point complex FFT
    for (uint32_t i = 0; i < h; i++) c[i] = std::complex<float>(spec[2 * i], spec[m - 1 - 2 * i]) * f.pre[i];
    f.run(c);
    float y[kLong];
    for (uint32_t k = 0; k < h; k++) {
        const std::complex<float> u = c[k] * f.pre[k];
        y[2 * k] = u.real(), y[m - 1 - 2 * k] = -u.imag();
    }
    // x[n] = y[n + m/2] for the first quarter, then the odd/even extension of the DCT-IV kernel
    const float s = 1.0f / float(m);
    for (uint32_t n = 0; n < h; n++) out[n] = y[n + h] * s;
    for (uint32_t n = h; n < 3 * h; n++) out[n] = -y[3 * h - 1 - n] * s;
    for (uint32_t n = 3 * h; n < 2 * m; n++) out[n] = -y[n - 3 * h] * s;
}

namespace {

// ---- syntax elements ----------------------------------------------------------------------------------------------------------------------

struct TnsFilter {
    int length = 0, order = 0, direction = 0;
    float lpc[20 + 1];
};
struct Ics {
    int window_sequence = OnlyLong, window_shape = 0, max_sfb = 0, num_groups = 1;
    int group_len[8] = {1};
    bool is_short() const { return window_sequence == EightShort; }
    int num_windows() const { return is_short() ? 8 : 1; }
    uint8_t cb[8][kMaxSfb];
    int sf[8][kMaxSfb];  // scalefactor, noise energy (cb 13) or intensity position (cb 14, 15)
    int pulse_n = 0, pulse_start = 0, pulse_off[4], pulse_amp[4];
    bool tns_present = false;
    int tns_nfilt[8] = {};
    TnsFilter tns[8][3];
};

}  // namespace

struct Decoder::Impl {
    // persistent state
    float overlap[kMaxChannels][kLong] = {};
    int prev_shape[kMaxChannels] = {};
    uint32_t rng = 0x1f2e3d4c;
    std::string err;

    // per frame
    uint32_t sf_index = 0;
    SwbTable swb_long{}, swb_short{};
    int tns_max_long = 0, tns_max_short = 0;
    int nch = 0;
    float spec[kMaxChannels][kLong];
    int32_t q[kLong];
    Ics ics[kMaxChannels];
    bool ms_present[8][kMaxSfb];
    int ms_mask_present = 0;

    void reset() {
        std::memset(overlap, 0, sizeof overlap);
        std::fill(std::begin(prev_shape), std::end(prev_shape), 0);
        rng = 0x1f2e3d4c;
    }

    const uint16_t* offsets(const Ics& ic) const { return ic.is_short() ? swb_short.offsets : swb_long.offsets; }
    int num_swb(const Ics& ic) const { return ic.is_short() ? swb_short.bands : swb_long.bands; }

    void read_ics_info(Bits& b, Ics& ic) {
        if (b.bit()) fail("reserved bit set in ics_info");
        ic.window_sequence = int(b.get(2));
        ic.window_shape = int(b.get(1));
        if (ic.is_short()) {
            ic.max_sfb = int(b.get(4));
            const uint32_t grouping = b.get(7);
            ic.num_groups = 1, ic.group_len[0] = 1;
            for (int i = 0; i < 7; i++) {
                if (grouping >> (6 - i) & 1) ic.group_len[ic.num_groups - 1]++;
                else ic.group_len[ic.num_groups++] = 1;
            }
        } else {
            ic.max_sfb = int(b.get(6));
            ic.num_groups = 1, ic.group_len[0] = 1;
            if (b.bit()) fail("predictor data (main profile / long-term prediction) is not supported");
        }
        if (ic.max_sfb > num_swb(ic)) fail("max_sfb beyond the scalefactor bands of the sampling rate");
    }

    // 4.4.2.5 section_data, 4.4.2.6 scale_factor_data
    void read_sections_and_scalefactors(Bits& b, Ics& ic, int global_gain) {
        const Tables& t = tables();
        const unsigned len_bits = ic.is_short() ? 3 : 5, esc = (1u << len_bits) - 1;
        for (int g = 0; g < ic.num_groups; g++) {
            int k = 0;
            while (k < ic.max_sfb) {
                const int cb = int(b.get(4));
                if (cb == 12) fail("reserved codebook 12");
                int len = 0;
                uint32_t incr;
                do {
                    incr = b.get(len_bits);
                    len += int(incr);
                } while (incr == esc);
                if (k + len > ic.max_sfb) fail("section runs past max_sfb");
                for (int s = k; s < k + len; s++) ic.cb[g][s] = uint8_t(cb);
                k += len;
            }
            for (int s = ic.max_sfb; s < kMaxSfb; s++) ic.cb[g][s] = 0;
        }
        int sf = global_gain, noise = global_gain - 90, is_pos = 0;
        bool noise_first = true;
        for (int g = 0; g < ic.num_groups; g++)
            for (int s = 0; s < ic.max_sfb; s++) {
                const int cb = ic.cb[g][s];
                ic.sf[g][s] = 0;
                if (cb == ZERO_HCB) continue;
                if (cb == INTENSITY_HCB || cb == INTENSITY_HCB2) {
                    is_pos += t.scalefactor.decode(b) - 60;
                    ic.sf[g][s] = is_pos;
                } else if (cb == NOISE_HCB) {
                    if (noise_first) noise += int(b.get(9)) - 256, noise_first = false;
                    else noise += t.scalefactor.decode(b) - 60;
                    ic.sf[g][s] = noise;
                } else {
                    sf += t.scalefactor.decode(b) - 60;
                    if (sf < 0 || sf > 255) fail("scalefactor out of range");
                    ic.sf[g][s] = sf;
                }
            }
    }

    void read_pulse(Bits& b, Ics& ic) {
        ic.pulse_n = int(b.get(2)) + 1;
        ic.pulse_start = int(b.get(6));
        for (int i = 0; i < ic.pulse_n; i++) ic.pulse_off[i] = int(b.get(5)), ic.pulse_amp[i] = int(b.get(4));
        if (ic.is_short()) fail("pulse data in a short window");
        if (ic.pulse_start >= swb_long.bands) fail("pulse start band out of range");
    }

    void read_tns(Bits& b, Ics& ic) {
        const bool sh = ic.is_short();
        for (int w = 0; w < ic.num_windows(); w++) {
            ic.tns_nfilt[w] = int(b.get(sh ? 1 : 2));
            if (!ic.tns_nfilt[w]) continue;
            const int coef_res = int(b.get(1));
            for (int f = 0; f < ic.tns_nfilt[w]; f++) {
                TnsFilter& tf = ic.tns[w][f];
                tf.length = int(b.get(sh ? 4 : 6));
                tf.order = int(b.get(sh ? 3 : 5));
                if (tf.order > 20) fail("TNS order too large");
                tf.direction = 0;
                if (!tf.order) continue;
                tf.direction = int(b.get(1));
                const int compress = int(b.get(1));
                const int res_bits = coef_res + 3, bits = res_bits - compress;
                float parcor[20];
                // 4.6.9.3: the coefficient (`bits` wide, coef_compress drops the top bit) is a signed integer v, the reflection coefficient is sin(v / q)
                const double iq = ((1 << (res_bits - 1)) - 0.5) / (kPi / 2), iq_m = ((1 << (res_bits - 1)) + 0.5) / (kPi / 2);
                for (int i = 0; i < tf.order; i++) {
                    const int raw = int(b.get(unsigned(bits)));
                    const int v = raw >= (1 << (bits - 1)) ? raw - (1 << bits) : raw;  // two's complement in `bits` bits
                    parcor[i] = float(std::sin(v / (v >= 0 ? iq : iq_m)));
                }
                // step-up recursion from reflection coefficients to the direct form filter 1 + a1 z^-1 + ...
                float a[21] = {1}, n[21];
                for (int m = 1; m <= tf.order; m++) {
                    for (int i = 1; i < m; i++) n[i] = a[i] + parcor[m - 1] * a[m - i];
                    for (int i = 1; i < m; i++) a[i] = n[i];
                    a[m] = parcor[m - 1];
                }
                for (int i = 0; i <= tf.order; i++) tf.lpc[i] = a[i];
            }
        }
    }

    // Reads the escape sequence of codebook 11 (4.6.3.3).
    static int read_escape(Bits& b) {
        unsigned n = 4;
        while (b.bit()) {
            if (++n > 12) fail("escape sequence too long");
        }
        return int(b.get(n)) + (1 << n);
    }

    // Quantised values of one band of a window group: `count` values, window-major (`width` values of the first window, then the next):
    // value k goes to qq[base[k / width] + k % width].
    void read_band(Bits& b, int cb, int32_t* qq, int count, int width, const int* base) {
        const Tables& t = tables();
        const BookShape& sh = kShapes[cb - 1];
        for (int k = 0; k < count; k += sh.dim) {
            int idx = t.spectral[cb - 1].decode(b), v[4];
            for (int i = sh.dim - 1; i >= 0; i--) v[i] = idx % sh.mod + sh.off, idx /= sh.mod;
            if (sh.is_unsigned)
                for (int i = 0; i < sh.dim; i++)
                    if (v[i] && b.bit()) v[i] = -v[i];
            if (cb == 11)
                for (int i = 0; i < 2; i++)
                    if (std::abs(v[i]) == 16) v[i] = v[i] < 0 ? -read_escape(b) : read_escape(b);
            for (int i = 0; i < sh.dim; i++) qq[base[(k + i) / width] + (k + i) % width] = v[i];
        }
    }

    // 4.4.2.7 spectral_data into `qq` (8 windows of 128, or 1024), zero for bands without data
    void read_spectrum(Bits& b, const Ics& ic, int32_t* qq) {
        std::memset(qq, 0, sizeof(int32_t) * kLong);
        const uint16_t* off = offsets(ic);
        int win0 = 0;
        for (int g = 0; g < ic.num_groups; g++) {
            const int len = ic.group_len[g];
            for (int s = 0; s < ic.max_sfb; s++) {
                const int cb = ic.cb[g][s];
                if (cb == ZERO_HCB || cb >= NOISE_HCB) continue;
                const int width = off[s + 1] - off[s];
                int base[8];
                for (int w = 0; w < len; w++) base[w] = (ic.is_short() ? (win0 + w) * int(kShort) : 0) + off[s];
                read_band(b, cb, qq, width * len, width, base);
            }
            win0 += len;
        }
    }

    // 4.4.2.1 individual_channel_stream
    void read_channel(Bits& b, Ics& ic, bool common_window, int ch) {
        const int global_gain = int(b.get(8));
        if (!common_window) read_ics_info(b, ic);
        read_sections_and_scalefactors(b, ic, global_gain);
        ic.pulse_n = 0, ic.tns_present = false;
        if (b.bit()) read_pulse(b, ic);
        if (b.bit()) ic.tns_present = true, read_tns(b, ic);
        if (b.bit()) fail("gain control data (SSR profile) is not supported");
        read_spectrum(b, ic, q);
        if (ic.pulse_n) {
            const uint16_t* off = swb_long.offsets;
            int k = off[ic.pulse_start];
            for (int i = 0; i < ic.pulse_n; i++) {
                k += ic.pulse_off[i];
                if (k >= int(kLong)) fail("pulse position out of range");
                q[k] += q[k] > 0 ? ic.pulse_amp[i] : -ic.pulse_amp[i];
            }
        }
        dequantize(ic, spec[ch]);
    }

    // 4.6.2 inverse quantisation and 4.6.13 noise substitution
    void dequantize(const Ics& ic, float* out) {
        const Tables& t = tables();
        const uint16_t* off = offsets(ic);
        std::memset(out, 0, sizeof(float) * kLong);
        int win0 = 0;
        for (int g = 0; g < ic.num_groups; g++) {
            for (int s = 0; s < ic.max_sfb; s++) {
                const int cb = ic.cb[g][s];
                if (cb == ZERO_HCB || cb > NOISE_HCB) continue;
                const int width = off[s + 1] - off[s];
                for (int w = win0; w < win0 + ic.group_len[g]; w++) {
                    float* o = out + (ic.is_short() ? w * int(kShort) : 0) + off[s];
                    const int32_t* qq = q + (ic.is_short() ? w * int(kShort) : 0) + off[s];
                    if (cb == NOISE_HCB) {
                        double energy = 0;
                        for (int i = 0; i < width; i++) {
                            rng = rng * 1664525u + 1013904223u;
                            o[i] = float(int32_t(rng));
                            energy += double(o[i]) * double(o[i]);
                        }
                        if (energy <= 0) continue;
                        // total energy of the band is 2^(noise_nrg / 2): see ADR 0005
                        const float scale = float(std::exp2(0.25 * ic.sf[g][s]) / std::sqrt(energy));
                        for (int i = 0; i < width; i++) o[i] *= scale;
                        continue;
                    }
                    const float gain = t.sfgain[ic.sf[g][s]];
                    for (int i = 0; i < width; i++) {
                        const int32_t v = qq[i];
                        const uint32_t a = uint32_t(std::abs(v));
                        if (a >= 8192) fail("quantised value too large");
                        o[i] = (v < 0 ? -t.pow43[a] : t.pow43[a]) * gain;
                    }
                }
            }
            win0 += ic.group_len[g];
        }
    }

    // 4.6.8 stereo: M/S then intensity, on the dequantised spectra of a channel pair that share their window layout
    void stereo(const Ics& a, const Ics& r, float* sl, float* sr) {
        const uint16_t* off = offsets(a);
        int win0 = 0;
        for (int g = 0; g < a.num_groups; g++) {
            for (int s = 0; s < a.max_sfb; s++) {
                const int cb0 = a.cb[g][s], cb1 = r.cb[g][s];
                const bool ms = ms_mask_present && ms_present[g][s];
                const int width = off[s + 1] - off[s];
                for (int w = win0; w < win0 + a.group_len[g]; w++) {
                    const int at = (a.is_short() ? w * int(kShort) : 0) + off[s];
                    float* l = sl + at;
                    float* rr = sr + at;
                    if (cb1 == INTENSITY_HCB || cb1 == INTENSITY_HCB2) {
                        float scale = float(std::exp2(-0.25 * r.sf[g][s]));
                        if (cb1 == INTENSITY_HCB2) scale = -scale;
                        if (ms) scale = -scale;
                        for (int i = 0; i < width; i++) rr[i] = l[i] * scale;
                    } else if (ms && cb0 < NOISE_HCB && cb1 < NOISE_HCB) {
                        for (int i = 0; i < width; i++) {
                            const float m = l[i], sd = rr[i];
                            l[i] = m + sd, rr[i] = m - sd;
                        }
                    }
                }
            }
            win0 += a.group_len[g];
        }
    }

    // 4.6.9 temporal noise shaping: an all-pole filter over the bands the filter covers, from the top band down
    void apply_tns(const Ics& ic, float* sp) {
        const bool sh = ic.is_short();
        const uint16_t* off = offsets(ic);
        const int nbands = num_swb(ic), tmax = sh ? tns_max_short : tns_max_long;
        for (int w = 0; w < ic.num_windows(); w++) {
            int bottom = nbands;
            for (int f = 0; f < ic.tns_nfilt[w]; f++) {
                const TnsFilter& tf = ic.tns[w][f];
                const int top = bottom;
                bottom = std::max(top - tf.length, 0);
                if (!tf.order) continue;
                const int start = off[std::min({bottom, tmax, ic.max_sfb})], end = off[std::min({top, tmax, ic.max_sfb})];
                const int size = end - start;
                if (size <= 0) continue;
                float* x = sp + (sh ? w * int(kShort) : 0);
                const int inc = tf.direction ? -1 : 1;
                int pos = tf.direction ? end - 1 : start;
                for (int m = 0; m < size; m++, pos += inc) {
                    float y = x[pos];
                    const int lim = std::min(m, tf.order);
                    for (int i = 1; i <= lim; i++) y -= tf.lpc[i] * x[pos - i * inc];
                    x[pos] = y;
                }
            }
        }
    }

    // 4.6.11 filterbank: windowing, IMDCT and overlap-add. Returns the 1024 output samples of the channel.
    void filterbank(int ch, const Ics& ic, float* out) {
        const Tables& t = tables();
        const std::vector<float>& wl_prev = prev_shape[ch] ? t.kbd_long : t.sine_long;
        const std::vector<float>& wl_cur = ic.window_shape ? t.kbd_long : t.sine_long;
        const std::vector<float>& ws_prev = prev_shape[ch] ? t.kbd_short : t.sine_short;
        const std::vector<float>& ws_cur = ic.window_shape ? t.kbd_short : t.sine_short;
        float buf[2 * kLong];
        if (ic.is_short()) {
            std::memset(buf, 0, sizeof buf);
            float x[2 * kShort];
            for (int w = 0; w < 8; w++) {
                imdct(spec[ch] + w * kShort, kShort, x);
                float* d = buf + 448 + 128 * w;
                for (uint32_t n = 0; n < 2 * kShort; n++) {
                    const float win = n < kShort ? (w == 0 ? ws_prev : ws_cur)[n] : ws_cur[n];
                    d[n] += x[n] * win;
                }
            }
        } else {
            imdct(spec[ch], kLong, buf);
            for (uint32_t n = 0; n < 2 * kLong; n++) {
                float win;
                if (ic.window_sequence == OnlyLong) win = n < kLong ? wl_prev[n] : wl_cur[n];
                else if (ic.window_sequence == LongStart) win = n < kLong ? wl_prev[n] : n < 1472 ? 1.0f : n < 1600 ? ws_cur[n - 1472 + 128] : 0.0f;
                else win = n < 448 ? 0.0f : n < 576 ? ws_prev[n - 448] : n < kLong ? 1.0f : wl_cur[n];
                buf[n] *= win;
            }
        }
        for (uint32_t i = 0; i < kLong; i++) out[i] = buf[i] + overlap[ch][i], overlap[ch][i] = buf[kLong + i];
        prev_shape[ch] = ic.window_shape;
    }

    // 4.4.2 raw_data_block: fills out.pcm with `nch` interleaved channels
    void raw_data_block(Bits& b, std::vector<float>* chans) {
        nch = 0;
        for (;;) {
            const int id = int(b.get(3));
            if (id == ID_END) break;
            switch (id) {
                case ID_SCE:
                case ID_LFE: {
                    b.get(4);
                    if (nch + 1 > kMaxChannels) fail("more than two channels");
                    read_channel(b, ics[nch], false, nch);
                    finish_channel(nch);
                    nch++;
                    break;
                }
                case ID_CPE: {
                    b.get(4);
                    if (nch + 2 > kMaxChannels) fail("more than two channels");
                    const bool common = b.bit();
                    ms_mask_present = 0;
                    if (common) {
                        read_ics_info(b, ics[nch]);
                        ics[nch + 1] = ics[nch];
                        ms_mask_present = int(b.get(2));
                        if (ms_mask_present == 3) fail("reserved ms_mask_present");
                        for (int g = 0; g < ics[nch].num_groups; g++)
                            for (int s = 0; s < ics[nch].max_sfb; s++) ms_present[g][s] = ms_mask_present == 2 || (ms_mask_present == 1 && b.bit());
                    }
                    read_channel(b, ics[nch], common, nch);
                    read_channel(b, ics[nch + 1], common, nch + 1);
                    if (common) stereo(ics[nch], ics[nch + 1], spec[nch], spec[nch + 1]);
                    finish_channel(nch);
                    finish_channel(nch + 1);
                    nch += 2;
                    break;
                }
                case ID_CCE: fail("coupling channel elements are not supported");
                case ID_DSE: {
                    b.get(4);
                    const bool align = b.bit();
                    uint32_t cnt = b.get(8);
                    if (cnt == 255) cnt += b.get(8);
                    if (align) b.align();
                    for (uint32_t i = 0; i < cnt; i++) b.get(8);
                    break;
                }
                case ID_PCE: {
                    b.get(4 + 2 + 4);
                    const uint32_t nf = b.get(4), ns = b.get(4), nb = b.get(4), nl = b.get(2), na = b.get(3), nc = b.get(4);
                    if (b.bit()) b.get(4);
                    if (b.bit()) b.get(4);
                    if (b.bit()) b.get(3);
                    b.get(5 * (nf + ns + nb) + 4 * (nl + na) + 5 * nc);
                    b.align();
                    const uint32_t cl = b.get(8);
                    for (uint32_t i = 0; i < cl; i++) b.get(8);
                    break;
                }
                case ID_FIL: {
                    uint32_t cnt = b.get(4);
                    if (cnt == 15) cnt += b.get(8) - 1;
                    for (uint32_t i = 0; i < cnt; i++) b.get(8);
                    break;
                }
            }
        }
        for (int c = 0; c < nch; c++) {
            chans[c].resize(kLong);
            filterbank(c, ics[c], chans[c].data());
        }
    }

    void finish_channel(int ch) {
        if (ics[ch].tns_present) apply_tns(ics[ch], spec[ch]);
    }
};

Decoder::Decoder() : p_(new Impl) {}
Decoder::~Decoder() = default;
void Decoder::reset() { p_->reset(); }
const char* Decoder::error() const { return p_->err.c_str(); }

bool Decoder::decode(const uint8_t* d, size_t size, Frame& out) {
    Impl& s = *p_;
    s.err.clear();
    try {
        if (size < 7) fail("ADTS header is truncated");
        if (d[0] != 0xFF || (d[1] & 0xF6) != 0xF0) fail("no ADTS sync word");
        const bool crc = !(d[1] & 1);
        const int profile = d[2] >> 6;
        const uint32_t sfi = d[2] >> 2 & 15;
        const uint32_t frame_len = uint32_t(d[3] & 3) << 11 | uint32_t(d[4]) << 3 | d[5] >> 5;
        const uint32_t header = crc ? 9 : 7;
        if (profile > 1) fail("only the Main and LC audio object types are supported");
        if (sfi >= 13) fail("invalid sampling frequency index");
        if (d[6] & 3) fail("ADTS frames with several raw data blocks are not supported");
        if (frame_len < header || frame_len > size) fail("ADTS frame length does not fit the data");
        s.sf_index = sfi;
        s.swb_long = kSwbLong[sfi], s.swb_short = kSwbShort[sfi];
        s.tns_max_long = kTnsMaxBandsLong[sfi], s.tns_max_short = kTnsMaxBandsShort[sfi];
        Bits b(d + header, frame_len - header);
        std::vector<float> chans[kMaxChannels];
        s.raw_data_block(b, chans);
        if (s.nch == 0) fail("frame without audio channels");
        out.sample_rate = kSampleRates[sfi];
        out.channels = uint32_t(s.nch);
        out.samples = kLong;
        out.consumed = frame_len;
        out.pcm.resize(size_t(kLong) * s.nch);
        for (int c = 0; c < s.nch; c++)
            for (uint32_t i = 0; i < kLong; i++) {
                const float v = std::nearbyint(chans[c][i]);
                out.pcm[i * s.nch + c] = int16_t(std::clamp(v, -32768.0f, 32767.0f));
            }
        return true;
    } catch (const Error& e) {
        s.err = e.what;
        return false;
    }
}

}  // namespace ctrhle::aac
