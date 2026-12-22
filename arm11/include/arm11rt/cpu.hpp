// SPDX-License-Identifier: GPL-3.0-or-later
// arm11rt: runtime library for the C++ that arm11-gen emits. CPU state, the process memory map with a page table, the function table
// used by indirect calls, the SVC dispatch table and the poll point. Nothing here knows a game or a service.
// The runtime is C++17 for GCC and Clang on a little-endian host (it uses the __atomic builtins for the exclusive monitor).
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(__GNUC__) || defined(__clang__)
#define ARM11_LIKELY(x) __builtin_expect(!!(x), 1)
#define ARM11_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define ARM11_LIKELY(x) (x)
#define ARM11_UNLIKELY(x) (x)
#endif

namespace arm11rt {

constexpr uint32_t kPageShift = 12;
constexpr uint32_t kPageSize = 1u << kPageShift;
constexpr uint32_t kPageCount = 1u << (32 - kPageShift);
constexpr uint32_t kMaxDepth = 8192;     // nested guest calls per thread
constexpr int32_t kPollBudget = 1 << 14;  // function entries / backward branches between two slow polls

// Process-wide layout of a 3DS application (3dbrew "Memory layout"); the ExHeader gives text/ro/data and the stack size.
constexpr uint32_t kCodeBase = 0x00100000;
constexpr uint32_t kHeapBase = 0x08000000;
constexpr uint32_t kStackTop = 0x10000000;
constexpr uint32_t kLinearBase = 0x14000000;
constexpr uint32_t kConfigPage = 0x1FF80000;  // kernel configuration memory (read-only)
constexpr uint32_t kSharedPage = 0x1FF81000;
constexpr uint32_t kTlsBase = 0x1FF82000;     // thread-local storage slots of 0x200 bytes
constexpr uint32_t kTlsSlot = 0x200;

enum Perm : uint8_t { PermR = 1, PermW = 2, PermX = 4 };

// A guest-visible error: bad memory access, undefined instruction, call to code that was not recompiled, unsupported feature.
struct Fault : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct ProcessExit {
    int code;
};
struct ThreadExit {};

struct Cpu;
struct System;

// ---- memory -------------------------------------------------------------------------------------------------------------

struct MemInfo {  // what svcQueryMemory reports
    uint32_t base = 0, size = 0;
    uint8_t perm = 0;
    uint32_t state = 0;  // 3dbrew MemoryState: 0 free, 3 static, 4 code, 5 private, 6 shared, 7 continuous ...
};

// 4 GiB guest address space as 4 KiB pages. Read and write permission are two tables of host page pointers (null = not allowed),
// so an access is one load, one test and the access itself. Freed pages go back to the OS but stay reserved on the host.
class Memory {
public:
    Memory();
    ~Memory();
    Memory(const Memory&) = delete;
    Memory& operator=(const Memory&) = delete;

    // Maps zero-filled host memory. Fails (false) when a page of the range is already mapped.
    bool map(uint32_t addr, uint32_t size, uint8_t perm, uint32_t state);
    // Maps host memory the caller owns (a shared memory block) at addr; unmapping leaves its content alone. `size` is rounded up to pages:
    // the block must hold that many bytes.
    bool map_external(uint32_t addr, uint8_t* host, uint32_t size, uint8_t perm, uint32_t state);
    bool unmap(uint32_t addr, uint32_t size);  // pages not mapped are ignored
    bool protect(uint32_t addr, uint32_t size, uint8_t perm);
    bool is_mapped(uint32_t addr) const;
    bool range_mapped(uint32_t addr, uint32_t size) const;
    bool range_free(uint32_t addr, uint32_t size) const;
    MemInfo query(uint32_t addr) const;  // the maximal run of pages with the same permission and state around addr

    // Host-side access (ignores permissions; false when a page is not mapped).
    bool read(uint32_t addr, void* dst, uint32_t n) const;
    bool write(uint32_t addr, const void* src, uint32_t n);
    bool read_cstr(uint32_t addr, std::string& out, uint32_t max) const;

    // The host address of a guest word (any permission; null when the page is not mapped): for kernel code that must update a word atomically with
    // the guest's own LDREX/STREX (address arbiter).
    uint32_t* host_word(uint32_t addr) const {
        uint8_t* p = host_[addr >> kPageShift];
        return p ? reinterpret_cast<uint32_t*>(p + (addr & (kPageSize - 1))) : nullptr;
    }
    uint8_t* const* read_table() const { return rd_; }
    uint8_t* const* write_table() const { return wr_; }

private:
    uint8_t** rd_;
    uint8_t** wr_;
    uint8_t** host_;   // page -> host memory regardless of permission
    uint8_t* perm_;    // per page: Perm bits, plus 0x80 when the page is mapped
    uint32_t* state_;  // per page: MemInfo state
    mutable std::mutex mu_;
    std::vector<std::pair<void*, size_t>> blocks_;
    void set_perm_locked(uint32_t page, uint8_t perm);
};

// ---- programs, functions ------------------------------------------------------------------------------------------------

using GuestFn = void (*)(Cpu&);
struct FnEntry {
    uint32_t key;  // address, bit 0 set for Thumb
    GuestFn fn;
};

struct Program {  // what the generated code exports
    const FnEntry* functions = nullptr;  // sorted by key
    uint32_t count = 0;
    uint32_t entry = 0;  // key of the process entry point
    uint32_t text_base = 0, text_size = 0;
    bool has_hash = false;
    uint8_t code_sha256[32] = {};  // SHA-256 of the decompressed .code the code was generated from
    const char* name = "";
};

// ---- CPU ----------------------------------------------------------------------------------------------------------------

struct Cpu {
    uint32_t r[16] = {};  // r15 is never read by generated code (PC reads are constants)
    uint8_t nf = 0, zf = 0, cf = 0, vf = 0, qf = 0;
    uint8_t ge = 0;  // GE[3:0]
    uint32_t fpscr = 0, fpexc = 0;
    uint32_t s[64] = {};  // VFP single registers; d(n) = s[2n], s[2n+1]. D16-D31 exist for code that saves them.
    uint32_t tpidrurw = 0;  // CP15 c13,c0,2: user read/write thread ID
    uint32_t tls = 0;       // CP15 c13,c0,3: user read-only thread ID = thread local storage address
    uint32_t ex_addr = 0;   // exclusive monitor
    uint64_t ex_val = 0;
    uint8_t ex_size = 0;    // 0: monitor open
    int32_t budget = kPollBudget;
    uint32_t depth = 0;
    uint32_t rv = 0;  // the address the last guest return went to (a function that tail-transferred to another reads it: the callee may have returned into the caller's own code)
    uint32_t pc = 0;  // address of the last instruction recorded when generated with --track-pc, else 0
    uint32_t thread_id = 0;
    System* sys = nullptr;
    uint8_t* const* pg_r = nullptr;
    uint8_t* const* pg_w = nullptr;
    uint32_t ra[kMaxDepth];  // return addresses of the guest call stack (LR values), innermost last
};

// ---- the process --------------------------------------------------------------------------------------------------------

struct System {
    Memory mem;
    bool trace = false;
    std::FILE* trace_out = stderr;
    std::vector<uint32_t> watch;  // function entries logged like --trace does, and only those (every entry takes the slow path while this is not empty)
    bool slow_entries() const { return trace || !watch.empty(); }
    std::atomic<bool> stop{false};  // set by the host (timeout): guest code unwinds at the next poll
    std::function<void(Cpu&, uint32_t imm)> svc_handlers[256];
    std::function<void(Cpu&)> poll_hook;  // called at every slow poll
    std::mutex log_mu;

    void load_program(const Program& p);
    GuestFn find(uint32_t key) const;
    const Program* program() const { return prog_; }
    // Creates a guest thread context bound to this process (not started).
    std::unique_ptr<Cpu> new_cpu(uint32_t thread_id);

private:
    const Program* prog_ = nullptr;
    std::vector<FnEntry> table_;  // open addressing, key 0xFFFFFFFF = empty
    uint32_t mask_ = 0;
};

// ---- dispatch and errors (runtime.cpp) ----------------------------------------------------------------------------------

[[noreturn]] void fault(Cpu& c, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
[[noreturn]] void data_abort(Cpu& c, uint32_t addr, unsigned size, bool write);
std::string guest_backtrace(const Cpu& c);

// Debugging aid (3ds-run --trap-invalid): called for every VFP operation on two non-NaN operands that gives the default NaN (0/0, inf - inf, 0 * inf,
// sqrt of a negative number), with the thread's Cpu and the operands. Null: not called.
extern void (*invalid_op_hook)(Cpu& c, double a, double b);
extern thread_local Cpu* current_cpu;  // the Cpu of the guest code running on this host thread

// Runs the function at `key` as the outermost guest frame of this thread; its return address is the LR the caller set.
void run_function(Cpu& c, uint32_t key);

void call_slow(Cpu& c, uint32_t t, bool push_frame);  // lookup + call, fault when t is not a recompiled function
void enter_slow(Cpu& c, uint32_t addr);
void poll_slow(Cpu& c);
void svc_dispatch(Cpu& c, uint32_t imm);

// A function the generated code calls: pushes the frame (the LR value the caller set), runs, pops.
inline void call(Cpu& c, GuestFn f) {
    if (ARM11_UNLIKELY(c.depth >= kMaxDepth)) fault(c, "guest call stack deeper than %u frames", kMaxDepth);
    c.ra[c.depth++] = c.r[14];
    f(c);
    c.depth--;
}

// Interworking target value (bit 0 = Thumb) -> function table key.
inline uint32_t key_of(uint32_t t) { return (t & 1) ? t : (t & ~3u); }
inline uint32_t key_arm(uint32_t t) { return t & ~3u; }
inline uint32_t key_thumb(uint32_t t) { return (t & ~1u) | 1u; }

inline void icall(Cpu& c, uint32_t t) { call_slow(c, key_of(t), true); }          // BLX Rm, mov lr,pc; mov pc,Rm, ldr pc
inline void icall_key(Cpu& c, uint32_t key) { call_slow(c, key, true); }
inline void tail(Cpu& c, uint32_t t) { call_slow(c, key_of(t), false); }          // indirect branch: the callee returns for us
inline void tail_key(Cpu& c, uint32_t key) { call_slow(c, key, false); }
// True when an indirect branch goes to the return address of the current frame, i.e. it is a return.
inline bool is_return(const Cpu& c, uint32_t key) { return c.depth != 0 && c.ra[c.depth - 1] == key; }

inline void enter(Cpu& c, uint32_t addr) {
    if (ARM11_UNLIKELY(--c.budget < 0)) enter_slow(c, addr);
}
inline void poll(Cpu& c) {
    if (ARM11_UNLIKELY(--c.budget < 0)) poll_slow(c);
}
inline void svc(Cpu& c, uint32_t imm) { svc_dispatch(c, imm); }

}  // namespace arm11rt
