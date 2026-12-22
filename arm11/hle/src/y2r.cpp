// SPDX-License-Identifier: GPL-3.0-or-later
// y2r:u (3dbrew "Y2R Services"): the conversion parameters, the receive/send buffers and the conversion itself (ctrhle/y2r.hpp), done in one go
// when the title starts it; the transfer-end event is signalled at once. Command ids and layouts follow libctru's service wrapper.
#include "ctrhle/y2r.hpp"

#include "internal.hpp"

namespace ctrhle {

namespace {

constexpr uint32_t kOutOfRange = 0xE0E053FD, kBadEnum = 0xE0E053ED;  // CAM module, usage level

struct Buffer {
    uint32_t addr = 0, size = 0;
    int16_t unit = 0, gap = 0;
};

class Y2r : public TableService {
public:
    explicit Y2r(Hle& h) {
        hle_ = &h;
        reset();
        // Get/Set of one plain parameter
        auto byte_param = [this](uint32_t set, uint32_t get, const char* sname, const char* gname, uint8_t* field, uint32_t limit) {
            cmd(set, sname, [field, limit](Call& c) {
                if (c.in.w[1] >= limit) return c.done(kBadEnum);
                *field = uint8_t(c.in.w[1]);
                c.done();
            });
            cmd(get, gname, [field](Call& c) {
                c.reply(2, 0);
                c.out.w[2] = *field;
            });
        };
        byte_param(0x01, 0x02, "SetInputFormat", "GetInputFormat", reinterpret_cast<uint8_t*>(&p_.input), 5);
        byte_param(0x03, 0x04, "SetOutputFormat", "GetOutputFormat", reinterpret_cast<uint8_t*>(&p_.output), 4);
        byte_param(0x05, 0x06, "SetRotation", "GetRotation", reinterpret_cast<uint8_t*>(&p_.rotation), 4);
        byte_param(0x07, 0x08, "SetBlockAlignment", "GetBlockAlignment", reinterpret_cast<uint8_t*>(&p_.alignment), 2);
        byte_param(0x09, 0x0A, "SetSpacialDithering", "GetSpacialDithering", &spacial_, 2);
        byte_param(0x0B, 0x0C, "SetTemporalDithering", "GetTemporalDithering", &temporal_, 2);
        byte_param(0x0D, 0x0E, "SetTransferEndInterrupt", "GetTransferEndInterrupt", &end_interrupt_, 2);
        cmd(0x0F, "GetTransferEndEvent", [this](Call& c) {
            if (!event_) event_ = c.env.create_event(false, "y2r transfer end");
            c.reply(1, 2);
            c.out.w[2] = desc_copy_handles(1);
            c.out.w[3] = event_;
        });
        const char* sending[] = {"SetSendingY", "SetSendingU", "SetSendingV", "SetSendingYUYV"};
        for (uint32_t i = 0; i < 4; i++)
            cmd(0x10 + i, sending[i], [this, i](Call& c) { src_[i] = buffer_of(c); c.done(); });
        for (uint32_t i = 0; i < 4; i++)  // IsDoneSendingYUYV/Y/U/V: the transfer happens inside StartConversion
            cmd(0x14 + i, "IsDoneSending", [](Call& c) { c.reply(2, 0), c.out.w[2] = 1; });
        cmd(0x18, "SetReceiving", [this](Call& c) { dst_ = buffer_of(c); c.done(); });
        cmd(0x19, "IsDoneReceiving", [this](Call& c) { c.reply(2, 0), c.out.w[2] = !busy_; });
        cmd(0x1A, "SetInputLineWidth", [this](Call& c) {
            const uint32_t w = c.in.w[1];
            if (w == 0 || w > 1024 || w % 8) return c.done(kOutOfRange);
            p_.line_width = uint16_t(w);
            c.done();
        });
        cmd(0x1B, "GetInputLineWidth", [this](Call& c) { c.reply(2, 0), c.out.w[2] = p_.line_width; });
        cmd(0x1C, "SetInputLines", [this](Call& c) {
            const uint32_t n = c.in.w[1];
            if (n == 0 || n > 1024) return c.done(kOutOfRange);
            p_.lines = uint16_t(n);
            c.done();
        });
        cmd(0x1D, "GetInputLines", [this](Call& c) { c.reply(2, 0), c.out.w[2] = p_.lines; });
        cmd(0x1E, "SetCoefficient", [this](Call& c) {
            for (int i = 0; i < 8; i++) p_.coefficients[i] = int16_t(c.in.w[1 + i / 2] >> (16 * (i & 1)));
            c.done();
        });
        cmd(0x1F, "GetCoefficient", [this](Call& c) { put_coefficients(c, p_.coefficients); });
        cmd(0x20, "SetStandardCoefficient", [this](Call& c) {
            if (c.in.w[1] >= 4) return c.done(kBadEnum);
            p_.coefficients = y2r::kStandardCoefficients[c.in.w[1]];
            c.done();
        });
        cmd(0x21, "GetStandardCoefficient", [this](Call& c) {
            if (c.in.w[1] >= 4) return c.done(kBadEnum);
            put_coefficients(c, y2r::kStandardCoefficients[c.in.w[1]]);
        });
        cmd(0x22, "SetAlpha", [this](Call& c) { p_.alpha = uint8_t(c.in.w[1]), c.done(); });
        cmd(0x23, "GetAlpha", [this](Call& c) { c.reply(2, 0), c.out.w[2] = p_.alpha; });
        cmd(0x24, "SetDitheringWeightParams", [this](Call& c) {
            std::memcpy(dither_, &c.in.w[1], sizeof dither_);
            c.done();
        });
        cmd(0x25, "GetDitheringWeightParams", [this](Call& c) {
            c.reply(9, 0);
            std::memcpy(&c.out.w[2], dither_, sizeof dither_);
        });
        cmd(0x26, "StartConversion", [this](Call& c) { c.done(start(c)); });
        cmd(0x27, "StopConversion", [this](Call& c) { busy_ = false, c.done(); });
        cmd(0x28, "IsBusyConversion", [this](Call& c) { c.reply(2, 0), c.out.w[2] = busy_; });
        cmd(0x29, "SetConversionParams", [this](Call& c) {  // 7 words: formats, rotation, alignment, line width, lines, standard coefficient, alpha
            const uint32_t w1 = c.in.w[1], w2 = c.in.w[2], w3 = c.in.w[3];
            const uint32_t in = w1 & 0xFF, out = w1 >> 8 & 0xFF, rot = w1 >> 16 & 0xFF, al = w1 >> 24, width = w2 & 0xFFFF, lines = w2 >> 16, std_c = w3 & 0xFF;
            if (in >= 5 || out >= 4 || rot >= 4 || al >= 2 || std_c >= 4) return c.done(kBadEnum);
            if (width == 0 || width > 1024 || width % 8 || lines == 0 || lines > 1024) return c.done(kOutOfRange);
            p_.input = y2r::InputFormat(in), p_.output = y2r::OutputFormat(out), p_.rotation = y2r::Rotation(rot), p_.alignment = y2r::Alignment(al);
            p_.line_width = uint16_t(width), p_.lines = uint16_t(lines);
            p_.coefficients = y2r::kStandardCoefficients[std_c];
            p_.alpha = uint8_t(w3 >> 16);
            c.done();
        });
        cmd(0x2A, "PingProcess", [](Call& c) { c.reply(2, 0), c.out.w[2] = 0; });
        cmd(0x2B, "DriverInitialize", [this](Call& c) {
            reset();
            if (event_) c.env.clear_event(event_);
            c.done();
        });
        cmd(0x2C, "DriverFinalize", [](Call& c) { c.done(); });
    }
    const char* name() const override { return "y2r:u"; }

private:
    y2r::Params p_;
    Buffer src_[4], dst_;
    uint8_t spacial_ = 0, temporal_ = 0, end_interrupt_ = 0;
    uint32_t dither_[8] = {};
    uint32_t event_ = 0;
    bool busy_ = false;

    void reset() {
        p_ = y2r::Params{};
        p_.alpha = 0;
        for (auto& b : src_) b = Buffer{};
        dst_ = Buffer{};
        spacial_ = temporal_ = end_interrupt_ = 0;
        busy_ = false;
    }
    static Buffer buffer_of(Call& c) { return Buffer{c.in.w[1], c.in.w[2], int16_t(c.in.w[3]), int16_t(c.in.w[4])}; }  // [5] descriptor, [6] process
    static void put_coefficients(Call& c, const y2r::Coefficients& k) {
        c.reply(5, 0);
        for (int i = 0; i < 4; i++) c.out.w[2 + i] = uint16_t(k[2 * i]) | uint32_t(uint16_t(k[2 * i + 1])) << 16;
    }
    // the plane stream the title sent: `size` bytes in units of `unit` bytes, `gap` bytes skipped after each
    bool gather(Env& env, const Buffer& b, std::vector<uint8_t>& out) {
        out.clear();
        if (b.unit <= 0 || b.gap < 0) return b.size == 0;
        for (uint32_t done = 0, a = b.addr; done < b.size; done += b.unit, a += uint32_t(b.unit + b.gap)) {
            const uint32_t n = std::min<uint32_t>(uint32_t(b.unit), b.size - done);
            out.resize(out.size() + n);
            if (!env.read(a, out.data() + out.size() - n, n)) return false;
        }
        return true;
    }
    std::string last_logged_;
    uint32_t start(Call& c) {
        std::vector<uint8_t> pl[4];
        const bool yuyv = p_.input == y2r::Yuyv422Batch;
        if (!gather(c.env, src_[yuyv ? 3 : 0], pl[0])) return res::BadAddress;
        if (!yuyv && (!gather(c.env, src_[1], pl[1]) || !gather(c.env, src_[2], pl[2]))) return res::BadAddress;
        const std::vector<uint8_t> out = y2r::convert(p_, pl[0], pl[1], pl[2]);
        if (dst_.unit <= 0 || dst_.gap < 0) return kOutOfRange;
        uint32_t a = dst_.addr;
        for (size_t done = 0; done < out.size(); done += size_t(dst_.unit), a += uint32_t(dst_.unit + dst_.gap)) {
            const uint32_t n = uint32_t(std::min<size_t>(size_t(dst_.unit), out.size() - done));
            if (!c.env.write(a, out.data() + done, n)) return res::BadAddress;
        }
        // One line per distinct configuration: a video title converts every frame.
        char sig[128];
        std::snprintf(sig, sizeof sig, "%ux%u, input format %u, output format %u, rotation %u, alignment %u -> %zu bytes", p_.line_width, p_.lines, p_.input, p_.output,
                      p_.rotation, p_.alignment, out.size());
        if (last_logged_ != sig) {
            last_logged_ = sig;
            hle_->logf("hle: y2r converted %s", sig);
        }
        busy_ = false;
        if (event_) c.env.signal_event(event_);
        return res::Success;
    }
};

}  // namespace

std::shared_ptr<Service> make_y2r(Hle& h) { return std::make_shared<Y2r>(h); }

}  // namespace ctrhle
