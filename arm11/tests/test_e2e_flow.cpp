// SPDX-License-Identifier: GPL-3.0-or-later
// Control flow of generated code on assembled programs (flow_programs.s): branches, calls, recursion, the `mov lr,pc` call idiom,
// interworking, jump tables as switch, tail calls, returns through a copy of LR, fall-through between functions, SVC dispatch,
// CP15 thread registers, and the fatal errors. Expected values are worked out by hand next to each case.
#include <cstring>
#include <map>

#include "e2e.hpp"
#include "flow_programs.inc"

using namespace tasm;

namespace {

std::map<std::string, uint32_t> g_addr;
std::map<std::string, bool> g_thumb;

std::string hexs(uint32_t v) {
    char b[16];
    std::snprintf(b, sizeof b, "%x", v);
    return b;
}
// key of a function: address, bit 0 set for Thumb
uint32_t key(const char* name) { return g_addr.at(name) | (g_thumb.at(name) ? 1u : 0u); }

struct Run {
    std::string reply;
    bool ok() const { return reply.rfind("ok", 0) == 0; }
    uint32_t r(const char* name) const {
        uint32_t v = 0xDEADDEAD;
        e2e::field(reply, name, v);
        return v;
    }
    bool has(const char* text) const { return reply.find(text) != std::string::npos; }
};

Run call(e2e::Program& p, const char* fn, const std::string& tokens = "") { return Run{p.run("run " + hexs(key(fn)) + " " + tokens)}; }

void check_programs(e2e::Program& p, bool pc_tracking) {
    auto expect_r0 = [&](const char* fn, const std::string& tokens, uint32_t want) {
        Run r = call(p, fn, tokens);
        if (!r.ok() || r.r("r0") != want) {
            std::fprintf(stderr, "%s %s: got '%s', expected r0 = %u\n", fn, tokens.c_str(), r.reply.c_str(), want);
            check_failures()++;
        }
    };
    auto expect_fault = [&](const char* fn, const std::string& tokens, const char* text) {
        Run r = call(p, fn, tokens);
        if (r.reply.rfind("fault", 0) != 0 || !r.has(text)) {
            std::fprintf(stderr, "%s %s: expected a fault containing '%s', got '%s'\n", fn, tokens.c_str(), text, r.reply.c_str());
            check_failures()++;
        }
    };
    const std::string twice = hexs(g_addr["twice"]), add3 = hexs(key("t_add3"));

    expect_r0("sum_loop", "r0=a", 55);       // 1 + ... + 10
    expect_r0("sum_loop", "r0=1", 1);
    expect_r0("twice", "r0=15", 42);         // 0x15 = 21
    expect_r0("call_twice_plus1", "r0=5", 11);
    expect_r0("fact", "r0=1", 1);
    expect_r0("fact", "r0=5", 120);
    expect_r0("fact", "r0=c", 479001600);    // 12!
    {
        Run r = call(p, "fact", "r0=5");  // the frame is balanced: sp is back where it was
        CHECK_EQ(r.r("r13"), 0x310000u);
    }

    // the call idiom: continues after the branch, for ARM and Thumb targets and for a direct branch
    expect_r0("lr_pair", "r0=5 r1=0", 106);
    expect_r0("lr_pair", "r0=5 r1=1", 107);
    expect_r0("lr_far", "r0=5 r1=" + twice, 110);
    expect_r0("lr_fall", "r0=5", 112);
    expect_r0("lr_two_steps", "r0=5 r1=" + twice, 110);
    expect_r0("lr_shared", "r0=5 r1=0", 106);
    expect_r0("lr_shared", "r0=5 r1=1", 115);
    expect_r0("lr_shared_tail", "r0=5 r1=0 r2=" + twice, 106);
    expect_r0("lr_shared_tail", "r0=5 r1=1 r2=" + twice, 110);
    expect_r0("lr_pop_cont", "r0=5 r1=0 r2=" + hexs(g_addr["pop_frame"]), 106);
    expect_r0("lr_pop_cont", "r0=5 r1=1 r2=" + hexs(g_addr["pop_frame"]), 112);
    expect_r0("lr_idiom_reg", "r0=5 r1=" + twice, 110);
    expect_r0("lr_idiom_mem", "r0=5 r1=200000 m:200004=" + twice, 110);
    expect_r0("lr_idiom_bx", "r0=5 r1=" + add3, 108);
    expect_r0("lr_idiom_b", "r0=7", 114);
    expect_r0("blx_reg", "r0=5 r1=" + twice, 110);
    expect_r0("blx_reg", "r0=5 r1=" + add3, 108);
    expect_r0("call_indirect", "r0=5 r1=" + add3, 8);

    // Thumb
    expect_r0("t_add3", "r0=1", 4);
    expect_r0("t_sum_loop", "r0=a", 55);
    expect_r0("t_call_arm", "r0=4", 9);      // twice(4) + 1
    expect_r0("t_call_thumb", "r0=4", 8);    // 4 + 3 + 1

    // jump tables
    for (uint32_t i = 0; i < 4; i++) expect_r0("table_ldr", "r0=" + hexs(i), 10 * (i + 1));
    expect_r0("table_ldr", "r0=4", 99);
    expect_r0("table_ldr", "r0=ffffffff", 99);
    for (uint32_t i = 0; i < 3; i++) expect_r0("table_add", "r0=" + hexs(i), i + 1);
    expect_r0("table_add", "r0=3", 99);
    for (uint32_t i = 0; i < 3; i++) expect_r0("table_bx", "r0=" + hexs(i), 5 + i);
    expect_r0("table_bx", "r0=3", 99);

    for (uint32_t i = 0; i < 40; i++) expect_r0("table_big", "r0=" + hexs(i), 100 + i);
    expect_r0("table_big", "r0=28", 99);

    // tail calls and returns
    expect_r0("tail_b", "r0=15", 42);
    expect_r0("tail_via_copy", "r0=4", 8);
    expect_r0("indirect_tail", "r0=6 r1=" + twice, 12);
    expect_r0("entry_not_lowest", "r0=100", 12);  // 7 + 5, not 0x100 + 5: execution starts at the entry, not at the lowest address
    expect_r0("fall_a", "r0=0", 11);
    expect_r0("fall_b", "r0=0", 10);
    expect_r0("lit_jump", "r0=9", 18);
    expect_r0("cond_return", "r0=0", 0);
    expect_r0("cond_return", "r0=5", 7);
    expect_r0("cond_call", "r0=0", 0);
    expect_r0("cond_call", "r0=3", 6);
    expect_r0("hints", "", 0);

    // SVC, CP15
    expect_r0("svc_call", "r0=3 r1=4", 7);
    expect_fault("svc_unknown", "", "svc 0x99 is not implemented");
    expect_r0("tls_read", "tls=1ff82000", 0x1FF82000);
    {
        Run r = call(p, "tidrw", "r0=1234");
        CHECK_EQ(r.r("r1"), 0x1234u);
    }
    expect_r0("barriers", "r0=77", 0x77);

    // poll points: 100000 iterations of a backward branch reach the slow poll more than once (every 16384)
    {
        Run r = call(p, "spin", "r0=186a0");
        uint32_t polls = r.r("polls");
        CHECK(r.ok() && r.r("r0") == 0 && polls >= 5 && polls <= 8);
    }

    // fatal errors with their address
    expect_fault("call_indirect", "r1=100010", "indirect call to 0x00100010 (ARM state) is not the start of a recompiled function");
    expect_fault("call_indirect", "r1=100011", "indirect call to 0x00100010 (Thumb state)");
    expect_fault("indirect_tail", "r1=100010", "indirect branch to 0x00100010");
    expect_fault("bkpt_fn", "", "BKPT 0x5");
    expect_fault("call_noreturn", "r0=1", "could not translate");
    if (pc_tracking) expect_fault("bkpt_fn", "", ("last instruction recorded: 0x" + [&] { char b[16]; std::snprintf(b, sizeof b, "%08x", g_addr["bkpt_fn"]); return std::string(b); }()).c_str());
}

}  // namespace

int main() {
    for (const auto& s : kFlowSyms) g_addr[s.name] = s.addr, g_thumb[s.name] = s.thumb;
    const size_t bytes = sizeof kFlowWords;
    Prog p(0x1000 + uint32_t((bytes + 0xFFF) & ~0xFFFu), 0x100);
    uint32_t stub = kBase;
    for (const auto& s : kFlowSyms) {  // an entry that calls everything, so that the analysis finds every function
        p.put32(stub, s.thumb ? blx(stub, s.addr) : bl(stub, s.addr));
        stub += 4;
    }
    p.put32(stub, kBxLr);
    for (size_t i = 0; i < sizeof kFlowWords / 4; i++) p.put32(0x00101000 + uint32_t(4 * i), kFlowWords[i]);

    for (int variant = 0; variant < 2; variant++) {
        arm11::GenOptions opt;
        if (variant == 1) {
            opt.insns_per_file = 40;  // several translation units
            opt.track_pc = true;
            opt.comments = false;
        }
        e2e::Program prog;
        std::string log;
        if (!prog.build(p, opt, log)) {
            std::fprintf(stderr, "variant %d: generated code does not build cleanly:\n%s\n", variant, log.c_str());
            return 1;
        }
        CHECK_EQ(prog.gen.stats.stubs, uint64_t(1));  // the word after the call in call_noreturn
        CHECK(prog.gen.stats.switches >= 4);          // the three table shapes and the long one
        CHECK(prog.gen.stats.lr_calls >= 4);
        CHECK_EQ(prog.gen.stats.regions, uint64_t(1));  // lr_pair, lr_far, lr_shared, lr_shared_tail, lr_pop_cont are laid out within the gap
        if (variant == 1) CHECK(prog.gen.files.size() > 5);
        check_programs(prog, variant == 1);
    }
    return check_result();
}
