// SPDX-License-Identifier: GPL-3.0-or-later
// APT:U / APT:S / APT:A, the applet manager (3dbrew "NS and APT Services"). This HLE is the applet manager as seen by one application
// started from the HOME menu: Initialize registers it, Enable makes the manager send it the Wakeup parameter, receiving that parameter
// puts it in the "running" state. Library and system applets, jumping and sleeping are not implemented and answer "not supported".
#include <algorithm>
#include <cstring>

#include "internal.hpp"

namespace ctrhle {

namespace {
constexpr uint32_t kSignalWakeup = 1;
constexpr uint32_t kMaxParam = 0x1000;  // largest parameter buffer the interface takes
}  // namespace

void Apt::send_param(uint32_t sender, uint32_t signal, const void* data, uint32_t size) {
    Param p;
    p.sender = sender;
    p.signal = signal;
    p.data.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
    params_.push_back(std::move(p));
    if (resume_event_) hle_->env().signal_event(resume_event_);
}

void Apt::post_notification(uint32_t type) {
    notifications_.push_back(type);
    if (notification_event_) hle_->env().signal_event(notification_event_);
}

// ReceiveParameter (0x000D) and GlanceParameter (0x000E): [1] app id, [2] buffer size. Reply: result, sender, signal, size, then the
// translate words: a copy-handle descriptor and handle (none), the static buffer descriptor and address the data was written to.
void Apt::receive(Call& c, bool pop) {
    if (state_ == State::Idle) return c.done(res::AptNotInitialized);
    if (params_.empty()) return c.done(res::AptNoParameter);
    const Param& p = params_.front();
    const uint32_t capacity = std::min(c.in.w[2], kMaxParam);
    const uint32_t n = std::min<uint32_t>(capacity, uint32_t(p.data.size()));
    uint32_t addr = 0, size = 0;
    if (n && c.static_buffer(0, addr, size) && size) c.env.write(addr, p.data.data(), std::min(n, size));
    else addr = 0;
    c.reply(4, 4);
    c.out.w[2] = p.sender;
    c.out.w[3] = p.signal;
    c.out.w[4] = n;
    c.out.w[5] = desc_copy_handles(1);
    c.out.w[6] = 0;  // no handle travels with the parameter
    c.out.w[7] = desc_static_buffer(n, 0);
    c.out.w[8] = addr;
    if (p.signal == kSignalWakeup && state_ == State::Enabled && pop) {
        state_ = State::Running;
        hle_->logf("hle: APT: application is running (Wakeup received)");
    }
    if (pop) params_.pop_front();
}

Apt::Apt(Hle& h) {
    hle_ = &h;
    cmd(0x0001, "GetLockHandle", [this](Call& c) {  // [1] flags. Reply: result, attributes, APT state, translate descriptor, the lock mutex
        if (!lock_) lock_ = c.env.create_mutex("APT lock");
        c.reply(3, 2);
        c.out.w[2] = attr_;
        c.out.w[3] = state_ == State::Idle ? 0 : 1;
        c.out.w[4] = desc_copy_handles(1);
        c.out.w[5] = lock_;
    });
    cmd(0x0002, "Initialize", [this](Call& c) {  // [1] app id, [2] attributes. Reply: result, translate descriptor, notification event, resume event
        if (state_ != State::Idle) return c.done(res::AptAlreadyInitialized);
        app_id_ = c.in.w[1];
        attr_ = c.in.w[2];
        if (!notification_event_) notification_event_ = c.env.create_event(false, "APT notification");
        if (!resume_event_) resume_event_ = c.env.create_event(false, "APT resume");
        state_ = State::Initialized;
        c.reply(1, 3);
        c.out.w[2] = desc_copy_handles(2);
        c.out.w[3] = notification_event_;
        c.out.w[4] = resume_event_;
    });
    cmd(0x0003, "Enable", [this](Call& c) {  // [1] attributes
        if (state_ == State::Idle) return c.done(res::AptNotInitialized);
        attr_ = c.in.w[1];
        if (state_ == State::Initialized) {
            state_ = State::Enabled;
            send_param(kAppIdHomeMenu, kSignalWakeup, nullptr, 0);  // the HOME menu starts the application: Wakeup
        }
        c.done();
    });
    cmd(0x0004, "Finalize", [this](Call& c) {
        if (state_ == State::Idle) return c.done(res::AptNotInitialized);
        state_ = State::Idle;
        c.done();
    });
    cmd(0x0005, "GetAppletManInfo", [this](Call& c) {  // [1] unknown. Reply: previous applet position, menu app id, home app id, active app id
        c.reply(5, 0);
        c.out.w[2] = 0;
        c.out.w[3] = kAppIdHomeMenu;
        c.out.w[4] = kAppIdApplication;
        c.out.w[5] = kAppIdApplication;
    });
    cmd(0x0009, "IsRegistered", [this](Call& c) {  // [1] app id
        const uint32_t id = c.in.w[1];
        c.reply(2, 0);
        c.out.w[2] = id == kAppIdHomeMenu || (id == app_id_ && state_ != State::Idle) ? 1 : 0;
    });
    cmd(0x000A, "GetAttribute", [this](Call& c) {
        c.reply(2, 0);
        c.out.w[2] = attr_;
    });
    cmd(0x000B, "InquireNotification", [this](Call& c) {  // [1] app id. Reply: the signal type, 0 when none
        if (state_ == State::Idle) return c.done(res::AptNotInitialized);
        c.reply(2, 0);
        c.out.w[2] = 0;
        if (!notifications_.empty()) {
            c.out.w[2] = notifications_.front();
            notifications_.pop_front();
        }
    });
    cmd(0x000C, "SendParameter", [this](Call& c) {  // [1] source app id, [2] destination, [3] signal, [4] size, [5] desc, [6] handle, [7] desc, [8] buffer
        if (state_ == State::Idle) return c.done(res::AptNotInitialized);
        if (c.in.w[2] != app_id_) {
            hle_->logf("hle: APT SendParameter to applet 0x%x: only the application itself exists here", c.in.w[2]);
            return c.done(res::AptNotSupported);
        }
        uint8_t buf[kMaxParam];
        const uint32_t n = std::min(c.in.w[4], kMaxParam);
        if (n && !c.env.read(c.in.w[8], buf, n)) return c.done(res::BadAddress);
        send_param(c.in.w[1], c.in.w[3], buf, n);
        c.done();
    });
    cmd(0x000D, "ReceiveParameter", [this](Call& c) { receive(c, true); });
    cmd(0x000E, "GlanceParameter", [this](Call& c) { receive(c, false); });
    cmd(0x0013, "GetPreparationState", [this](Call& c) {
        c.reply(2, 0);
        c.out.w[2] = preparation_state_;
    });
    cmd(0x0014, "SetPreparationState", [this](Call& c) {
        preparation_state_ = c.in.w[1];
        c.done();
    });
    cmd(0x0022, "PrepareToCloseApplication", [this](Call& c) {  // [1] cancel preload flag
        if (state_ != State::Running) return c.done(res::AptNotInitialized);
        state_ = State::Closing;
        c.done();
    });
    cmd(0x0027, "CloseApplication", [this](Call& c) {  // [1] parameter size, [2] ..., the process ends
        if (state_ != State::Closing) return c.done(res::AptNotInitialized);
        hle_->logf("hle: APT: CloseApplication, the application ends");
        c.done();
        c.env.exit_process(0);
    });
    cmd(0x003E, "ReplySleepQuery", [](Call& c) { c.done(); });
    cmd(0x003F, "ReplySleepNotificationComplete", [](Call& c) { c.done(); });
    cmd(0x0043, "NotifyToWait", [this](Call& c) {  // [1] app id
        if (state_ == State::Idle) return c.done(res::AptNotInitialized);
        c.done();
    });
    cmd(0x0044, "GetSharedFont", [this](Call& c) {  // needs the system's shared font archive, which is not part of the title
        hle_->logf("hle: APT GetSharedFont: the shared font is a system archive and is not provided");
        c.done(res::AptNotSupported);
    });
    cmd(0x004B, "AppletUtility", [this](Call& c) {  // [1] utility id, [2] input size, [3] output size, [4] descriptor, [5] input address. Undocumented.
        const uint32_t util = c.in.w[1], in_size = std::min(c.in.w[2], 0x40u), out_size = c.in.w[3];
        uint8_t in[0x40] = {};
        if (in_size && !c.env.read(c.in.w[5], in, in_size)) return c.done(res::BadAddress);
        std::string bytes;
        char b[8];
        for (uint32_t i = 0; i < in_size; i++) {
            std::snprintf(b, sizeof b, " %02x", in[i]);
            bytes += b;
        }
        hle_->logf("hle: APT AppletUtility %u (undocumented): input%s, %u output bytes answered as zero", util, bytes.c_str(), out_size);
        uint32_t addr = 0, size = 0;
        if (out_size && c.static_buffer(0, addr, size) && size) {
            std::vector<uint8_t> zero(std::min(out_size, size), 0);
            c.env.write(addr, zero.data(), uint32_t(zero.size()));
        }
        c.done();
    });
    cmd(0x004C, "SetFatalErrDispMode", [](Call& c) { c.done(); });
    cmd(0x004F, "SetApplicationCpuTimeLimit", [this](Call& c) {  // [1] must be 1, [2] percent (5 to 80)
        if (c.in.w[1] != 1 || c.in.w[2] < 5 || c.in.w[2] > 80) return c.done(res::OutOfRange);
        cpu_time_limit_ = c.in.w[2];
        c.done();
    });
    cmd(0x0050, "GetApplicationCpuTimeLimit", [this](Call& c) {
        if (c.in.w[1] != 1) return c.done(res::OutOfRange);
        c.reply(2, 0);
        c.out.w[2] = cpu_time_limit_;
    });
    cmd(0x0051, "GetStartupArgument", [](Call& c) {  // [1] type, [2] size. Reply: exists (none), then an empty static buffer
        c.reply(2, 2);
        c.out.w[2] = 0;
        c.out.w[3] = desc_static_buffer(0, 0);
        c.out.w[4] = 0;
    });
    cmd(0x0055, "SetScreenCapturePostPermission", [this](Call& c) {
        screen_capture_permission_ = c.in.w[1];
        c.done();
    });
    cmd(0x0056, "GetScreenCapturePostPermission", [this](Call& c) {
        c.reply(2, 0);
        c.out.w[2] = screen_capture_permission_;
    });
}

}  // namespace ctrhle
