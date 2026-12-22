// SPDX-License-Identifier: GPL-3.0-or-later
// C++ generator (see docs/adr/0002-generated-code-model.md). Per function: walk the code reachable from the entry, emit one C++
// statement block per instruction, labels for branch targets, gotos for branches, C++ calls for calls.
#include "arm11/gen.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <set>
#include <stdexcept>

#include "arm11/insn.hpp"

namespace arm11 {
namespace {

#if defined(__GNUC__) || defined(__clang__)
std::string S(const char* fmt, ...) __attribute__((format(printf, 1, 2)));  // the compiler checks the format strings (GCC, Clang)
#endif
std::string S(const char* fmt, ...) {
    char buf[256];
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    const int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    std::string out;
    if (n >= 0 && size_t(n) < sizeof buf) {
        out.assign(buf, size_t(n));
    } else if (n >= 0) {  // longer than the buffer (a jump table switch inside an `if` block): format again at full size
        out.resize(size_t(n) + 1);
        std::vsnprintf(&out[0], out.size(), fmt, ap2);
        out.resize(size_t(n));
    }
    va_end(ap2);
    return out;
}

std::string hex(uint32_t v) { return S("0x%08xu", v); }
std::string reg(unsigned n) { return S("c.r[%u]", n); }

const char* cond_expr(uint8_t cond) {
    switch (cond) {
        case 0: return "c.zf";
        case 1: return "!c.zf";
        case 2: return "c.cf";
        case 3: return "!c.cf";
        case 4: return "c.nf";
        case 5: return "!c.nf";
        case 6: return "c.vf";
        case 7: return "!c.vf";
        case 8: return "cond_hi(c)";
        case 9: return "!cond_hi(c)";
        case 10: return "cond_ge(c)";
        case 11: return "!cond_ge(c)";
        case 12: return "cond_gt(c)";
        case 13: return "!cond_gt(c)";
        default: return "true";
    }
}

bool logical_op(Op op) {
    switch (op) {
        case Op::And: case Op::Eor: case Op::Tst: case Op::Teq: case Op::Orr: case Op::Mov: case Op::Bic: case Op::Mvn: return true;
        default: return false;
    }
}

struct Node {
    enum Kind { Code, Stub, FnTail } kind = Code;
    Insn in;
    std::string msg;      // Stub: why
    uint32_t target = 0;  // FnTail: function address
    bool thumb = false;
};

class Gen {
public:
    Gen(const Image& img, const Analysis& an, const GenOptions& opt, GenStats& st) : img_(img), an_(an), opt_(opt), st_(st) {
        for (const JumpTable& t : an.tables) tables_[t.site] = t;
    }

    static std::string fn_name(uint32_t addr, bool thumb) { return S("%s_%08x", thumb ? "ft" : "fa", addr); }

    // Emits the C++ function of `f` (declared in the decls header); `count` receives the instruction count.
    std::string function(const Function& f, uint64_t& count) {
        nodes_.clear();
        used_.clear();
        region_ = false;
        entry_ = f.addr;
        entry_thumb_ = f.thumb;
        walk({&f});
        std::vector<std::pair<uint32_t, std::string>> bodies;
        bodies.reserve(nodes_.size());
        count = 0;
        for (auto it = nodes_.begin(); it != nodes_.end(); ++it) {
            auto nx = std::next(it);
            const uint32_t next_addr = nx == nodes_.end() ? 0xFFFFFFFFu : nx->first;
            bodies.emplace_back(it->first, node_body(it->first, it->second, next_addr));
            if (it->second.kind == Node::Code) count++;
        }
        std::string out = S("void %s(Cpu& c) {\n    enter(c, %s);\n", fn_name(f.addr, f.thumb).c_str(), hex(f.addr).c_str());
        // nodes are emitted in address order: when code of the function lies below its entry, start by jumping to the entry
        if (nodes_.begin()->first != f.addr) out += S("    goto %s;\n", label(f.addr).c_str());
        for (auto& b : bodies) {
            if (used_.count(b.first)) out += S("L%08x:;\n", b.first);
            out += b.second;
        }
        out += "}\n\n";
        return out;
    }

    // True when the function's code sets LR to an address inside itself that shared code returns to (the C++ call/return model of
    // ADR 0002 cannot express that): such functions are emitted in regions.
    bool irregular(const Function& f) {
        if (f.thumb) return false;
        const GenStats saved = st_;  // the probe walk counts stubs and tail nodes again
        nodes_.clear();
        used_.clear();
        region_ = false;
        entry_ = f.addr;
        walk({&f});
        st_ = saved;
        return irregular_;
    }

    // One C++ function for a group of functions, with architectural control flow: PC and LR are values, every instruction of the group is
    // a label, calls inside the group are jumps, returns and indirect branches jump to `np` through a switch over all addresses.
    // Leaving the region: `np` equals the return address of the C++ caller (return), or a function outside (it runs with the current LR as its return address
    // and the region goes on where it returned to, Cpu::rv).
    std::string region(const std::vector<const Function*>& group, unsigned id, uint64_t& count) {
        nodes_.clear();
        used_.clear();
        members_.clear();
        for (const Function* f : group) members_.insert(f->addr);
        region_ = true;
        entry_ = group.front()->addr;
        walk(group);
        std::vector<std::pair<uint32_t, std::string>> bodies;
        count = 0;
        for (auto it = nodes_.begin(); it != nodes_.end(); ++it) {
            auto nx = std::next(it);
            const uint32_t next_addr = nx == nodes_.end() ? 0xFFFFFFFFu : nx->first;
            bodies.emplace_back(it->first, node_body(it->first, it->second, next_addr));
            if (it->second.kind == Node::Code) count++;
        }
        for (const auto& kv : nodes_) used_.insert(kv.first);  // every instruction is a case of the dispatch switch
        std::string out = S("static void rg_%04u(Cpu& c, uint32_t np) {\n    goto Ldispatch;\n", id);
        for (auto& b : bodies) {
            if (used_.count(b.first)) out += S("L%08x:;\n", b.first);
            out += b.second;
        }
        // returning to the caller comes first: a nested region (entered by a function the region called) must leave for the frame that
        // called it, even where its own code has that address
        out += "Ldispatch:;\n    poll(c);\n    if (np == c.ra[c.depth - 1]) {\n        c.rv = np;\n        return;\n    }\n    switch (np) {\n";
        for (const auto& kv : nodes_) out += S("        case %s: goto L%08x;\n", hex(kv.first | (kv.second.thumb ? 1u : 0u)).c_str(), kv.first);
        out += "        default: break;\n    }\n";
        out += "    icall_key(c, np);\n    np = c.rv;\n    goto Ldispatch;\n}\n\n";
        for (const Function* f : group)
            out += S("void %s(Cpu& c) {\n    enter(c, %s);\n    rg_%04u(c, %s);\n}\n\n", fn_name(f->addr, f->thumb).c_str(), hex(f->addr).c_str(), id, hex(f->addr).c_str());
        st_.regions++;
        st_.region_functions += group.size();
        return out;
    }

private:
    const Image& img_;
    const Analysis& an_;
    const GenOptions& opt_;
    GenStats& st_;
    std::map<uint32_t, JumpTable> tables_;
    std::map<uint32_t, Node> nodes_;
    std::set<uint32_t> used_;
    bool region_ = false;             // emitting a region: functions whose control flow is architectural (see region())
    bool irregular_ = false;          // the walk met a branch with LR set to code inside the function
    std::set<uint32_t> members_;      // region: entry addresses of its functions
    uint32_t entry_ = 0;
    bool entry_thumb_ = false;

    // ---- walking ---------------------------------------------------------------------------------------------------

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

    bool in_text(uint32_t a, bool thumb) const { return img_.executable(a) && !(a & (thumb ? 1 : 3)); }

    void stub(uint32_t a, bool thumb, const char* why) {
        Node n;
        n.kind = Node::Stub;
        n.msg = why;
        n.thumb = thumb;
        nodes_[a] = n;
        st_.stubs++;
    }

    void walk(const std::vector<const Function*>& fns) {
        irregular_ = false;
        std::vector<std::pair<uint32_t, bool>> work;
        for (const Function* f : fns) work.emplace_back(f->addr, f->thumb);
        while (!work.empty()) {
            auto [a, th] = work.back();
            work.pop_back();
            for (;;) {
                if (nodes_.count(a)) break;
                if (!in_text(a, th)) {
                    stub(a, th, "outside the executable segment");
                    break;
                }
                if (region_ ? members_.count(a) == 0 : a != entry_) {
                    auto it = an_.functions.find(a);
                    if (it != an_.functions.end() && it->second.thumb == th) {
                        Node n;
                        n.kind = Node::FnTail;
                        n.target = a;
                        n.thumb = th;
                        nodes_[a] = n;
                        st_.tail_nodes++;
                        break;
                    }
                }
                const Analysis::State s = an_.state_at(a);
                if (s == Analysis::Data) {
                    stub(a, th, "data (a literal pool or table word)");
                    break;
                }
                if (s != (th ? Analysis::ThumbHead : Analysis::ArmHead)) {
                    stub(a, th, "not reached by the analysis");
                    break;
                }
                Insn in;
                if (!fetch(a, th, in) || !in.valid()) {
                    stub(a, th, "undecodable");
                    break;
                }
                Node n;
                n.in = in;
                n.thumb = th;
                nodes_[a] = n;
                const bool lr_call = an_.lr_calls.count(a) != 0;
                auto lc = an_.lr_conts.find(a);
                if (lc != an_.lr_conts.end() && !th) {
                    irregular_ = true;
                    if (region_) work.emplace_back(lc->second, false);
                }
                if (in.flow == Flow::Branch && !lr_call) {
                    if (in.has_target) work.emplace_back(in.target, in.target_thumb);
                } else if (in.flow == Flow::IndirectBranch && !lr_call) {
                    auto t = tables_.find(a);
                    if (t != tables_.end()) {
                        const JumpTable& jt = t->second;
                        for (uint32_t k = 0; k < jt.entries; k++) {
                            if (jt.kind == TableKind::AddPcPc) {
                                work.emplace_back(jt.base + 4 * k, false);
                            } else {
                                uint32_t v;
                                if (img_.read32(jt.base + 4 * k, v)) work.emplace_back(v & ~1u, (v & 1) != 0);
                            }
                        }
                    }
                }
                const bool ends = (in.terminates() && !lr_call) || in.exits();
                if (ends) break;
                a += in.size;
            }
        }
    }

    // ---- per node ---------------------------------------------------------------------------------------------------

    std::string label(uint32_t a) {
        used_.insert(a);
        return S("L%08x", a);
    }

    std::string node_body(uint32_t at, const Node& n, uint32_t next_addr) {
        std::string out;
        switch (n.kind) {
            case Node::Stub: return S("    fell_off(c, %s, \"%s\");\n", hex(at).c_str(), n.msg.c_str());
            case Node::FnTail:
                if (region_) return S("    icall_key(c, %s);\n    np = c.rv;\n    goto Ldispatch;\n", hex(n.target | (n.thumb ? 1u : 0u)).c_str());
                return S("    %s(c);\n    return;\n", fn_name(n.target, n.thumb).c_str());
            case Node::Code: break;
        }
        const Insn& in = n.in;
        const bool lr_call = an_.lr_calls.count(in.addr) != 0;
        if (lr_call) st_.lr_calls++;
        std::string code;
        bool falls = true;
        sem(in, lr_call, code, falls);
        if (opt_.comments) out += S("    // %08x %s%s\n", in.addr, format(in).c_str(), lr_call ? "  [call through mov lr,pc]" : "");
        if (opt_.track_pc) out += S("    c.pc = %s;\n", hex(in.addr).c_str());
        if (!code.empty()) {
            if (in.conditional()) out += S("    if (%s) {\n%s    }\n", cond_expr(in.cond), indent(code).c_str());
            else out += "    {\n" + indent(code) + "    }\n";
        }
        // the failed-condition path always continues; an unconditional instruction continues unless it transferred control
        const uint32_t fall_to = in.addr + in.size;
        if ((in.conditional() || falls) && fall_to != next_addr) {
            if (!nodes_.count(fall_to)) throw std::logic_error(S("arm11-gen: %08x falls through to an address that was not walked", in.addr));
            out += S("    goto %s;\n", label(fall_to).c_str());
        }
        return out;
    }

    static std::string indent(const std::string& s) {
        std::string out;
        size_t pos = 0;
        while (pos < s.size()) {
            size_t e = s.find('\n', pos);
            out += "        " + s.substr(pos, e - pos) + "\n";
            pos = e == std::string::npos ? s.size() : e + 1;
        }
        return out;
    }

    // ---- operand helpers --------------------------------------------------------------------------------------------

    uint32_t pc_read(const Insn& in, bool regreg = false) const { return in.thumb ? in.addr + 4 : in.addr + (regreg ? 12 : 8); }
    std::string R(const Insn& in, unsigned n, bool regreg = false) const { return n == kPc ? hex(pc_read(in, regreg)) : reg(n); }

    // Register operand shifted by an immediate; `carry` selects the forms that set the carry flag.
    std::string shift_imm(const Insn& in, const std::string& v, Shift sh, unsigned n, bool carry) const {
        const char* sfx = carry ? "c" : "";
        const std::string cc = carry ? "c, " : "";
        switch (sh) {
            case Shift::Lsl:
                if (n == 0) return v;
                return S("lsl_i%s(%s%s, %u)", sfx, cc.c_str(), v.c_str(), n);
            case Shift::Lsr: return S("lsr_i%s(%s%s, %u)", sfx, cc.c_str(), v.c_str(), n);
            case Shift::Asr: return S("asr_i%s(%s%s, %u)", sfx, cc.c_str(), v.c_str(), n);
            case Shift::Ror: return S("ror_i%s(%s%s, %u)", sfx, cc.c_str(), v.c_str(), n);
            case Shift::Rrx: return carry ? S("rrx_ic(c, %s)", v.c_str()) : S("rrx_i(c, %s)", v.c_str());
        }
        (void)in;
        return v;
    }

    struct Op2 {
        std::string pre, val;
    };

    Op2 op2(const Insn& in, bool carry) const {
        Op2 o;
        switch (in.op2) {
            case Opnd::Imm:
                o.val = hex(in.imm);
                if (carry && !in.thumb && ((in.raw >> 8) & 15)) o.pre = S("c.cf = %u;\n", in.imm >> 31);
                break;
            case Opnd::Reg: o.val = shift_imm(in, R(in, in.rm), in.shift, in.shamt, carry && !(in.shift == Shift::Lsl && in.shamt == 0)); break;
            case Opnd::RegReg: {
                const char* fn = in.shift == Shift::Lsl ? "lsl_r" : in.shift == Shift::Lsr ? "lsr_r" : in.shift == Shift::Asr ? "asr_r" : "ror_r";
                const std::string amt = S("(%s & 0xFFu)", R(in, in.rs, true).c_str());
                o.val = carry ? S("%sc(c, %s, %s)", fn, R(in, in.rm, true).c_str(), amt.c_str()) : S("%s(%s, %s)", fn, R(in, in.rm, true).c_str(), amt.c_str());
                break;
            }
            case Opnd::None: o.val = "0u"; break;
        }
        return o;
    }

    // Memory offset (immediate or shifted register), value only.
    std::string mem_offset(const Insn& in) const {
        if (in.op2 == Opnd::Imm) return hex(in.imm);
        return shift_imm(in, R(in, in.rm), in.shift, in.shamt, false);
    }

    // ---- control transfer -------------------------------------------------------------------------------------------

    std::string call_to(const Insn& in, uint32_t target, bool target_thumb, bool set_lr) {
        std::string s;
        const std::string ret_addr = hex(in.thumb ? (in.addr + in.size) | 1 : in.addr + in.size);
        if (set_lr) s += S("c.r[14] = %s;\n", ret_addr.c_str());
        if (region_ && !target_thumb && members_.count(target)) {  // inside the region a call is a jump: LR is just a register
            if (target <= in.addr) s += "poll(c);\n";
            return s + S("goto %s;\n", label(target).c_str());
        }
        auto it = an_.functions.find(target);
        if (it != an_.functions.end() && it->second.thumb == target_thumb) s += S("call(c, %s);\n", fn_name(target, target_thumb).c_str());
        else s += S("icall_key(c, %s);\n", hex(target | (target_thumb ? 1 : 0)).c_str());
        // the callee may have returned somewhere else than the next instruction (it popped a frame that held another address)
        if (region_) s += S("if (c.rv != %s) {\nnp = c.rv;\ngoto Ldispatch;\n}\n", ret_addr.c_str());
        return s;
    }

    // A return to `value`. Normally the function returns to its C++ caller and records where it went (Cpu::rv: a callee that popped a
    // frame returns somewhere else than LR, which only a region can follow). In a region the return is a jump to the address.
    std::string ret(const std::string& value) {
        if (region_) return S("np = key_of(%s);\ngoto Ldispatch;\n", value.c_str());
        return S("c.rv = %s;\nreturn;\n", value.c_str());
    }

    // A transfer of control that ends the function: `call` runs the target, whose return is ours.
    std::string tail(const std::string& call) { return call + "return;\n"; }

    // Indirect transfer of control to `value`. interwork: bit 0 selects the state (BX, LDR/LDM to PC); otherwise the state is kept.
    // is_call: LR is already set, run the target as a nested call and continue. Else the transfer ends the instruction.
    std::string indirect(const Insn& in, const std::string& value, bool interwork, bool is_call) {
        std::string s;
        const std::string key = interwork ? S("key_of(%s)", value.c_str()) : in.thumb ? S("key_thumb(%s)", value.c_str()) : S("key_arm(%s)", value.c_str());
        if (region_) return S("np = %s;\ngoto Ldispatch;\n", key.c_str());  // LR is set, if the code sets it: nothing else to do
        s += S("uint32_t t = %s;\n", key.c_str());
        if (is_call) {
            s += "icall_key(c, t);\n";
            return s;
        }
        auto tab = tables_.find(in.addr);
        if (tab != tables_.end()) {
            const JumpTable& jt = tab->second;
            std::set<uint32_t> keys;
            std::string cases;
            for (uint32_t k = 0; k < jt.entries; k++) {
                uint32_t key_v;
                if (jt.kind == TableKind::AddPcPc) {
                    key_v = jt.base + 4 * k;
                } else {
                    uint32_t v;
                    if (!img_.read32(jt.base + 4 * k, v)) continue;
                    key_v = key_of_word(v);
                }
                if (!keys.insert(key_v).second) continue;
                if (!nodes_.count(key_v & ~1u)) continue;
                cases += S("case %s: goto %s;\n", hex(key_v).c_str(), label(key_v & ~1u).c_str());
            }
            if (!cases.empty()) {
                st_.switches++;
                s += "switch (t) {\n" + cases + "default: break;\n}\n";
            }
        }
        s += "if (is_return(c, t)) {\nc.rv = t;\nreturn;\n}\n";
        s += tail(S("tail_key(c, t);\n"));
        return s;
    }

    static uint32_t key_of_word(uint32_t v) { return (v & 1) ? v : (v & ~3u); }

    // ---- instruction semantics --------------------------------------------------------------------------------------

    // Appends to `code` the statements of one instruction (without the condition) and clears `falls` when control never continues.
    void sem(const Insn& in, bool lr_call, std::string& code, bool& falls) {
        auto put = [&](const std::string& s) { code += s; };
        switch (in.op) {
            case Op::And: case Op::Eor: case Op::Sub: case Op::Rsb: case Op::Add: case Op::Adc: case Op::Sbc: case Op::Rsc:
            case Op::Tst: case Op::Teq: case Op::Cmp: case Op::Cmn: case Op::Orr: case Op::Mov: case Op::Bic: case Op::Mvn:
                data_processing(in, code, falls);
                return;
            case Op::Mul: case Op::Mla: {
                std::string e = S("%s * %s", R(in, in.rm).c_str(), R(in, in.rs).c_str());
                if (in.op == Op::Mla) e += " + " + R(in, in.ra);
                if (in.s) e = S("logic_nz(c, %s)", e.c_str());
                put(S("c.r[%u] = %s;\n", in.rd, e.c_str()));
                return;
            }
            case Op::Umull: case Op::Umlal: case Op::Smull: case Op::Smlal:
                put(S("%s(c, %u, %u, %s, %s, %s);\n", op_name(in.op), in.rd, in.ra, R(in, in.rm).c_str(), R(in, in.rs).c_str(), in.s ? "true" : "false"));
                return;
            case Op::Umaal: put(S("umaal(c, %u, %u, %s, %s);\n", in.rd, in.ra, R(in, in.rm).c_str(), R(in, in.rs).c_str())); return;
            case Op::Smla: put(S("c.r[%u] = smla(c, %s, %s, %s, %s, %s);\n", in.rd, R(in, in.rm).c_str(), R(in, in.rs).c_str(), R(in, in.ra).c_str(), in.aux ? "true" : "false", in.aux2 ? "true" : "false")); return;
            case Op::Smul: put(S("c.r[%u] = smul(%s, %s, %s, %s);\n", in.rd, R(in, in.rm).c_str(), R(in, in.rs).c_str(), in.aux ? "true" : "false", in.aux2 ? "true" : "false")); return;
            case Op::Smlaw: put(S("c.r[%u] = smlaw(c, %s, %s, %s, %s);\n", in.rd, R(in, in.rm).c_str(), R(in, in.rs).c_str(), R(in, in.ra).c_str(), in.aux2 ? "true" : "false")); return;
            case Op::Smulw: put(S("c.r[%u] = smulw(%s, %s, %s);\n", in.rd, R(in, in.rm).c_str(), R(in, in.rs).c_str(), in.aux2 ? "true" : "false")); return;
            case Op::Smlalxy: put(S("smlalxy(c, %u, %u, %s, %s, %s, %s);\n", in.rd, in.ra, R(in, in.rm).c_str(), R(in, in.rs).c_str(), in.aux ? "true" : "false", in.aux2 ? "true" : "false")); return;
            case Op::Smlad: case Op::Smuad: case Op::Smlsd: case Op::Smusd: {
                const bool sub = in.op == Op::Smlsd || in.op == Op::Smusd, acc = in.op == Op::Smlad || in.op == Op::Smlsd;
                put(S("c.r[%u] = smlad(c, %s, %s, %s, %s, %s);\n", in.rd, R(in, in.rm).c_str(), R(in, in.rs).c_str(), acc ? R(in, in.ra).c_str() : "0u", sub ? "true" : "false", in.aux ? "true" : "false"));
                return;
            }
            case Op::Smlald: case Op::Smlsld:
                put(S("smlald(c, %u, %u, %s, %s, %s, %s);\n", in.rd, in.ra, R(in, in.rm).c_str(), R(in, in.rs).c_str(), in.op == Op::Smlsld ? "true" : "false", in.aux ? "true" : "false"));
                return;
            case Op::Smmla: put(S("c.r[%u] = smmla(%s, %s, %s, %s);\n", in.rd, R(in, in.rm).c_str(), R(in, in.rs).c_str(), R(in, in.ra).c_str(), in.aux ? "true" : "false")); return;
            case Op::Smmul: put(S("c.r[%u] = smmla(%s, %s, 0u, %s);\n", in.rd, R(in, in.rm).c_str(), R(in, in.rs).c_str(), in.aux ? "true" : "false")); return;
            case Op::Smmls: put(S("c.r[%u] = smmls(%s, %s, %s, %s);\n", in.rd, R(in, in.rm).c_str(), R(in, in.rs).c_str(), R(in, in.ra).c_str(), in.aux ? "true" : "false")); return;
            case Op::Usad8: put(S("c.r[%u] = usad8(%s, %s, 0u);\n", in.rd, R(in, in.rm).c_str(), R(in, in.rs).c_str())); return;
            case Op::Usada8: put(S("c.r[%u] = usad8(%s, %s, %s);\n", in.rd, R(in, in.rm).c_str(), R(in, in.rs).c_str(), R(in, in.ra).c_str())); return;

            case Op::Qadd: case Op::Qsub: case Op::Qdadd: case Op::Qdsub:
                put(S("c.r[%u] = %s(c, %s, %s);\n", in.rd, op_name(in.op), R(in, in.rm).c_str(), R(in, in.rn).c_str()));
                return;
            case Op::Ssat: case Op::Usat: {
                const std::string v = shift_imm(in, R(in, in.rm), in.shift, in.shamt, false);
                put(S("c.r[%u] = %s(c, %s, %u);\n", in.rd, op_name(in.op), v.c_str(), in.imm));
                return;
            }
            case Op::Ssat16: case Op::Usat16: put(S("c.r[%u] = %s(c, %s, %u);\n", in.rd, op_name(in.op), R(in, in.rm).c_str(), in.imm)); return;
            case Op::Pkhbt: put(S("c.r[%u] = pkhbt(%s, %s);\n", in.rd, R(in, in.rn).c_str(), shift_imm(in, R(in, in.rm), Shift::Lsl, in.shamt, false).c_str())); return;
            case Op::Pkhtb: put(S("c.r[%u] = pkhtb(%s, %s);\n", in.rd, R(in, in.rn).c_str(), shift_imm(in, R(in, in.rm), Shift::Asr, in.shamt, false).c_str())); return;
            case Op::Sel: put(S("c.r[%u] = sel(c, %s, %s);\n", in.rd, R(in, in.rn).c_str(), R(in, in.rm).c_str())); return;
            case Op::Clz: put(S("c.r[%u] = clz(%s);\n", in.rd, R(in, in.rm).c_str())); return;
            case Op::Rev: case Op::Rev16: case Op::Revsh: put(S("c.r[%u] = %s(%s);\n", in.rd, op_name(in.op), R(in, in.rm).c_str())); return;
            case Op::Sxtb: case Op::Sxth: case Op::Sxtb16: case Op::Uxtb: case Op::Uxth: case Op::Uxtb16:
            case Op::Sxtab: case Op::Sxtah: case Op::Sxtab16: case Op::Uxtab: case Op::Uxtah: case Op::Uxtab16: {
                const std::string rot = in.shamt ? S("ror_i(%s, %u)", R(in, in.rm).c_str(), in.shamt) : R(in, in.rm);
                std::string e;
                switch (in.op) {
                    case Op::Sxtb: case Op::Sxtab: e = S("sxtb(%s)", rot.c_str()); break;
                    case Op::Sxth: case Op::Sxtah: e = S("sxth(%s)", rot.c_str()); break;
                    case Op::Sxtb16: case Op::Sxtab16: e = S("sxtb16(%s)", rot.c_str()); break;
                    case Op::Uxtb: case Op::Uxtab: e = S("(%s & 0xFFu)", rot.c_str()); break;
                    case Op::Uxth: case Op::Uxtah: e = S("(%s & 0xFFFFu)", rot.c_str()); break;
                    default: e = S("uxtb16(%s)", rot.c_str()); break;
                }
                switch (in.op) {
                    case Op::Sxtab: case Op::Sxtah: case Op::Uxtab: case Op::Uxtah: e = S("%s + %s", R(in, in.rn).c_str(), e.c_str()); break;
                    case Op::Sxtab16: case Op::Uxtab16: e = S("add16x2(%s, %s)", R(in, in.rn).c_str(), e.c_str()); break;
                    default: break;
                }
                put(S("c.r[%u] = %s;\n", in.rd, e.c_str()));
                return;
            }
            case Op::ParAddSub: put(S("c.r[%u] = parallel(c, %u, %u, %s, %s);\n", in.rd, in.aux, in.aux2, R(in, in.rn).c_str(), R(in, in.rm).c_str())); return;

            case Op::Ldr: case Op::Ldrb: case Op::Ldrh: case Op::Ldrsb: case Op::Ldrsh: case Op::Ldrd:
            case Op::Str: case Op::Strb: case Op::Strh: case Op::Strd:
                load_store(in, code, falls);
                return;
            case Op::Ldm: case Op::Stm: load_store_multiple(in, code, falls); return;
            case Op::Swp: put(S("c.r[%u] = swp(c, %s, %s, 4);\n", in.rd, R(in, in.rn).c_str(), R(in, in.rm).c_str())); return;
            case Op::Swpb: put(S("c.r[%u] = swp(c, %s, %s, 1);\n", in.rd, R(in, in.rn).c_str(), R(in, in.rm).c_str())); return;
            case Op::Ldrex: put(S("c.r[%u] = ldrex(c, %s, 4);\n", in.rd, R(in, in.rn).c_str())); return;
            case Op::Ldrexb: put(S("c.r[%u] = ldrex(c, %s, 1);\n", in.rd, R(in, in.rn).c_str())); return;
            case Op::Ldrexh: put(S("c.r[%u] = ldrex(c, %s, 2);\n", in.rd, R(in, in.rn).c_str())); return;
            case Op::Ldrexd: put(S("ldrexd(c, %s, c.r[%u], c.r[%u]);\n", R(in, in.rn).c_str(), in.rd, in.rd + 1)); return;
            case Op::Strex: put(S("c.r[%u] = strex(c, %s, %s, 4);\n", in.rd, R(in, in.rn).c_str(), R(in, in.rm).c_str())); return;
            case Op::Strexb: put(S("c.r[%u] = strex(c, %s, %s, 1);\n", in.rd, R(in, in.rn).c_str(), R(in, in.rm).c_str())); return;
            case Op::Strexh: put(S("c.r[%u] = strex(c, %s, %s, 2);\n", in.rd, R(in, in.rn).c_str(), R(in, in.rm).c_str())); return;
            case Op::Strexd: put(S("c.r[%u] = strexd(c, %s, %s, %s);\n", in.rd, R(in, in.rn).c_str(), R(in, in.rm).c_str(), R(in, in.rm + 1).c_str())); return;
            case Op::Clrex: put("clrex(c);\n"); return;
            case Op::Pld: case Op::Nop: return;
            case Op::Yield: case Op::Wfe: case Op::Wfi: put("hint_yield(c);\n"); return;
            case Op::Sev: return;

            case Op::B: case Op::Bl: case Op::Blx: case Op::BlxReg: case Op::Bx: case Op::Bxj: branches(in, lr_call, code, falls); return;
            case Op::Svc:
                put(S("svc(c, %u);\n", in.imm));
                if (in.exits()) falls = false;
                return;
            case Op::Bkpt: put(S("bkpt(c, %u);\n", in.imm)); falls = false; return;

            case Op::Mrs:
                if (in.aux) put(S("unsupported(c, %s, \"mrs from SPSR\");\n", hex(in.addr).c_str()));
                else put(S("c.r[%u] = cpsr_read(c, %s);\n", in.rd, in.thumb ? "true" : "false"));
                return;
            case Op::Msr:
                if (in.aux) put(S("unsupported(c, %s, \"msr to SPSR\");\n", hex(in.addr).c_str()));
                else put(S("msr_write(c, %s, %u);\n", in.op2 == Opnd::Imm ? hex(in.imm).c_str() : R(in, in.rm).c_str(), in.aux2));
                return;
            case Op::Cps: case Op::Setend: case Op::Srs: case Op::Rfe:
                put(S("unsupported(c, %s, \"%s (privileged or not supported in user mode)\");\n", hex(in.addr).c_str(), op_name(in.op)));
                if (in.op == Op::Rfe) falls = false;
                return;
            case Op::Mcr: case Op::Mrc: coprocessor(in, code); return;
            case Op::Cdp: case Op::Mcrr: case Op::Mrrc: case Op::Ldc: case Op::Stc:
                put(S("unsupported(c, %s, \"%s p%u\");\n", hex(in.addr).c_str(), op_name(in.op), in.cp));
                return;

            case Op::Undefined: put(S("undefined(c, %s, %s);\n", hex(in.addr).c_str(), hex(in.raw).c_str())); falls = false; return;
            default: vfp(in, code); return;
        }
    }

    void data_processing(const Insn& in, std::string& code, bool& falls) {
        const bool logical = logical_op(in.op);
        const bool regreg = in.op2 == Opnd::RegReg;
        const Op2 o = op2(in, in.s && logical);
        code += o.pre;
        const std::string rn = R(in, in.rn, regreg);
        if (in.has_lit && !in.s && (in.op == Op::Add || in.op == Op::Sub) && in.rd != kPc) {  // ADR: the address is a constant (Thumb aligns PC)
            code += S("c.r[%u] = %s;\n", in.rd, hex(in.lit).c_str());
            return;
        }
        std::string e;
        switch (in.op) {
            case Op::And: case Op::Tst: e = S("%s & %s", rn.c_str(), o.val.c_str()); break;
            case Op::Eor: case Op::Teq: e = S("%s ^ %s", rn.c_str(), o.val.c_str()); break;
            case Op::Orr: e = S("%s | %s", rn.c_str(), o.val.c_str()); break;
            case Op::Bic: e = S("%s & ~%s", rn.c_str(), o.val.c_str()); break;
            case Op::Mov: e = o.val; break;
            case Op::Mvn: e = S("~%s", o.val.c_str()); break;
            case Op::Add: case Op::Cmn: e = in.s ? S("add_nzcv(c, %s, %s, 0)", rn.c_str(), o.val.c_str()) : S("%s + %s", rn.c_str(), o.val.c_str()); break;
            case Op::Adc: e = in.s ? S("add_nzcv(c, %s, %s, c.cf)", rn.c_str(), o.val.c_str()) : S("%s + %s + c.cf", rn.c_str(), o.val.c_str()); break;
            case Op::Sub: case Op::Cmp: e = in.s ? S("sub_nzcv(c, %s, %s)", rn.c_str(), o.val.c_str()) : S("%s - %s", rn.c_str(), o.val.c_str()); break;
            case Op::Sbc: e = in.s ? S("add_nzcv(c, %s, ~%s, c.cf)", rn.c_str(), o.val.c_str()) : S("%s + ~%s + c.cf", rn.c_str(), o.val.c_str()); break;
            case Op::Rsb: e = in.s ? S("sub_nzcv(c, %s, %s)", o.val.c_str(), rn.c_str()) : S("%s - %s", o.val.c_str(), rn.c_str()); break;
            default: e = in.s ? S("add_nzcv(c, %s, ~%s, c.cf)", o.val.c_str(), rn.c_str()) : S("%s + ~%s + c.cf", o.val.c_str(), rn.c_str()); break;  // Rsc
        }
        const bool tests = in.op == Op::Tst || in.op == Op::Teq || in.op == Op::Cmp || in.op == Op::Cmn;
        if (logical && in.s) e = S("logic_nz(c, %s)", e.c_str());
        if (tests) {
            code += e + ";\n";
            return;
        }
        if (in.rd != kPc) {
            code += S("c.r[%u] = %s;\n", in.rd, e.c_str());
            return;
        }
        if (in.s) {
            code += S("unsupported(c, %s, \"%s with S and PC as destination (exception return)\");\n", hex(in.addr).c_str(), op_name(in.op));
            falls = false;
            return;
        }
        if (in.flow == Flow::Return) {
            code += ret(e);
            falls = false;
            return;
        }
        const bool call = an_.lr_calls.count(in.addr) != 0;
        code += indirect(in, e, false, call);
        if (!call) falls = false;
    }

    void load_store(const Insn& in, std::string& code, bool& falls) {
        const bool load = in.op == Op::Ldr || in.op == Op::Ldrb || in.op == Op::Ldrh || in.op == Op::Ldrsb || in.op == Op::Ldrsh || in.op == Op::Ldrd;
        std::string a, newbase;
        const std::string base = R(in, in.rn);
        const std::string off = mem_offset(in);
        const std::string moved = in.up ? S("%s + %s", base.c_str(), off.c_str()) : S("%s - %s", base.c_str(), off.c_str());
        if (in.pre) {
            a = in.has_lit ? hex(in.lit) : moved;
            if (in.wb) newbase = "a";
        } else {
            a = base;
            newbase = S("a %s %s", in.up ? "+" : "-", off.c_str());
        }
        // A word literal in the (read-only) text segment is a constant of the program.
        if (in.op == Op::Ldr && in.has_lit && img_.executable(in.lit) && in.rd != kPc) {
            uint32_t v;
            if (img_.read32(in.lit, v)) {
                code += S("c.r[%u] = %s;\n", in.rd, hex(v).c_str());
                return;
            }
        }
        code += S("uint32_t a = %s;\n", a.c_str());
        auto wb = [&]() {
            if (!newbase.empty()) code += S("c.r[%u] = %s;\n", in.rn, newbase.c_str());
        };
        if (load) {
            if (in.op == Op::Ldrd) {
                code += S("uint32_t lo = ld32(c, a), hi = ld32(c, a + 4);\n");
                wb();
                code += S("c.r[%u] = lo;\nc.r[%u] = hi;\n", in.rd, in.rd + 1);
                return;
            }
            const char* fn = in.op == Op::Ldr ? "ld32" : in.op == Op::Ldrb ? "ld8" : in.op == Op::Ldrh ? "ld16" : in.op == Op::Ldrsb ? "ld8s" : "ld16s";
            const bool ret = in.rd == kPc && in.flow == Flow::Return;
            code += S("uint32_t v = %s(c, a);\n", fn);
            wb();
            if (in.rd == kPc) {
                if (ret) {
                    code += this->ret("v");
                } else {
                    code += indirect(in, "v", true, an_.lr_calls.count(in.addr) != 0);
                    if (an_.lr_calls.count(in.addr)) return;
                }
                falls = false;
            } else {
                code += S("c.r[%u] = v;\n", in.rd);
            }
            return;
        }
        if (in.op == Op::Strd) {
            code += S("uint32_t lo = %s, hi = %s;\nst32(c, a, lo);\nst32(c, a + 4, hi);\n", R(in, in.rd).c_str(), R(in, in.rd + 1).c_str());
            wb();
            return;
        }
        const char* fn = in.op == Op::Str ? "st32" : in.op == Op::Strb ? "st8" : "st16";
        code += S("uint32_t v = %s;\n%s(c, a, v);\n", R(in, in.rd).c_str(), fn);
        wb();
    }

    void load_store_multiple(const Insn& in, std::string& code, bool& falls) {
        const bool load = in.op == Op::Ldm;
        unsigned n = 0;
        for (unsigned i = 0; i < 16; i++) n += (in.reglist >> i) & 1;
        const bool has_pc = (in.reglist & 0x8000) != 0;
        if (load && has_pc && in.user) {
            code += S("unsupported(c, %s, \"ldm with the user-bank flag and PC (exception return)\");\n", hex(in.addr).c_str());
            falls = false;
            return;
        }
        const unsigned bytes = 4 * n;
        // lowest address transferred
        std::string start;
        const std::string b = "b";
        if (in.up && !in.pre) start = b;
        else if (in.up) start = S("b + 4");
        else if (in.pre) start = S("b - %u", bytes);
        else start = S("b - %u", bytes - 4);
        code += S("uint32_t b = %s;\nuint32_t a = (%s) & ~3u;\n", R(in, in.rn).c_str(), start.c_str());
        unsigned k = 0;
        bool pc_loaded = false;
        for (unsigned i = 0; i < 16; i++) {
            if (!((in.reglist >> i) & 1)) continue;
            const std::string at = k ? S("a + %u", 4 * k) : "a";
            if (load) {
                if (i == kPc) {
                    code += S("uint32_t v = ld32(c, %s);\n", at.c_str());
                    pc_loaded = true;
                } else {
                    code += S("c.r[%u] = ld32(c, %s);\n", i, at.c_str());
                }
            } else {
                const std::string val = i == in.rn ? "b" : R(in, i);
                code += S("st32(c, %s, %s);\n", at.c_str(), val.c_str());
            }
            k++;
        }
        const bool base_loaded = load && ((in.reglist >> in.rn) & 1);
        if (in.wb && !base_loaded) code += S("c.r[%u] = b %s %u;\n", in.rn, in.up ? "+" : "-", bytes);
        if (pc_loaded) {
            if (in.flow == Flow::Return) code += ret("v");
            else code += indirect(in, "v", true, an_.lr_calls.count(in.addr) != 0);
            if (!an_.lr_calls.count(in.addr)) falls = false;
        }
    }

    void branches(const Insn& in, bool lr_call, std::string& code, bool& falls) {
        switch (in.op) {
            case Op::B:
                if (lr_call) {
                    code += call_to(in, in.target, in.target_thumb, false);
                    return;
                }
                if (in.target <= in.addr) code += "poll(c);\n";
                code += S("goto %s;\n", label(in.target).c_str());
                falls = false;
                return;
            case Op::Bl: case Op::Blx:
                code += call_to(in, in.target, in.target_thumb, true);
                return;
            case Op::BlxReg:
                if (region_) code += S("np = key_of(%s);\nc.r[14] = %s;\ngoto Ldispatch;\n", R(in, in.rm).c_str(), hex(in.thumb ? (in.addr + in.size) | 1 : in.addr + in.size).c_str());
                else code += S("uint32_t t = key_of(%s);\nc.r[14] = %s;\nicall_key(c, t);\n", R(in, in.rm).c_str(), hex(in.thumb ? (in.addr + in.size) | 1 : in.addr + in.size).c_str());
                return;
            default:  // Bx, Bxj
                if (in.flow == Flow::Return) {
                    code += ret(R(in, in.rm));
                    falls = false;
                } else if (in.flow == Flow::Branch) {  // Thumb BX PC
                    code += S("goto %s;\n", label(in.target).c_str());
                    falls = false;
                } else {
                    code += indirect(in, R(in, in.rm), true, lr_call);
                    if (!lr_call) falls = false;
                }
                return;
        }
    }

    void coprocessor(const Insn& in, std::string& code) {
        const bool read = in.op == Op::Mrc;
        auto form = [&]() { return S("%s p%u, %u, c%u, c%u, %u", op_name(in.op), in.cp, in.opc1, in.rn, in.rm, in.opc2); };
        if (in.cp == 15 && in.opc1 == 0 && in.rd != kPc) {
            if (in.rn == 13 && in.rm == 0 && in.opc2 == 3 && read) { code += S("c.r[%u] = c.tls;\n", in.rd); return; }
            if (in.rn == 13 && in.rm == 0 && in.opc2 == 2) {
                if (read) code += S("c.r[%u] = c.tpidrurw;\n", in.rd);
                else code += S("c.tpidrurw = %s;\n", R(in, in.rd).c_str());
                return;
            }
            if (in.rn == 7 && !read) { code += "barrier();\n"; return; }  // barriers and cache maintenance
        }
        code += S("unsupported(c, %s, \"%s\");\n", hex(in.addr).c_str(), form().c_str());
    }

    void vfp(const Insn& in, std::string& code) {
        const unsigned d = in.rd, n = in.rn, m = in.rm;
        const char* ty = in.dbl ? "64" : "32";
        auto get = [&](unsigned r) { return S("fget%s(c, %u)", ty, r); };
        auto set = [&](unsigned r, const std::string& e) { return S("fset%s(c, %u, %s);\n", ty, r, e.c_str()); };
        // data-processing instructions: scalar, or a short vector when FPSCR LEN is set
        auto arith = [&](const char* vop, const std::string& scalar) {
            code += S("if (vlen(c)) {\nvfp_vector(c, %s, %s, %u, %u, %u);\n} else {\n", vop, in.dbl ? "true" : "false", d, n, m) + scalar + "}\n";
        };
        switch (in.op) {
            case Op::Vadd: arith("kVAdd", set(d, "fp_add(" + get(n) + ", " + get(m) + ")")); return;
            case Op::Vsub: arith("kVSub", set(d, "fp_sub(" + get(n) + ", " + get(m) + ")")); return;
            case Op::Vmul: arith("kVMul", set(d, "fp_mul(" + get(n) + ", " + get(m) + ")")); return;
            case Op::Vnmul: arith("kVNmul", set(d, "-fp_mul(" + get(n) + ", " + get(m) + ")")); return;
            case Op::Vdiv: arith("kVDiv", set(d, "fp_div(" + get(n) + ", " + get(m) + ")")); return;
            case Op::Vmla: arith("kVMla", set(d, "fp_add(" + get(d) + ", fp_mul(" + get(n) + ", " + get(m) + "))")); return;
            case Op::Vmls: arith("kVMls", set(d, "fp_sub(" + get(d) + ", fp_mul(" + get(n) + ", " + get(m) + "))")); return;
            case Op::Vnmla: arith("kVNmla", set(d, "fp_sub(-" + get(d) + ", fp_mul(" + get(n) + ", " + get(m) + "))")); return;
            case Op::Vnmls: arith("kVNmls", set(d, "fp_add(-" + get(d) + ", fp_mul(" + get(n) + ", " + get(m) + "))")); return;
            case Op::Vabs: arith("kVAbs", set(d, "std::fabs(" + get(m) + ")")); return;
            case Op::Vneg: arith("kVNeg", set(d, "-" + get(m))); return;
            case Op::Vsqrt: arith("kVSqrt", set(d, "fp_sqrt(" + get(m) + ")")); return;
            case Op::Vmov:
                arith("kVCpy", in.dbl ? S("c.s[%u] = c.s[%u];\nc.s[%u] = c.s[%u];\n", 2 * d, 2 * m, 2 * d + 1, 2 * m + 1) : S("c.s[%u] = c.s[%u];\n", d, m));
                return;
            case Op::Vcmp: case Op::Vcmpe:
                code += S("vcmp(c, %s, %s, %s);\n", get(d).c_str(), in.op2 == Opnd::None ? "0.0" : get(m).c_str(), in.op == Op::Vcmpe ? "true" : "false");
                return;
            case Op::VcvtFF:
                if (in.aux) code += S("fset64(c, %u, double(fget32(c, %u)));\n", d, m);
                else code += S("fset32(c, %u, float(fget64(c, %u)));\n", d, m);
                return;
            case Op::VcvtFI: {
                const std::string src = in.aux ? S("int32_t(c.s[%u])", m) : S("c.s[%u]", m);
                code += set(d, S("%s(%s)", in.dbl ? "double" : "float", src.c_str()));
                return;
            }
            case Op::VcvtIF:
                code += S("c.s[%u] = vcvt_to_int(c, %s, %s, %s);\n", d, in.dbl ? get(m).c_str() : S("double(fget32(c, %u))", m).c_str(), in.aux ? "true" : "false", in.aux2 ? "true" : "false");
                return;
            case Op::VmovCS:
                if (in.aux) code += S("c.r[%u] = c.s[%u];\n", in.rd, n);
                else code += S("c.s[%u] = %s;\n", n, R(in, in.rd).c_str());
                return;
            case Op::VmovCD:
                if (in.aux2) code += S("c.r[%u] = c.s[%u];\n", in.rd, 2 * n + in.aux);
                else code += S("c.s[%u] = %s;\n", 2 * n + in.aux, R(in, in.rd).c_str());
                return;
            case Op::VmovCC2D: case Op::VmovCC2S: {
                const unsigned lo = in.op == Op::VmovCC2D ? 2 * m : m;
                if (in.aux2) code += S("c.r[%u] = c.s[%u];\nc.r[%u] = c.s[%u];\n", in.rd, lo, in.ra, lo + 1);
                else code += S("c.s[%u] = %s;\nc.s[%u] = %s;\n", lo, R(in, in.rd).c_str(), lo + 1, R(in, in.ra).c_str());
                return;
            }
            case Op::Vmrs:
                if (in.rd == kPc) {
                    code += S("uint32_t f = vmrs(c, %u, %s);\nc.nf = uint8_t(f >> 31 & 1);\nc.zf = uint8_t(f >> 30 & 1);\nc.cf = uint8_t(f >> 29 & 1);\nc.vf = uint8_t(f >> 28 & 1);\n", in.rn, hex(in.addr).c_str());
                } else {
                    code += S("c.r[%u] = vmrs(c, %u, %s);\n", in.rd, in.rn, hex(in.addr).c_str());
                }
                return;
            case Op::Vmsr: code += S("vmsr(c, %u, %s, %s);\n", in.rn, R(in, in.rd).c_str(), hex(in.addr).c_str()); return;
            case Op::Vldr: case Op::Vstr: {
                std::string a = in.has_lit ? hex(in.lit) : S("%s %s %u", R(in, in.rn).c_str(), in.up ? "+" : "-", in.imm);
                if (in.rn == kPc && !in.has_lit) a = S("%s %s %u", hex((in.addr & ~3u) + 8).c_str(), in.up ? "+" : "-", in.imm);
                code += S("uint32_t a = %s;\n", a.c_str());
                const unsigned words = in.dbl ? 2 : 1;
                for (unsigned w = 0; w < words; w++) {
                    const unsigned sr = (in.dbl ? 2 * d : d) + w;
                    const std::string at = w ? S("a + %u", 4 * w) : "a";
                    if (in.op == Op::Vldr) code += S("c.s[%u] = ld32(c, %s);\n", sr, at.c_str());
                    else code += S("st32(c, %s, c.s[%u]);\n", at.c_str(), sr);
                }
                return;
            }
            case Op::Vldm: case Op::Vstm: {
                const unsigned words = in.imm;  // transferred words, including the extra FLDMX/FSTMX word
                const unsigned regs = in.dbl ? words / 2 : words;
                code += S("uint32_t b = %s;\nuint32_t a = %s;\n", R(in, in.rn).c_str(), in.up ? "b" : S("b - %u", 4 * words).c_str());
                unsigned k = 0;
                for (unsigned r = 0; r < regs; r++) {
                    for (unsigned w = 0; w < (in.dbl ? 2u : 1u); w++, k++) {
                        const unsigned sr = (in.dbl ? 2 * d : d) + (in.dbl ? 2 * r : r) + w;
                        const std::string at = k ? S("a + %u", 4 * k) : "a";
                        if (in.op == Op::Vldm) code += S("c.s[%u] = ld32(c, %s);\n", sr, at.c_str());
                        else code += S("st32(c, %s, c.s[%u]);\n", at.c_str(), sr);
                    }
                }
                if (in.wb) code += S("c.r[%u] = b %s %u;\n", in.rn, in.up ? "+" : "-", 4 * words);
                return;
            }
            default:
                code += S("unsupported(c, %s, \"%s\");\n", hex(in.addr).c_str(), op_name(in.op));
                return;
        }
    }
};

std::string file_header(const GenOptions& o) {
    (void)o;
    return "// SPDX-License-Identifier: GPL-3.0-or-later\n// Output of arm11-gen from the executable of the player. It is a translation of that executable: never commit or distribute it.\n";
}

}  // namespace

GenResult generate(const Image& img, const Analysis& an, const GenOptions& opt, const Sha256Digest* code_hash) {
    GenResult res;
    Gen gen(img, an, opt, res.stats);
    const std::string head = file_header(opt);

    // declarations
    std::string decls = head + "#pragma once\n#include \"arm11rt/ops.hpp\"\n\nnamespace " + opt.ns + " {\n";
    for (const auto& kv : an.functions) decls += "void " + Gen::fn_name(kv.first, kv.second.thumb) + "(arm11rt::Cpu& c);\n";
    decls += "extern const arm11rt::Program program;\n}  // namespace " + opt.ns + "\n";

    // function bodies, split into translation units
    std::string unit;
    uint64_t unit_insns = 0;
    unsigned unit_no = 0;
    auto flush = [&]() {
        if (unit.empty()) return;
        GenFile f;
        f.name = S("arm11_gen_%04u.cpp", unit_no++);
        f.text = head + "#include \"arm11_decls.hpp\"\n\nnamespace " + opt.ns + " {\nusing namespace arm11rt;\n\n" + unit + "}  // namespace " + opt.ns + "\n";
        res.files.push_back(std::move(f));
        unit.clear();
        unit_insns = 0;
    };
    // Functions the C++ call model cannot express go in regions: runs of them (entries less than kRegionGap apart) form one region.
    constexpr uint32_t kRegionGap = 0x2000;
    std::map<uint32_t, unsigned> region_of;                // function address -> region id
    std::map<unsigned, std::vector<const Function*>> regions;
    {
        const Function* prev = nullptr;
        unsigned id = 0;
        for (const auto& kv : an.functions) {
            if (!gen.irregular(kv.second)) continue;
            if (prev && kv.first - prev->addr > kRegionGap) id++;
            region_of[kv.first] = id;
            regions[id].push_back(&kv.second);
            prev = &kv.second;
        }
    }
    std::set<unsigned> emitted;
    for (const auto& kv : an.functions) {
        uint64_t n = 0;
        auto ro = region_of.find(kv.first);
        if (ro != region_of.end()) {
            if (!emitted.insert(ro->second).second) continue;  // the whole region was emitted with its first function
            unit += gen.region(regions[ro->second], ro->second, n);
            res.stats.functions += regions[ro->second].size();
        } else {
            unit += gen.function(kv.second, n);
            res.stats.functions++;
        }
        unit_insns += n;
        res.stats.instructions += n;
        if (unit_insns >= opt.insns_per_file) flush();
    }
    flush();

    // program table: keys sorted ascending (addr | thumb)
    std::vector<uint32_t> keys;
    std::map<uint32_t, std::string> names;
    for (const auto& kv : an.functions) {
        const uint32_t key = kv.first | (kv.second.thumb ? 1u : 0u);
        keys.push_back(key);
        names[key] = Gen::fn_name(kv.first, kv.second.thumb);
    }
    std::sort(keys.begin(), keys.end());
    std::string tab = head + "#include \"arm11_decls.hpp\"\n\nnamespace " + opt.ns + " {\nnamespace {\nconst arm11rt::FnEntry kFunctions[] = {\n";
    for (uint32_t k : keys) tab += S("    {%s, %s},\n", hex(k).c_str(), names[k].c_str());
    if (keys.empty()) tab += "    {0xFFFFFFFFu, nullptr},\n";
    tab += "};\n}  // namespace\n\nconst arm11rt::Program program = {\n";
    uint32_t text_base = 0, text_size = 0;
    for (const Region& r : img.regions)
        if (r.exec) text_base = r.base, text_size = uint32_t(r.bytes.size());
    tab += S("    kFunctions, %zu, %s, %s, %s,\n", keys.size(), hex(img.entry).c_str(), hex(text_base).c_str(), hex(text_size).c_str());
    tab += code_hash ? "    true, {" : "    false, {";
    if (code_hash)
        for (size_t i = 0; i < 32; i++) tab += S("%s0x%02x", i ? ", " : "", (*code_hash)[i]);
    tab += "},\n    \"";
    for (char ch : opt.program_name) tab += (ch >= 0x20 && ch < 0x7F && ch != '"' && ch != '\\') ? std::string(1, ch) : S("\\x%02x", unsigned(uint8_t(ch)));
    tab += "\",\n};\n}  // namespace " + opt.ns + "\n";

    std::string main_cpp = head + "#include \"arm11_decls.hpp\"\n#include \"arm11host/host.hpp\"\n\nint main(int argc, char** argv) { return arm11host::run(argc, argv, " + opt.ns + "::program); }\n";

    std::string cmake =
        "# Output of arm11-gen. Build with: cmake -S <this directory> -B <build> -DARM11_ROOT=<path of tools/arm11>\n"
        "cmake_minimum_required(VERSION 3.20)\n"
        "project(arm11_generated LANGUAGES CXX)\n"
        "set(CMAKE_CXX_STANDARD 17)\n"
        "set(CMAKE_CXX_STANDARD_REQUIRED ON)\n"
        "set(ARM11_ROOT \"\" CACHE PATH \"tools/arm11 (the directory holding its CMakeLists.txt)\")\n"
        "if(NOT ARM11_ROOT)\n"
        "  message(FATAL_ERROR \"set -DARM11_ROOT=<path of tools/arm11>\")\n"
        "endif()\n"
        "set(ARM11_BUILD_TESTS OFF CACHE BOOL \"\" FORCE)\n"
        "add_subdirectory(${ARM11_ROOT} arm11)\n"
        "file(GLOB GEN_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/arm11_gen_*.cpp)\n"
        "add_executable(3ds-run ${GEN_SOURCES} arm11_program.cpp main.cpp)\n"
        "target_include_directories(3ds-run PRIVATE ${CMAKE_CURRENT_LIST_DIR})\n"
        "target_link_libraries(3ds-run PRIVATE arm11host arm11rt arm11)\n"
        "if(COMMAND arm11_utf8_manifest)\n"
        "  arm11_utf8_manifest(3ds-run)\n"
        "endif()\n"
        "set(ARM11_GEN_OPT \"-O1\" CACHE STRING \"optimization level of the generated code (large functions: -O1 compiles much faster than -O2)\")\n"
        "# The VFP semantics need IEEE single/double arithmetic without fused multiply-add.\n"
        "if(MSVC)\n"
        "  # /bigobj: large units; the default /fp:precise does not fuse multiply-adds.\n"
        "  target_compile_options(3ds-run PRIVATE /W3 /utf-8 /bigobj /fp:precise ${ARM11_GEN_OPT})\n"
        "  target_compile_definitions(3ds-run PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)\n"
        "else()\n"
        "  target_compile_options(3ds-run PRIVATE -Wall -ffp-contract=off ${ARM11_GEN_OPT})\n"
        "endif()\n"
        "if(WIN32 AND NOT MSVC)\n"
        "  # MinGW toolchains: no libc++/libstdc++/libunwind DLLs next to the executable\n"
        "  target_link_options(3ds-run PRIVATE -static)\n"
        "endif()\n";

    res.files.insert(res.files.begin(), GenFile{"arm11_decls.hpp", decls});
    res.files.push_back(GenFile{"arm11_program.cpp", tab});
    res.files.push_back(GenFile{"main.cpp", main_cpp});
    res.files.push_back(GenFile{"CMakeLists.txt", cmake});
    res.stats.files = res.files.size();
    return res;
}

}  // namespace arm11
