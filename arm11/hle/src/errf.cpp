// SPDX-License-Identifier: GPL-3.0-or-later
// err:f, the error display port (3dbrew "ERR:ThrowFatalError"): the title hands over a FatalErrInfo and the system shows the error screen
// and ends the process. Here the error is written to the log and the process stops with status 71.
#include <cstring>

#include "internal.hpp"

namespace ctrhle {

namespace {

const char* fatal_type(uint8_t t) {
    static const char* n[] = {"Generic", "Corrupted", "Card removed", "Exception", "Result failure", "Logged"};
    return t < 6 ? n[t] : "unknown";
}

class ErrF : public TableService {
public:
    explicit ErrF(Hle& h) {
        hle_ = &h;
        cmd(0x0001, "ThrowFatalError", [this](Call& c) {  // [1..32] FatalErrInfo (0x80 bytes)
            uint8_t info[0x80];
            std::memcpy(info, &c.in.w[1], sizeof info);
            const uint8_t type = info[0];
            const uint32_t result = rd32(info + 4), pc = rd32(info + 8), pid = rd32(info + 0xC);
            const uint32_t level = result >> 27;
            hle_->logf("hle: err:f ThrowFatalError: type %u (%s) result 0x%08x (level %u summary %u module %u description %u) pc 0x%08x process id %u", type,
                       fatal_type(type), result, level, (result >> 21) & 0x3F, (result >> 10) & 0xFF, result & 0x3FF, pc, pid);
            if (type == 4) {  // result failure: a message of up to 0x60 bytes
                char msg[0x61] = {};
                std::memcpy(msg, info + 0x20, 0x60);
                hle_->logf("hle: err:f message: %s", msg);
            } else if (type == 3) {  // exception: ExceptionInfo, then r0-r12, sp, lr, pc, cpsr
                static const char* et[] = {"prefetch abort", "data abort", "undefined instruction", "VFP exception"};
                const uint8_t kind = info[0x20];
                hle_->logf("hle: err:f exception: %s, fault status 0x%08x, address/pc 0x%08x", kind < 4 ? et[kind] : "unknown", rd32(info + 0x24), rd32(info + 0x28));
                std::string regs;
                char b[24];
                for (int i = 0; i < 17; i++) {
                    std::snprintf(b, sizeof b, " %08x", rd32(info + 0x38 + 4 * i));
                    regs += b;
                }
                hle_->logf("hle: err:f registers r0-r12 sp lr pc cpsr:%s", regs.c_str());
            }
            c.done();
            c.env.exit_process(71);
        });
    }
    const char* name() const override { return "err:f"; }
};

}  // namespace

std::shared_ptr<Service> make_errf(Hle& h) { return std::make_shared<ErrF>(h); }

}  // namespace ctrhle
