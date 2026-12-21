// SPDX-License-Identifier: GPL-3.0-or-later
#include "arm11/analysis.hpp"

#include <algorithm>
#include <set>
#include <unordered_set>

namespace arm11 {

const char* origin_name(Origin o) {
    static const char* n[] = {"entry", "call", "literal-pool", "data-pointer", "prologue-scan", "init-table", "leaf-scan", "offset-table", "gap-pointer"};
    return n[unsigned(o)];
}

const char* stop_name(StopKind k) {
    static const char* n[] = {"undecodable", "data-reached", "overlap", "outside-code", "call-in-leaf"};
    return n[unsigned(k)];
}

Analysis::State Analysis::state_at(uint32_t addr) const {
    if (addr < text_base || addr - text_base >= text_bytes) return Unseen;
    return State(state[(addr - text_base) / 2]);
}

namespace {

using State = Analysis::State;

struct Item {
    uint32_t addr;
    bool thumb;
    uint32_t from;
    bool after_call;
};

// Everything a walk changes is journaled so that a speculative function can be undone as a whole.
struct Txn {
    bool strict = false;
    bool failed = false;
    bool leaf = false;  // leaf scan: the walk refuses calls
    Stop why;  // first reason a strict walk failed
    std::vector<std::pair<uint32_t, uint8_t>> marks;  // halfword index, previous value
    std::vector<Function> funcs;
    std::unordered_set<uint32_t> fset;
    std::vector<uint32_t> pool_values;
    std::vector<JumpTable> tables;
    std::vector<uint32_t> lr_calls;
    std::vector<std::pair<uint32_t, uint32_t>> lr_conts;
    std::vector<uint32_t> unresolved;
    std::vector<uint32_t> unresolved_tail;
    std::vector<Stop> stops;
    std::map<uint32_t, uint64_t> svc;
    std::map<std::string, uint64_t> cp_ops;
    uint64_t arm = 0, thumb = 0, bytes = 0, pool_words = 0, indirect_calls = 0, calls_outside = 0;
};

bool sets_flags(const Insn& i) {
    switch (i.op) {
        case Op::Cmp: case Op::Cmn: case Op::Tst: case Op::Teq: case Op::Msr: case Op::Vcmp: case Op::Vcmpe: return true;
        case Op::Mrc: return i.rd == kPc;
        case Op::Vmrs: return i.rd == kPc;
        default: return i.s;
    }
}

// The address `mov lr,pc` / `add lr,pc,#n` put in LR before a branch (0: none). Usually the address after the branch (a call); otherwise
// code elsewhere in the function that shared code returns to through LR (`add lr,pc,#4; beq A; bne B`, `add lr,pc,#0x1c; ldr ..; add pc,..`).
// `from`: index just past the last instruction to look at (the branch itself is ring[from - 1]); `set_addr` receives the address of the write.
uint32_t return_address_set(const std::vector<Insn>& ring, size_t from, uint32_t* set_addr = nullptr) {
    uint32_t extra = 0;  // `add lr,lr,#n` after the write that made LR a code address
    for (size_t k = from - 1; k-- > 0;) {
        const Insn& i = ring[k];
        if (i.flow == Flow::Call || i.flow == Flow::IndirectCall) return 0;  // a call overwrote LR
        if (i.rd != kLr) continue;
        switch (i.op) {
            case Op::Cmp: case Op::Cmn: case Op::Tst: case Op::Teq: case Op::Str: case Op::Strb: case Op::Strh: case Op::Stm: continue;
            default: break;
        }
        if ((i.op == Op::Add || i.op == Op::Sub) && i.rn == kLr && i.op2 == Opnd::Imm && !i.s && !i.conditional()) {
            extra += i.op == Op::Add ? i.imm : 0u - i.imm;
            continue;
        }
        if (set_addr) *set_addr = i.addr;
        if (i.op == Op::Mov && i.op2 == Opnd::Reg && i.rm == kPc && i.shift == Shift::Lsl && i.shamt == 0) return i.addr + 8 + extra;
        if (i.op == Op::Add && i.has_lit) return i.lit + extra;
        return 0;
    }
    return 0;
}

// `mov rX,lr` earlier on the path and `bx rX` / `mov pc,rX` now: a return through a copy of LR.
bool returns_via_copy(const std::vector<Insn>& ring) {
    const Insn& br = ring.back();
    if (br.op != Op::Bx && !(br.op == Op::Mov && br.rd == kPc && br.op2 == Opnd::Reg && br.shift == Shift::Lsl && br.shamt == 0)) return false;
    for (size_t k = ring.size() - 1; k-- > 0;) {
        const Insn& i = ring[k];
        if (i.rd != br.rm || i.op == Op::Cmp || i.op == Op::Tst || i.op == Op::Cmn || i.op == Op::Teq || i.op == Op::Str || i.op == Op::Stm) continue;
        return i.op == Op::Mov && i.op2 == Opnd::Reg && i.rm == kLr && i.shift == Shift::Lsl && i.shamt == 0;
    }
    return false;
}

// An indirect branch through a pointer loaded (virtual call, callback slot, threaded dispatch), or right
// after the frame was torn down (LR restored), is a tail call or dispatch, not a switch.
bool tail_call_like(const std::vector<Insn>& ring) {
    const size_t n = ring.size() - 1;
    const Insn& br = ring.back();
    if (br.op == Op::Bx || br.op == Op::Mov) {
        for (size_t k = n; k-- > 0;) {
            const Insn& i = ring[k];
            if (i.rd != br.rm || i.op == Op::Cmp || i.op == Op::Tst || i.op == Op::Cmn || i.op == Op::Teq || i.op == Op::Str || i.op == Op::Stm) continue;
            if (i.op == Op::Ldr) return true;
            break;
        }
    }
    for (size_t k = n; k-- > 0 && n - k <= 4;) {
        const Insn& i = ring[k];
        if (i.op == Op::Ldm && i.rn == kSp && (i.reglist & 0x4000)) return true;
        if (i.op == Op::Ldr && i.rd == kLr) return true;
        if (i.op == Op::Mov && i.rd == kLr) return true;
    }
    return false;
}

bool looks_like_prologue(const Insn& i) {
    if (i.cond != kCondAl) return false;
    // Thumb PUSH saves callee-saved registers (r4-r7) with LR; ARM STMDB may save anything
    if (i.op == Op::Stm && i.rn == kSp && i.wb && i.pre && !i.up && (i.reglist & 0x4000) && (!i.thumb || !(i.reglist & 0x0F))) return true;
    if (i.op == Op::Str && i.rd == kLr && i.rn == kSp && i.wb && i.pre && !i.up) return true;
    if (!i.thumb && i.op == Op::Mov && i.rd == 12 && i.op2 == Opnd::Reg && i.rm == kSp && i.shift == Shift::Lsl && i.shamt == 0) return true;
    return false;
}

class Analyzer {
public:
    Analyzer(const Image& img, const Options& opt, Analysis& out) : img_(img), opt_(opt), A_(out) {}

    void run() {
        const Region* text = nullptr;
        for (const Region& r : img_.regions)
            if (r.exec) text = &r;
        if (!text) return;
        text_ = text;
        base_ = text->base;
        size_ = uint32_t(text->bytes.size());
        A_.text_base = base_;
        A_.text_bytes = size_;
        A_.state.assign(size_ / 2, 0);

        Txn t;
        t.strict = false;
        walk(t, {Item{img_.entry, false, img_.entry, false}});
        add_function(t, img_.entry, false, Origin::Entry);
        commit(t);

        if (opt_.data_pointers) collect_data_pointers();
        for (bool changed = true; changed;) {
            changed = false;
            for (auto& r : A_.rejected) r = 0;
            A_.rejects.clear();
            if (opt_.pool_pointers) changed |= try_candidates(pool_cands_, Origin::LiteralPool, false);
            if (opt_.data_pointers) changed |= try_data_candidates();
            if (opt_.data_pointers) changed |= init_tables();
            if (opt_.prologue_scan) changed |= prologue_scan();
            if (opt_.prologue_scan) changed |= leaf_scan();
            if (opt_.data_pointers) changed |= gap_pointer_scan();
            if (opt_.data_pointers) changed |= offset_table_scan();
        }
    }

private:
    const Image& img_;
    const Options& opt_;
    Analysis& A_;
    const Region* text_ = nullptr;
    uint32_t base_ = 0, size_ = 0;
    std::vector<uint32_t> pool_cands_;  // function pointer values, thumb bit included
    std::vector<std::pair<uint32_t, uint32_t>> data_cands_;  // (value, address of the word)
    std::set<uint32_t> pool_seen_, data_seen_, init_seen_, offset_seen_;
    std::vector<uint32_t> init_cands_;  // function pointers (thumb bit included) from position-relative init tables

    bool in_text(uint32_t a, uint32_t n) const { return a >= base_ && a - base_ <= size_ && n <= size_ - (a - base_); }
    uint8_t& st(uint32_t a) { return A_.state[(a - base_) / 2]; }

    void set(Txn& t, uint32_t a, uint8_t v) {
        uint8_t& s = st(a);
        t.marks.emplace_back((a - base_) / 2, s);
        s = v;
    }

    void rollback(Txn& t) {
        for (size_t k = t.marks.size(); k-- > 0;) A_.state[t.marks[k].first] = t.marks[k].second;
        t.marks.clear();
    }

    void commit(Txn& t) {
        for (const Function& f : t.funcs) A_.functions.emplace(f.addr, f);
        A_.tables.insert(A_.tables.end(), t.tables.begin(), t.tables.end());
        A_.lr_calls.insert(t.lr_calls.begin(), t.lr_calls.end());
        A_.lr_conts.insert(t.lr_conts.begin(), t.lr_conts.end());
        A_.unresolved.insert(A_.unresolved.end(), t.unresolved.begin(), t.unresolved.end());
        A_.indirect_tail.insert(A_.indirect_tail.end(), t.unresolved_tail.begin(), t.unresolved_tail.end());
        A_.stops.insert(A_.stops.end(), t.stops.begin(), t.stops.end());
        for (const auto& kv : t.svc) A_.svc[kv.first] += kv.second;
        for (const auto& kv : t.cp_ops) A_.cp_ops[kv.first] += kv.second;
        A_.insns_arm += t.arm;
        A_.insns_thumb += t.thumb;
        A_.code_bytes += t.bytes;
        A_.pool_words += t.pool_words;
        A_.indirect_calls += t.indirect_calls;
        A_.calls_outside += t.calls_outside;
        for (uint32_t v : t.pool_values)
            if (pool_seen_.insert(v).second) pool_cands_.push_back(v);
    }

    // A continuation LR is set to must be code the walk can follow.
    bool continuation_ok(uint32_t cont) {
        Insn i;
        return in_text(cont, 4) && !(cont & 3) && st(cont) != State::Data && fetch(cont, false, i) && i.valid();
    }

    bool fetch(uint32_t a, bool thumb, Insn& out) const {
        if (thumb) {
            uint16_t h1, h2 = 0;
            if (!img_.read16(a, h1)) return false;
            if ((h1 >> 11) == 0x1E) img_.read16(a + 2, h2);
            out = decode_thumb(h1, h2, a);
        } else {
            uint32_t w;
            if (!img_.read32(a, w)) return false;
            out = decode_arm(w, a);
        }
        return true;
    }

    bool known_function(const Txn& t, uint32_t a) const { return A_.functions.count(a) || t.fset.count(a); }

    void add_function(Txn& t, uint32_t a, bool thumb, Origin o) {
        if (known_function(t, a)) return;
        t.fset.insert(a);
        t.funcs.push_back(Function{a, thumb, o});
    }

    static void fail(Txn& t, const Stop& s) {
        if (!t.failed) t.why = s;
        t.failed = true;
    }

    // Returns false when a strict walk must be abandoned.
    bool stop(Txn& t, uint32_t addr, uint32_t from, bool thumb, StopKind k, bool after_call) {
        // A direct call followed by data or garbage is a call that does not return (or consumes inline data): not evidence against the guess.
        const bool noreturn_call = after_call && (k == StopKind::Undecodable || k == StopKind::DataReached);
        if (t.strict && !noreturn_call) {
            fail(t, Stop{addr, from, thumb, k, after_call});
            return false;
        }
        t.stops.push_back(Stop{addr, from, thumb, k, after_call});
        return true;
    }

    bool mark_data(Txn& t, uint32_t a, uint32_t n) {
        if (!in_text(a, n) || (a & 1)) return true;  // pool outside the executable segment (ro): nothing to mark
        for (uint32_t o = 0; o < n; o += 2) {
            uint8_t s = st(a + o);
            if (s == State::Unseen) {
                set(t, a + o, State::Data);
                if (o == 0) t.pool_words++;
            } else if (s != State::Data) {
                if (t.strict) {
                    fail(t, Stop{a + o, a, false, StopKind::Overlap, false});
                    return false;
                }
            }
        }
        return true;
    }

    void note_pool(Txn& t, const Insn& in) {
        if (!in.has_lit) return;
        switch (in.op) {
            case Op::Ldr: {
                mark_data(t, in.lit, 4);
                uint32_t v;
                if (img_.read32(in.lit, v) && in_text(v & ~1u, 2) && opt_.pool_pointers) t.pool_values.push_back(v);
                break;
            }
            case Op::Ldrh: case Op::Ldrsh: mark_data(t, in.lit, 2); break;
            case Op::Vldr: mark_data(t, in.lit, in.dbl ? 8 : 4); break;
            default: break;
        }
    }

    // ---- jump tables ---------------------------------------------------------------------------------------------

    static const Insn* last_writer(const std::vector<Insn>& ring, size_t before, uint8_t r) {
        for (size_t k = before; k-- > 0;) {
            const Insn& i = ring[k];
            switch (i.op) {
                case Op::Cmp: case Op::Cmn: case Op::Tst: case Op::Teq: case Op::Str: case Op::Strb: case Op::Strh: case Op::Stm: continue;
                default: break;
            }
            if (i.rd == r && i.op != Op::Undefined) return &i;
        }
        return nullptr;
    }

    // Entry count from "cmp Rx,#N" and the following HI/LS/CS/CC condition. Returns 0 when unknown.
    static uint32_t bound(const std::vector<Insn>& ring, size_t upto, const Insn& br, uint8_t idx) {
        for (size_t k = upto; k-- > 0;) {
            const Insn& c = ring[k];
            if (c.op != Op::Cmp || c.op2 != Opnd::Imm || c.rn != idx || c.conditional()) continue;
            auto scan = [&](const Insn& x) -> int {
                switch (x.cond) {
                    case 8: case 9: return int(c.imm) + 1;  // HI / LS
                    case 2: case 3: return int(c.imm);      // CS / CC
                    default: return -1;
                }
            };
            for (size_t j = k + 1; j < upto; j++) {
                int n = scan(ring[j]);
                if (n >= 0 && (ring[j].flow == Flow::Branch || ring[j].op == Op::B)) return uint32_t(n);
            }
            int n = scan(br);
            return n > 0 ? uint32_t(n) : 0;
        }
        return 0;
    }

    bool word_target(uint32_t v, bool& thumb, uint32_t& addr) const {
        thumb = v & 1;
        addr = v & ~1u;
        if (!thumb && (addr & 3)) return false;
        return in_text(addr, thumb ? 2 : 4);
    }

    // Reads `count` words at `base` (0 = scan while they look like code pointers) and queues them.
    bool read_table(Txn& t, const Insn& br, uint32_t base, uint32_t count, TableKind kind, std::vector<Item>& work) {
        std::vector<Item> found;
        uint32_t n = 0;
        const uint32_t limit = count ? count : 1024;
        for (; n < limit; n++) {
            uint32_t v;
            bool th;
            uint32_t a;
            if (!img_.read32(base + 4 * n, v) || !word_target(v, th, a)) break;
            found.push_back(Item{a, th, br.addr, false});
        }
        if (count && n != count) return false;
        if (n == 0) return false;
        for (uint32_t k = 0; k < n; k++) mark_data(t, base + 4 * k, 4);
        if (t.failed) return false;
        t.tables.push_back(JumpTable{br.addr, base, n, kind, count != 0});
        work.insert(work.end(), found.begin(), found.end());
        return true;
    }

    bool resolve(Txn& t, const std::vector<Insn>& ring, const Insn& br, std::vector<Item>& work) {
        const size_t n = ring.size() - 1;  // ring.back() == br
        if (br.thumb) {
            if (br.op != Op::Bx && br.op != Op::Mov) return false;
        }
        // ARM: ldr pc,[pc,Rx,lsl #2] / add pc,pc,Rx,lsl #2
        if (!br.thumb && br.op == Op::Ldr && br.rd == kPc && br.rn == kPc && br.op2 == Opnd::Reg && br.shift == Shift::Lsl && br.shamt == 2 && br.up && br.pre)
            return read_table(t, br, br.addr + 8, bound(ring, n, br, br.rm), TableKind::LdrPcPc, work);
        if (!br.thumb && br.op == Op::Add && br.rd == kPc && br.rn == kPc && br.op2 == Opnd::Reg && br.shift == Shift::Lsl && br.shamt == 2) {
            uint32_t count = bound(ring, n, br, br.rm);
            uint32_t k = 0;
            const uint32_t limit = count ? count : 512;
            for (; k < limit; k++) {
                Insn e;
                if (!fetch(br.addr + 8 + 4 * k, false, e) || e.op != Op::B || e.conditional()) break;
                work.push_back(Item{br.addr + 8 + 4 * k, false, br.addr, false});
            }
            if (count && k != count) { work.resize(work.size() - k); return false; }
            if (k == 0) return false;
            t.tables.push_back(JumpTable{br.addr, br.addr + 8, k, TableKind::AddPcPc, count != 0});
            return true;
        }
        // Table base in a register: the branch is `ldr pc,[Rb,Rx,lsl #2]`, or `bx/mov pc,Rr` after `ldr Rr,[Rb,Rx,lsl #2]`.
        const Insn* ld = nullptr;
        size_t ld_pos = n;
        if (br.op == Op::Ldr && br.rd == kPc) {
            ld = &br;
        } else if (br.op == Op::Bx || (br.op == Op::Mov && br.rd == kPc && br.op2 == Opnd::Reg)) {
            const Insn* w = last_writer(ring, n, br.rm);
            if (w && w->op == Op::Ldr && w->op2 == Opnd::Reg) {
                ld = w;
                ld_pos = size_t(w - ring.data());
            }
        }
        if (!ld || ld->op2 != Opnd::Reg || !ld->pre || !ld->up || ld->rn == kPc) return false;
        const bool scaled = ld->shift == Shift::Lsl && ld->shamt == 2;
        uint8_t idx = ld->rm;
        if (!scaled) {
            if (!ld->thumb || ld->shamt) return false;
            // Thumb: `lsl Rt,Rx,#2` before the load
            const Insn* sh = last_writer(ring, ld_pos, idx);
            if (!sh || sh->op != Op::Mov || sh->op2 != Opnd::Reg || sh->shift != Shift::Lsl || sh->shamt != 2) return false;
            idx = sh->rm;
        }
        const Insn* def = last_writer(ring, ld_pos, ld->rn);
        if (!def || !def->has_lit) return false;
        uint32_t table = 0;
        if (def->op == Op::Ldr) {
            if (!img_.read32(def->lit, table)) return false;
        } else if (def->op == Op::Add || def->op == Op::Sub) {
            table = def->lit;
        } else {
            return false;
        }
        return read_table(t, br, table, bound(ring, ld_pos, *ld, idx), TableKind::LdrBx, work);
    }

    // ---- walking -------------------------------------------------------------------------------------------------

    bool walk(Txn& t, std::vector<Item> work) {
        std::vector<Insn> ring;
        while (!work.empty()) {
            Item it = work.back();
            work.pop_back();
            uint32_t a = it.addr;
            const bool th = it.thumb;
            uint32_t from = it.from;
            bool after_call = it.after_call;
            ring.clear();
            uint16_t ended = 0;  // condition codes of conditional path ends (b/bx/pop pc) since the flags last changed
            for (;;) {
                if (!in_text(a, th ? 2 : 4) || (a & (th ? 1 : 3))) {
                    if (!stop(t, a, from, th, StopKind::OutsideCode, after_call)) return false;
                    break;
                }
                const uint8_t s = st(a);
                if (s == (th ? State::ThumbHead : State::ArmHead)) {
                    // The path runs into code that is already known (another function's entry) with LR set to an address of its own: the
                    // code that follows returns there, so the setting instruction owns that continuation.
                    uint32_t set_at = 0;
                    const uint32_t cont = th || ring.empty() ? 0 : return_address_set(ring, ring.size() + 1, &set_at);
                    if (cont != 0 && cont != a && set_at != 0 && continuation_ok(cont)) {
                        t.lr_conts.emplace_back(set_at, cont);
                        work.push_back(Item{cont, th, set_at, false});
                    }
                    break;
                }
                if (s == State::Data) {
                    if (!stop(t, a, from, th, StopKind::DataReached, after_call)) return false;
                    break;
                }
                if (s != State::Unseen) {
                    if (!stop(t, a, from, th, StopKind::Overlap, after_call)) return false;
                    break;
                }
                Insn in;
                if (!fetch(a, th, in) || !in.valid()) {
                    if (!stop(t, a, from, th, StopKind::Undecodable, after_call)) return false;
                    break;
                }
                bool overlap = false;
                for (uint32_t o = 2; o < in.size; o += 2)
                    if (!in_text(a + o, 2) || st(a + o) != State::Unseen) overlap = true;
                if (overlap) {
                    if (!stop(t, a, from, th, StopKind::Overlap, after_call)) return false;
                    break;
                }
                set(t, a, th ? State::ThumbHead : State::ArmHead);
                for (uint32_t o = 2; o < in.size; o += 2) set(t, a + o, State::Interior);
                (th ? t.thumb : t.arm)++;
                t.bytes += in.size;
                ring.push_back(in);
                if (ring.size() > 12) ring.erase(ring.begin());

                note_pool(t, in);
                if (t.failed) return false;
                if (in.op == Op::Svc) t.svc[in.imm]++;
                if (in.op == Op::Mcr || in.op == Op::Mrc || in.op == Op::Mcrr || in.op == Op::Mrrc || in.op == Op::Cdp) {
                    // the form without the register operand: "mrc p15, 0, c13, c0, 3"
                    std::string f = op_name(in.op);
                    f += " p" + std::to_string(in.cp) + ", " + std::to_string(in.opc1);
                    if (in.op != Op::Mcrr && in.op != Op::Mrrc) f += ", c" + std::to_string(in.rn) + ", c" + std::to_string(in.rm) + ", " + std::to_string(in.opc2);
                    else f += ", c" + std::to_string(in.rm);
                    t.cp_ops[f]++;
                }

                Flow flow = in.flow;
                uint32_t cont = 0;
                if ((flow == Flow::Branch || flow == Flow::IndirectBranch || flow == Flow::Return) && !in.thumb) cont = return_address_set(ring, ring.size());
                const bool lr_call = cont != 0 && cont == a + in.size && flow != Flow::Return;
                if (lr_call) {
                    // the continuation is the instruction after the branch: queue it now, since the branch ends the straight line
                    flow = flow == Flow::Branch ? Flow::Call : Flow::IndirectCall;
                    work.push_back(Item{a + in.size, th, a, true});
                    t.lr_calls.push_back(a);
                } else if (cont != 0 && continuation_ok(cont)) {
                    t.lr_conts.emplace_back(a, cont);
                    work.push_back(Item{cont, th, a, false});
                }
                if (t.leaf && (flow == Flow::Call || flow == Flow::IndirectCall)) {
                    fail(t, Stop{a, a, th, StopKind::LeafCall, false});
                    return false;
                }
                switch (flow) {
                    case Flow::Branch:
                    case Flow::Call:
                        if (!in_text(in.target, in.target_thumb ? 2 : 4)) {
                            if (flow == Flow::Call && !t.strict) t.calls_outside++;
                            if (!stop(t, in.target, a, in.target_thumb, StopKind::OutsideCode, false)) return false;
                        } else {
                            if (flow == Flow::Call) add_function(t, in.target, in.target_thumb, Origin::Call);
                            work.push_back(Item{in.target, in.target_thumb, a, false});
                        }
                        break;
                    case Flow::IndirectCall: t.indirect_calls++; break;
                    case Flow::IndirectBranch: {
                        bool ok = false;
                        if (returns_via_copy(ring)) {
                            ok = true;  // a return
                        } else if (in.op == Op::Ldr && in.rd == kPc && in.rn == kPc && in.has_lit) {
                            uint32_t v, ta;
                            bool tt;
                            if (img_.read32(in.lit, v) && word_target(v, tt, ta)) {
                                work.push_back(Item{ta, tt, a, false});
                                ok = true;
                            }
                        } else {
                            ok = resolve(t, ring, in, work);
                            if (t.failed) return false;
                        }
                        if (!ok) (tail_call_like(ring) ? t.unresolved_tail : t.unresolved).push_back(a);
                        break;
                    }
                    default: break;
                }
                if (in.terminates() || in.exits()) break;
                if (sets_flags(in)) ended = 0;
                if (in.conditional() && (in.flow == Flow::Branch || in.flow == Flow::IndirectBranch || in.flow == Flow::Return || in.flow == Flow::Trap)) {
                    // EQ then NE (and the other complementary pairs) end the path: nothing falls through to what follows
                    ended |= uint16_t(1u << in.cond);
                    if (ended & (1u << (in.cond ^ 1))) break;
                }
                from = a;
                after_call = flow == Flow::Call;
                a += in.size;
            }
        }
        return true;
    }

    // ---- speculative functions -----------------------------------------------------------------------------------

    // A function does not start in the middle of straight-line code: the word before is data, unseen, or ends a path.
    // Alignment padding (`nop`, `mov r0,r0`) before a function that starts with a push of LR also counts: the padding is not part of the
    // function before it, and a caller may enter at the padding while a table points at the push.
    bool boundary_ok(uint32_t a, bool thumb, const Insn& first) const {
        if (thumb || a < base_ + 4) return true;
        if (A_.state[(a - 4 - base_) / 2] != State::ArmHead) return true;
        Insn prev;
        if (!fetch(a - 4, false, prev) || prev.terminates()) return true;
        const bool padding = !prev.conditional() && (prev.op == Op::Nop || (prev.op == Op::Mov && prev.op2 == Opnd::Reg && prev.rd == prev.rm && prev.shamt == 0 && !prev.s));
        return padding && looks_like_prologue(first);
    }

    bool try_function(uint32_t value, Origin origin, bool need_prologue) {
        const bool thumb = value & 1;
        const uint32_t a = value & ~1u;
        if (A_.functions.count(a)) return false;
        if (!in_text(a, thumb ? 2 : 4) || (!thumb && (a & 3))) return false;
        Insn first;
        if (!fetch(a, thumb, first) || !first.valid() || ((need_prologue || thumb) ? !looks_like_prologue(first) : !boundary_ok(a, thumb, first))) return false;
        // A pointer into the literal pool of another function would decode as code: those words are addresses or small constants (top
        // nibble 0, condition EQ), so a function reached from a literal pool or a data pointer must start with an unconditional instruction.
        if ((origin == Origin::LiteralPool || origin == Origin::DataPointer || origin == Origin::LeafScan || origin == Origin::GapPointer || origin == Origin::OffsetTable) && first.cond != kCondAl) return false;
        const uint8_t s = st(a);
        if (s == (thumb ? State::ThumbHead : State::ArmHead)) {
            Txn t;
            add_function(t, a, thumb, origin);
            commit(t);
            return true;
        }
        if (s != State::Unseen) return false;
        Txn t;
        t.strict = true;
        t.leaf = origin == Origin::LeafScan;
        walk(t, {Item{a, thumb, a, false}});
        if (t.failed) {
            rollback(t);
            A_.rejected[unsigned(origin)]++;
            A_.rejects.push_back(Rejected{a, origin, t.why});
            return false;
        }
        add_function(t, a, thumb, origin);
        commit(t);
        return true;
    }

    bool try_candidates(const std::vector<uint32_t>& cands, Origin origin, bool need_prologue) {
        bool changed = false;
        for (size_t k = 0; k < cands.size(); k++)  // pool_cands_ may grow while trying
            changed |= try_function(cands[k], origin, need_prologue);
        return changed;
    }

    // Words of resolved jump tables are case labels, not function pointers.
    bool try_data_candidates() {
        std::map<uint32_t, uint32_t> tables;
        for (const JumpTable& t : A_.tables) tables[t.base] = t.base + 4 * t.entries;
        bool changed = false;
        for (const auto& c : data_cands_) {
            auto it = tables.upper_bound(c.second);
            if (it != tables.begin() && c.second < std::prev(it)->second) continue;
            changed |= try_function(c.first, Origin::DataPointer, false);
        }
        return changed;
    }

    void collect_data_pointers() {
        for (const Region& r : img_.regions) {
            if (r.exec) continue;
            for (size_t o = 0; o + 4 <= r.bytes.size(); o += 4) {
                const uint8_t* p = &r.bytes[o];
                uint32_t v = p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24;
                if (!in_text(v & ~1u, 2)) continue;
                if (!(v & 1) && (v & 3)) continue;
                if (data_seen_.insert(v).second) data_cands_.emplace_back(v, r.base + uint32_t(o));
            }
        }
    }

    // Static constructor lists: a loop that calls `[Rb] + Rb` for every word between two PC-relative bounds,
    //     ldr Rt,[Rb]; add lr,pc,#4; add Rt,Rt,Rb; mov pc,Rt; add Rb,Rb,#4; cmp Rb,Rc; bne loop
    // with Rb = pc + literal and Rc = pc + literal set up before the loop. Each word is the offset of a function from the word itself.
    bool init_tables() {
        bool changed = false;
        auto arm_at = [&](uint32_t a, Insn& out) { return in_text(a, 4) && st(a) == State::ArmHead && fetch(a, false, out) && out.valid(); };
        // `add Rd,pc,Rx` with `ldr Rx,[pc,#n]` shortly before: the address pc + literal, 0 when the shape is not found
        auto pc_relative_base = [&](uint32_t from, uint8_t rd) -> uint32_t {
            for (uint32_t k = 4; k <= 64; k += 4) {
                Insn add;
                if (from < base_ + k || !arm_at(from - k, add)) return 0;
                if (add.op != Op::Add || add.rd != rd || add.rn != kPc || add.op2 != Opnd::Reg || add.shift != Shift::Lsl || add.shamt != 0 || add.s) continue;
                for (uint32_t j = 4; j <= 16; j += 4) {
                    Insn ld;
                    uint32_t lit = 0;
                    if (from - k < base_ + j || !arm_at(from - k - j, ld)) return 0;
                    if (ld.op == Op::Ldr && ld.rd == add.rm && ld.has_lit && img_.read32(ld.lit, lit)) return add.addr + 8 + lit;
                }
                return 0;
            }
            return 0;
        };
        for (uint32_t a = base_; a + 16 <= base_ + size_; a += 4) {
            if (st(a) != State::ArmHead) continue;
            Insn i0, i1, i2, i3, inc, cmp;
            if (!arm_at(a, i0) || !arm_at(a + 4, i1) || !arm_at(a + 8, i2) || !arm_at(a + 12, i3)) continue;
            if (i0.op != Op::Ldr || i0.op2 != Opnd::Imm || i0.imm != 0 || !i0.pre || i0.wb || i0.rd == kPc || i0.rn == kPc || i0.conditional()) continue;
            const uint8_t rt = i0.rd, rb = i0.rn;
            auto is_lr = [&](const Insn& x) { return x.op == Op::Add && x.rd == kLr && x.has_lit && x.lit == a + 16; };
            auto is_add = [&](const Insn& x) { return x.op == Op::Add && x.rd == rt && x.rn == rt && x.op2 == Opnd::Reg && x.rm == rb && x.shift == Shift::Lsl && x.shamt == 0 && !x.s; };
            if (!((is_lr(i1) && is_add(i2)) || (is_add(i1) && is_lr(i2)))) continue;
            if (i3.op != Op::Mov || i3.rd != kPc || i3.op2 != Opnd::Reg || i3.rm != rt || i3.shift != Shift::Lsl || i3.shamt != 0 || i3.conditional()) continue;
            // the loop bound: cmp Rb,Rc within the next three instructions
            uint8_t rc = 0xFF;
            for (uint32_t k = 16; k <= 28; k += 4)
                if (arm_at(a + k, cmp) && cmp.op == Op::Cmp && cmp.rn == rb && cmp.op2 == Opnd::Reg && cmp.shamt == 0) {
                    rc = cmp.rm;
                    break;
                }
            if (rc == 0xFF) continue;
            const uint32_t start = pc_relative_base(a, rb), end = pc_relative_base(a, rc);
            if (!start || !end || end <= start || (end - start) % 4 || (end - start) / 4 > 100000) continue;
            if (!init_seen_.insert(start).second) continue;
            for (uint32_t e = start; e < end; e += 4) {
                uint32_t w;
                if (!img_.read32(e, w)) break;
                const uint32_t target = e + w;
                if (in_text(target & ~1u, 2)) init_cands_.push_back(target);
                Txn t;
                mark_data(t, e, 4);
                commit(t);
            }
            changed = true;
        }
        for (size_t k = 0; k < init_cands_.size(); k++) changed |= try_function(init_cands_[k], Origin::InitTable, false);
        return changed;
    }

    // Leaf functions that nothing calls directly (virtual methods, callbacks stored as offsets) have no prologue to scan for. They start
    // where a function or a pool ends: an unreached, word-aligned address whose previous word is data or the last instruction of a path,
    // with an unconditional first instruction, and the whole closure decodes (strict walk, rolled back otherwise).
    bool leaf_scan() {
        bool changed = false;
        for (uint32_t a = base_ + 4; a + 4 <= base_ + size_; a += 4) {
            const size_t h = (a - base_) / 2;
            if (A_.state[h] != State::Unseen || A_.state[h + 1] != State::Unseen) continue;
            const uint8_t prev = A_.state[h - 2];
            if (prev != State::Data && prev != State::ArmHead) continue;  // (ArmHead: boundary_ok checks that it ends a path)
            changed |= try_function(a, Origin::LeafScan, false);
        }
        return changed;
    }

    // Computed jumps through a table of signed offsets from the table's own address, as codecs and library routines write them:
    //     sub Rb,pc,#n            ; Rb = the table
    //     ldr Rt,[Rb,Rx,lsl #2]   ; (or [Rb,Rx])
    //     add pc,Rb,Rt            ; (or add pc,Rt,Rb)
    // Every entry whose target lands on code in the segment is a function (the code is entered through the table with a return address set by
    // `add lr,pc,#n`, or as a tail call), and the table words are data. The table ends at the first word that is not such an offset or at code
    // the analysis already reached.
    bool offset_table_scan() {
        bool changed = false;
        for (uint32_t a = base_; a + 4 <= base_ + size_; a += 4) {
            if (A_.state[(a - base_) / 2] != State::ArmHead || offset_seen_.count(a)) continue;
            Insn br;
            if (!fetch(a, false, br) || br.op != Op::Add || br.rd != kPc || br.cond != kCondAl || br.op2 != Opnd::Reg || br.shift != Shift::Lsl || br.shamt != 0) continue;
            // the loaded offset register and the base register, in either order
            for (int order = 0; order < 2; order++) {
                const uint8_t base_reg = order ? br.rm : br.rn, off_reg = order ? br.rn : br.rm;
                uint32_t table = 0;
                bool have_load = false;
                for (uint32_t k = 1; k <= 10 && a >= base_ + 4 * k; k++) {
                    const uint32_t pa = a - 4 * k;
                    if (A_.state[(pa - base_) / 2] != State::ArmHead) break;
                    Insn p;
                    if (!fetch(pa, false, p)) break;
                    if (!have_load && p.op == Op::Ldr && p.rd == off_reg && p.rn == base_reg && p.pre && !p.wb && p.cond == kCondAl) {
                        have_load = true;
                        continue;
                    }
                    if (have_load && (p.op == Op::Sub || p.op == Op::Add) && p.rd == base_reg && p.rn == kPc && p.has_lit && p.cond == kCondAl) {
                        table = p.lit;
                        break;
                    }
                }
                if (!table) continue;
                offset_seen_.insert(a);
                std::vector<uint32_t> targets;
                uint32_t n = 0;
                for (; n < 1024; n++) {
                    const uint32_t wa = table + 4 * n;
                    uint32_t w;
                    if (!in_text(wa, 4) || !img_.read32(wa, w)) break;
                    if (A_.state[(wa - base_) / 2] == State::ArmHead || A_.state[(wa - base_) / 2] == State::Interior) break;
                    const uint32_t t = table + w;
                    Insn first;
                    if (!in_text(t, 4) || (t & 3) || !fetch(t, false, first) || !first.valid()) break;
                    targets.push_back(t);
                }
                if (targets.empty()) continue;
                Txn t;
                t.strict = false;
                mark_data(t, table, 4 * n);
                commit(t);
                for (uint32_t tg : targets) changed |= try_function(tg, Origin::OffsetTable, false);
                changed = true;
                break;
            }
        }
        return changed;
    }

    // Cells in the executable segment that no instruction reached and that hold the address of a function: global function pointers kept in
    // the middle of code (a vtable-less callback slot read as `ldr Rt,[Rt]` after `ldr Rt,[pc,#n]`, the pointer to the cell being the pool word).
    // The target must still start with an unconditional instruction and decode cleanly (strict walk, rolled back otherwise).
    bool gap_pointer_scan() {
        bool changed = false;
        const std::vector<uint8_t>& b = text_->bytes;
        for (uint32_t o = 0; o + 4 <= size_; o += 4) {
            if (A_.state[o / 2] != State::Unseen || A_.state[o / 2 + 1] != State::Unseen) continue;
            const uint32_t v = b[o] | b[o + 1] << 8 | b[o + 2] << 16 | uint32_t(b[o + 3]) << 24;
            if (v < base_ || v >= base_ + size_ || (v & 3)) continue;
            changed |= try_function(v, Origin::GapPointer, false);
        }
        return changed;
    }

    bool prologue_scan() {
        bool changed = false;
        const std::vector<uint8_t>& b = text_->bytes;
        for (uint32_t o = 0; o + 2 <= size_; o += 2) {
            if (A_.state[o / 2] != State::Unseen) continue;
            if (!(o & 2) && o + 4 <= size_ && A_.state[o / 2 + 1] == State::Unseen) {
                uint32_t w = b[o] | b[o + 1] << 8 | b[o + 2] << 16 | uint32_t(b[o + 3]) << 24;
                if ((w & 0xFFFF4000) == 0xE92D4000) changed |= try_function(base_ + o, Origin::PrologueScan, true);
                if (A_.state[o / 2] != State::Unseen) continue;
            }
            if (b[o + 1] == 0xB5) changed |= try_function((base_ + o) | 1, Origin::PrologueScan, true);
        }
        return changed;
    }
};

}  // namespace

Analysis analyze(const Image& img, const Options& opt) {
    Analysis a;
    Analyzer(img, opt, a).run();
    return a;
}

}  // namespace arm11
