// SPDX-License-Identifier: GPL-3.0-or-later
// The kernel objects and the SVCs of 3ds-run. Results are 3dbrew result codes where they are known; the rest is documented in the README.
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "arm11/container.hpp"
#include "ctrhle/hle.hpp"
#include "arm11rt/ops.hpp"

namespace arm11host {

constexpr uint32_t kResultSuccess = 0;
constexpr uint32_t kResultTimeout = 0x09401BFE;
constexpr uint32_t kResultOutOfMemory = 0xC860180A;
constexpr uint32_t kResultNotFound = 0xD88007FA;     // no port / service of that name: what every unimplemented service answers
constexpr uint32_t kResultBadEnum = 0xD8E007ED;
constexpr uint32_t kResultMisaligned = 0xD8E007F1;
constexpr uint32_t kResultBadHandle = 0xD8E007F7;
constexpr uint32_t kResultBadAddress = 0xE0E01BF5;
constexpr uint32_t kHandleCurrentThread = 0xFFFF8000, kHandleCurrentProcess = 0xFFFF8001;

struct KObject {
    enum Type { Mutex, Semaphore, Event, Thread, Session, Arbiter, ResourceLimit, SharedMemory, Timer } type;
    std::string name;
    // mutex
    uint32_t owner = 0, lock_count = 0;
    // semaphore
    int32_t count = 0, max = 0;
    // event: reset type 0 oneshot, 1 sticky, 2 pulse
    int reset = 0;
    bool signaled = false;
    uint64_t pulse_gen = 0;
    // timer (reset type in `reset`, signal in `signaled`): armed by SetTimer, evaluated when somebody looks (waits poll every millisecond)
    bool timer_active = false;
    std::chrono::steady_clock::time_point timer_next;
    int64_t timer_interval_ns = 0;
    // address arbiter: threads waiting, in arrival order
    struct Waiter {
        uint32_t addr;
        bool woken;
        uint32_t thread = 0;
    };
    std::vector<std::shared_ptr<Waiter>> waiters;
    // session: a connection to an HLE service (null for sessions this host does not serve)
    std::shared_ptr<ctrhle::Session> hle;
    // shared memory block handed out by a service: page aligned host memory the guest maps with svcMapMemoryBlock
    uint8_t* block = nullptr;
    uint32_t block_size = 0;
    ~KObject();
    // thread
    uint32_t thread_id = 0;
    bool finished = false;
    explicit KObject(Type t) : type(t) {}
};

// Hands the one application core from guest thread to guest thread: first come, first served. 3dbrew "Application core": a title's threads share
// one core and run one at a time (a thread runs until it blocks or is preempted), which is what the code was written against; running them truly
// in parallel loses wakeups in protocols that check a flag in user mode and then wait in the kernel.
class Baton {
public:
    void lock() {
        std::unique_lock<std::mutex> lk(m_);
        const uint64_t t = next_++;
        cv_.wait(lk, [&] { return serving_ == t; });
    }
    void unlock() {
        std::lock_guard<std::mutex> lk(m_);
        serving_++;
        cv_.notify_all();
    }
    bool contended() {
        std::lock_guard<std::mutex> lk(m_);
        return next_ - serving_ > 1;
    }
private:
    std::mutex m_;
    std::condition_variable cv_;
    uint64_t next_ = 0, serving_ = 0;
};

struct Options {
    bool lenient = false;      // an unimplemented SVC is logged and answered with an error instead of stopping the process
    std::string save_dir;      // host directory of the save-data archive; empty: no save data
    std::string trace_ipc;     // log the requests of the services whose name starts with this (ctrhle::Config::trace_ipc)
    bool parallel = false;     // run guest threads truly in parallel instead of one at a time on the application core (see Baton)
    bool frame_thread = true;  // the 60 Hz display interrupt thread of gsp::Gpu
};

class Kernel : private ctrhle::Env {
public:
    Kernel(arm11rt::System& sys, const arm11::Executable& exe, const arm11rt::Program& program, std::shared_ptr<const arm11::Source> source, Options opt);
    ~Kernel();
    // Maps the process: image segments, stack, TLS of the main thread, configuration pages. Returns false with a message on failure.
    bool setup_process(std::string& err);
    // Starts the main thread at the entry point.
    void start_main();
    // Blocks until the process ends (all threads finished, svcExitProcess, a fault) or `timeout_s` elapsed (0: forever). Returns the exit status.
    int wait(double timeout_s);
    // Logs the services and commands the title requested, in the order of their first request, with the number of requests.
    void log_service_summary();
    // Writes both LCD framebuffers as PNG files `<stem>-top.png` and `<stem>-bottom.png` (stem: `file` without a trailing .png) and logs what they hold
    // (size, share of non-black pixels). False when the title has not handed over a framebuffer yet.
    bool screenshot(const std::string& file);
    // Logs `words` guest words from `addr` (a debugging aid: what a polling thread is waiting for).
    void peek(uint32_t addr, uint32_t words);
    // Writes `len` guest bytes from `addr` to `file` (unmapped pages as zeros); false when the file cannot be written.
    bool dump(uint32_t addr, uint32_t len, const std::string& file);
    // The keys the title sees held (3dbrew HID bits).
    void set_buttons(uint32_t held) { hle_->set_buttons(held); }

private:
    arm11rt::System& sys_;
    const arm11::Executable& exe_;
    const arm11rt::Program& prog_;
    bool lenient_;
    std::shared_ptr<const arm11::Source> source_;
    std::unique_ptr<ctrhle::Hle> hle_;
    std::atomic<int> hle_exit_{-1};  // exit status asked for by a service (err:f, APT CloseApplication), -1: none

    std::mutex mu_;
    std::condition_variable cv_;
    std::map<uint32_t, std::shared_ptr<KObject>> handles_;
    uint32_t next_handle_ = 0x100;
    uint32_t next_thread_id_ = 0;
    uint32_t live_threads_ = 0;
    bool exit_requested_ = false;
    int exit_code_ = 0;
    uint32_t heap_cursor_ = arm11rt::kHeapBase, linear_cursor_ = arm11rt::kLinearBase;
    uint64_t committed_ = 0;  // bytes committed through ControlMemory, for the resource limit report
    std::chrono::steady_clock::time_point start_;
    std::vector<std::thread> threads_;
    Baton baton_;
    bool serialize_ = true;
    // what each guest thread is doing, for the dump at a timeout (3ds-run --timeout): the last SVC and whether the thread is still inside it
    struct ThreadInfo {
        std::atomic<uint32_t> svc{0xFFFF};
        std::atomic<bool> in_svc{false};
        std::atomic<uint32_t> args[3] = {};
        std::atomic<uint64_t> svcs{0};
        std::atomic<arm11rt::Cpu*> cpu{nullptr};
        std::string waiting;  // under mu_: the objects a WaitSynchronization is blocked on
    };
    static constexpr uint32_t kMaxThreads = 128;
    std::mutex tinfo_mu_;  // guards `cpu` of tinfo_ against the end of the thread it points to
    ThreadInfo tinfo_[kMaxThreads];
    void dump_threads();
    void dump_arbiters();
    std::map<uint32_t, std::shared_ptr<KObject>> thread_objs_;  // by thread id

    void install();
    std::shared_ptr<KObject> get(uint32_t handle);
    uint32_t add(std::shared_ptr<KObject> o);
    uint32_t tls_for(uint32_t slot);
    void thread_main(std::shared_ptr<arm11rt::Cpu> cpu, uint32_t entry_key, std::shared_ptr<KObject> self);
    void request_exit(int code);

    // waiting
    uint32_t wait_objects(arm11rt::Cpu& c, const std::vector<std::shared_ptr<KObject>>& objs, bool all, int64_t timeout_ns, int32_t& index);
    bool signaled(const KObject& o, uint32_t tid, uint64_t snapshot) const;
    static void update_timer(KObject& o);
    void acquire(KObject& o, uint32_t tid);

    // svcs
    void svc_control_memory(arm11rt::Cpu& c);
    void svc_query_memory(arm11rt::Cpu& c);
    void svc_create_thread(arm11rt::Cpu& c);
    void svc_wait1(arm11rt::Cpu& c);
    void svc_wait_n(arm11rt::Cpu& c);
    void svc_connect_to_port(arm11rt::Cpu& c);
    void svc_send_sync_request(arm11rt::Cpu& c);
    void svc_arbitrate_address(arm11rt::Cpu& c);
    void svc_resource_limit_values(arm11rt::Cpu& c, bool current);
    void svc_map_memory_block(arm11rt::Cpu& c);
    uint64_t system_ticks() const;

    // ctrhle::Env
    bool read(uint32_t addr, void* dst, uint32_t n) override;
    bool write(uint32_t addr, const void* src, uint32_t n) override;
    uint32_t create_event(bool sticky, const std::string& label) override;
    uint32_t create_mutex(const std::string& label) override;
    uint32_t create_semaphore(int32_t initial, int32_t max, const std::string& label) override;
    uint32_t create_shared_memory(uint32_t size, const std::string& label) override;
    uint32_t create_session(std::shared_ptr<ctrhle::Session> s) override;
    uint8_t* shared_memory(uint32_t handle, uint32_t* size) override;
    void signal_event(uint32_t handle) override;
    void clear_event(uint32_t handle) override;
    void release_semaphore(uint32_t handle, int32_t count) override;
    uint32_t process_id() override { return 0x1F; }
    uint64_t ticks() override { return system_ticks(); }
    void exit_process(int code) override { hle_exit_ = code; }
    void log(const std::string& line) override;
};

}  // namespace arm11host
