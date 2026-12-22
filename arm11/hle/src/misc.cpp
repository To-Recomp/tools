// SPDX-License-Identifier: GPL-3.0-or-later
// The small services: cfg:u, ptm:u, ac:u, ndm:u. Each answers what 3dbrew documents for its commands with the values of a
// console that is not connected to a network, runs on mains power, and answers with the values of that console (see the comment of each service).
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
            case 0x000D0000: d = {0x00, 0x00, 0x00, 0x00}; return true;                  // EULA version agreed to (none) and the latest version
            case 0x00070001: d = {0x01}; return true;                                    // sound output mode: stereo
            case 0x00050005: {  // stereo display settings, "hard-coded in the cfg module" (3dbrew): eye distance, screen distance and size, in mm
                const float f[8] = {62.0f, 289.0f, 76.80f, 46.08f, 10.0f, 5.0f, 55.58f, 21.57f};
                d.resize(sizeof f);
                std::memcpy(d.data(), f, sizeof f);
                return true;
            }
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

}  // namespace

std::shared_ptr<Service> make_cfg(Hle& h) { return std::make_shared<Cfg>(h); }
std::shared_ptr<Service> make_ptm(Hle& h) { return std::make_shared<Ptm>(h); }
std::shared_ptr<Service> make_ac(Hle& h) { return std::make_shared<Ac>(h); }
std::shared_ptr<Service> make_ndm(Hle& h) { return std::make_shared<Ndm>(h); }

}  // namespace ctrhle
