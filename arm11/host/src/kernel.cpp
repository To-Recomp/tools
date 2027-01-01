// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel.hpp"

#include "ctrhle/png.hpp"

#include <algorithm>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "arm11host/host.hpp"

namespace arm11host {

using arm11rt::Cpu;
namespace rt = arm11rt;

namespace {

constexpr uint64_t kSystemTickHz = 268111856;  // ARM11 clock of the 3DS

void hostlog(rt::System& sys, const char* fmt, ...) ARM11_PRINTF_LIKE(2, 3);
void hostlog(rt::System& sys, const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> g(sys.log_mu);
    std::fprintf(stderr, "3ds-run: %s\n", buf);
    std::fflush(stderr);
}

uint64_t pair64(uint32_t lo, uint32_t hi) { return uint64_t(hi) << 32 | lo; }

}  // namespace

KObject::~KObject() { rt::plat::free_aligned(block); }

Kernel::Kernel(rt::System& sys, const arm11::Executable& exe, const rt::Program& program, std::shared_ptr<const arm11::Source> source, Options opt)
    : sys_(sys), exe_(exe), prog_(program), lenient_(opt.lenient), source_(std::move(source)), start_(std::chrono::steady_clock::now()) {
    ctrhle::Config cfg;
    cfg.title.program_id = exe.exheader.program_id;
    cfg.title.product_code = exe.ncch.product_code;
    cfg.title.source = source_;
    cfg.title.ncch = exe.ncch;
    cfg.title.exefs = exe.exefs;
    cfg.title.save_data_size = exe.exheader.save_data_size;
    cfg.title.save_dir = opt.save_dir;
    cfg.vblank_thread = opt.frame_thread;
    cfg.clock_speed = opt.speed;
    serialize_ = !opt.parallel;
    cfg.trace = sys.trace;
    cfg.trace_ipc = opt.trace_ipc;
    cfg.gpu_backend = opt.gpu_backend;
    cfg.gpu_shadow = opt.gpu_shadow;
    cfg.gpu_shadow_dir = opt.gpu_shadow_dir;
    hle_ = std::make_unique<ctrhle::Hle>(static_cast<ctrhle::Env&>(*this), std::move(cfg));
    install();
}

Kernel::~Kernel() = default;

// ---- process setup ------------------------------------------------------------------------------------------------------

bool Kernel::setup_process(std::string& err) {
    for (const arm11::Region& r : exe_.image.regions) {
        const uint8_t perm = uint8_t(rt::PermR | (r.write ? rt::PermW : 0) | (r.exec ? rt::PermX : 0));
        if (!sys_.mem.map(r.base, uint32_t(r.bytes.size()), perm, 4) || !sys_.mem.write(r.base, r.bytes.data(), uint32_t(r.bytes.size()))) {
            err = "cannot map the " + r.name + " segment at the ExHeader address";
            return false;
        }
    }
    const uint32_t stack = std::max<uint32_t>((exe_.exheader.stack_size + 0xFFF) & ~0xFFFu, 0x1000);
    if (!sys_.mem.map(rt::kStackTop - stack, stack, rt::PermR | rt::PermW, 5)) {
        err = "cannot map the main thread stack";
        return false;
    }
    // kernel configuration memory: all zero except the application memory type and size (64 MiB, the legacy layout)
    if (!sys_.mem.map(rt::kConfigPage, 0x2000, rt::PermR | rt::PermW, 6)) {
        err = "cannot map the configuration pages";
        return false;
    }
    const uint32_t appmemalloc = 0x04000000;
    sys_.mem.write(rt::kConfigPage + 0x40, &appmemalloc, 4);
    // DSP memory (3dbrew "Memory layout"): zero, written by the dsp::DSP service only
    if (!sys_.mem.map(0x1FF00000, 0x80000, rt::PermR | rt::PermW, 6)) {
        err = "cannot map the DSP memory";
        return false;
    }
    // VRAM, mapped into the application for gsp::Gpu (3dbrew "Memory layout")
    if (!sys_.mem.map(0x1F000000, 0x600000, rt::PermR | rt::PermW, 6)) {
        err = "cannot map VRAM";
        return false;
    }
    sys_.mem.protect(rt::kConfigPage, 0x1000, rt::PermR);  // read-only for the guest; the shared page stays writable (zeroed)
    return true;
}

uint32_t Kernel::tls_for(uint32_t slot) {
    const uint32_t addr = rt::kTlsBase + slot * rt::kTlsSlot;
    const uint32_t page = addr & ~(rt::kPageSize - 1);
    if (!sys_.mem.is_mapped(page)) sys_.mem.map(page, rt::kPageSize, rt::PermR | rt::PermW, 6);
    return addr;
}

void Kernel::start_main() {
    std::lock_guard<std::mutex> g(mu_);
    auto cpu = std::shared_ptr<Cpu>(sys_.new_cpu(next_thread_id_).release());
    auto self = std::make_shared<KObject>(KObject::Thread);
    self->thread_id = next_thread_id_;
    self->name = "main";
    thread_objs_[next_thread_id_] = self;
    cpu->tls = tls_for(next_thread_id_);
    cpu->r[13] = rt::kStackTop;
    next_thread_id_++;
    live_threads_++;
    threads_.emplace_back(&Kernel::thread_main, this, cpu, prog_.entry, self);
}

void Kernel::thread_main(std::shared_ptr<Cpu> cpu, uint32_t entry_key, std::shared_ptr<KObject> self) {
    if (cpu->thread_id < kMaxThreads) tinfo_[cpu->thread_id].cpu = cpu.get();
    struct Core {
        Baton* b;
        Core(Baton* x, uint32_t priority) : b(x) { if (b) b->lock(priority); }
        ~Core() { if (b) b->unlock(); }
    } core(serialize_ && on_app_core(*cpu) ? &baton_ : nullptr, cpu->thread_id < kMaxThreads ? tinfo_[cpu->thread_id].priority.load() : 0x30);
    try {
        rt::run_function(*cpu, entry_key);
        if (cpu->thread_id == 0) hostlog(sys_, "the entry function of the main thread returned");
    } catch (const rt::ThreadExit&) {
    } catch (const rt::ProcessExit& e) {
        request_exit(e.code);
    } catch (const rt::Fault& f) {
        {
            std::lock_guard<std::mutex> g(sys_.log_mu);
            std::fprintf(stderr, "3ds-run: guest fault: %s\n", f.what());
            std::fflush(stderr);
        }
        // what the registers point at: eight words each, for the registers that hold a mapped address
        for (int i = 0; i < 14; i++) {
            uint32_t probe;
            if (cpu->r[i] >= 0x1000 && sys_.mem.read(cpu->r[i], &probe, 4)) peek(cpu->r[i], 8);
        }
        dump_threads();  // what the other threads were doing
        request_exit(70);
    } catch (const std::exception& e) {
        hostlog(sys_, "internal error on guest thread %u: %s", cpu->thread_id, e.what());
        request_exit(70);
    }
    {
        // the Cpu dies with this function: the dump of a timeout or a fault must not find it any more
        std::lock_guard<std::mutex> g(tinfo_mu_);
        if (cpu->thread_id < kMaxThreads) tinfo_[cpu->thread_id].cpu = nullptr;
    }
    std::lock_guard<std::mutex> g(mu_);
    // a thread that ends releases every mutex it still owns (a thread waiting for one would wait for ever)
    for (auto& kv : handles_)
        if (kv.second->type == KObject::Mutex && kv.second->lock_count != 0 && kv.second->owner == cpu->thread_id) kv.second->lock_count = 0;
    self->finished = true;
    live_threads_--;
    cv_.notify_all();
}

void Kernel::request_exit(int code) {
    std::lock_guard<std::mutex> g(mu_);
    if (!exit_requested_) {
        exit_requested_ = true;
        exit_code_ = code;
        sys_.stop = true;
    }
    cv_.notify_all();
}

int Kernel::wait(double timeout_s) {
    std::unique_lock<std::mutex> lk(mu_);
    auto done = [&] { return exit_requested_ || live_threads_ == 0; };
    if (timeout_s > 0) {
        if (!cv_.wait_for(lk, std::chrono::duration<double>(timeout_s), done)) {
            hostlog(sys_, "timeout after %g s", timeout_s);
            lk.unlock();
            dump_threads();
            dump_arbiters();
            lk.lock();
            exit_requested_ = true;
            exit_code_ = 124;
            sys_.stop = true;
            cv_.notify_all();
        }
    } else {
        cv_.wait(lk, done);
    }
    return exit_code_;
}

void Kernel::dump_threads() {
    for (uint32_t t = 0; t < kMaxThreads; t++) {
        ThreadInfo& ti = tinfo_[t];
        std::lock_guard<std::mutex> tg(tinfo_mu_);  // a thread that ends clears its entry under this lock, before its Cpu is freed
        Cpu* cpu = ti.cpu;
        if (!cpu) continue;
        std::string waiting;
        {
            std::lock_guard<std::mutex> g(mu_);
            waiting = ti.waiting;
        }
        const uint32_t svc = ti.svc;
        std::string line = "thread " + std::to_string(t) + ": ";
        if (ti.in_svc && svc != 0xFFFF) {
            char b[96];
            std::snprintf(b, sizeof b, "in svc 0x%02x %s (r0=%08x r1=%08x r2=%08x)", svc, svc_name(svc), ti.args[0].load(), ti.args[1].load(), ti.args[2].load());
            line += b;
            if (!waiting.empty() && (svc == 0x24 || svc == 0x25)) line += " waiting on " + waiting;
        } else {
            char b[64];
            std::snprintf(b, sizeof b, "running guest code (last svc 0x%02x %s, %llu svcs)", svc, svc == 0xFFFF ? "-" : svc_name(svc), static_cast<unsigned long long>(ti.svcs.load()));
            line += b;
        }
        hostlog(sys_, "%s%s", line.c_str(), rt::guest_backtrace(*cpu).c_str());
    }
}

void Kernel::dump_arbiters() {
    std::lock_guard<std::mutex> g(mu_);
    for (auto& h : handles_) {
        if (h.second->type != KObject::Arbiter) continue;
        for (auto& w : h.second->waiters) {
            uint32_t word = 0;
            sys_.mem.read(w->addr, &word, 4);
            hostlog(sys_, "arbiter 0x%x: thread %u waits on 0x%08x (word %d)%s", h.first, w->thread, w->addr, int32_t(word), w->woken ? ", already woken" : "");
        }
    }
}

void Kernel::log_service_summary() {
    hostlog(sys_, "hle: %s", hle_->gpu_summary().c_str());
    if (const std::string b = hle_->gpu_backend_summary(); !b.empty()) hostlog(sys_, "hle: %s", b.c_str());
    if (const std::string b = hle_->gpu_shadow_summary(); !b.empty()) hostlog(sys_, "hle: %s", b.c_str());
    hostlog(sys_, "hle: %s", hle_->dsp_summary().c_str());
    std::string last;
    for (const auto& r : hle_->requests()) {
        if (r.service != last) hostlog(sys_, "hle: summary service %s", r.service.c_str());
        last = r.service;
        hostlog(sys_, "hle: summary   0x%04x %s x%llu", r.id, r.name.empty() ? "(not implemented)" : r.name.c_str(), static_cast<unsigned long long>(r.count));
    }
}

bool Kernel::screenshot(const std::string& file) {
    std::string stem = file;
    if (stem.size() > 4 && stem.compare(stem.size() - 4, 4, ".png") == 0) stem.resize(stem.size() - 4);
    bool any = false;
    for (uint32_t screen = 0; screen < 2; screen++) {
        ctrhle::pica::Image img;
        if (!hle_->screenshot(screen, img)) {
            hostlog(sys_, "screenshot: the %s screen has no framebuffer yet", screen ? "bottom" : "top");
            continue;
        }
        const std::string path = stem + (screen ? "-bottom.png" : "-top.png");
        size_t lit = 0;
        for (size_t i = 0; i < img.rgba.size(); i += 4) lit += (img.rgba[i] | img.rgba[i + 1] | img.rgba[i + 2]) != 0;
        if (!ctrhle::write_png(path, img.width, img.height, img.rgba.data())) {
            hostlog(sys_, "screenshot: cannot write %s", path.c_str());
            continue;
        }
        hostlog(sys_, "screenshot: %s %ux%u from 0x%08x (stride %u, format 0x%x), %.1f%% of the pixels are not black", path.c_str(), img.width, img.height, img.address, img.stride, img.format,
                100.0 * double(lit) / double(img.width * img.height));
        any = true;
    }
    if (any) {
        hostlog(sys_, "%s", hle_->gpu_summary().c_str());
        if (const std::string b = hle_->gpu_backend_summary(); !b.empty()) hostlog(sys_, "%s", b.c_str());
    }
    return any;
}

void Kernel::peek(uint32_t addr, uint32_t words) {
    std::string line;
    char b[16];
    for (uint32_t i = 0; i < words; i++) {
        uint32_t v = 0;
        if (!sys_.mem.read(addr + 4 * i, &v, 4)) {
            line += " --------";
            continue;
        }
        std::snprintf(b, sizeof b, " %08x", v);
        line += b;
    }
    hostlog(sys_, "peek 0x%08x:%s", addr, line.c_str());
}

void Kernel::peek(const WordRef& ref, uint32_t words) {
    uint32_t addr = 0;
    const auto read = [this](uint32_t a, uint32_t& v) { return read_word(a, v); };
    if (!resolve_word_ref(ref, read, addr)) {
        hostlog(sys_, "peek %s: unmapped", word_ref_name(ref).c_str());
        return;
    }
    if (ref.depth) hostlog(sys_, "peek %s = 0x%08x", word_ref_name(ref).c_str(), addr);
    peek(addr, words);
}

bool Kernel::poke(uint32_t addr, uint32_t value) {
    const bool ok = sys_.mem.write(addr, &value, 4);
    hostlog(sys_, "poke 0x%08x = 0x%08x%s", addr, value, ok ? "" : " (unmapped)");
    return ok;
}

bool Kernel::dump(uint32_t addr, uint32_t len, const std::string& file) {
    std::FILE* f = std::fopen(file.c_str(), "wb");
    if (!f) return false;
    std::vector<uint8_t> page(rt::kPageSize);
    bool ok = true;
    for (uint32_t done = 0; done < len && ok; done += rt::kPageSize) {
        const uint32_t n = std::min<uint32_t>(rt::kPageSize, len - done);
        if (!sys_.mem.read(addr + done, page.data(), n)) std::fill(page.begin(), page.end(), 0);
        ok = std::fwrite(page.data(), 1, n, f) == n;
    }
    ok = std::fclose(f) == 0 && ok;
    hostlog(sys_, "dump 0x%08x + 0x%x -> %s", addr, len, file.c_str());
    return ok;
}

// ---- handles and waiting ------------------------------------------------------------------------------------------------

std::shared_ptr<KObject> Kernel::get(uint32_t handle) {
    std::lock_guard<std::mutex> g(mu_);
    auto it = handles_.find(handle);
    return it == handles_.end() ? nullptr : it->second;
}

uint32_t Kernel::add(std::shared_ptr<KObject> o) {
    std::lock_guard<std::mutex> g(mu_);
    const uint32_t h = next_handle_;
    next_handle_ += 4;
    if (o->name.empty()) {  // guest-created objects are named by their handle, for the wait trace
        static const char* kinds[] = {"mutex", "semaphore", "event", "thread", "session", "arbiter", "resource limit", "shared memory", "timer"};
        char b[48];
        std::snprintf(b, sizeof b, "guest %s 0x%x", kinds[o->type], h);
        o->name = b;
    }
    handles_[h] = std::move(o);
    return h;
}

bool Kernel::signaled(const KObject& o, uint32_t tid, uint64_t snapshot) const {
    switch (o.type) {
        case KObject::Mutex: return o.lock_count == 0 || o.owner == tid;
        case KObject::Semaphore: return o.count > 0;
        case KObject::Event: return o.reset == 2 ? o.pulse_gen != snapshot : o.signaled;
        case KObject::Thread: return o.finished;
        case KObject::Timer: return o.signaled;
        case KObject::Session:
        case KObject::Arbiter:
        case KObject::ResourceLimit:
        case KObject::SharedMemory: return false;
    }
    return false;
}

bool Kernel::first_in_line(const KObject::SyncWaiter& me, const KObject& o) const {
    // what a wait does not use up is everybody's at once: sticky and pulse events and timers, a finished thread
    const bool takes = o.type == KObject::Mutex || o.type == KObject::Semaphore || ((o.type == KObject::Event || o.type == KObject::Timer) && o.reset == 0);
    if (!takes) return true;
    if (o.type == KObject::Mutex && o.lock_count != 0 && o.owner == me.thread) return true;  // a mutex the thread holds is taken again by it alone
    const uint32_t mine = me.thread < kMaxThreads ? tinfo_[me.thread].priority.load() : 0x30;
    bool before_me = true;
    for (const KObject::SyncWaiter* w : o.sync_waiters) {
        if (w == &me) {
            before_me = false;
            continue;
        }
        bool can = true;  // could w take `o` now?
        for (size_t i = 0; i < w->objs.size() && can; i++) {
            if (w->all || w->objs[i] == &o) can = signaled(*w->objs[i], w->thread, w->snap[i]);
            if (!w->all && w->objs[i] == &o) break;
        }
        if (!can) continue;
        const uint32_t theirs = w->thread < kMaxThreads ? tinfo_[w->thread].priority.load() : 0x30;
        if (theirs < mine || (theirs == mine && before_me)) return false;
    }
    return true;
}

void Kernel::update_timer(KObject& o) {
    if (o.type != KObject::Timer || !o.timer_active) return;
    const auto now = std::chrono::steady_clock::now();
    if (now < o.timer_next) return;
    o.signaled = true;
    if (o.timer_interval_ns > 0) {
        const int64_t late = std::chrono::duration_cast<std::chrono::nanoseconds>(now - o.timer_next).count();
        o.timer_next += std::chrono::nanoseconds((late / o.timer_interval_ns + 1) * o.timer_interval_ns);
    } else {
        o.timer_active = false;
    }
}

void Kernel::acquire(KObject& o, uint32_t tid) {
    switch (o.type) {
        case KObject::Mutex: o.owner = tid, o.lock_count++; break;
        case KObject::Semaphore: o.count--; break;
        case KObject::Event:
        case KObject::Timer: if (o.reset == 0) o.signaled = false; break;
        default: break;
    }
}

uint32_t Kernel::wait_objects(Cpu& c, const std::vector<std::shared_ptr<KObject>>& objs, bool all, int64_t timeout_ns, int32_t& index) {
    std::unique_lock<std::mutex> lk(mu_);
    std::vector<uint64_t> snap;
    for (auto& o : objs) snap.push_back(o->pulse_gen);
    const bool forever = timeout_ns < 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(forever ? 0 : timeout_ns);
    bool has_timer = false;
    for (auto& o : objs) has_timer = has_timer || o->type == KObject::Timer;
    if (c.thread_id < kMaxThreads) {
        std::string what;
        for (auto& o : objs) what += (what.empty() ? "" : ", ") + o->name;
        tinfo_[c.thread_id].waiting = what;
    }
    if (sys_.trace) {
        std::string what;
        for (auto& o : objs) what += (what.empty() ? "" : ", ") + o->name;
        std::lock_guard<std::mutex> g(sys_.log_mu);
        std::fprintf(sys_.trace_out, "[t%u] wait%s on %s (timeout %lld ns)\n", c.thread_id, all ? " all" : "", what.c_str(), static_cast<long long>(timeout_ns));
    }
    // The thread is on the waiting list of every object until the wait ends (the kernel hands an object to the waiter of the highest priority).
    KObject::SyncWaiter me{c.thread_id, all, {}, snap};
    for (auto& o : objs) me.objs.push_back(o.get());
    for (auto& o : objs) o->sync_waiters.push_back(&me);
    struct Listed {
        const std::vector<std::shared_ptr<KObject>>& objs;
        KObject::SyncWaiter* w;
        ~Listed() {
            for (auto& o : objs) o->sync_waiters.erase(std::remove(o->sync_waiters.begin(), o->sync_waiters.end(), w), o->sync_waiters.end());
        }
    } listed{objs, &me};
    for (;;) {
        if (sys_.stop) throw rt::ProcessExit{124};
        for (auto& o : objs) update_timer(*o);
        if (all) {
            bool ok = true;
            for (size_t i = 0; i < objs.size() && ok; i++) ok = signaled(*objs[i], c.thread_id, snap[i]) && first_in_line(me, *objs[i]);
            if (ok) {
                for (auto& o : objs) acquire(*o, c.thread_id);
                index = int32_t(objs.size()) - 1;
                return kResultSuccess;
            }
        } else {
            for (size_t i = 0; i < objs.size(); i++)
                if (signaled(*objs[i], c.thread_id, snap[i]) && first_in_line(me, *objs[i])) {
                    acquire(*objs[i], c.thread_id);
                    index = int32_t(i);
                    return kResultSuccess;
                }
        }
        const auto now = std::chrono::steady_clock::now();
        if (!forever && now >= deadline) return kResultTimeout;
        auto until = now + std::chrono::milliseconds(has_timer ? 1 : 20);  // wake regularly to notice a stop request (and an expired timer)
        if (!forever && deadline < until) until = deadline;
        cv_.wait_until(lk, until);
    }
}

// ---- SVCs ---------------------------------------------------------------------------------------------------------------

void Kernel::svc_control_memory(Cpu& c) {
    const uint32_t op = c.r[0], addr0 = c.r[1], size = c.r[3], perm = c.r[4] & 7;
    const uint32_t kind = op & 0xFF;
    const bool linear = (op & 0x10000) != 0;
    const uint32_t len = (size + rt::kPageSize - 1) & ~(rt::kPageSize - 1);
    c.r[1] = addr0;
    if (addr0 & (rt::kPageSize - 1)) { c.r[0] = kResultMisaligned; return; }
    switch (kind) {
        case 3: {  // commit (allocate)
            if (!len) { c.r[0] = kResultBadEnum; return; }
            std::lock_guard<std::mutex> g(mu_);
            uint32_t a = addr0;
            uint32_t& cursor = linear ? linear_cursor_ : heap_cursor_;
            if (!a) a = cursor;
            if (!sys_.mem.map(a, len, uint8_t(perm), linear ? 7 : 5)) { c.r[0] = sys_.mem.range_free(a, len) ? kResultOutOfMemory : kResultBadAddress; return; }
            if (a + len > cursor && a >= cursor) cursor = a + len;
            committed_ += len;
            hostlog(sys_, "svcControlMemory commit %s 0x%08x + 0x%x (committed %llu)", linear ? "linear" : "heap", a, len, (unsigned long long)committed_);
            c.r[0] = kResultSuccess;
            c.r[1] = a;
            return;
        }
        case 1:  // free
            if (!sys_.mem.range_mapped(addr0, len)) { c.r[0] = kResultBadAddress; return; }
            sys_.mem.unmap(addr0, len);
            committed_ -= std::min<uint64_t>(committed_, len);
            c.r[0] = kResultSuccess;
            return;
        case 6:  // protect
            c.r[0] = sys_.mem.protect(addr0, len, uint8_t(perm)) ? kResultSuccess : kResultBadAddress;
            return;
        default:
            hostlog(sys_, "svcControlMemory operation 0x%x (map/unmap of aliases) is not implemented", op);
            c.r[0] = kResultBadEnum;
            return;
    }
}

void Kernel::svc_query_memory(Cpu& c) {
    const rt::MemInfo m = sys_.mem.query(c.r[2]);
    c.r[0] = kResultSuccess;
    c.r[1] = m.base;
    c.r[2] = m.size;
    c.r[3] = m.perm;
    c.r[4] = m.state;
    c.r[5] = 0;
}

void Kernel::svc_create_thread(Cpu& c) {
    const uint32_t entry = c.r[1], arg = c.r[2], stack_top = c.r[3];
    hostlog(sys_, "svcCreateThread priority 0x%x entry 0x%08x arg 0x%08x stack top 0x%08x processor %d (thread %u)", c.r[0], entry, arg, stack_top, int32_t(c.r[4]), next_thread_id_);
    std::shared_ptr<KObject> self;
    std::shared_ptr<Cpu> cpu;
    uint32_t handle;
    {
        std::lock_guard<std::mutex> g(mu_);
        cpu = std::shared_ptr<Cpu>(sys_.new_cpu(next_thread_id_).release());
        self = std::make_shared<KObject>(KObject::Thread);
        self->thread_id = next_thread_id_;
        self->name = "thread " + std::to_string(next_thread_id_);
        thread_objs_[next_thread_id_] = self;
        cpu->tls = tls_for(next_thread_id_);
        if (next_thread_id_ < kMaxThreads) {
            tinfo_[next_thread_id_].priority = c.r[0] & 0x3F;
            tinfo_[next_thread_id_].other_core = int32_t(c.r[4]) >= 1;  // -2 default and -1 all cores run on the application core here
        }
        cpu->r[0] = arg;
        cpu->r[13] = stack_top;
        next_thread_id_++;
        live_threads_++;
        handle = next_handle_;
        next_handle_ += 4;
        handles_[handle] = self;
        threads_.emplace_back(&Kernel::thread_main, this, cpu, rt::key_of(entry), self);
    }
    c.r[0] = kResultSuccess;
    c.r[1] = handle;
}

void Kernel::svc_wait1(Cpu& c) {
    std::shared_ptr<KObject> o;
    if (c.r[0] == kHandleCurrentThread) {
        std::lock_guard<std::mutex> g(mu_);
        o = thread_objs_[c.thread_id];
    } else {
        o = get(c.r[0]);
    }
    if (!o) { c.r[0] = kResultBadHandle; return; }
    int32_t idx;
    c.r[0] = wait_objects(c, {o}, false, int64_t(pair64(c.r[2], c.r[3])), idx);
}

void Kernel::svc_wait_n(Cpu& c) {
    const uint32_t handles = c.r[1], count = c.r[2];
    const bool all = c.r[3] != 0;
    const int64_t timeout = int64_t(pair64(c.r[0], c.r[4]));
    std::vector<std::shared_ptr<KObject>> objs;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t h;
        if (!sys_.mem.read(handles + 4 * i, &h, 4)) { c.r[0] = kResultBadAddress; return; }
        auto o = get(h);
        if (!o) { c.r[0] = kResultBadHandle; return; }
        objs.push_back(o);
    }
    int32_t idx = -1;
    c.r[0] = wait_objects(c, objs, all, timeout, idx);
    c.r[1] = uint32_t(idx);
}

// ArbitrateAddress(arbiter r0, address r1, type r2, value r3, timeout ns r4:r5). Types: 0 signal (wake `value` waiters, -1 = all),
// 1 wait if the word is less than value, 2 decrement the word and wait if it was less than value, 3 and 4 the same with a timeout.
void Kernel::svc_arbitrate_address(Cpu& c) {
    auto arb = get(c.r[0]);
    if (!arb || arb->type != KObject::Arbiter) { c.r[0] = kResultBadHandle; return; }
    const uint32_t addr = c.r[1], type = c.r[2];
    const int32_t value = int32_t(c.r[3]);
    if (type > 4) { c.r[0] = kResultBadEnum; return; }
    if (addr & 3) { c.r[0] = kResultMisaligned; return; }
    std::unique_lock<std::mutex> lk(mu_);
    if (sys_.trace) {
        uint32_t w = 0;
        sys_.mem.read(addr, &w, 4);
        std::lock_guard<std::mutex> g(sys_.log_mu);
        std::fprintf(sys_.trace_out, "[t%u] arbitrate 0x%08x type %u value %d (word %d, %zu waiting)\n", c.thread_id, addr, type, value, int32_t(w), arb->waiters.size());
    }
    if (type == 0) {
        // the kernel wakes the waiters of the highest priority first, equal priorities in the order they began to wait (3dbrew SVC 0x22)
        std::vector<KObject::Waiter*> order;
        for (auto& w : arb->waiters)
            if (w->addr == addr && !w->woken) order.push_back(w.get());
        std::stable_sort(order.begin(), order.end(), [&](const KObject::Waiter* a, const KObject::Waiter* b) {
            return (a->thread < kMaxThreads ? tinfo_[a->thread].priority.load() : 0x30) < (b->thread < kMaxThreads ? tinfo_[b->thread].priority.load() : 0x30);
        });
        int32_t n = value;
        for (KObject::Waiter* w : order) {
            if (n == 0) break;
            w->woken = true;
            n--;
        }
        cv_.notify_all();
        c.r[0] = kResultSuccess;
        return;
    }
    // The compare and the decrement are one atomic step against the guest's own LDREX/STREX users of the word (the kernel does them with an
    // exclusive pair): a plain read and write here would overwrite a concurrent unlock and leave the lock held for ever.
    uint32_t* hw = sys_.mem.host_word(addr);
    if (!hw) { c.r[0] = kResultBadAddress; return; }
    for (;;) {
        uint32_t word = rt::plat::atomic_load(hw);
        if (int32_t(word) >= value) { c.r[0] = kResultSuccess; return; }  // nothing to wait for
        if (type != 2 && type != 4) break;
        if (rt::plat::atomic_cas(hw, word, word - 1)) break;
    }
    auto me = std::make_shared<KObject::Waiter>(KObject::Waiter{addr, false, c.thread_id});
    arb->waiters.push_back(me);
    const bool forever = type < 3;
    const int64_t ns = int64_t(pair64(c.r[4], c.r[5]));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(ns < 0 ? 0 : ns);
    uint32_t result = kResultSuccess;
    for (;;) {
        if (sys_.stop) {
            arb->waiters.erase(std::remove(arb->waiters.begin(), arb->waiters.end(), me), arb->waiters.end());
            throw rt::ProcessExit{124};
        }
        if (me->woken) break;
        const auto now = std::chrono::steady_clock::now();
        if (!forever && now >= deadline) { result = kResultTimeout; break; }
        auto until = now + std::chrono::milliseconds(20);
        if (!forever && deadline < until) until = deadline;
        cv_.wait_until(lk, until);
    }
    arb->waiters.erase(std::remove(arb->waiters.begin(), arb->waiters.end(), me), arb->waiters.end());
    c.r[0] = result;
}

// GetResourceLimitLimitValues / GetResourceLimitCurrentValues(values r0 (s64 each), limit handle r1, names r2 (u32 each), count r3).
// Names (3dbrew): 0 priority, 1 commit, 2 thread, 3 event, 4 mutex, 5 semaphore, 6 timer, 7 shared memory, 8 address arbiter, 9 CPU time.
// The host's limits are its own choice, not the console's: commit is the 64 MiB application memory the configuration page reports,
// priority 0x18 is the lowest priority an application thread may take, the object counts are generous. The current values are real:
// bytes committed through ControlMemory, live threads, and live handles of each kind.
void Kernel::svc_resource_limit_values(Cpu& c, bool current) {
    auto o = get(c.r[1]);
    if (!o || o->type != KObject::ResourceLimit) { c.r[0] = kResultBadHandle; return; }
    const uint32_t values = c.r[0], names = c.r[2], count = c.r[3];
    for (uint32_t i = 0; i < count; i++) {
        uint32_t name;
        if (!sys_.mem.read(names + 4 * i, &name, 4)) { c.r[0] = kResultBadAddress; return; }
        uint64_t v = 0;
        std::lock_guard<std::mutex> g(mu_);
        auto live = [&](KObject::Type t) {
            uint64_t n = 0;
            for (auto& kv : handles_) n += kv.second->type == t;
            return n;
        };
        switch (name) {
            case 0: v = 0x18; break;
            case 1: v = current ? committed_ : 0x04000000; break;
            case 2: v = current ? live_threads_ : 32; break;
            case 3: v = current ? live(KObject::Event) : 64; break;
            case 4: v = current ? live(KObject::Mutex) : 64; break;
            case 5: v = current ? live(KObject::Semaphore) : 64; break;
            case 6: v = 0; break;
            case 7: v = 0; break;
            case 8: v = current ? live(KObject::Arbiter) : 64; break;
            case 9: v = 0; break;
            default: c.r[0] = kResultBadEnum; return;
        }
        if (!sys_.mem.write(values + 8 * i, &v, 8)) { c.r[0] = kResultBadAddress; return; }
    }
    c.r[0] = kResultSuccess;
}

void Kernel::svc_connect_to_port(Cpu& c) {
    std::string name;
    if (!sys_.mem.read_cstr(c.r[1], name, 12)) { c.r[0] = kResultBadAddress; return; }
    auto port = hle_->connect_port(name);
    if (!port) {  // not a port this host serves (services are reached through srv:)
        hostlog(sys_, "service not implemented: %s (svcConnectToPort)", name.c_str());
        c.r[0] = kResultNotFound;
        c.r[1] = 0;
        return;
    }
    c.r[1] = create_session(std::move(port));
    c.r[0] = kResultSuccess;
}

void Kernel::svc_send_sync_request(Cpu& c) {
    auto o = get(c.r[0]);
    if (!o || o->type != KObject::Session || !o->hle) { c.r[0] = kResultBadHandle; return; }
    hle_->handle_request(*o->hle, c.tls);
    const int code = hle_exit_.load();
    if (code >= 0) throw rt::ProcessExit{code};
    c.r[0] = kResultSuccess;  // the request was delivered; the service's result is in the reply
}

// MapMemoryBlock(handle r0, address r1, my permissions r2, other permissions r3)
void Kernel::svc_map_memory_block(Cpu& c) {
    auto o = get(c.r[0]);
    if (!o || o->type != KObject::SharedMemory) { c.r[0] = kResultBadHandle; return; }
    const uint32_t addr = c.r[1];
    if (addr & (rt::kPageSize - 1)) { c.r[0] = kResultMisaligned; return; }
    c.r[0] = sys_.mem.map_external(addr, o->block, o->block_size, uint8_t(c.r[2] & 7), 6) ? kResultSuccess : kResultBadAddress;
}

// ---- ctrhle::Env --------------------------------------------------------------------------------------------------------------

bool Kernel::read(uint32_t addr, void* dst, uint32_t n) { return sys_.mem.read(addr, dst, n); }
bool Kernel::write(uint32_t addr, const void* src, uint32_t n) { return sys_.mem.write(addr, src, n); }

uint32_t Kernel::create_event(bool sticky, const std::string& label) {
    auto o = std::make_shared<KObject>(KObject::Event);
    o->reset = sticky ? 1 : 0;
    o->name = label;
    return add(o);
}
uint32_t Kernel::create_mutex(const std::string& label) {
    auto o = std::make_shared<KObject>(KObject::Mutex);
    o->name = label;
    return add(o);
}
uint32_t Kernel::create_semaphore(int32_t initial, int32_t max, const std::string& label) {
    auto o = std::make_shared<KObject>(KObject::Semaphore);
    o->count = initial, o->max = max;
    o->name = label;
    return add(o);
}
uint32_t Kernel::create_shared_memory(uint32_t size, const std::string& label) {
    auto o = std::make_shared<KObject>(KObject::SharedMemory);
    o->block_size = (size + rt::kPageSize - 1) & ~(rt::kPageSize - 1);
    void* p = rt::plat::alloc_aligned_zeroed(rt::kPageSize, o->block_size);
    if (!p) return 0;
    o->block = static_cast<uint8_t*>(p);
    o->name = label;
    return add(o);
}
uint32_t Kernel::create_session(std::shared_ptr<ctrhle::Session> s) {
    auto o = std::make_shared<KObject>(KObject::Session);
    o->name = s->name;
    o->hle = std::move(s);
    return add(o);
}
uint8_t* Kernel::shared_memory(uint32_t handle, uint32_t* size) {
    auto o = get(handle);
    if (!o || o->type != KObject::SharedMemory) return nullptr;
    if (size) *size = o->block_size;
    return o->block;
}
void Kernel::signal_event(uint32_t handle) {
    auto o = get(handle);
    if (!o || o->type != KObject::Event) return;
    std::lock_guard<std::mutex> g(mu_);
    if (o->reset == 2) o->pulse_gen++;
    else o->signaled = true;
    cv_.notify_all();
}
void Kernel::clear_event(uint32_t handle) {
    auto o = get(handle);
    if (!o || o->type != KObject::Event) return;
    std::lock_guard<std::mutex> g(mu_);
    o->signaled = false;
}
void Kernel::release_semaphore(uint32_t handle, int32_t count) {
    auto o = get(handle);
    if (!o || o->type != KObject::Semaphore) return;
    std::lock_guard<std::mutex> g(mu_);
    o->count = std::min<int32_t>(o->count + count, o->max);
    cv_.notify_all();
}
void Kernel::log(const std::string& line) { ::arm11host::hostlog(sys_, "%s", line.c_str()); }

uint64_t Kernel::system_ticks() const {
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start_).count();
    // floor(ns * Hz / 1e9) without a 128-bit product: ns = q * 1e9 + r, and r * Hz stays far below 2^64
    const uint64_t q = uint64_t(ns) / 1000000000u, r = uint64_t(ns) % 1000000000u;
    return q * kSystemTickHz + r * kSystemTickHz / 1000000000u;
}

void Kernel::install() {
    auto& h = sys_.svc_handlers;
    for (unsigned i = 0; i < 256; i++)
        h[i] = [this, i](Cpu& c, uint32_t) {
            if (lenient_) {  // --lenient: report it, answer with an error and let the title decide
                hostlog(sys_, "svc 0x%02x (%s) is not implemented (answered with an error): r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x", i, svc_name(i), c.r[0], c.r[1], c.r[2], c.r[3], c.r[4]);
                c.r[0] = kResultBadEnum;
                return;
            }
            rt::fault(c, "svc 0x%02x (%s) is not implemented: r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x", i, svc_name(i), c.r[0], c.r[1], c.r[2], c.r[3], c.r[4]);
        };

    h[0x01] = [this](Cpu& c, uint32_t) { svc_control_memory(c); };
    h[0x02] = [this](Cpu& c, uint32_t) { svc_query_memory(c); };
    h[0x03] = [](Cpu& c, uint32_t) { throw rt::ProcessExit{int(c.r[0])}; };
    h[0x08] = [this](Cpu& c, uint32_t) { svc_create_thread(c); };
    h[0x09] = [](Cpu&, uint32_t) { throw rt::ThreadExit{}; };
    h[0x0B] = [this](Cpu& c, uint32_t) {  // GetThreadPriority(thread) -> priority
        std::shared_ptr<KObject> o;
        if (c.r[1] == kHandleCurrentThread) {
            c.r[1] = priority_of(c);
            c.r[0] = kResultSuccess;
            return;
        }
        o = get(c.r[1]);
        if (!o || o->type != KObject::Thread) { c.r[0] = kResultBadHandle; return; }
        c.r[1] = o->thread_id < kMaxThreads ? tinfo_[o->thread_id].priority.load() : 0x30;
        c.r[0] = kResultSuccess;
    };
    h[0x0C] = [this](Cpu& c, uint32_t) {  // SetThreadPriority(thread, priority): takes effect at the next switch
        uint32_t id = c.thread_id;
        if (c.r[0] != kHandleCurrentThread) {
            auto o = get(c.r[0]);
            if (!o || o->type != KObject::Thread) { c.r[0] = kResultBadHandle; return; }
            id = o->thread_id;
        }
        if (c.r[1] > 0x3F) { c.r[0] = kResultBadEnum; return; }
        if (id < kMaxThreads) tinfo_[id].priority = c.r[1];
        c.r[0] = kResultSuccess;
    };
    h[0x0A] = [this](Cpu& c, uint32_t) {  // SleepThread(ns)
        const uint64_t ns = pair64(c.r[0], c.r[1]);
        const auto until = std::chrono::steady_clock::now() + std::chrono::nanoseconds(ns > uint64_t(INT64_MAX) ? INT64_MAX : int64_t(ns));
        if (ns == 0) std::this_thread::yield();
        while (std::chrono::steady_clock::now() < until) {
            if (sys_.stop) throw rt::ProcessExit{124};
            std::this_thread::sleep_for(std::min<std::chrono::nanoseconds>(std::chrono::milliseconds(10), until - std::chrono::steady_clock::now()));
        }
    };
    h[0x13] = [this](Cpu& c, uint32_t) {  // CreateMutex(initially_locked)
        auto o = std::make_shared<KObject>(KObject::Mutex);
        if (c.r[1] & 1) o->owner = c.thread_id, o->lock_count = 1;
        c.r[1] = add(o);
        c.r[0] = kResultSuccess;
    };
    h[0x14] = [this](Cpu& c, uint32_t) {  // ReleaseMutex(handle)
        auto o = get(c.r[0]);
        if (!o || o->type != KObject::Mutex) { c.r[0] = kResultBadHandle; return; }
        std::lock_guard<std::mutex> g(mu_);
        if (o->lock_count == 0 || o->owner != c.thread_id) { c.r[0] = kResultBadHandle; return; }
        if (--o->lock_count == 0) cv_.notify_all();
        c.r[0] = kResultSuccess;
    };
    h[0x15] = [this](Cpu& c, uint32_t) {  // CreateSemaphore(initial, max)
        if (int32_t(c.r[1]) < 0 || int32_t(c.r[2]) < int32_t(c.r[1])) { c.r[0] = kResultBadEnum; return; }
        auto o = std::make_shared<KObject>(KObject::Semaphore);
        o->count = int32_t(c.r[1]);
        o->max = int32_t(c.r[2]);
        c.r[1] = add(o);
        c.r[0] = kResultSuccess;
    };
    h[0x16] = [this](Cpu& c, uint32_t) {  // ReleaseSemaphore(handle in r1, count in r2) -> previous count
        auto o = get(c.r[1]);
        if (!o || o->type != KObject::Semaphore) { c.r[0] = kResultBadHandle; return; }
        std::lock_guard<std::mutex> g(mu_);
        const int32_t n = int32_t(c.r[2]);
        if (n < 0 || o->count + n > o->max) { c.r[0] = kResultOutOfRange; return; }
        c.r[1] = uint32_t(o->count);
        o->count += n;
        cv_.notify_all();
        c.r[0] = kResultSuccess;
    };
    h[0x17] = [this](Cpu& c, uint32_t) {  // CreateEvent(reset type)
        if (c.r[1] > 2) { c.r[0] = kResultBadEnum; return; }
        auto o = std::make_shared<KObject>(KObject::Event);
        o->reset = int(c.r[1]);
        c.r[1] = add(o);
        c.r[0] = kResultSuccess;
    };
    h[0x18] = [this](Cpu& c, uint32_t) {  // SignalEvent
        auto o = get(c.r[0]);
        if (!o || o->type != KObject::Event) { c.r[0] = kResultBadHandle; return; }
        std::lock_guard<std::mutex> g(mu_);
        if (o->reset == 2) o->pulse_gen++;
        else o->signaled = true;
        cv_.notify_all();
        c.r[0] = kResultSuccess;
    };
    h[0x19] = [this](Cpu& c, uint32_t) {  // ClearEvent
        auto o = get(c.r[0]);
        if (!o || o->type != KObject::Event) { c.r[0] = kResultBadHandle; return; }
        std::lock_guard<std::mutex> g(mu_);
        o->signaled = false;
        c.r[0] = kResultSuccess;
    };
    h[0x1F] = [this](Cpu& c, uint32_t) { svc_map_memory_block(c); };
    h[0x20] = [this](Cpu& c, uint32_t) {  // UnmapMemoryBlock(handle r0, address r1)
        auto o = get(c.r[0]);
        if (!o || o->type != KObject::SharedMemory) { c.r[0] = kResultBadHandle; return; }
        c.r[0] = sys_.mem.unmap(c.r[1], o->block_size) ? kResultSuccess : kResultBadAddress;
    };
    h[0x21] = [this](Cpu& c, uint32_t) {  // CreateAddressArbiter
        c.r[1] = add(std::make_shared<KObject>(KObject::Arbiter));
        c.r[0] = kResultSuccess;
    };
    h[0x22] = [this](Cpu& c, uint32_t) { svc_arbitrate_address(c); };
    h[0x23] = [this](Cpu& c, uint32_t) {  // CloseHandle
        std::lock_guard<std::mutex> g(mu_);
        c.r[0] = handles_.erase(c.r[0]) ? kResultSuccess : kResultBadHandle;
    };
    h[0x24] = [this](Cpu& c, uint32_t) { svc_wait1(c); };
    h[0x25] = [this](Cpu& c, uint32_t) { svc_wait_n(c); };
    h[0x27] = [this](Cpu& c, uint32_t) {  // DuplicateHandle(original in r1) -> r1: another handle to the same object
        std::shared_ptr<KObject> o;
        if (c.r[1] == kHandleCurrentThread) {
            std::lock_guard<std::mutex> g(mu_);
            o = thread_objs_[c.thread_id];
        } else {
            o = get(c.r[1]);
        }
        if (!o) { c.r[0] = kResultBadHandle; return; }
        c.r[1] = add(o);
        c.r[0] = kResultSuccess;
    };
    h[0x28] = [this](Cpu& c, uint32_t) {  // GetSystemTick: host time scaled to the ARM11 clock
        const uint64_t ticks = system_ticks();
        c.r[0] = uint32_t(ticks);
        c.r[1] = uint32_t(ticks >> 32);
    };
    h[0x2D] = [this](Cpu& c, uint32_t) { svc_connect_to_port(c); };
    h[0x32] = [this](Cpu& c, uint32_t) { svc_send_sync_request(c); };
    h[0x1A] = [this](Cpu& c, uint32_t) {  // CreateTimer(reset type in r1) -> r1
        if (c.r[1] > 2) { c.r[0] = kResultBadEnum; return; }
        auto o = std::make_shared<KObject>(KObject::Timer);
        o->reset = int(c.r[1]);
        c.r[1] = add(o);
        c.r[0] = kResultSuccess;
    };
    h[0x1B] = [this](Cpu& c, uint32_t) {  // SetTimer(handle r0, initial r3:r2 ns, interval r4:r1 ns)
        auto o = get(c.r[0]);
        if (!o || o->type != KObject::Timer) { c.r[0] = kResultBadHandle; return; }
        const int64_t initial = int64_t(pair64(c.r[2], c.r[3])), interval = int64_t(pair64(c.r[1], c.r[4]));
        if (initial < 0 || interval < 0) { c.r[0] = kResultBadEnum; return; }
        std::lock_guard<std::mutex> g(mu_);
        o->timer_active = true;
        o->timer_next = std::chrono::steady_clock::now() + std::chrono::nanoseconds(initial);
        o->timer_interval_ns = interval;
        c.r[0] = kResultSuccess;
    };
    h[0x1C] = [this](Cpu& c, uint32_t) {  // CancelTimer
        auto o = get(c.r[0]);
        if (!o || o->type != KObject::Timer) { c.r[0] = kResultBadHandle; return; }
        std::lock_guard<std::mutex> g(mu_);
        o->timer_active = false;
        c.r[0] = kResultSuccess;
    };
    h[0x1D] = [this](Cpu& c, uint32_t) {  // ClearTimer
        auto o = get(c.r[0]);
        if (!o || o->type != KObject::Timer) { c.r[0] = kResultBadHandle; return; }
        std::lock_guard<std::mutex> g(mu_);
        o->signaled = false;
        c.r[0] = kResultSuccess;
    };
    h[0x35] = [this](Cpu& c, uint32_t) {  // GetProcessId(handle in r1) -> r1: the one process of this host
        if (c.r[1] != kHandleCurrentProcess) { c.r[0] = kResultBadHandle; return; }
        c.r[1] = process_id();
        c.r[0] = kResultSuccess;
    };
    h[0x37] = [this](Cpu& c, uint32_t) {  // GetThreadId(handle in r1) -> r1
        std::shared_ptr<KObject> o;
        if (c.r[1] == kHandleCurrentThread) {
            std::lock_guard<std::mutex> g(mu_);
            o = thread_objs_[c.thread_id];
        } else {
            o = get(c.r[1]);
        }
        if (!o || o->type != KObject::Thread) { c.r[0] = kResultBadHandle; return; }
        c.r[1] = o->thread_id;
        c.r[0] = kResultSuccess;
    };
    h[0x38] = [this](Cpu& c, uint32_t) {  // GetResourceLimit(process handle in r1) -> r1: only the current process
        if (c.r[1] != kHandleCurrentProcess) { c.r[0] = kResultBadHandle; return; }
        c.r[1] = add(std::make_shared<KObject>(KObject::ResourceLimit));
        c.r[0] = kResultSuccess;
    };
    h[0x39] = [this](Cpu& c, uint32_t) { svc_resource_limit_values(c, false); };
    h[0x3A] = [this](Cpu& c, uint32_t) { svc_resource_limit_values(c, true); };
    h[0x3C] = [this](Cpu& c, uint32_t) {  // Break(reason)
        const uint32_t reason = c.r[0];
        hostlog(sys_, "svcBreak reason %u (%s)", reason, reason == 0 ? "panic" : reason == 1 ? "assert" : reason == 2 ? "user" : reason == 3 ? "load RO" : reason == 4 ? "unload RO" : "unknown");
        throw rt::ProcessExit{1};
    };
    h[0x3D] = [this](Cpu& c, uint32_t) {  // OutputDebugString(ptr, len): the guest's own text goes to stdout
        std::string s(std::min<uint32_t>(c.r[1], 4096), '\0');
        if (!sys_.mem.read(c.r[0], &s[0], uint32_t(s.size()))) { c.r[0] = kResultBadAddress; return; }
        {
            std::lock_guard<std::mutex> g(sys_.log_mu);
            std::fwrite(s.data(), 1, s.size(), stdout);
            if (s.empty() || s.back() != '\n') std::fputc('\n', stdout);
            std::fflush(stdout);
        }
        c.r[0] = kResultSuccess;
    };

    if (serialize_) {  // the application core is free while a thread sleeps, waits or is inside a service call (the service runs on other cores), and a long-running thread is preempted at its slow polls
        for (unsigned i : {0x0Au, 0x22u, 0x24u, 0x25u, 0x32u}) {  // SleepThread, ArbitrateAddress, WaitSynchronization1/N, SendSyncRequest
            auto inner = h[i];
            h[i] = [this, inner](Cpu& c, uint32_t imm) {
                if (!on_app_core(c)) return inner(c, imm);
                baton_.unlock();
                try {
                    inner(c, imm);
                } catch (...) {
                    baton_.lock(priority_of(c));
                    throw;
                }
                baton_.lock(priority_of(c));
            };
        }
        sys_.poll_hook = [this](Cpu& c) {
            if (!on_app_core(c)) return;
            const uint32_t prio = priority_of(c);
            if (baton_.contended(prio)) {
                baton_.unlock();
                baton_.lock(prio);
            }
        };
    }
    for (unsigned i = 0; i < 256; i++) {  // what every thread is doing, for the dump at a timeout
        auto inner = h[i];
        h[i] = [this, i, inner](Cpu& c, uint32_t imm) {
            if (c.thread_id < kMaxThreads) {
                ThreadInfo& ti = tinfo_[c.thread_id];
                ti.args[0] = c.r[0], ti.args[1] = c.r[1], ti.args[2] = c.r[2];
                ti.svc = i;
                ti.svcs++;
                ti.in_svc = true;
                inner(c, imm);
                ti.in_svc = false;
            } else {
                inner(c, imm);
            }
        };
    }
    if (sys_.trace) {  // log every SVC with its arguments and results
        for (unsigned i = 0; i < 256; i++) {
            auto inner = h[i];
            h[i] = [this, i, inner](Cpu& c, uint32_t imm) {
                {
                    std::lock_guard<std::mutex> g(sys_.log_mu);
                    std::fprintf(sys_.trace_out, "[t%u] svc 0x%02x %s r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x\n", c.thread_id, i, svc_name(i), c.r[0], c.r[1], c.r[2], c.r[3], c.r[4]);
                }
                inner(c, imm);
                std::lock_guard<std::mutex> g(sys_.log_mu);
                std::fprintf(sys_.trace_out, "[t%u]   -> r0=%08x r1=%08x r2=%08x\n", c.thread_id, c.r[0], c.r[1], c.r[2]);
            };
        }
    }
}

}  // namespace arm11host
