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
    enum Type { Mutex, Semaphore, Event, Thread, Session, Arbiter, ResourceLimit } type;
    std::string name;
    // mutex
    uint32_t owner = 0, lock_count = 0;
    // semaphore
    int32_t count = 0, max = 0;
    // event: reset type 0 oneshot, 1 sticky, 2 pulse
    int reset = 0;
    bool signaled = false;
    uint64_t pulse_gen = 0;
    // address arbiter: threads waiting, in arrival order
    struct Waiter {
        uint32_t addr;
        bool woken;
    };
    std::vector<std::shared_ptr<Waiter>> waiters;
    // thread
    uint32_t thread_id = 0;
    bool finished = false;
    explicit KObject(Type t) : type(t) {}
};

class Kernel {
public:
    Kernel(arm11rt::System& sys, const arm11::Executable& exe, const arm11rt::Program& program, bool lenient = false);
    // Maps the process: image segments, stack, TLS of the main thread, configuration pages. Returns false with a message on failure.
    bool setup_process(std::string& err);
    // Starts the main thread at the entry point.
    void start_main();
    // Blocks until the process ends (all threads finished, svcExitProcess, a fault) or `timeout_s` elapsed (0: forever). Returns the exit status.
    int wait(double timeout_s);

private:
    arm11rt::System& sys_;
    const arm11::Executable& exe_;
    const arm11rt::Program& prog_;
    bool lenient_;  // an unimplemented SVC is logged and answered with an error instead of stopping the process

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
    void log_ipc(arm11rt::Cpu& c, const std::string& service, const char* what);
};

}  // namespace arm11host
