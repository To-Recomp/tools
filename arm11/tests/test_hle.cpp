// SPDX-License-Identifier: GPL-3.0-or-later
// ctrhle: every service driven through synthetic IPC command buffers against a fake environment (flat memory, handle table, signal log).
#include <cstring>
#include <filesystem>
#include <chrono>
#include <fstream>
#include <future>
#include <map>

#include "check.hpp"

#include "ctrhle/hle.hpp"
#include "internal.hpp"  // Apt::post_notification, Gsp::gx_commands

using namespace ctrhle;
namespace fsys = std::filesystem;

namespace {

constexpr uint32_t kTls = 0x1000;
constexpr uint32_t kMemSize = 0x400000;
constexpr uint32_t kScratch = 0x10000;  // guest buffers used by the tests

struct FakeEnv : Env {
    std::vector<uint8_t> mem = std::vector<uint8_t>(kMemSize);
    struct Obj {
        enum Kind { Event, Mutex, Semaphore, Shared, Session } kind;
        std::string label;
        int32_t count = 0;
        bool signaled = false;
        std::vector<uint8_t> bytes;
        std::shared_ptr<ctrhle::Session> session;
    };
    std::map<uint32_t, Obj> objs;
    uint32_t next = 0x100;
    std::vector<std::string> logs;
    int exit_code = -1;
    uint64_t tick = 1000;

    bool read(uint32_t a, void* d, uint32_t n) override {
        if (uint64_t(a) + n > mem.size()) return false;
        std::memcpy(d, &mem[a], n);
        return true;
    }
    bool write(uint32_t a, const void* s, uint32_t n) override {
        if (uint64_t(a) + n > mem.size()) return false;
        std::memcpy(&mem[a], s, n);
        return true;
    }
    uint32_t add(Obj o) {
        const uint32_t h = next;
        next += 4;
        objs[h] = std::move(o);
        return h;
    }
    uint32_t create_event(bool, const std::string& l) override { return add(Obj{Obj::Event, l}); }
    uint32_t create_mutex(const std::string& l) override { return add(Obj{Obj::Mutex, l}); }
    uint32_t create_semaphore(int32_t i, int32_t, const std::string& l) override {
        Obj o{Obj::Semaphore, l};
        o.count = i;
        return add(o);
    }
    uint32_t create_shared_memory(uint32_t size, const std::string& l) override {
        Obj o{Obj::Shared, l};
        o.bytes.assign(size, 0);
        return add(o);
    }
    uint32_t create_session(std::shared_ptr<ctrhle::Session> s) override {
        Obj o{Obj::Session, s->name};
        o.session = s;
        return add(o);
    }
    uint8_t* shared_memory(uint32_t h, uint32_t* size) override {
        auto& o = objs.at(h);
        if (size) *size = uint32_t(o.bytes.size());
        return o.bytes.data();
    }
    void signal_event(uint32_t h) override {
        auto it = objs.find(h);
        if (it != objs.end()) it->second.signaled = true;
    }
    void clear_event(uint32_t h) override { objs.at(h).signaled = false; }
    void release_semaphore(uint32_t h, int32_t n) override { objs.at(h).count += n; }
    uint32_t process_id() override { return 0x1F; }
    uint64_t ticks() override { return tick += 1000; }
    void exit_process(int c) override { exit_code = c; }
    void log(const std::string& l) override { logs.push_back(l); }

    bool logged(const char* part) const {
        for (auto& l : logs)
            if (l.find(part) != std::string::npos) return true;
        return false;
    }
    bool signaled(uint32_t h) { return objs.at(h).signaled; }
    void put32(uint32_t a, uint32_t v) { write(a, &v, 4); }
    uint32_t get32(uint32_t a) {
        uint32_t v = 0;
        read(a, &v, 4);
        return v;
    }
};

struct Rig {
    FakeEnv env;
    std::unique_ptr<Hle> hle;
    explicit Rig(Title t = {}) {
        Config c;
        c.title = std::move(t);
        c.vblank_thread = false;
        hle = std::make_unique<Hle>(env, std::move(c));
    }
    // sends `words` (header first) from the command buffer of the test thread; returns the reply words
    std::vector<uint32_t> call(Session& s, std::vector<uint32_t> words, size_t reply_words = 16) {
        env.write(kTls + kCmdBufferOffset, words.data(), uint32_t(4 * words.size()));
        hle->handle_request(s, kTls);
        std::vector<uint32_t> r(reply_words);
        env.read(kTls + kCmdBufferOffset, r.data(), uint32_t(4 * reply_words));
        return r;
    }
    // srv: connected and registered
    std::shared_ptr<Session> srv() {
        auto s = hle->connect_port("srv:");
        auto r = call(*s, {0x00010002, 0x20, 0});
        CHECK_EQ(r[1], 0u);
        return s;
    }
    // a session of the named service through srv:
    std::shared_ptr<Session> service(Session& srv, const char* name) {
        char n[8] = {};
        std::memcpy(n, name, std::min<size_t>(std::strlen(name), 8));
        uint32_t w[2];
        std::memcpy(w, n, 8);
        auto r = call(srv, {0x00050100, w[0], w[1], uint32_t(std::strlen(name)), 0});
        CHECK_EQ(r[1], 0u);
        auto it = env.objs.find(r[3]);
        CHECK(it != env.objs.end());
        return it == env.objs.end() ? nullptr : it->second.session;
    }
};

uint32_t hdr(uint32_t id, uint32_t n, uint32_t t) { return make_header(id, n, t); }

void test_results() {
    CHECK_EQ(res::SrvAccessDenied, 0xD8E06406u);
    CHECK_EQ(res::SrvInvalidNameLength, 0xD9006405u);
    CHECK_EQ(res::SrvNameMismatch, 0xD9006407u);
    CHECK_EQ(res::SrvNotRegistered, 0xD0406401u);
    CHECK_EQ(res::InvalidCommandHeader, 0xD900182Fu);
    CHECK_EQ(res::AptNoParameter, 0xC880CFFAu);
    CHECK_EQ(res::FsNotFormatted, 0xC8A04554u);
    CHECK_EQ(res::FsArchiveNotMounted, 0xC8804465u);
    CHECK_EQ(res::FsNotFound, 0xC8804478u);
    CHECK_EQ(make_header(0x0005, 1, 2), 0x00050042u);
}

void test_srv() {
    Rig r;
    auto s = r.hle->connect_port("srv:");
    CHECK(s != nullptr);
    CHECK(r.hle->connect_port("fs:USER") == nullptr);  // services are reached through srv:, not as ports
    auto get = [&](Session& se, const char* name, uint32_t len) {
        char n[8] = {};
        std::memcpy(n, name, std::min<size_t>(std::strlen(name), 8));
        uint32_t w[2];
        std::memcpy(w, n, 8);
        return r.call(se, {0x00050100, w[0], w[1], len, 0});
    };
    // not registered: access denied
    CHECK_EQ(get(*s, "APT:U", 5)[1], res::SrvAccessDenied);
    CHECK_EQ(r.call(*s, {0x00010002, 0x21, 0})[1], res::InvalidCommandHeader);  // RegisterClient needs the pid descriptor
    auto rr = r.call(*s, {0x00010002, 0x20, 0});
    CHECK_EQ(rr[0], 0x00010040u);
    CHECK_EQ(rr[1], 0u);
    // name length and contents
    CHECK_EQ(get(*s, "APT:U", 0)[1], res::SrvInvalidNameLength);
    CHECK_EQ(get(*s, "APT:U", 9)[1], res::SrvInvalidNameLength);
    CHECK_EQ(get(*s, "APT:U", 6)[1], res::SrvNameMismatch);  // a NUL inside the stated length
    // a service this HLE does not provide: refused as access denied, and logged
    CHECK_EQ(get(*s, "soc:U", 5)[1], res::SrvAccessDenied);
    CHECK(r.env.logged("service unavailable: soc:U"));
    // a service that exists: a session handle comes back with the move-handle descriptor
    auto g = get(*s, "APT:U", 5);
    CHECK_EQ(g[0], 0x00050042u);
    CHECK_EQ(g[1], 0u);
    CHECK_EQ(g[2], 0x10u);
    CHECK(r.env.objs.count(g[3]) && r.env.objs[g[3]].kind == FakeEnv::Obj::Session && r.env.objs[g[3]].session->name == "APT:U");
    // IsServiceRegistered
    char n[8] = {'f', 's', ':', 'U', 'S', 'E', 'R', 0};
    uint32_t w[2];
    std::memcpy(w, n, 8);
    auto q = r.call(*s, {0x000E00C0, w[0], w[1], 7});
    CHECK_EQ(q[0], 0x000E0080u);
    CHECK_EQ(q[2], 1u);
    std::memcpy(n, "nwm::UDS", 8);
    std::memcpy(w, n, 8);
    CHECK_EQ(r.call(*s, {0x000E00C0, w[0], w[1], 8})[2], 0u);
    // notifications: EnableNotification gives a semaphore, Subscribe + publish releases it and queues the id
    auto en = r.call(*s, {0x00020000});
    CHECK_EQ(en[0], 0x00020042u);
    const uint32_t sem = en[3];
    CHECK(r.env.objs.count(sem) && r.env.objs[sem].kind == FakeEnv::Obj::Semaphore);
    CHECK_EQ(r.call(*s, {0x000B0000})[1], mk_result(25, 4, 25, 1018));  // nothing pending
    r.call(*s, {0x00090040, 0x100});
    r.hle->publish_notification(0x101);  // not subscribed: ignored
    CHECK_EQ(r.env.objs[sem].count, 0);
    r.call(*s, {0x000C0080, 0x100, 0});  // PublishToSubscriber
    CHECK_EQ(r.env.objs[sem].count, 1);
    auto rn = r.call(*s, {0x000B0000});
    CHECK_EQ(rn[0], 0x000B0080u);
    CHECK_EQ(rn[1], 0u);
    CHECK_EQ(rn[2], 0x100u);
    r.call(*s, {0x000A0040, 0x100});  // Unsubscribe
    r.hle->publish_notification(0x100);
    CHECK_EQ(r.env.objs[sem].count, 1);
    // an unknown command
    auto u = r.call(*s, {0x00630000});
    CHECK_EQ(u[1], res::InvalidCommandHeader);
    CHECK(r.env.logged("srv: command 0x0063 not implemented"));
}

void test_srv_access_list() {
    Title t;
    t.allowed_services = {"APT:U", "gsp::Gpu"};
    Rig r(t);
    auto s = r.srv();
    uint32_t w[2] = {};
    std::memcpy(w, "fs:USER", 7);
    CHECK_EQ(r.call(*s, {0x00050100, w[0], w[1], 7, 0})[1], res::SrvAccessDenied);
    CHECK(r.env.logged("not in the title's service access list"));
    CHECK(r.service(*s, "APT:U") != nullptr);
}

void test_apt() {
    Rig r;
    auto srv = r.srv();
    auto apt = r.service(*srv, "APT:U");
    // before Initialize
    CHECK_EQ(r.call(*apt, {0x00030040, 0})[1], res::AptNotInitialized);
    CHECK_EQ(r.call(*apt, {0x000D0080, 0x300, 0x100})[1], res::AptNotInitialized);
    // GetLockHandle: result, attributes, state, then the mutex
    auto lk = r.call(*apt, {0x00010040, 0});
    CHECK_EQ(lk[0], 0x000100C2u);
    CHECK_EQ(lk[1], 0u);
    CHECK_EQ(lk[4], 0u);
    CHECK(r.env.objs[lk[5]].kind == FakeEnv::Obj::Mutex);
    CHECK_EQ(r.call(*apt, {0x00010040, 0})[5], lk[5]);  // the same lock every time
    // Initialize: two events
    auto in = r.call(*apt, {0x00020080, 0x300, 0});
    CHECK_EQ(in[0], 0x00020043u);
    CHECK_EQ(in[1], 0u);
    CHECK_EQ(in[2], 0x04000000u);
    const uint32_t notif = in[3], resume = in[4];
    CHECK(r.env.objs[notif].kind == FakeEnv::Obj::Event && r.env.objs[resume].kind == FakeEnv::Obj::Event);
    CHECK_EQ(r.call(*apt, {0x00020080, 0x300, 0})[1], res::AptAlreadyInitialized);
    // no parameter before Enable
    CHECK_EQ(r.call(*apt, {0x000D0080, 0x300, 0x100})[1], res::AptNoParameter);
    CHECK(!r.env.signaled(resume));
    // IsRegistered: home menu and the application itself
    CHECK_EQ(r.call(*apt, {0x00090040, 0x101})[2], 1u);
    CHECK_EQ(r.call(*apt, {0x00090040, 0x300})[2], 1u);
    CHECK_EQ(r.call(*apt, {0x00090040, 0x402})[2], 0u);
    // Enable: the Wakeup parameter arrives and the resume event is signalled
    CHECK_EQ(r.call(*apt, {0x00030040, 0})[1], 0u);
    CHECK(r.env.signaled(resume));
    // static buffer for the parameter data at TLS+0x180
    r.env.put32(kTls + kStaticBufferOffset, desc_static_buffer(0x100, 0));
    r.env.put32(kTls + kStaticBufferOffset + 4, kScratch);
    auto gl = r.call(*apt, {0x000E0080, 0x300, 0x100});
    CHECK_EQ(gl[0], 0x000E0104u);
    CHECK_EQ(gl[1], 0u);
    CHECK_EQ(gl[2], 0x101u);  // sender: the HOME menu
    CHECK_EQ(gl[3], 1u);      // signal: Wakeup
    CHECK_EQ(gl[4], 0u);      // no data
    // glance does not consume it, and the applet is not running yet
    auto gl2 = r.call(*apt, {0x000E0080, 0x300, 0x100});
    CHECK_EQ(gl2[3], 1u);
    CHECK(!r.env.logged("application is running"));
    auto rc = r.call(*apt, {0x000D0080, 0x300, 0x100});
    CHECK_EQ(rc[0], 0x000D0104u);
    CHECK_EQ(rc[1], 0u);
    CHECK_EQ(rc[3], 1u);
    CHECK(r.env.logged("application is running"));
    CHECK_EQ(r.call(*apt, {0x000D0080, 0x300, 0x100})[1], res::AptNoParameter);
    // a parameter with data sent to ourselves comes back through the static buffer
    const uint8_t payload[4] = {1, 2, 3, 4};
    r.env.write(kScratch + 0x400, payload, 4);
    CHECK_EQ(r.call(*apt, {0x000C0104, 0x300, 0x300, 5, 4, 0, 0, desc_static_buffer(4, 0), kScratch + 0x400})[1], 0u);
    auto rd = r.call(*apt, {0x000D0080, 0x300, 0x100});
    CHECK_EQ(rd[2], 0x300u);
    CHECK_EQ(rd[3], 5u);
    CHECK_EQ(rd[4], 4u);
    CHECK_EQ(r.env.get32(kScratch), 0x04030201u);
    CHECK_EQ(r.call(*apt, {0x000C0104, 0x300, 0x402, 5, 0, 0, 0, 0, 0})[1], res::AptNotSupported);  // other applets do not exist
    // notifications
    CHECK_EQ(r.call(*apt, {0x000B0040, 0x300})[2], 0u);
    r.hle->apt().post_notification(7);
    CHECK(r.env.signaled(notif));
    CHECK_EQ(r.call(*apt, {0x000B0040, 0x300})[2], 7u);
    CHECK_EQ(r.call(*apt, {0x000B0040, 0x300})[2], 0u);
    // misc: NotifyToWait, CPU time limit, shared font (not provided), manager info
    CHECK_EQ(r.call(*apt, {0x00430040, 0x300})[1], 0u);
    CHECK_EQ(r.call(*apt, {0x004F0080, 1, 4})[1], res::OutOfRange);
    CHECK_EQ(r.call(*apt, {0x004F0080, 1, 30})[1], 0u);
    auto lim = r.call(*apt, {0x00500040, 1});
    CHECK_EQ(lim[0], 0x00500080u);
    CHECK_EQ(lim[2], 30u);
    CHECK_EQ(r.call(*apt, {0x00440000})[1], res::AptNotSupported);
    CHECK_EQ(r.call(*apt, {0x00050040, 0})[0], 0x00050140u);
    // closing: only from the running state, the process ends
    CHECK_EQ(r.call(*apt, {0x00270044, 0, 0, 0, 0})[1], res::AptNotInitialized);
    CHECK_EQ(r.call(*apt, {0x00220040, 0})[1], 0u);
    CHECK_EQ(r.env.exit_code, -1);
    CHECK_EQ(r.call(*apt, {0x00270044, 0, 0, 0, 0})[1], 0u);
    CHECK_EQ(r.env.exit_code, 0);
    // APT:S and APT:A are the same applet manager
    CHECK(r.service(*srv, "APT:S") != nullptr);
}

void test_apt_requests() {
    Rig r;
    auto srv = r.srv();
    auto apt = r.service(*srv, "APT:U");
    r.call(*apt, {0x00010040, 0});
    r.call(*apt, {0x00020080, 0x300, 0});
    r.call(*apt, {0x00010040, 0});
    r.call(*apt, {0x00630000});
    auto reqs = r.hle->requests();
    CHECK(reqs.size() >= 4);
    // first-use order: srv RegisterClient, srv GetServiceHandle, APT GetLockHandle, APT Initialize, an unknown APT command
    CHECK(reqs[0].service == "srv:" && reqs[0].id == 1 && reqs[0].name == "RegisterClient");
    CHECK(reqs[1].service == "srv:" && reqs[1].id == 5);
    CHECK(reqs[2].service == "APT" && reqs[2].id == 1 && reqs[2].count == 2);
    CHECK(reqs[3].service == "APT" && reqs[3].id == 2);
    CHECK(reqs.back().id == 0x63 && reqs.back().name.empty());
}

void test_errf() {
    Rig r;
    auto e = r.hle->connect_port("err:f");
    CHECK(e != nullptr);
    std::vector<uint32_t> w(33, 0);
    w[0] = 0x00010800;
    uint8_t info[0x80] = {};
    info[0] = 4;  // result failure
    const uint32_t result = 0xC8804464, pc = 0x00123456;
    std::memcpy(info + 4, &result, 4);
    std::memcpy(info + 8, &pc, 4);
    std::memcpy(info + 0x20, "save data is broken", 19);
    std::memcpy(&w[1], info, sizeof info);
    auto rep = r.call(*e, w);
    CHECK_EQ(rep[0], 0x00010040u);
    CHECK_EQ(rep[1], 0u);
    CHECK_EQ(r.env.exit_code, 71);
    CHECK(r.env.logged("ThrowFatalError: type 4 (Result failure) result 0xc8804464 (level 25 summary 4 module 17 description 100) pc 0x00123456"));
    CHECK(r.env.logged("err:f message: save data is broken"));
    // reachable through srv: as well
    auto s = r.srv();
    CHECK(r.service(*s, "err:f") != nullptr);
}

void test_hid() {
    Rig r;
    auto s = r.srv();
    auto hid = r.service(*s, "hid:USER");
    auto h = r.call(*hid, {0x000A0000});
    CHECK_EQ(h[0], 0x000A0047u);
    CHECK_EQ(h[1], 0u);
    CHECK_EQ(h[2], 0x14000000u);  // six copied handles
    const uint32_t shm = h[3];
    CHECK(r.env.objs[shm].kind == FakeEnv::Obj::Shared && r.env.objs[shm].bytes.size() == 0x1000);
    for (int i = 4; i < 9; i++) CHECK(r.env.objs[h[i]].kind == FakeEnv::Obj::Event);
    CHECK_EQ(r.call(*hid, {0x000A0000})[3], shm);  // asked twice: the same block
    CHECK(!r.env.signaled(h[4]));
    r.hle->vblank();
    CHECK(r.env.signaled(h[4]));
    CHECK(r.env.signaled(h[5]));
    CHECK(!r.env.signaled(h[6]));  // accelerometer and gyroscope events only while enabled
    CHECK(!r.env.signaled(h[7]));
    const uint8_t* m = r.env.objs[shm].bytes.data();
    auto u16 = [&](uint32_t off) { uint16_t v; std::memcpy(&v, m + off, 2); return v; };
    auto u32 = [&](uint32_t off) { uint32_t v; std::memcpy(&v, m + off, 4); return v; };
    auto u64 = [&](uint32_t off) { uint64_t v; std::memcpy(&v, m + off, 8); return v; };
    CHECK(u32(0x10) < 8);
    CHECK(u64(0) > 1000);
    for (int i = 0; i < 16; i++) CHECK_EQ(m[0x28 + u32(0x10) * 0x10 + i], 0);  // the newest pad entry is neutral
    // ticks: the one before is the previous update's
    const uint64_t t1 = u64(0);
    r.hle->vblank();
    CHECK_EQ(u64(8), t1);
    CHECK(u64(0) > t1);
    // the ring advances by one entry per update and wraps after 8
    const uint32_t i0 = u32(0x10);
    r.hle->vblank();
    CHECK_EQ(u32(0x10), (i0 + 1) % 8);
    for (int k = 0; k < 7; k++) r.hle->vblank();
    CHECK_EQ(u32(0x10), (i0 + 8) % 8);
    // keys: held, newly pressed, newly released
    auto entry = [&](uint32_t k) { return u32(0x28 + u32(0x10) * 0x10 + 4 * k); };
    Input in;
    in.buttons = ctrhle::key_bit("start") | ctrhle::key_bit("A");
    r.hle->set_input(in);
    r.hle->vblank();
    CHECK_EQ(entry(0), 0x9u);
    CHECK_EQ(entry(1), 0x9u);
    CHECK_EQ(entry(2), 0u);
    CHECK_EQ(u32(0x1C), 0x9u);  // the PAD state word
    r.hle->vblank();
    CHECK_EQ(entry(0), 0x9u);
    CHECK_EQ(entry(1), 0u);  // not new any more
    in.buttons = ctrhle::key_bit("A");
    r.hle->set_input(in);
    r.hle->vblank();
    CHECK_EQ(entry(0), 0x1u);
    CHECK_EQ(entry(2), 0x8u);  // Start released
    CHECK_EQ(ctrhle::key_bit("zr"), 1u << 15);
    CHECK_EQ(ctrhle::key_bit("nothing"), 0u);
    // circle pad: s16 x in the low half, s16 y in the high half; the direction keys 28-31 from +-41
    in = Input{};
    in.circle_x = 100, in.circle_y = -156;
    r.hle->set_input(in);
    r.hle->vblank();
    CHECK_EQ(entry(3), uint32_t(100) | uint32_t(uint16_t(-156)) << 16);
    CHECK_EQ(entry(0), kKeyCpadRight | kKeyCpadDown);
    CHECK_EQ(entry(1), kKeyCpadRight | kKeyCpadDown);
    CHECK_EQ(u32(0x1C), 0u);  // not in the PAD register word
    in.circle_x = -41, in.circle_y = 40;
    r.hle->set_input(in);
    r.hle->vblank();
    CHECK_EQ(entry(0), kKeyCpadLeft);  // 40 is below the threshold
    CHECK_EQ(entry(2), kKeyCpadRight | kKeyCpadDown);
    // touch screen (0xA8): index at +0x10, pixel entries at +0x20 (x, y, flag), all zero without a touch
    const uint32_t ti = u32(0xA8 + 0x10);
    CHECK(ti < 8);
    for (int i = 0; i < 8; i++) CHECK_EQ(u32(0xA8 + 0x20 + ti * 8 + i % 2 * 4), 0u);
    in = Input{};
    in.touching = true, in.touch_x = 123, in.touch_y = 200;
    r.hle->set_input(in);
    r.hle->vblank();
    const uint32_t ti2 = u32(0xA8 + 0x10);
    CHECK_EQ(ti2, (ti + 1) % 8);
    CHECK_EQ(u16(0xA8 + 0x20 + ti2 * 8), 123u);
    CHECK_EQ(u16(0xA8 + 0x20 + ti2 * 8 + 2), 200u);
    CHECK_EQ(m[0xA8 + 0x20 + ti2 * 8 + 4], 1);
    CHECK_EQ(u16(0xA8 + 0x18), 123u * 4095 / 319);  // the raw entry
    in.touching = false;
    r.hle->set_input(in);
    r.hle->vblank();
    for (int i = 0; i < 8; i++) CHECK_EQ(m[0xA8 + 0x20 + u32(0xA8 + 0x10) * 8 + i], 0);  // released: all zero
    // motion is sampled only after Enable*
    in = Input{};
    in.accel[0] = 5, in.accel[1] = -6, in.accel[2] = 512;
    in.gyro[0] = 1, in.gyro[1] = 2, in.gyro[2] = 3;
    r.hle->set_input(in);
    r.hle->vblank();
    CHECK_EQ(u32(0x108 + 0x10), 0u);
    CHECK_EQ(r.call(*hid, {0x00110000})[1], 0u);
    CHECK_EQ(r.call(*hid, {0x00130000})[1], 0u);
    r.hle->vblank();
    CHECK(r.env.signaled(h[6]));
    CHECK(r.env.signaled(h[7]));
    const uint32_t ai = u32(0x108 + 0x10), gi = u32(0x158 + 0x10);
    CHECK_EQ(ai, 1u);
    CHECK_EQ(gi, 1u);
    CHECK_EQ(u16(0x108 + 0x18), 5u);
    CHECK_EQ(u16(0x108 + 0x1A), uint16_t(-6));
    CHECK_EQ(u16(0x108 + 0x1C), 512u);
    CHECK_EQ(u16(0x108 + 0x20 + ai * 6 + 4), 512u);
    CHECK_EQ(u16(0x158 + 0x18), 1u);  // the current gyroscope entry: x, y, z
    CHECK_EQ(u16(0x158 + 0x1A), 2u);
    CHECK_EQ(u16(0x158 + 0x1C), 3u);
    CHECK_EQ(u16(0x158 + 0x20 + gi * 6), 1u);  // the array entries: x, z, y
    CHECK_EQ(u16(0x158 + 0x20 + gi * 6 + 2), 3u);
    CHECK_EQ(u16(0x158 + 0x20 + gi * 6 + 4), 2u);
    for (int k = 0; k < 31; k++) r.hle->vblank();
    CHECK_EQ(u32(0x158 + 0x10), 0u);  // the gyroscope ring has 32 entries
    CHECK_EQ(r.call(*hid, {0x00120000})[1], 0u);
    r.hle->vblank();
    CHECK_EQ(u32(0x108 + 0x10), (ai + 31) % 8);  // no accelerometer update while disabled
    CHECK_EQ(r.call(*hid, {0x00140000})[1], 0u);
    // coefficient and calibration
    auto co = r.call(*hid, {0x00150000});
    CHECK_EQ(co[0], 0x00150080u);
    float coef;
    std::memcpy(&coef, &co[2], 4);
    CHECK(coef > 14.0f && coef < 15.0f);
    auto cal = r.call(*hid, {0x00160000});
    CHECK_EQ(cal[0], 0x00160180u);
    CHECK_EQ(cal[1], 0u);
    CHECK_EQ(r.call(*hid, {0x00170000})[0], 0x00170080u);
}

void test_input_mixer() {
    std::vector<Input> seen;
    InputMixer mix([&](const Input& in) { seen.push_back(in); });
    Input a, b;
    a.buttons = key_bit("A");
    mix.set(0, a);
    CHECK_EQ(seen.size(), 1u);
    mix.set(0, a);  // unchanged: nothing delivered
    CHECK_EQ(seen.size(), 1u);
    b.buttons = key_bit("B") | (1u << 28);  // a source cannot set the derived circle pad key bits
    b.circle_x = 80, b.circle_y = 10;
    b.touching = true, b.touch_x = 10, b.touch_y = 20;
    b.accel[0] = 7;
    mix.set(1, b);
    CHECK_EQ(seen.back().buttons, key_bit("A") | key_bit("B"));
    CHECK_EQ(seen.back().circle_x, 80);
    CHECK(seen.back().touching && seen.back().touch_x == 10);
    CHECK_EQ(seen.back().accel[0], 7);
    Input c;
    c.circle_x = -100, c.circle_y = 0;
    c.touching = true, c.touch_x = 300, c.touch_y = 5;
    mix.set(2, c);  // further deflection wins the pad, the highest source the touch
    CHECK_EQ(seen.back().circle_x, -100);
    CHECK_EQ(seen.back().touch_x, 300);
    mix.set(1, Input{});
    mix.set(2, Input{});
    CHECK_EQ(seen.back().buttons, key_bit("A"));
    CHECK(!seen.back().touching);
    CHECK_EQ(seen.back().circle_x, 0);
}

struct GspRig : Rig {
    std::shared_ptr<Session> srv_s, gsp;
    uint32_t event = 0, shm = 0, client = 0;
    GspRig() {
        srv_s = srv();
        gsp = service(*srv_s, "gsp::Gpu");
        event = env.create_event(false, "gsp interrupt");
        CHECK_EQ(call(*gsp, {0x00160042, 0, 0, 0xFFFF8001})[1], 0u);  // AcquireRight
        auto rg = call(*gsp, {0x00130042, 1, 0, event});
        CHECK_EQ(rg[0], 0x00130082u);
        CHECK_EQ(rg[1], 0u);
        client = rg[2];
        CHECK_EQ(rg[3], 0u);
        shm = rg[4];
    }
    uint8_t* mem() { return env.objs[shm].bytes.data(); }
    void push_gx(std::vector<uint32_t> cmd) {
        uint8_t* q = mem() + 0x800 + client * 0x200;
        cmd.resize(8, 0);
        const uint32_t slot = (q[0] + q[1]) % 15;
        std::memcpy(q + 0x20 + slot * 0x20, cmd.data(), 0x20);
        q[1]++;
    }
    std::vector<int> interrupts() {  // what the interrupt queue holds, oldest first
        uint8_t* q = mem() + client * 0x40;
        std::vector<int> v;
        for (int i = 0; i < q[1]; i++) v.push_back(q[0xC + (q[0] + i) % 0x34]);
        return v;
    }
    void drain() { mem()[client * 0x40 + 1] = 0; }
};

void test_gsp() {
    GspRig g;
    CHECK_EQ(g.client, 0u);
    CHECK(g.env.objs[g.shm].kind == FakeEnv::Obj::Shared);
    // cache maintenance and the other plain commands just succeed
    CHECK_EQ(g.call(*g.gsp, {0x00080082, 0x14000000, 0x1000, 0, 0xFFFF8001})[1], 0u);
    CHECK_EQ(g.call(*g.gsp, {0x000B0040, 0})[1], 0u);
    // display interrupts: two per frame, the event is signalled
    g.hle->vblank();
    CHECK(g.env.signaled(g.event));
    CHECK((g.interrupts() == std::vector<int>{2, 3}));
    g.drain();
    // a DisplayTransfer through the GX queue: logged with its parameters, acknowledged with PPF
    g.push_gx({0x03, 0x14000000, 0x1F000000, 0x01E00190, 0x01E00190, 0x1000});
    CHECK_EQ(g.call(*g.gsp, {0x000C0000})[1], 0u);  // TriggerCmdReqQueue
    CHECK(g.env.logged("gx DisplayTransfer src 0x14000000 dst 0x1f000000 in dim 0x01e00190 out dim 0x01e00190 flags 0x00001000"));
    CHECK((g.interrupts() == std::vector<int>{4}));
    uint8_t* q = g.mem() + 0x800;
    CHECK_EQ(q[0], 1);  // command index advanced
    CHECK_EQ(q[1], 0);  // total consumed
    g.drain();
    // MemoryFill with both buffers: PSC0 and PSC1; with one: only its unit
    g.push_gx({0x02, 0x1F000000, 0xFF0000FF, 0x1F046500, 0x1F100000, 0, 0x1F146500, 0x00010001});
    g.push_gx({0x02, 0x1F200000, 0, 0x1F246500, 0, 0, 0, 0x201});
    g.call(*g.gsp, {0x000C0000});
    CHECK((g.interrupts() == std::vector<int>{0, 1, 0}));
    CHECK(g.env.logged("gx MemoryFill buf0 0x1f000000-0x1f046500 value 0xff0000ff, buf1 0x1f100000-0x1f146500"));
    g.drain();
    // TextureCopy, ProcessCommandList, RequestDma, FlushCacheRegions
    g.push_gx({0x04, 0x1F000000, 0x1F100000, 0x4000, 0x100, 0x100, 8});
    g.push_gx({0x01, 0x14100000, 0x2000, 1, 0, 0, 0, 1});
    g.push_gx({0x00, 0x14000000, 0x14200000, 0x400, 0, 0, 0, 1});
    g.push_gx({0x05, 0x14000000, 0x100, 0, 0, 0, 0});
    g.call(*g.gsp, {0x000C0000});
    CHECK((g.interrupts() == std::vector<int>{4, 5, 6}));
    CHECK(g.env.logged("gx ProcessCommandList buffer 0x14100000 size 0x2000"));
    CHECK(g.env.logged("gx TextureCopy src 0x1f000000"));
    CHECK(g.env.logged("gx RequestDma src 0x14000000 dst 0x14200000 size 0x400"));
    CHECK(g.env.logged("gx FlushCacheRegions"));
    CHECK_EQ(g.hle->gsp().gx_commands(), uint64_t(7));
    g.drain();
    // the GX queue wraps at 15 entries
    for (int i = 0; i < 20; i++) {
        g.push_gx({0x03, 0x14000000, 0x1F000000, 0, 0, 0});
        g.call(*g.gsp, {0x000C0000});
        g.drain();
    }
    CHECK_EQ(q[0], uint8_t((1 + 2 + 4 + 20) % 15));
    // "stop processing" flag in the command header halts the queue
    g.push_gx({0x03 | 1u << 16, 0x14000000, 0x1F000000});
    g.push_gx({0x03, 0x14000000, 0x1F000000});
    g.call(*g.gsp, {0x000C0000});
    CHECK_EQ(q[1], 1);
    g.drain();
    q[1] = 0;
    // interrupt queue limits: PDC stops at 0x20 and counts what it missed, other interrupts at 0x34 and set the missed flag
    for (int i = 0; i < 20; i++) g.hle->vblank();
    uint8_t* iq = g.mem();
    CHECK_EQ(iq[1], 0x20);
    CHECK_EQ(rd32(iq + 4) , 4u);
    CHECK_EQ(rd32(iq + 8) , 4u);
    g.drain();
    iq[3] = 1;  // skip PDC
    g.hle->vblank();
    CHECK_EQ(iq[1], 0);
    iq[3] = 0;
    // framebuffer info: written by the client, taken over at the next frame
    uint8_t* fb = g.mem() + 0x200;
    fb[0] = 1;
    uint32_t e[7] = {1, 0x1F000000, 0x1F100000, 0x1E0 * 2, 0x00080001, 0, 0};
    std::memcpy(fb + 4 + 0x1C, e, sizeof e);
    fb[1] = 1;
    g.hle->vblank();
    CHECK_EQ(fb[1] & 1, 0);
    CHECK(g.env.logged("gsp framebuffer info top screen: left 0x1f000000 right 0x1f100000"));
    // hardware registers
    g.env.put32(kScratch, 0x12345678);
    CHECK_EQ(g.call(*g.gsp, {0x00010082, 0x0010, 4, 0, kScratch})[1], 0u);
    g.env.put32(kTls + kStaticBufferOffset, desc_static_buffer(4, 0));
    g.env.put32(kTls + kStaticBufferOffset + 4, kScratch + 0x100);
    auto rr = g.call(*g.gsp, {0x00040080, 0x0010, 4});
    CHECK_EQ(rr[1], 0u);
    CHECK_EQ(g.env.get32(kScratch + 0x100), 0x12345678u);
    CHECK_EQ(g.call(*g.gsp, {0x00010082, 0x0011, 4, 0, kScratch})[1], res::OutOfRange);
    // SetBufferSwap is logged
    CHECK_EQ(g.call(*g.gsp, {0x00050200, 0, 1, 0x14000000, 0x14100000, 0x1E0, 0x00080001, 0, 0})[1], 0u);
    CHECK(g.env.logged("gsp SetBufferSwap screen 0"));
}

void test_gsp_without_right() {
    GspRig g;
    CHECK_EQ(g.call(*g.gsp, {0x00170000})[1], 0u);  // ReleaseRight
    g.push_gx({0x03, 0x14000000, 0x1F000000});
    g.call(*g.gsp, {0x000C0000});
    CHECK(g.env.logged("gx DisplayTransfer ignored: the process does not hold the GPU right"));
    CHECK(g.interrupts().empty());
}

// ---- fs ------------------------------------------------------------------------------------------------------------------------

struct FsRig {
    std::string dir;
    Rig* rig = nullptr;
    std::unique_ptr<Rig> owned;
    std::shared_ptr<Session> srv_s, fs;
    std::vector<uint8_t> image;
    explicit FsRig(uint64_t save_size = 0) {
        dir = (fsys::temp_directory_path() / ("ctrhle-fs-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))).string();
        fsys::remove_all(dir);
        // image: NCCH at 0x100, RomFS at +0x2000 (0x1800 bytes), ExeFS at +0x1000 (header 0x200, `.code` at +0x0, 0x40 bytes)
        image.assign(0x8000, 0);
        // RomFS: an IVFC header (master hash 0x20 bytes, level 3 of 0x800 bytes with 0x1000-byte blocks), level 3 at +0x1000
        const uint32_t ivfc[] = {0x43465649, 0x10000, 0x20};
        std::memcpy(&image[0x100 + 0x2000], ivfc, sizeof ivfc);
        const uint32_t l3_size = 0x800, block = 12;
        std::memcpy(&image[0x100 + 0x2000 + 0x44], &l3_size, 4);
        std::memcpy(&image[0x100 + 0x2000 + 0x4C], &block, 4);
        for (size_t i = 0; i < 0x800; i++) image[0x100 + 0x2000 + 0x1000 + i] = uint8_t(i * 7 + 3);
        for (size_t i = 0; i < 0x40; i++) image[0x100 + 0x1000 + 0x200 + 0x20 + i] = uint8_t(0xA0 + i);
        Title t;
        t.source = std::make_shared<arm11::MemorySource>(image);
        t.ncch.offset = 0x100;
        t.ncch.romfs_offset = 0x2000;
        t.ncch.romfs_size = 0x1800;
        t.ncch.exefs_offset = 0x1000;
        t.ncch.exefs_size = 0x400;
        t.exefs = {{".code", 0x20, 0x40, true}, {"icon", 0x100, 0x10, true}};
        t.save_dir = dir;
        t.save_data_size = save_size;
        owned = std::make_unique<Rig>(t);
        rig = owned.get();
        srv_s = rig->srv();
        fs = rig->service(*srv_s, "fs:USER");
    }
    ~FsRig() {
        fs.reset(), srv_s.reset(), owned.reset();  // the open file streams first: Windows cannot remove a directory with open files
        std::error_code ec;
        fsys::remove_all(dir, ec);
    }
    std::vector<uint32_t> call(Session& s, std::vector<uint32_t> w, size_t n = 16) { return rig->call(s, std::move(w), n); }
    // path bytes placed at kScratch + off; returns the address
    uint32_t put(const void* p, uint32_t n, uint32_t off) {
        rig->env.write(kScratch + off, p, n);
        return kScratch + off;
    }
    uint32_t put_utf16(const char* s, uint32_t off, uint32_t& bytes) {
        std::vector<uint8_t> v;
        for (; *s; s++) v.push_back(uint8_t(*s)), v.push_back(0);
        v.push_back(0), v.push_back(0);
        bytes = uint32_t(v.size());
        return put(v.data(), bytes, off);
    }
    uint32_t file_session(const std::vector<uint32_t>& r) {
        CHECK_EQ(r[1], 0u);
        return r[3];
    }
    std::shared_ptr<Session> sess(uint32_t h) { return rig->env.objs.at(h).session; }
};

void test_fs_self_ncch() {
    FsRig f;
    // not initialized yet
    uint8_t romfs_path[12] = {};
    const uint32_t pa = f.put(romfs_path, 12, 0);
    CHECK_EQ(f.call(*f.fs, {0x08030204, 0, 3, 1, 0, 2, 12, 1, 0, 0, 0, desc_static_buffer(12, 0), pa})[1], res::FsNotInitialized);
    CHECK_EQ(f.call(*f.fs, {0x08010002, 0x20, 0})[1], 0u);
    // OpenFileDirectly(SelfNCCH, empty archive path, binary {0,0,0} = RomFS)
    auto o = f.call(*f.fs, {0x08030204, 0, 3, 1, 0, 2, 12, 1, 0, desc_static_buffer(0, 0), 0, desc_static_buffer(12, 1), pa});
    CHECK_EQ(o[0], 0x08030042u);
    const uint32_t h = f.file_session(o);
    auto file = f.sess(h);
    CHECK_EQ(f.call(*file, {0x08040000})[0], 0x080400C0u);
    CHECK_EQ(f.call(*file, {0x08040000})[2], 0x800u);  // level 3 only: the IVFC header and hash levels are not part of the file
    // Read(offset 0x10, 0x20 bytes)
    auto rd = f.call(*file, {0x080200C2, 0x10, 0, 0x20, desc_buffer_write(0x20), kScratch + 0x1000});
    CHECK_EQ(rd[0], 0x08020082u);
    CHECK_EQ(rd[1], 0u);
    CHECK_EQ(rd[2], 0x20u);
    uint8_t buf[0x20];
    f.rig->env.read(kScratch + 0x1000, buf, 0x20);
    for (int i = 0; i < 0x20; i++) CHECK_EQ(buf[i], uint8_t((0x10 + i) * 7 + 3));
    // the first bytes are level 3's, not the IVFC header
    // a read crossing the end returns what is there, one past the end returns nothing
    auto tail = f.call(*file, {0x080200C2, 0x7F0, 0, 0x100, desc_buffer_write(0x100), kScratch + 0x1000});
    CHECK_EQ(tail[2], 0x10u);
    CHECK_EQ(f.call(*file, {0x080200C2, 0x800, 0, 0x10, desc_buffer_write(0x10), kScratch + 0x1000})[2], 0u);
    // read-only
    CHECK_EQ(f.call(*file, {0x08030102, 0, 0, 4, 0, desc_buffer_read(4), kScratch})[1], res::FsAccessDenied);
    CHECK_EQ(f.call(*file, {0x08080000})[1], 0u);  // Close
    CHECK_EQ(f.call(*file, {0x08040000})[1], res::InvalidHandle);
    // ExeFS: binary path {2, ".code\0\0\0"}
    uint8_t exe_path[12] = {2, 0, 0, 0, '.', 'c', 'o', 'd', 'e', 0, 0, 0};
    const uint32_t pe = f.put(exe_path, 12, 0x100);
    auto oe = f.call(*f.fs, {0x08030204, 0, 3, 1, 0, 2, 12, 1, 0, desc_static_buffer(0, 0), 0, desc_static_buffer(12, 1), pe});
    auto code = f.sess(f.file_session(oe));
    CHECK_EQ(f.call(*code, {0x08040000})[2], 0x40u);
    f.call(*code, {0x080200C2, 0, 0, 0x40, desc_buffer_write(0x40), kScratch + 0x1000});
    f.rig->env.read(kScratch + 0x1000, buf, 4);
    CHECK_EQ(buf[0], 0xA0);
    CHECK_EQ(buf[3], 0xA3);
    // an ExeFS file that does not exist, the logo, writing, other archives
    uint8_t none_path[12] = {2, 0, 0, 0, 'n', 'o', 'p', 'e', 0, 0, 0, 0};
    const uint32_t pn = f.put(none_path, 12, 0x200);
    CHECK_EQ(f.call(*f.fs, {0x08030204, 0, 3, 1, 0, 2, 12, 1, 0, desc_static_buffer(0, 0), 0, desc_static_buffer(12, 1), pn})[1], res::FsNotFound);
    uint8_t logo_path[12] = {3, 0, 0, 0};
    const uint32_t pl = f.put(logo_path, 12, 0x300);
    CHECK_EQ(f.call(*f.fs, {0x08030204, 0, 3, 1, 0, 2, 12, 1, 0, desc_static_buffer(0, 0), 0, desc_static_buffer(12, 1), pl})[1], res::FsNotFound);
    CHECK_EQ(f.call(*f.fs, {0x08030204, 0, 3, 1, 0, 2, 12, 3 /* read|write */, 0, desc_static_buffer(0, 0), 0, desc_static_buffer(12, 1), pa})[1], res::FsAccessDenied);
    CHECK_EQ(f.call(*f.fs, {0x08030204, 0, 9 /* SDMC */, 1, 0, 2, 12, 1, 0, desc_static_buffer(0, 0), 0, desc_static_buffer(12, 1), pa})[1], res::FsMediaNotFound);
    CHECK(f.rig->env.logged("archive 0x9 (SDMC): no SD card"));
    CHECK_EQ(f.call(*f.fs, {0x08030204, 0, 0x12345678, 1, 0, 2, 12, 1, 0, desc_static_buffer(0, 0), 0, desc_static_buffer(12, 1), pa})[1], res::FsArchiveNotMounted);
    CHECK(f.rig->env.logged("archive 0x12345678 is not provided"));
    // OpenArchive(SelfNCCH) then OpenFile through the handle
    auto oa = f.call(*f.fs, {0x080C00C2, 3, 1, 0, desc_static_buffer(0, 0), 0});
    CHECK_EQ(oa[0], 0x080C00C0u);
    CHECK_EQ(oa[1], 0u);
    auto of = f.call(*f.fs, {0x080201C2, 0, oa[2], oa[3], 2, 12, 1, 0, desc_static_buffer(12, 0), pa});
    CHECK_EQ(of[0], 0x08020042u);
    CHECK_EQ(of[1], 0u);
    CHECK_EQ(f.call(*f.fs, {0x080E0080, oa[2], oa[3]})[1], 0u);  // CloseArchive
    CHECK_EQ(f.call(*f.fs, {0x080E0080, oa[2], oa[3]})[1], res::InvalidHandle);
    CHECK_EQ(f.call(*f.fs, {0x080201C2, 0, oa[2], oa[3], 2, 12, 1, 0, desc_static_buffer(12, 0), pa})[1], res::InvalidHandle);
    // media type, SD card, card slot
    CHECK_EQ(f.call(*f.fs, {0x08680000})[2], 2u);
    CHECK_EQ(f.call(*f.fs, {0x08170000})[2], 0u);
    CHECK_EQ(f.call(*f.fs, {0x08210000})[2], 1u);
}

void test_fs_save() {
    FsRig f;
    f.call(*f.fs, {0x08610042, 0x0B, 0x20, 0});  // InitializeWithSdkVersion
    // the archive is not there before FormatSaveData: "not found", not a made-up success
    CHECK_EQ(f.call(*f.fs, {0x080C00C2, 4, 1, 0, desc_static_buffer(0, 0), 0})[1], res::FsNotFormatted);
    CHECK_EQ(f.call(*f.fs, {0x084C0242, 4, 1, 0, 0x200, 10, 10, 11, 11, 1, desc_static_buffer(0, 0), 0})[1], 0u);
    auto oa = f.call(*f.fs, {0x080C00C2, 4, 1, 0, desc_static_buffer(0, 0), 0});
    CHECK_EQ(oa[1], 0u);
    const uint32_t ah = oa[2], al = oa[3];
    CHECK_EQ(f.call(*f.fs, {0x08120080, ah, al})[2], 1u << 20);
    uint32_t bytes;
    // a file that does not exist; creating it needs the create flag
    const uint32_t p1 = f.put_utf16("/data.sav", 0, bytes);
    CHECK_EQ(f.call(*f.fs, {0x080201C2, 0, ah, al, 4, bytes, 1, 0, desc_static_buffer(bytes, 0), p1})[1], res::FsNotFound);
    // CreateFile with a size, then it exists
    CHECK_EQ(f.call(*f.fs, {0x08080202, 0, ah, al, 4, bytes, 0, 16, 0, desc_static_buffer(bytes, 0), p1})[1], 0u);
    CHECK_EQ(f.call(*f.fs, {0x08080202, 0, ah, al, 4, bytes, 0, 16, 0, desc_static_buffer(bytes, 0), p1})[1], res::FsFileAlreadyExists);
    CHECK_EQ(fsys::file_size(fsys::path(f.dir) / "files" / "data.sav"), 16u);
    auto of = f.call(*f.fs, {0x080201C2, 0, ah, al, 4, bytes, 3 /* read|write */, 0, desc_static_buffer(bytes, 0), p1});
    CHECK_EQ(of[1], 0u);
    auto file = f.sess(of[3]);
    CHECK_EQ(f.call(*file, {0x08040000})[2], 16u);
    // write 8 bytes at offset 4, read the file back
    const uint8_t data[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    f.rig->env.write(kScratch + 0x800, data, 8);
    auto w = f.call(*file, {0x08030102, 4, 0, 8, 1, desc_buffer_read(8), kScratch + 0x800});
    CHECK_EQ(w[0], 0x08030082u);
    CHECK_EQ(w[1], 0u);
    CHECK_EQ(w[2], 8u);
    uint8_t back[16];
    auto rd = f.call(*file, {0x080200C2, 0, 0, 16, desc_buffer_write(16), kScratch + 0x900});
    CHECK_EQ(rd[2], 16u);
    f.rig->env.read(kScratch + 0x900, back, 16);
    const uint8_t expect[16] = {0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 0, 0, 0, 0};
    CHECK(std::memcmp(back, expect, 16) == 0);
    {  // the bytes are in the host file
        std::ifstream in(fsys::path(f.dir) / "files" / "data.sav", std::ios::binary);
        char hb[16];
        in.read(hb, 16);
        CHECK(std::memcmp(hb, expect, 16) == 0);
    }
    // a write past the end grows the file with zeros; SetSize shrinks it
    f.call(*file, {0x08030102, 20, 0, 4, 1, desc_buffer_read(4), kScratch + 0x800});
    CHECK_EQ(f.call(*file, {0x08040000})[2], 24u);
    CHECK_EQ(f.call(*file, {0x08050080, 8, 0})[1], 0u);
    CHECK_EQ(f.call(*file, {0x08040000})[2], 8u);
    // a read-only open cannot write
    auto ro = f.call(*f.fs, {0x080201C2, 0, ah, al, 4, bytes, 1, 0, desc_static_buffer(bytes, 0), p1});
    CHECK_EQ(f.call(*f.sess(ro[3]), {0x08030102, 0, 0, 4, 1, desc_buffer_read(4), kScratch + 0x800})[1], res::FsAccessDenied);
    // open with the create flag creates; directories; paths cannot leave the archive
    const uint32_t p2 = f.put_utf16("/new.bin", 0x100, bytes);
    CHECK_EQ(f.call(*f.fs, {0x080201C2, 0, ah, al, 4, bytes, 7, 0, desc_static_buffer(bytes, 0), p2})[1], 0u);
    CHECK(fsys::exists(fsys::path(f.dir) / "files" / "new.bin"));
    const uint32_t pd = f.put_utf16("/sub", 0x200, bytes);
    CHECK_EQ(f.call(*f.fs, {0x08090182, 0, ah, al, 4, bytes, 0, desc_static_buffer(bytes, 0), pd})[1], 0u);
    CHECK_EQ(f.call(*f.fs, {0x08090182, 0, ah, al, 4, bytes, 0, desc_static_buffer(bytes, 0), pd})[1], res::FsDirAlreadyExists);
    const uint32_t pf = f.put_utf16("/sub/x", 0x300, bytes);
    CHECK_EQ(f.call(*f.fs, {0x080201C2, 0, ah, al, 4, bytes, 4 | 1, 0, desc_static_buffer(bytes, 0), pf})[1], 0u);
    const uint32_t px = f.put_utf16("/../escape", 0x400, bytes);
    CHECK_EQ(f.call(*f.fs, {0x080201C2, 0, ah, al, 4, bytes, 7, 0, desc_static_buffer(bytes, 0), px})[1], res::FsInvalidPath);
    CHECK(!fsys::exists(fsys::path(f.dir) / "escape"));
    const uint32_t pm = f.put_utf16("/missing/dir/file", 0x500, bytes);
    CHECK_EQ(f.call(*f.fs, {0x080201C2, 0, ah, al, 4, bytes, 7, 0, desc_static_buffer(bytes, 0), pm})[1], res::FsNotFound);
    // ASCII paths work as well; DeleteFile
    const uint32_t pa = f.put("/new.bin", 9, 0x600);
    CHECK_EQ(f.call(*f.fs, {0x08040142, 0, ah, al, 3, 9, desc_static_buffer(9, 0), pa})[1], 0u);
    CHECK(!fsys::exists(fsys::path(f.dir) / "files" / "new.bin"));
    CHECK_EQ(f.call(*f.fs, {0x08040142, 0, ah, al, 3, 9, desc_static_buffer(9, 0), pa})[1], res::FsNotFound);
    // other archives
    CHECK_EQ(f.call(*f.fs, {0x080C00C2, 6 /* ExtSaveData */, 2, 12, desc_static_buffer(12, 0), kScratch})[1], res::FsArchiveNotMounted);
    // formatting again erases the files
    f.call(*f.fs, {0x084C0242, 4, 1, 0, 0x200, 10, 10, 11, 11, 1, desc_static_buffer(0, 0), 0});
    CHECK(!fsys::exists(fsys::path(f.dir) / "files" / "data.sav"));
}

// The whole archive: formats, directories, entries, renames, quota, flags, commit (3dbrew "Savegames", "FS:*").
void test_fs_save_archive() {
    FsRig f;
    f.call(*f.fs, {0x08010002, 0x20, 0});
    {  // the capacity is the ExHeader's save data size
        FsRig small(0x4000);
        small.call(*small.fs, {0x08010002, 0x20, 0});
        small.call(*small.fs, {0x080F0180, 0x200, 4, 8, 5, 9, 1});
        CHECK_EQ(small.call(*small.fs, {0x084500C2, 4, 1, 0, desc_static_buffer(0, 0), 0})[2], 0x4000u);
        auto sa = small.call(*small.fs, {0x080C00C2, 4, 1, 0, desc_static_buffer(0, 0), 0});
        CHECK_EQ(small.call(*small.fs, {0x08120080, sa[2], sa[3]})[2], 0x4000u);
    }
    // FormatThisUserSaveData (block size 0x200, 4 directories, 8 files, buckets 5 and 9, duplicate data) creates the archive as well
    CHECK_EQ(f.call(*f.fs, {0x084500C2, 4, 1, 0, desc_static_buffer(0, 0), 0})[1], res::FsNotFormatted);
    CHECK_EQ(f.call(*f.fs, {0x080F0180, 0x200, 4, 8, 5, 9, 1})[1], 0u);
    auto gi = f.call(*f.fs, {0x084500C2, 4, 1, 0, desc_static_buffer(0, 0), 0});
    CHECK_EQ(gi[0], 0x08450140u);
    CHECK_EQ(gi[1], 0u);
    CHECK_EQ(gi[2], 1u << 20);  // the archive's size
    CHECK_EQ(gi[3], 4u);
    CHECK_EQ(gi[4], 8u);
    CHECK_EQ(gi[5], 1u);
    CHECK_EQ(f.call(*f.fs, {0x084500C2, 6, 1, 0, desc_static_buffer(0, 0), 0})[1], res::FsNotSupported);
    auto oa = f.call(*f.fs, {0x080C00C2, 4, 1, 0, desc_static_buffer(0, 0), 0});
    const uint32_t ah = oa[2], al = oa[3];
    uint32_t bytes;
    // the format survives a new service object (a restart of the process): same directory, same archive
    {
        Title t = f.rig->hle->config().title;
        Rig r2(t);
        auto s2 = r2.srv();
        auto fs2 = r2.service(*s2, "fs:USER");
        r2.call(*fs2, {0x08010002, 0x20, 0});
        auto gi2 = r2.call(*fs2, {0x084500C2, 4, 1, 0, desc_static_buffer(0, 0), 0});
        CHECK_EQ(gi2[1], 0u);
        CHECK_EQ(gi2[3], 4u);
        CHECK_EQ(gi2[4], 8u);
    }
    // files: free bytes shrink by whole blocks, a file that does not fit is refused, space comes back on delete
    uint32_t bbig;
    const uint32_t pbig = f.put_utf16("/big", 0, bbig);
    CHECK_EQ(f.call(*f.fs, {0x08080202, 0, ah, al, 4, bbig, 0, 0xF0000, 0, desc_static_buffer(bbig, 0), pbig})[1], 0u);
    CHECK_EQ(f.call(*f.fs, {0x08120080, ah, al})[2], (1u << 20) - 0xF0000);
    const uint32_t pmed = f.put_utf16("/med", 0x100, bytes);
    CHECK_EQ(f.call(*f.fs, {0x08080202, 0, ah, al, 4, bytes, 0, 0x10001, 0, desc_static_buffer(bytes, 0), pmed})[1], res::FsNotEnoughSpace);
    CHECK(!fsys::exists(fsys::path(f.dir) / "files" / "med"));
    CHECK_EQ(f.call(*f.fs, {0x08080202, 0, ah, al, 4, bytes, 0, 0x10000, 0, desc_static_buffer(bytes, 0), pmed})[1], 0u);
    CHECK_EQ(f.call(*f.fs, {0x08120080, ah, al})[2], 0u);
    // growing a file by a write or SetSize is refused the same way, within the last block it is not
    auto om = f.call(*f.fs, {0x080201C2, 0, ah, al, 4, bytes, 2 /* write */, 0, desc_static_buffer(bytes, 0), pmed});
    auto med = f.sess(om[3]);
    const uint8_t b8[8] = {9, 9, 9, 9, 9, 9, 9, 9};
    f.rig->env.write(kScratch + 0x800, b8, 8);
    CHECK_EQ(f.call(*med, {0x08030102, 0x10000, 0, 8, 1, desc_buffer_read(8), kScratch + 0x800})[1], res::FsNotEnoughSpace);
    CHECK_EQ(f.call(*med, {0x08050080, 0x20000, 0})[1], res::FsNotEnoughSpace);
    CHECK_EQ(f.call(*med, {0x08030102, 0x8000, 0, 8, 1, desc_buffer_read(8), kScratch + 0x800})[1], 0u);
    // read needs the read flag (this one is write only)
    CHECK_EQ(f.call(*med, {0x080200C2, 0, 0, 8, desc_buffer_write(8), kScratch + 0x900})[1], res::FsAccessDenied);
    CHECK_EQ(f.call(*f.fs, {0x08040142, 0, ah, al, 4, bytes, desc_static_buffer(bytes, 0), pmed})[1], 0u);
    CHECK_EQ(f.call(*f.fs, {0x08120080, ah, al})[2], 0x10000u);
    CHECK_EQ(f.call(*f.fs, {0x08040142, 0, ah, al, 4, 0, desc_static_buffer(0, 0), 0})[1], res::FsNotFound);  // the empty path is the root, not a file
    // open flags: none of read/write is refused and creates nothing
    const uint32_t pnf = f.put_utf16("/flags", 0x200, bytes);
    CHECK_EQ(f.call(*f.fs, {0x080201C2, 0, ah, al, 4, bytes, 4 /* create only */, 0, desc_static_buffer(bytes, 0), pnf})[1], res::FsInvalidOpenFlags);
    CHECK(!fsys::exists(fsys::path(f.dir) / "files" / "flags"));
    CHECK_EQ(f.call(*f.fs, {0x08040142, 0, ah, al, 4, bbig, desc_static_buffer(bbig, 0), pbig})[1], 0u);
    // directories, entries
    uint32_t bd;
    const uint32_t pd = f.put_utf16("/dir", 0x300, bd);
    CHECK_EQ(f.call(*f.fs, {0x08090182, 0, ah, al, 4, bd, 0, desc_static_buffer(bd, 0), pd})[1], 0u);
    const uint32_t pd2 = f.put_utf16("/dir/slot0.bin", 0x400, bytes);
    CHECK_EQ(f.call(*f.fs, {0x08080202, 0, ah, al, 4, bytes, 0, 40, 0, desc_static_buffer(bytes, 0), pd2})[1], 0u);
    const uint32_t pd3 = f.put_utf16("/dir/sub", 0x500, bytes);
    CHECK_EQ(f.call(*f.fs, {0x08090182, 0, ah, al, 4, bytes, 0, desc_static_buffer(bytes, 0), pd3})[1], 0u);
    auto od = f.call(*f.fs, {0x080B0102, ah, al, 4, bd, desc_static_buffer(bd, 0), pd});
    CHECK_EQ(od[0], 0x080B0042u);
    CHECK_EQ(od[1], 0u);
    auto dir = f.sess(od[3]);
    auto rd = f.call(*dir, {0x08010042, 8, desc_buffer_write(8 * 0x228), kScratch + 0x2000});
    CHECK_EQ(rd[0], 0x08010082u);
    CHECK_EQ(rd[1], 0u);
    CHECK_EQ(rd[2], 2u);  // slot0.bin, sub (sorted by name)
    uint8_t e[2 * 0x228];
    f.rig->env.read(kScratch + 0x2000, e, sizeof e);
    auto name_of = [&](const uint8_t* p) {
        std::string n;
        for (int i = 0; i < 0x106 && (p[2 * i] | p[2 * i + 1]); i++) n.push_back(char(p[2 * i]));
        return n;
    };
    CHECK(name_of(e) == "slot0.bin");
    CHECK(std::memcmp(e + 0x20C, "SLOT0   ", 8) == 0);
    CHECK(std::memcmp(e + 0x216, "BIN", 3) == 0);
    CHECK_EQ(e[0x21C], 0u);
    CHECK_EQ(rd32(e + 0x220), 40u);
    CHECK(name_of(e + 0x228) == "sub");
    CHECK_EQ(e[0x228 + 0x21C], 1u);
    CHECK_EQ(f.call(*dir, {0x08010042, 8, desc_buffer_write(8 * 0x228), kScratch + 0x2000})[2], 0u);  // the end
    CHECK_EQ(f.call(*dir, {0x08020000})[1], 0u);
    CHECK_EQ(f.call(*dir, {0x08010042, 8, desc_buffer_write(8 * 0x228), kScratch + 0x2000})[1], res::InvalidHandle);
    uint32_t bm;
    const uint32_t pmissing = f.put_utf16("/nodir", 0x600, bm);
    CHECK_EQ(f.call(*f.fs, {0x080B0102, ah, al, 4, bm, desc_static_buffer(bm, 0), pmissing})[1], res::FsNotFound);
    // DeleteDirectory refuses a directory with content; DeleteDirectoryRecursively does not
    CHECK_EQ(f.call(*f.fs, {0x08060142, 0, ah, al, 4, bd, desc_static_buffer(bd, 0), pd})[1], res::FsDirNotEmpty);
    CHECK(fsys::exists(fsys::path(f.dir) / "files" / "dir" / "slot0.bin"));
    // renames: a file, a directory (with its content); an existing target and a missing source are refused
    uint32_t b1, b2;
    const uint32_t from = f.put_utf16("/dir/slot0.bin", 0x700, b1), to = f.put_utf16("/dir/slot1.bin", 0x800, b2);
    auto ren = [&](uint32_t cmd, uint32_t pf, uint32_t nf, uint32_t pt, uint32_t nt) {
        return f.call(*f.fs, {cmd, 0, ah, al, 4, nf, ah, al, 4, nt, desc_static_buffer(nf, 0), pf, desc_static_buffer(nt, 1), pt})[1];
    };
    CHECK_EQ(ren(0x08050244, from, b1, to, b2), 0u);
    CHECK(fsys::exists(fsys::path(f.dir) / "files" / "dir" / "slot1.bin") && !fsys::exists(fsys::path(f.dir) / "files" / "dir" / "slot0.bin"));
    CHECK_EQ(ren(0x08050244, from, b1, to, b2), res::FsNotFound);
    uint32_t b3;
    const uint32_t onto = f.put_utf16("/dir/sub", 0x900, b3);
    CHECK_EQ(ren(0x08050244, to, b2, onto, b3), res::FsDirAlreadyExists);
    uint32_t bn;
    const uint32_t dn = f.put_utf16("/renamed", 0xA00, bn);
    CHECK_EQ(ren(0x080A0244, pd, bd, dn, bn), 0u);
    CHECK(fsys::exists(fsys::path(f.dir) / "files" / "renamed" / "slot1.bin") && !fsys::exists(fsys::path(f.dir) / "files" / "dir"));
    uint32_t bi;
    const uint32_t inside = f.put_utf16("/renamed/sub/inner", 0xB00, bi);
    CHECK_EQ(ren(0x080A0244, dn, bn, inside, bi), res::FsAccessDenied);  // not into itself
    CHECK_EQ(f.call(*f.fs, {0x08070142, 0, ah, al, 4, bn, desc_static_buffer(bn, 0), dn})[1], 0u);
    CHECK(!fsys::exists(fsys::path(f.dir) / "files" / "renamed"));
    CHECK_EQ(f.call(*f.fs, {0x08070142, 0, ah, al, 4, bn, desc_static_buffer(bn, 0), dn})[1], res::FsNotFound);
    // ControlArchive: commit (action 0) works, other actions and other archives are not claimed
    CHECK_EQ(f.call(*f.fs, {0x080D0144, ah, al, 0, 0, 0, desc_static_buffer(0, 0), 0, desc_static_buffer(0, 1), 0})[1], 0u);
    CHECK_EQ(f.call(*f.fs, {0x080D0144, ah, al, 7, 0, 0, desc_static_buffer(0, 0), 0, desc_static_buffer(0, 1), 0})[1], res::FsNotSupported);
    CHECK_EQ(f.call(*f.fs, {0x080D0144, ah + 99, al, 0, 0, 0, desc_static_buffer(0, 0), 0, desc_static_buffer(0, 1), 0})[1], res::InvalidHandle);
    auto self = f.call(*f.fs, {0x080C00C2, 3, 1, 0, desc_static_buffer(0, 0), 0});
    CHECK_EQ(f.call(*f.fs, {0x080D0144, self[2], self[3], 0, 0, 0, desc_static_buffer(0, 0), 0, desc_static_buffer(0, 1), 0})[1], res::FsNotSupported);
    // the files are plain host files: what a game wrote before a restart is read after it
    const uint32_t ps = f.put_utf16("/slot.sav", 0xC00, bytes);
    auto cr = f.call(*f.fs, {0x080201C2, 0, ah, al, 4, bytes, 7, 0, desc_static_buffer(bytes, 0), ps});
    CHECK_EQ(cr[1], 0u);
    const uint8_t save[5] = {'S', 'A', 'V', 'E', '!'};
    f.rig->env.write(kScratch + 0x800, save, 5);
    CHECK_EQ(f.call(*f.sess(cr[3]), {0x08030102, 0, 0, 5, 1, desc_buffer_read(5), kScratch + 0x800})[1], 0u);
    CHECK_EQ(f.call(*f.sess(cr[3]), {0x08090000})[1], 0u);  // Flush
    CHECK_EQ(f.call(*f.sess(cr[3]), {0x08080000})[1], 0u);  // Close
    {
        Title t = f.rig->hle->config().title;
        Rig r2(t);
        auto s2 = r2.srv();
        auto fs2 = r2.service(*s2, "fs:USER");
        r2.call(*fs2, {0x08010002, 0x20, 0});
        auto oa2 = r2.call(*fs2, {0x080C00C2, 4, 1, 0, desc_static_buffer(0, 0), 0});
        CHECK_EQ(oa2[1], 0u);  // formatted: the title is not asked to format again
        std::vector<uint8_t> v;
        for (const char* q = "/slot.sav"; *q; q++) v.push_back(uint8_t(*q)), v.push_back(0);
        v.push_back(0), v.push_back(0);
        const uint32_t pb = uint32_t(v.size());
        r2.env.write(kScratch + 0xC00, v.data(), pb);
        auto of2 = r2.call(*fs2, {0x080201C2, 0, oa2[2], oa2[3], 4, pb, 1, 0, desc_static_buffer(pb, 0), kScratch + 0xC00});
        CHECK_EQ(of2[1], 0u);
        auto file2 = r2.env.objs.at(of2[3]).session;
        CHECK_EQ(r2.call(*file2, {0x08040000})[2], 5u);
        r2.call(*file2, {0x080200C2, 0, 0, 5, desc_buffer_write(5), kScratch + 0x900});
        uint8_t got[5];
        r2.env.read(kScratch + 0x900, got, 5);
        CHECK(std::memcmp(got, save, 5) == 0);
    }
}

void test_fs_without_save_dir() {
    Title t;
    Rig r(t);
    auto s = r.srv();
    auto fs = r.service(*s, "fs:USER");
    r.call(*fs, {0x08010002, 0x20, 0});
    CHECK_EQ(r.call(*fs, {0x080C00C2, 4, 1, 0, desc_static_buffer(0, 0), 0})[1], res::FsArchiveNotMounted);
    CHECK_EQ(r.call(*fs, {0x084C0242, 4, 1, 0, 0x200, 10, 10, 11, 11, 1, desc_static_buffer(0, 0), 0})[1], res::FsArchiveNotMounted);
}

// ---- the small services ----------------------------------------------------------------------------------------------------------

void test_cfg() {
    Title t;
    t.product_code = "CTR-P-AABE";
    t.program_id = 0x0004000000061300ull;
    Rig r(t);
    auto s = r.srv();
    auto cfg = r.service(*s, "cfg:u");
    CHECK_EQ(r.call(*cfg, {0x00020000})[2], 1u);  // USA
    CHECK_EQ(r.call(*cfg, {0x00040000})[2], 1u);
    CHECK_EQ(r.call(*cfg, {0x00050000})[2], 0u);
    auto g = r.call(*cfg, {0x00010082, 1, 0x000A0002, desc_buffer_write(1), kScratch});
    CHECK_EQ(g[0], 0x00010042u);
    CHECK_EQ(g[1], 0u);
    uint8_t lang = 99;
    r.env.read(kScratch, &lang, 1);
    CHECK_EQ(lang, 1);  // English
    // the stereo display settings (block 0x00050005, 0x20 bytes of floats): a title computes its camera from them and divides by the screen height
    // (46.08 mm at +0xC); zeros there made every vertex of a 3D scene NaN
    auto st = r.call(*cfg, {0x00010082, 0x20, 0x00050005, desc_buffer_write(0x20), kScratch});
    CHECK_EQ(st[1], 0u);
    float stereo[8] = {};
    r.env.read(kScratch, stereo, sizeof stereo);
    CHECK(stereo[0] == 62.0f && stereo[1] == 289.0f && stereo[2] == 76.80f && stereo[3] == 46.08f);
    CHECK(stereo[4] == 10.0f && stereo[5] == 5.0f && stereo[6] == 55.58f && stereo[7] == 21.57f);
    // the sound output mode is stereo (1)
    CHECK_EQ(r.call(*cfg, {0x00010082, 1, 0x00070001, desc_buffer_write(1), kScratch})[1], 0u);
    uint8_t mode = 99;
    r.env.read(kScratch, &mode, 1);
    CHECK_EQ(mode, 1);
    // an unknown block is an error, not zeros
    CHECK(r.call(*cfg, {0x00010082, 4, 0x00123456, desc_buffer_write(4), kScratch})[1] != 0);
    CHECK(r.env.logged("block 0x00123456"));
    // the console-unique hash is stable per title
    auto h1 = r.call(*cfg, {0x00030040, 5});
    auto h2 = r.call(*cfg, {0x00030040, 5});
    CHECK(h1[2] == h2[2] && h1[3] == h2[3]);
    Title j;
    j.product_code = "CTR-P-AABJ";
    Rig rj(j);
    auto sj = rj.srv();
    auto cj = rj.service(*sj, "cfg:u");
    CHECK_EQ(rj.call(*cj, {0x00020000})[2], 0u);
    rj.call(*cj, {0x00010082, 1, 0x000A0002, desc_buffer_write(1), kScratch});
    uint8_t jl = 99;
    rj.env.read(kScratch, &jl, 1);
    CHECK_EQ(jl, 0);  // Japanese
    Title e;
    e.product_code = "CTR-P-AABP";
    Rig re(e);
    auto se = re.srv();
    CHECK_EQ(re.call(*re.service(*se, "cfg:u"), {0x00020000})[2], 2u);
}

void test_ptm_ac_ndm() {
    Rig r;
    auto s = r.srv();
    auto ptm = r.service(*s, "ptm:u");
    CHECK_EQ(r.call(*ptm, {0x00070000})[2], 5u);
    CHECK_EQ(r.call(*ptm, {0x00060000})[2], 1u);
    CHECK_EQ(r.call(*ptm, {0x00080000})[2], 0u);
    auto ac = r.service(*s, "ac:u");
    CHECK_EQ(r.call(*ac, {0x000C0000})[0], 0x000C0080u);
    CHECK_EQ(r.call(*ac, {0x000C0000})[2], 0u);  // not connected
    CHECK_EQ(r.call(*ac, {0x000D0000})[2], 0u);
    auto cfgr = r.call(*ac, {0x00010002, desc_buffer_write(0x200), kScratch});
    CHECK_EQ(cfgr[1], 0u);
    auto ndm = r.service(*s, "ndm:u");
    CHECK_EQ(r.call(*ndm, {0x00060040, 0})[1], 0u);
    CHECK_EQ(r.call(*ndm, {0x00070040, 0})[1], 0u);
}

void test_y2r() {
    Rig r;
    auto s = r.srv();
    auto y2r = r.service(*s, "y2r:u");
    CHECK_EQ(r.call(*y2r, {0x002B0000})[1], 0u);            // DriverInitialize
    CHECK_EQ(r.call(*y2r, {0x002A0000})[0], 0x002A0080u);   // PingProcess
    CHECK_EQ(r.call(*y2r, {0x00010040, 9})[1], 0xE0E053EDu);   // input format out of range
    CHECK_EQ(r.call(*y2r, {0x001A0040, 12})[1], 0xE0E053FDu);  // line width not a multiple of 8
    CHECK_EQ(r.call(*y2r, {0x001A0040, 0})[1], 0xE0E053FDu);
    CHECK_EQ(r.call(*y2r, {0x00010040, 0})[1], 0u);
    CHECK_EQ(r.call(*y2r, {0x00020000})[2], 0u);
    CHECK_EQ(r.call(*y2r, {0x00030040, 1})[1], 0u);         // output RGB24
    CHECK_EQ(r.call(*y2r, {0x001A0040, 8})[1], 0u);
    CHECK_EQ(r.call(*y2r, {0x001C0040, 8})[1], 0u);
    CHECK_EQ(r.call(*y2r, {0x001B0000})[2], 8u);
    CHECK_EQ(r.call(*y2r, {0x00200040, 0})[1], 0u);         // Rec 601
    auto co = r.call(*y2r, {0x001F0000});
    CHECK_EQ(co[2], 0x01660100u);                           // coefficient 0 = 0x100 in the low half, 1 = 0x166 in the high half
    auto ev = r.call(*y2r, {0x000F0000});
    CHECK(r.env.objs[ev[3]].kind == FakeEnv::Obj::Event);
    // Y = 0..63 ramp, U = V = 128 (R = Y exactly), received as 8-byte units
    for (uint32_t i = 0; i < 64; i++) r.env.mem[kScratch + i] = uint8_t(i);
    for (uint32_t i = 0; i < 32; i++) r.env.mem[kScratch + 0x100 + i] = 128, r.env.mem[kScratch + 0x200 + i] = 128;
    CHECK_EQ(r.call(*y2r, {0x00100102, kScratch, 64, 64, 0, desc_copy_handles(1), 0xFFFF8001})[1], 0u);
    CHECK_EQ(r.call(*y2r, {0x00110102, kScratch + 0x100, 32, 32, 0, desc_copy_handles(1), 0xFFFF8001})[1], 0u);
    CHECK_EQ(r.call(*y2r, {0x00120102, kScratch + 0x200, 32, 32, 0, desc_copy_handles(1), 0xFFFF8001})[1], 0u);
    CHECK_EQ(r.call(*y2r, {0x00180102, kScratch + 0x1000, 192, 24, 8, desc_copy_handles(1), 0xFFFF8001})[1], 0u);  // 24-byte units, 8-byte gaps
    CHECK_EQ(r.call(*y2r, {0x00260000})[1], 0u);            // StartConversion
    CHECK(r.env.signaled(ev[3]));
    CHECK_EQ(r.call(*y2r, {0x00280000})[2], 0u);            // not busy
    CHECK_EQ(r.env.mem[kScratch + 0x1000 + 2], 0);          // pixel 0 R
    CHECK_EQ(r.env.mem[kScratch + 0x1000 + 3 * 7 + 2], 7);  // pixel 7: the first unit holds 8 pixels
    CHECK_EQ(r.env.mem[kScratch + 0x1000 + 32 + 2], 8);     // pixel 8 starts after the gap
    // SetConversionParams in one command: formats, 16x8, Rec 709
    CHECK_EQ(r.call(*y2r, {0x002901C0, 0x00000100, 8u | 8u << 16, 1u | 0x10u << 16, 0, 0, 0, 0})[1], 0u);
    CHECK_EQ(r.call(*y2r, {0x00040000})[2], 1u);            // output format RGB24 from the parameter block
    CHECK_EQ(r.call(*y2r, {0x00230000})[2], 0x10u);         // alpha
    CHECK_EQ(r.call(*y2r, {0x002901C0, 0x00000100, 12u | 8u << 16, 0, 0, 0, 0, 0})[1], 0xE0E053FDu);
}

void test_dsp() {
    Rig r;
    auto s = r.srv();
    auto dsp = r.service(*s, "dsp::DSP");
    const uint32_t ev = r.env.create_event(false, "dsp");
    CHECK_EQ(r.call(*dsp, {0x00150082, 0, 2, 0, ev})[1], 0u);
    auto sem = r.call(*dsp, {0x00160000});
    CHECK_EQ(sem[0], 0x00160042u);
    CHECK(r.env.objs[sem[3]].kind == FakeEnv::Obj::Event);
    CHECK_EQ(r.call(*dsp, {0x001100C2, 0x1000, 0xFF, 0xFF, desc_buffer_read(0x1000), kScratch})[2], 1u);  // reported as loaded (stub)
    CHECK(r.env.logged("the DSP program is not run"));
    CHECK_EQ(r.call(*dsp, {0x000F0080, 2, 0})[2], 0u);  // pipe readable size: nothing yet
    // the audio pipe: Initialize is answered with 15 structure addresses and the registered pipe event is signalled
    CHECK_EQ(r.call(*dsp, {0x00150082, 2, 2, 0, ev})[1], 0u);
    CHECK(!r.env.signaled(ev));
    const uint32_t init = 0;
    r.env.write(kScratch + 0x100, &init, 4);
    CHECK_EQ(r.call(*dsp, {0x000D0082, 2, 4, desc_static_buffer(4, 1), kScratch + 0x100})[1], 0u);
    CHECK(r.env.signaled(ev));
    CHECK_EQ(r.call(*dsp, {0x000F0080, 2, 0})[2], 32u);
    CHECK_EQ(r.call(*dsp, {0x000F0080, 2, 0})[0], 0x000F0080u);
    r.env.put32(kTls + kStaticBufferOffset, desc_static_buffer(0x40, 0));
    r.env.put32(kTls + kStaticBufferOffset + 4, kScratch + 0x200);
    auto rp = r.call(*dsp, {0x001000C0, 2, 0, 0xABCD0002});  // the size is the low 16 bits: the count first
    CHECK_EQ(rp[0], 0x00100082u);
    CHECK_EQ(rp[2], 2u);
    CHECK_EQ(r.call(*dsp, {0x000F0080, 2, 0})[2], 30u);
    rp = r.call(*dsp, {0x001000C0, 2, 0, 30});
    CHECK_EQ(rp[2], 30u);
    uint16_t resp[16];
    r.env.read(kScratch + 0x200, resp, 32);
    CHECK_EQ(resp[0], 0xBFFF);  // the second read overwrote the buffer: the addresses, the frame counter first
    CHECK_EQ(resp[14], 0xAC5C);
    CHECK_EQ(r.call(*dsp, {0x000F0080, 2, 0})[2], 0u);  // consumed
    CHECK_EQ(r.call(*dsp, {0x000C0040, 0x8000})[2], 0x1FF40000u + 0x10000u);  // DSP word address to process address
    CHECK_EQ(r.call(*dsp, {0x000F0080, 9, 0})[1], res::OutOfRange);
    CHECK_EQ(r.call(*dsp, {0x001F0000})[2], 0u);
}

// The DSP's audio frames and requests do not wait for the lock the other services run under (the GPU model draws a command list under it for
// as long as the frame takes: the audio frames used to wait for it and the application's audio thread starved).
void test_dsp_does_not_wait_for_other_services() {
    Rig r;
    auto s = r.srv();
    auto dsp = r.service(*s, "dsp::DSP");
    std::lock_guard<std::mutex> other_services(r.hle->mutex());
    auto done = std::async(std::launch::async, [&] {
        r.hle->audio_frame();
        r.hle->dsp_summary();
        return r.call(*dsp, {0x000F0080, 2, 0})[1];
    });
    CHECK(done.wait_for(std::chrono::seconds(20)) == std::future_status::ready);
    if (done.wait_for(std::chrono::seconds(0)) == std::future_status::ready) CHECK_EQ(done.get(), 0u);
}

void test_unknown_service_command() {
    Rig r;
    auto s = r.srv();
    auto cfg = r.service(*s, "cfg:u");
    auto u = r.call(*cfg, {0x00EE0040, 0});
    CHECK_EQ(u[0], 0x00EE0040u);
    CHECK_EQ(u[1], res::InvalidCommandHeader);
    CHECK(r.env.logged("cfg:u command 0x00ee not implemented"));
}

}  // namespace

int main() {
    test_results();
    test_srv();
    test_srv_access_list();
    test_apt();
    test_apt_requests();
    test_errf();
    test_hid();
    test_input_mixer();
    test_gsp();
    test_gsp_without_right();
    test_fs_self_ncch();
    test_fs_save();
    test_fs_save_archive();
    test_fs_without_save_dir();
    test_cfg();
    test_ptm_ac_ndm();
    test_dsp();
    test_dsp_does_not_wait_for_other_services();
    test_y2r();
    test_unknown_service_command();
    return check_result();
}
