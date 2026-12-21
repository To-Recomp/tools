// SPDX-License-Identifier: GPL-3.0-or-later
// The small services: cfg:u, ptm:u, ac:u, dsp::DSP, ndm:u, y2r:u. Each answers what 3dbrew documents for its commands with the values of a
// console that is not connected to a network, runs on mains power, and has no DSP firmware loaded (see the comment of each service).
#include <cstring>

#include "internal.hpp"

namespace ctrhle {

namespace {

constexpr uint32_t kCfgNotFound = mk_result(25, 4, 64, 1018);  // config block not found (not a documented code)

// ---- cfg:u -------------------------------------------------------------------------------------------------------------------

class Cfg : public TableService {
public:
    explicit Cfg(Hle& h) {
        hle_ = &h;
        const std::string& code = h.config().title.product_code;
        const char r = code.empty() ? 'E' : code.back();  // CTR-P-AABE: the last letter is the destination
        region_ = r == 'J' ? 0 : r == 'E' ? 1 : r == 'P' ? 2 : r == 'U' ? 3 : r == 'C' ? 4 : r == 'K' ? 5 : r == 'T' ? 6 : 1;
        language_ = region_ == 0 ? 0 : 1;  // Japanese for the Japanese release, English otherwise
        cmd(0x0001, "GetConfigInfoBlk2", [this](Call& c) {  // [1] size, [2] block id, [3] descriptor, [4] address
            const uint32_t size = c.in.w[1], block = c.in.w[2], ptr = c.in.w[4];
            std::vector<uint8_t> data;
            if (!block_data(block, data)) {
                hle_->logf("hle: cfg:u GetConfigInfoBlk2: block 0x%08x (%u bytes) is not provided", block, size);
                return c.done(kCfgNotFound);
            }
            data.resize(size, 0);
            if (!c.env.write(ptr, data.data(), size)) return c.done(res::BadAddress);
            c.reply(1, 2);
            c.out.w[2] = c.in.w[3];
            c.out.w[3] = ptr;
        });
        cmd(0x0002, "GetRegion", [this](Call& c) {
            c.reply(2, 0);
            c.out.w[2] = region_;
        });
        cmd(0x0003, "GenHashConsoleUnique", [this](Call& c) {  // [1] application id. A fixed value derived from the program id, not a console's.
            const uint64_t id = hle_->config().title.program_id ^ (uint64_t(c.in.w[1]) * 0x9E3779B97F4A7C15ull);
            c.reply(3, 0);
            c.out.w[2] = uint32_t(id);
            c.out.w[3] = uint32_t(id >> 32);
        });
        cmd(0x0004, "IsCoppacsSupported", [this](Call& c) {  // true for the USA/Canada region
            c.reply(2, 0);
            c.out.w[2] = region_ == 1 ? 1 : 0;
        });
        cmd(0x0005, "GetSystemModel", [](Call& c) {  // 0: Nintendo 3DS
            c.reply(2, 0);
            c.out.w[2] = 0;
        });
        cmd(0x0006, "GetModelNintendo2DS", [](Call& c) {  // 0 would be a 2DS
            c.reply(2, 0);
            c.out.w[2] = 1;
        });
    }
    const char* name() const override { return "cfg:u"; }

private:
    uint32_t region_ = 1, language_ = 1;
    // 3dbrew "Config Savegame" blocks that exist on every console.
    bool block_data(uint32_t id, std::vector<uint8_t>& d) {
        switch (id) {
            case 0x000A0002: d = {uint8_t(language_)}; return true;                     // language
            case 0x000B0000: d = {uint8_t(region_ == 0 ? 1 : region_ == 1 ? 49 : 110), 0, 0, 0}; return true;  // country info: JP, US, GB (country code)
            case 0x00070001: d = {0x00, 0x00, 0x00, 0x00}; return true;                  // EULA version (never accepted)
            case 0x00050005: d = {0x00, 0x00, 0x00, 0x00}; return true;                  // sound output mode: stereo
            default: return false;
        }
    }
};

// ---- ptm:u -------------------------------------------------------------------------------------------------------------------

class Ptm : public TableService {
public:
    explicit Ptm(Hle& h) {
        hle_ = &h;
        auto value = [this](uint32_t id, const char* n, uint32_t v) {
            cmd(id, n, [v](Call& c) {
                c.reply(2, 0);
                c.out.w[2] = v;
            });
        };
        value(0x0005, "GetAdapterState", 1);    // charger plugged in
        value(0x0006, "GetShellState", 1);      // shell open
        value(0x0007, "GetBatteryLevel", 5);    // full (0 to 5)
        value(0x0008, "GetBatteryChargeState", 0);
        value(0x0009, "GetPedometerState", 0);
        value(0x000C, "GetTotalStepCount", 0);
        value(0x000E, "GetPedometerRecordingMode", 0);
    }
    const char* name() const override { return "ptm:u"; }
};

// ---- ac:u --------------------------------------------------------------------------------------------------------------------

class Ac : public TableService {
public:
    explicit Ac(Hle& h) {
        hle_ = &h;
        cmd(0x000C, "GetStatus", [](Call& c) {  // 0: not connected
            c.reply(2, 0);
            c.out.w[2] = 0;
        });
        cmd(0x000D, "GetWifiStatus", [](Call& c) {  // 0: no connection
            c.reply(2, 0);
            c.out.w[2] = 0;
        });
        cmd(0x0001, "CreateDefaultConfig", [this](Call& c) {  // [1] descriptor, [2] address of the 0x200-byte config
            std::vector<uint8_t> cfg(0x200, 0);
            if (!c.env.write(c.in.w[2], cfg.data(), uint32_t(cfg.size()))) return c.done(res::BadAddress);
            c.reply(1, 2);
            c.out.w[2] = c.in.w[1];
            c.out.w[3] = c.in.w[2];
        });
    }
    const char* name() const override { return "ac:u"; }
};

}  // namespace

// ---- dsp::DSP ----------------------------------------------------------------------------------------------------------------
// Stub: LoadComponent says "loaded" but the component (the DSP program the title ships) is never run, nothing is mixed, no audio is made.
// The service takes the title's interrupt events and answers the queries with "nothing there": pipes have no data, semaphores are plain bits.

// ---- dsp::DSP ----------------------------------------------------------------------------------------------------------------
// Stub: LoadComponent says "loaded" but the component (the DSP program the title ships) is never run, nothing is mixed, no audio is made.
// The service takes the title's interrupt events and answers the queries with "nothing there": pipes have no data, semaphores are plain bits.
// The audio pipe (2) is the one piece of the DSP program's behaviour a title cannot start without, see WriteProcessPipe.

Dsp::Dsp(Hle& h) {
    hle_ = &h;
    cmd(0x0015, "RegisterInterruptEvents", [this](Call& c) {  // [1] interrupt, [2] channel, [3] descriptor, [4] event handle (0 unregisters)
        hle_->logf("hle: dsp RegisterInterruptEvents interrupt %u channel %u event 0x%x", c.in.w[1], c.in.w[2], c.in.w[4]);
        if (c.in.w[1] == 2 && c.in.w[2] < 4) pipe_event_[c.in.w[2]] = c.in.w[4];
        c.done();
    });
    cmd(0x0016, "GetSemaphoreEventHandle", [this](Call& c) {
        if (!sem_event_) sem_event_ = c.env.create_event(false, "dsp semaphore");
        c.reply(1, 2);
        c.out.w[2] = desc_copy_handles(1);
        c.out.w[3] = sem_event_;
    });
    cmd(0x0017, "SetSemaphoreMask", [](Call& c) { c.done(); });
    cmd(0x0007, "SetSemaphore", [](Call& c) { c.done(); });
    cmd(0x0009, "ClearSemaphore", [](Call& c) { c.done(); });
    cmd(0x000A, "MaskSemaphore", [](Call& c) { c.done(); });
    cmd(0x000C, "ConvertProcessAddressFromDspDram", [](Call& c) {  // [1] DSP word address -> process address
        c.reply(2, 0);
        c.out.w[2] = kDspVaddr + c.in.w[1] * 2;
    });
    cmd(0x0011, "LoadComponent", [this](Call& c) {  // [1] size, [2] program mask, [3] data mask, [4] descriptor, [5] address
        hle_->logf("hle: dsp LoadComponent size 0x%x: reported as loaded, no DSP code is run", c.in.w[1]);
        c.reply(2, 2);
        c.out.w[2] = 1;
        c.out.w[3] = c.in.w[4];
        c.out.w[4] = c.in.w[5];
    });
    cmd(0x0012, "UnloadComponent", [](Call& c) { c.done(); });
    cmd(0x0013, "FlushDataCache", [](Call& c) { c.done(); });
    cmd(0x0014, "InvalidateDCache", [](Call& c) { c.done(); });
    // The one piece of the DSP program's behaviour a title cannot start without: the audio pipe (2). The title writes a 4-byte state
    // change; "initialize" (0) is answered with the number of DSP-side structures (15) and the DSP word address of each, and the pipe event
    // is signalled. The structures stay zero, no frame is ever produced and nothing is played.
    cmd(0x000D, "WriteProcessPipe", [this](Call& c) {  // [1] pipe, [2] size, [3] descriptor, [4] address
        const uint32_t pipe = c.in.w[1], size = std::min(c.in.w[2], 0x40u);
        uint8_t b[0x40] = {};
        if (size && !c.env.read(c.in.w[4], b, size)) return c.done(res::BadAddress);
        std::string bytes;
        char h[8];
        for (uint32_t i = 0; i < size; i++) std::snprintf(h, sizeof h, " %02x", b[i]), bytes += h;
        hle_->logf("hle: dsp WriteProcessPipe pipe %u, %u bytes:%s", pipe, c.in.w[2], bytes.c_str());
        if (pipe == 2 && size == 4 && b[0] == 0) {  // Initialize
            std::vector<uint8_t> r(2 + 2 * kStructCount);
            r[0] = kStructCount;
            for (uint32_t i = 0; i < kStructCount; i++) {
                const uint16_t a = uint16_t(kStructBase + i * kStructStride);
                r[2 + 2 * i] = uint8_t(a), r[3 + 2 * i] = uint8_t(a >> 8);
            }
            pipe_data_[2] = std::move(r);
            if (pipe_event_[2]) c.env.signal_event(pipe_event_[2]);
            hle_->logf("hle: dsp audio pipe initialized: %u structures at DSP word 0x%x, stride 0x%x (all zero, no DSP code is run)", kStructCount, kStructBase, kStructStride);
        } else if (pipe == 2) {
            hle_->logf("hle: dsp audio pipe state change %u: accepted, nothing happens", b[0]);
        }
        c.done();
    });
    auto pipe_read = [this](Call& c) {  // [1] pipe, [2] peer, [3] size (16 bits); the data goes to the caller's static buffer 0
        const uint32_t pipe = c.in.w[1];
        if (pipe >= 4) return c.done(res::OutOfRange);
        auto& d = pipe_data_[pipe];
        uint32_t addr = 0, cap = 0;
        if (!c.static_buffer(0, addr, cap)) return c.done(res::BadAddress);
        const uint32_t n = std::min<uint32_t>({c.in.w[3] & 0xFFFF, cap, uint32_t(d.size())});
        if (n && !c.env.write(addr, d.data(), n)) return c.done(res::BadAddress);
        d.erase(d.begin(), d.begin() + n);
        c.reply(2, 2);
        c.out.w[2] = n;
        c.out.w[3] = desc_static_buffer(n, 0);
        c.out.w[4] = addr;
    };
    cmd(0x000E, "ReadPipe", pipe_read);
    cmd(0x0010, "ReadPipeIfPossible", pipe_read);
    cmd(0x000F, "GetPipeReadableSize", [this](Call& c) {  // [1] pipe, [2] unknown
        if (c.in.w[1] >= 4) return c.done(res::OutOfRange);
        c.reply(2, 0);
        c.out.w[2] = uint32_t(pipe_data_[c.in.w[1]].size());
    });
    cmd(0x001F, "GetHeadphoneStatus", [](Call& c) {
        c.reply(2, 0);
        c.out.w[2] = 0;
    });
}

void Dsp::audio_frame() {
    if (!audio_on_) return;
    // The DSP counts audio frames in the first structure; a title waits for the counter to move before it believes the DSP runs. Nothing else
    // in DSP memory changes.
    frame_counter_++;
    uint8_t b[2] = {uint8_t(frame_counter_), uint8_t(frame_counter_ >> 8)};
    hle_->env().write(kDspVaddr + kStructBase * 2, b, 2);
    if (pipe_event_[2]) hle_->env().signal_event(pipe_event_[2]);
}

namespace {

// ---- ndm:u -------------------------------------------------------------------------------------------------------------------

class Ndm : public TableService {
public:
    explicit Ndm(Hle& h) {
        hle_ = &h;
        for (auto [id, n] : {std::pair<uint32_t, const char*>{0x0006, "SuspendDaemons"}, {0x0007, "ResumeDaemons"}, {0x0008, "SuspendScheduler"},
                             {0x0009, "ResumeScheduler"}, {0x0004, "LockState"}, {0x0005, "UnlockState"}, {0x0002, "LeaveExclusiveState"}})
            cmd(id, n, [](Call& c) { c.done(); });  // there are no daemons to suspend: nothing to do
        cmd(0x0001, "EnterExclusiveState", [](Call& c) { c.done(); });
    }
    const char* name() const override { return "ndm:u"; }
};

class Y2r : public TableService {
public:
    explicit Y2r(Hle& h) { hle_ = &h; }
    const char* name() const override { return "y2r:u"; }
};

}  // namespace

std::shared_ptr<Service> make_cfg(Hle& h) { return std::make_shared<Cfg>(h); }
std::shared_ptr<Service> make_ptm(Hle& h) { return std::make_shared<Ptm>(h); }
std::shared_ptr<Service> make_ac(Hle& h) { return std::make_shared<Ac>(h); }
std::shared_ptr<Service> make_ndm(Hle& h) { return std::make_shared<Ndm>(h); }
std::shared_ptr<Service> make_y2r(Hle& h) { return std::make_shared<Y2r>(h); }

}  // namespace ctrhle
