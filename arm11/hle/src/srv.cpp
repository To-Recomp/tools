// SPDX-License-Identifier: GPL-3.0-or-later
// srv: the service manager. 3dbrew "SRV:" commands: RegisterClient, EnableNotification, GetServiceHandle, Subscribe, Unsubscribe,
// ReceiveNotification, PublishToSubscriber, IsServiceRegistered. RegisterService/RegisterPort and friends are for system modules that
// provide services; a title is not one, they are not answered.
#include <cstring>

#include "internal.hpp"

namespace ctrhle {

constexpr uint32_t kResultNoNotification = mk_result(25, 4, 25, 1018);  // not in 3dbrew: ReceiveNotification with nothing pending

Srv::Srv(Hle& h) {
    hle_ = &h;
    cmd(0x0001, "RegisterClient", [this](Call& c) {  // [1] = 0x20 (process id descriptor), [2] the kernel writes the pid
        if (c.in.w[1] != desc_pid()) return c.done(res::InvalidCommandHeader);
        pid_ = c.env.process_id();
        registered_ = true;
        c.done();
    });
    cmd(0x0002, "EnableNotification", [this](Call& c) {  // reply: result, translate descriptor, semaphore handle
        if (!sem_) sem_ = c.env.create_semaphore(0, 0x7FFFFFFF, "srv: notification semaphore");
        c.reply(1, 2);
        c.out.w[2] = desc_copy_handles(1);
        c.out.w[3] = sem_;
    });
    cmd(0x0005, "GetServiceHandle", [this](Call& c) {
        // [1-2] 8-byte name, [3] name length, [4] flags (bit0: fail at once when the port is full)
        const uint32_t len = c.in.w[3];
        char name[9] = {};
        std::memcpy(name, &c.in.w[1], 8);
        if (len == 0 || len > 8) return c.done(res::SrvInvalidNameLength);
        for (uint32_t i = 0; i < len; i++)
            if (!name[i]) return c.done(res::SrvNameMismatch);
        const std::string n(name, len);
        if (!registered_) {
            hle_->logf("hle: srv: GetServiceHandle \"%s\" refused: RegisterClient was not called on this session", n.c_str());
            return c.done(res::SrvAccessDenied);
        }
        const auto& allowed = hle_->config().title.allowed_services;
        if (!allowed.empty() && std::find(allowed.begin(), allowed.end(), n) == allowed.end()) {
            hle_->logf("hle: srv: GetServiceHandle \"%s\" refused: not in the title's service access list", n.c_str());
            return c.done(res::SrvAccessDenied);
        }
        auto svc = hle_->find_service(n);
        if (!svc) {
            hle_->logf("hle: service unavailable: %s (answered as access denied)", n.c_str());
            return c.done(res::SrvAccessDenied);
        }
        const uint32_t h = c.env.create_session(std::make_shared<Session>(Session{n, svc}));
        c.reply(1, 2);
        c.out.w[2] = desc_move_handles(1);
        c.out.w[3] = h;
    });
    cmd(0x0009, "Subscribe", [this](Call& c) {
        subscribed_.insert(c.in.w[1]);
        c.done();
    });
    cmd(0x000A, "Unsubscribe", [this](Call& c) {
        subscribed_.erase(c.in.w[1]);
        c.done();
    });
    cmd(0x000B, "ReceiveNotification", [this](Call& c) {
        if (pending_.empty()) return c.done(kResultNoNotification);
        c.reply(2, 0);
        c.out.w[2] = pending_.front();
        pending_.pop_front();
    });
    cmd(0x000C, "PublishToSubscriber", [this](Call& c) {  // [1] notification id, [2] flags
        c.hle.publish_notification_locked(c.in.w[1]);
        c.done();
    });
    cmd(0x000E, "IsServiceRegistered", [this](Call& c) {
        char name[9] = {};
        std::memcpy(name, &c.in.w[1], 8);
        const uint32_t len = c.in.w[3];
        if (len == 0 || len > 8) return c.done(res::SrvInvalidNameLength);
        c.reply(2, 0);
        c.out.w[2] = hle_->service_known(std::string(name, len)) ? 1 : 0;
    });
}

void Srv::notify(uint32_t id) {
    if (!subscribed_.count(id)) return;
    pending_.push_back(id);
    if (sem_ && hle_) hle_->env().release_semaphore(sem_, 1);
}

}  // namespace ctrhle
