// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <cfenv>
#include <cstdarg>
#include <cstring>
#include <thread>

#include "arm11rt/ops.hpp"

namespace arm11rt {

// ---- System -------------------------------------------------------------------------------------------------------------

void System::load_program(const Program& p) {
    prog_ = &p;
    uint32_t cap = 16;
    while (cap < p.count * 2u) cap <<= 1;
    table_.assign(cap, FnEntry{0xFFFFFFFFu, nullptr});
    mask_ = cap - 1;
    for (uint32_t i = 0; i < p.count; i++) {
        uint32_t h = (p.functions[i].key * 2654435761u) & mask_;
        while (table_[h].fn) h = (h + 1) & mask_;
        table_[h] = p.functions[i];
    }
}

GuestFn System::find(uint32_t key) const {
    if (table_.empty()) return nullptr;
    uint32_t h = (key * 2654435761u) & mask_;
    while (table_[h].key != 0xFFFFFFFFu) {
        if (table_[h].key == key) return table_[h].fn;
        h = (h + 1) & mask_;
    }
    return nullptr;
}

std::unique_ptr<Cpu> System::new_cpu(uint32_t thread_id) {
    std::unique_ptr<Cpu> c(new Cpu);
    c->sys = this;
    c->pg_r = mem.read_table();
    c->pg_w = mem.write_table();
    c->thread_id = thread_id;
    c->budget = slow_entries() ? 0 : kPollBudget;  // with tracing every function entry takes the slow path
    return c;
}

// ---- errors -------------------------------------------------------------------------------------------------------------

std::string guest_backtrace(const Cpu& c) {
    std::string s;
    char buf[64];
    const uint32_t n = c.depth;
    for (uint32_t i = 0; i < n && i < 12; i++) {
        std::snprintf(buf, sizeof buf, "\n    return to 0x%08x", c.ra[n - 1 - i] & ~1u);
        s += buf;
        if (c.ra[n - 1 - i] & 1) s += " (Thumb)";
    }
    if (n > 12) s += "\n    ...";
    return s;
}

void fault(Cpu& c, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    std::string m = "arm11rt: thread " + std::to_string(c.thread_id) + ": " + buf;
    char pc[64];
    if (c.pc) {
        std::snprintf(pc, sizeof pc, " (last instruction recorded: 0x%08x)", c.pc);
        m += pc;
    }
    m += "; r0-r12 = ";
    for (int i = 0; i < 13; i++) {
        std::snprintf(pc, sizeof pc, "%08x%s", c.r[i], i < 12 ? " " : "");
        m += pc;
    }
    std::snprintf(pc, sizeof pc, ", sp = %08x, lr = %08x", c.r[13], c.r[14]);
    m += pc;
    m += guest_backtrace(c);
    throw Fault(m);
}

void data_abort(Cpu& c, uint32_t addr, unsigned size, bool write) {
    const char* why = c.sys->mem.is_mapped(addr) ? "the page is mapped without that permission" : "the page is not mapped";
    fault(c, "data abort: %s of %u byte(s) at 0x%08x: %s", write ? "write" : "read", size, addr, why);
}

uint32_t ld_slow(Cpu& c, uint32_t a, unsigned n) {
    uint32_t v = 0;
    for (unsigned i = 0; i < n; i++) {
        const uint8_t* p = c.pg_r[(a + i) >> kPageShift];
        if (!p) data_abort(c, a + i, n, false);
        v |= uint32_t(p[(a + i) & (kPageSize - 1)]) << (8 * i);
    }
    return v;
}

void st_slow(Cpu& c, uint32_t a, uint32_t v, unsigned n) {
    for (unsigned i = 0; i < n; i++)
        if (!c.pg_w[(a + i) >> kPageShift]) data_abort(c, a + i, n, true);
    for (unsigned i = 0; i < n; i++) c.pg_w[(a + i) >> kPageShift][(a + i) & (kPageSize - 1)] = uint8_t(v >> (8 * i));
}

void unsupported(Cpu& c, uint32_t addr, const char* what) { fault(c, "unsupported instruction at 0x%08x: %s", addr, what); }
void undefined(Cpu& c, uint32_t addr, uint32_t raw) { fault(c, "undefined instruction 0x%08x at 0x%08x", raw, addr); }
void bkpt(Cpu& c, uint32_t imm) { fault(c, "BKPT 0x%x", imm); }
void fell_off(Cpu& c, uint32_t addr, const char* why) { fault(c, "execution reached 0x%08x, which the recompiler could not translate (%s)", addr, why); }
void bad_table(Cpu& c, uint32_t addr, uint32_t value) { fault(c, "jump table at 0x%08x: value 0x%08x is not an entry", addr, value); }
void barrier() { std::atomic_thread_fence(std::memory_order_seq_cst); }
void hint_yield(Cpu& c) {
    poll(c);
    std::this_thread::yield();
}

void vmsr(Cpu& c, uint32_t id, uint32_t v, uint32_t addr) {
    switch (id) {
        case 1:
            c.fpscr = v;
            std::feclearexcept(FE_ALL_EXCEPT);
            return;
        case 8: c.fpexc = v; return;
        default: unsupported(c, addr, "vmsr to a VFP system register other than FPSCR and FPEXC");
    }
}

// ---- VFP short vectors ---------------------------------------------------------------------------------------------------

namespace {
template <class T> T vec_apply(unsigned op, T acc, T a, T b) {
    switch (op) {
        case kVAdd: return fp_add(a, b);
        case kVSub: return fp_sub(a, b);
        case kVMul: return fp_mul(a, b);
        case kVNmul: return -fp_mul(a, b);
        case kVDiv: return fp_div(a, b);
        case kVMla: return fp_add(acc, fp_mul(a, b));
        case kVMls: return fp_sub(acc, fp_mul(a, b));
        case kVNmla: return fp_sub(-acc, fp_mul(a, b));
        case kVNmls: return fp_add(-acc, fp_mul(a, b));
        case kVAbs: return std::fabs(b);
        case kVNeg: return -b;
        case kVSqrt: return fp_sqrt(b);
        default: return b;  // kVCpy
    }
}
}  // namespace

void vfp_vector(Cpu& c, unsigned op, bool dbl, unsigned d, unsigned n, unsigned m) {
    const unsigned bank = dbl ? 4 : 8, mask = bank - 1;
    const unsigned stride = ((c.fpscr >> 20) & 3) == 3 ? 2 : 1;
    const unsigned count = d < bank ? 1 : ((c.fpscr >> 16) & 7) + 1;
    const bool m_scalar = m < bank;
    for (unsigned i = 0; i < count; i++) {
        const unsigned di = (d & ~mask) | ((d + i * stride) & mask);
        const unsigned ni = (n & ~mask) | ((n + i * stride) & mask);
        const unsigned mi = m_scalar ? m : (m & ~mask) | ((m + i * stride) & mask);
        if (dbl) fset64(c, int(di), vec_apply<double>(op, fget64(c, int(di)), fget64(c, int(ni)), fget64(c, int(mi))));
        else fset32(c, int(di), vec_apply<float>(op, fget32(c, int(di)), fget32(c, int(ni)), fget32(c, int(mi))));
    }
}

// ---- dispatch -----------------------------------------------------------------------------------------------------------

void call_slow(Cpu& c, uint32_t key, bool push_frame) {
    GuestFn f = c.sys->find(key);
    if (!f)
        fault(c, "%s to 0x%08x (%s state) is not the start of a recompiled function: the analysis did not find code there, or the target is not code",
              push_frame ? "indirect call" : "indirect branch", key & ~1u, (key & 1) ? "Thumb" : "ARM");
    if (push_frame) {
        if (ARM11_UNLIKELY(c.depth >= kMaxDepth)) fault(c, "guest call stack deeper than %u frames", kMaxDepth);
        c.ra[c.depth++] = c.r[14];
        f(c);
        c.depth--;
    } else {
        f(c);
    }
}

void (*invalid_op_hook)(Cpu&, double, double) = nullptr;
thread_local Cpu* current_cpu = nullptr;

void run_function(Cpu& c, uint32_t key) {
    current_cpu = &c;
    GuestFn f = c.sys->find(key);
    if (!f) fault(c, "entry 0x%08x is not a recompiled function", key & ~1u);
    call(c, f);  // the frame's return address is LR, so that a return through a copy of LR works in the outermost function too
}

void poll_slow(Cpu& c) {
    c.budget = c.sys->slow_entries() ? 0 : kPollBudget;
    if (c.sys->stop.load(std::memory_order_relaxed)) throw ProcessExit{124};
    if (c.sys->poll_hook) c.sys->poll_hook(c);
}

void enter_slow(Cpu& c, uint32_t addr) {
    if (c.sys->trace || std::find(c.sys->watch.begin(), c.sys->watch.end(), addr & ~1u) != c.sys->watch.end()) {
        std::lock_guard<std::mutex> g(c.sys->log_mu);
        std::fprintf(c.sys->trace_out, "[t%u] %08x depth=%u r0=%08x r1=%08x r2=%08x r3=%08x sp=%08x lr=%08x\n", c.thread_id, addr, c.depth, c.r[0], c.r[1],
                     c.r[2], c.r[3], c.r[13], c.r[14]);
    }
    poll_slow(c);
}

void svc_dispatch(Cpu& c, uint32_t imm) {
    if (imm > 0xFF || !c.sys->svc_handlers[imm]) fault(c, "svc 0x%x is not implemented", imm);
    c.sys->svc_handlers[imm](c, imm);
}

// ---- exclusive monitor and swap -----------------------------------------------------------------------------------------

namespace {
uint8_t* host_ptr(Cpu& c, uint32_t a, unsigned size, bool write) {
    if (a & (size - 1)) fault(c, "unaligned %u-byte exclusive/atomic access at 0x%08x", size, a);
    uint8_t* p = (write ? c.pg_w : c.pg_r)[a >> kPageShift];
    if (!p) data_abort(c, a, size, write);
    return p + (a & (kPageSize - 1));
}
}  // namespace

uint32_t ldrex(Cpu& c, uint32_t a, unsigned size) {
    uint8_t* p = host_ptr(c, a, size, false);
    uint32_t v;
    switch (size) {
        case 1: v = __atomic_load_n(p, __ATOMIC_SEQ_CST); break;
        case 2: v = __atomic_load_n(reinterpret_cast<uint16_t*>(p), __ATOMIC_SEQ_CST); break;
        default: v = __atomic_load_n(reinterpret_cast<uint32_t*>(p), __ATOMIC_SEQ_CST); break;
    }
    c.ex_addr = a, c.ex_val = v, c.ex_size = uint8_t(size);
    return v;
}

uint32_t strex(Cpu& c, uint32_t a, uint32_t v, unsigned size) {
    uint8_t* p = host_ptr(c, a, size, true);
    const bool armed = c.ex_size == size && c.ex_addr == a;
    c.ex_size = 0;
    if (!armed) return 1;
    bool ok;
    switch (size) {
        case 1: { uint8_t e = uint8_t(c.ex_val); ok = __atomic_compare_exchange_n(p, &e, uint8_t(v), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); break; }
        case 2: { uint16_t e = uint16_t(c.ex_val); ok = __atomic_compare_exchange_n(reinterpret_cast<uint16_t*>(p), &e, uint16_t(v), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); break; }
        default: { uint32_t e = uint32_t(c.ex_val); ok = __atomic_compare_exchange_n(reinterpret_cast<uint32_t*>(p), &e, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); break; }
    }
    return ok ? 0 : 1;
}

void ldrexd(Cpu& c, uint32_t a, uint32_t& lo, uint32_t& hi) {
    uint8_t* p = host_ptr(c, a, 8, false);
    const uint64_t v = __atomic_load_n(reinterpret_cast<uint64_t*>(p), __ATOMIC_SEQ_CST);
    c.ex_addr = a, c.ex_val = v, c.ex_size = 8;
    lo = uint32_t(v), hi = uint32_t(v >> 32);
}

uint32_t strexd(Cpu& c, uint32_t a, uint32_t lo, uint32_t hi) {
    uint8_t* p = host_ptr(c, a, 8, true);
    const bool armed = c.ex_size == 8 && c.ex_addr == a;
    c.ex_size = 0;
    if (!armed) return 1;
    uint64_t e = c.ex_val;
    return __atomic_compare_exchange_n(reinterpret_cast<uint64_t*>(p), &e, uint64_t(hi) << 32 | lo, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) ? 0 : 1;
}

uint32_t swp(Cpu& c, uint32_t a, uint32_t v, unsigned size) {
    uint8_t* p = host_ptr(c, a, size, true);
    if (!c.pg_r[a >> kPageShift]) data_abort(c, a, size, false);
    if (size == 1) return __atomic_exchange_n(p, uint8_t(v), __ATOMIC_SEQ_CST);
    return __atomic_exchange_n(reinterpret_cast<uint32_t*>(p), v, __ATOMIC_SEQ_CST);
}

}  // namespace arm11rt
