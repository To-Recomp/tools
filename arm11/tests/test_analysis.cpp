// SPDX-License-Identifier: GPL-3.0-or-later
// Function discovery on hand-assembled synthetic programs: every scenario has an exact expected outcome.
#include "arm11/analysis.hpp"
#include "asm.hpp"
#include "check.hpp"

using namespace arm11;
using namespace tasm;

namespace {

const Function* find(const Analysis& a, uint32_t addr) {
    auto it = a.functions.find(addr);
    return it == a.functions.end() ? nullptr : &it->second;
}

bool origin_is(const Analysis& a, uint32_t addr, Origin o, bool thumb = false) {
    const Function* f = find(a, addr);
    return f && f->origin == o && f->thumb == thumb;
}

size_t count_stops(const Analysis& a, StopKind k) {
    size_t n = 0;
    for (const Stop& s : a.stops) n += s.kind == k;
    return n;
}

}  // namespace

int main() {
    // 1. Recursive descent: entry, direct calls, conditional and unconditional branches, returns.
    {
        Prog p;
        const uint32_t f = kBase + 0x40, g = kBase + 0x80;
        p.code(kBase, {bl(kBase, f), cmp_imm(0, 0), b(kBase + 8, kBase + 0x14, 0x1) /* bne +.. */, bl(kBase + 0xC, g), kNop, kBxLr});
        // kBase+0x10 is the nop, 0x14 the bx lr
        p.code(f, {kPushLr, bl(f + 4, g), kPopPc});
        p.code(g, {cmp_imm(1, 7), 0x012FFF1E /* bxeq lr */, kMovPcLr});
        Analysis a = analyze(p.img);
        CHECK_EQ(a.functions.size(), size_t(3));
        CHECK(origin_is(a, kBase, Origin::Entry) && origin_is(a, f, Origin::Call) && origin_is(a, g, Origin::Call));
        CHECK_EQ(a.insns_arm, uint64_t(6 + 3 + 3));
        CHECK_EQ(a.insns_thumb, uint64_t(0));
        CHECK_EQ(a.code_bytes, uint64_t(12 * 4));
        CHECK(a.stops.empty() && a.unresolved.empty() && a.tables.empty());
        CHECK_EQ(a.state_at(kBase), Analysis::ArmHead);
        CHECK_EQ(a.state_at(kBase + 0x14), Analysis::ArmHead);
        CHECK_EQ(a.state_at(kBase + 0x18), Analysis::Unseen);
        CHECK_EQ(a.state_at(kBase + 0x2), Analysis::Interior);
    }

    // 2. Literal pools: pool words are data; a pool pointer to a prologue is a function (reached by no call), other pool words are not.
    {
        Prog p;
        const uint32_t pool = kBase + 0x20, cb = kBase + 0x60, data_in_text = kBase + 0x80;
        p.code(kBase, {ldr_lit(0, kBase, pool), ldr_lit(1, kBase + 4, pool + 4), bx(1), kBxLr});
        p.put32(pool, cb);               // pointer to a callback (push {r4, lr} first)
        p.put32(pool + 4, kBase + 0x3000);  // constant outside the executable segment
        p.code(cb, {kPushLr, kPopPc});
        p.code(data_in_text, {kPushLr, kUndef});  // looks like a prologue but runs into undecodable data
        p.put32(pool + 8, data_in_text);
        p.put32(kBase + 8, ldr_lit(2, kBase + 8, pool + 8));  // replaces `bx r1` -> now loads the third pool word
        p.put32(kBase + 12, kBxLr);
        Analysis a = analyze(p.img, Options{true, false, false});
        CHECK(origin_is(a, cb, Origin::LiteralPool));
        CHECK(find(a, data_in_text) == nullptr);
        CHECK_EQ(a.rejected[unsigned(Origin::LiteralPool)], uint64_t(1));
        CHECK(a.rejects.size() == 1 && a.rejects[0].addr == data_in_text && a.rejects[0].why.kind == StopKind::Undecodable);
        CHECK_EQ(a.state_at(pool), Analysis::Data);
        CHECK_EQ(a.state_at(pool + 4), Analysis::Data);
        CHECK(a.pool_words >= 3);
        CHECK(a.stops.empty());  // the refused guess is rolled back completely
        CHECK_EQ(a.state_at(data_in_text), Analysis::Unseen);
        CHECK_EQ(a.state_at(cb), Analysis::ArmHead);
        // with pool pointers disabled the callback stays unknown
        Analysis n = analyze(p.img, Options{false, false, false});
        CHECK(find(n, cb) == nullptr);
    }

    // 3. Data pointers: a word in ro pointing at code is a function even without a prologue (a leaf behind a terminator); pointers into
    //    the middle of straight-line code, jump-table words and odd values that are not Thumb prologues are not.
    {
        Prog p;
        const uint32_t leaf = kBase + 0x40, mid = kBase + 0x84, thumb_fn = kBase + 0xC0;
        p.code(kBase, {kBxLr});
        p.code(leaf, {0xE3A00001 /* mov r0, #1 */, kBxLr});
        p.code(kBase + 0x80, {kPushLr, kNop, kNop, kPopPc});  // `mid` is inside this body
        p.code(kBase + 0x90, {bl(kBase + 0x90, kBase + 0x80), kBxLr});  // reaches the body above through a call
        p.tcode(thumb_fn, {kTPush, kTPop});
        const uint32_t ro = p.ro_base();
        p.put32(ro, leaf);
        p.put32(ro + 4, mid);
        p.put32(ro + 8, thumb_fn | 1);
        p.put32(ro + 12, (kBase + 0x40) | 1);  // odd pointer to an ARM leaf: Thumb decode of `mov r0,#1` pair is not a prologue
        // reach 0x80 from the entry so that `mid` points into known code
        p.code(kBase, {bl(kBase, kBase + 0x90), kBxLr});
        Analysis a = analyze(p.img);
        CHECK(origin_is(a, leaf, Origin::DataPointer));
        CHECK(origin_is(a, thumb_fn, Origin::DataPointer, true));
        CHECK(find(a, mid) == nullptr);
        CHECK(origin_is(a, kBase + 0x80, Origin::Call));
        CHECK(a.insns_thumb == 2);
        CHECK_EQ(a.state_at(thumb_fn), Analysis::ThumbHead);
        CHECK_EQ(a.state_at(thumb_fn + 2), Analysis::ThumbHead);
        Analysis n = analyze(p.img, Options{true, false, false});
        CHECK(find(n, leaf) == nullptr && find(n, thumb_fn) == nullptr);
    }

    // 4. Jump tables: ldrls pc,[pc,r0,lsl #2] bounded by cmp r0,#N; entries are code pointers (Thumb by the low bit).
    {
        Prog p;
        const uint32_t t = kBase;
        const uint32_t c0 = kBase + 0x40, c1 = kBase + 0x50, c2 = kBase + 0x60, dflt = kBase + 0x70;
        // cmp r0,#2 ; ldrls pc,[pc,r0,lsl #2] ; b default ; table (3 words)
        p.code(t, {cmp_imm(0, 2), kLdrLsPcPc, b(t + 8, dflt)});
        p.put32(t + 12, c0);
        p.put32(t + 16, c1);
        p.put32(t + 20, c2 | 1);  // Thumb case
        p.code(c0, {kBxLr});
        p.code(c1, {kBxLr});
        p.tcode(c2, {kTBxLr});
        p.code(dflt, {kBxLr});
        Analysis a = analyze(p.img, Options{false, false, false});
        CHECK_EQ(a.tables.size(), size_t(1));
        if (!a.tables.empty()) {
            const JumpTable& jt = a.tables[0];
            CHECK(jt.site == t + 4 && jt.base == t + 12 && jt.entries == 3 && jt.bounded && jt.kind == TableKind::LdrPcPc);
        }
        CHECK(a.unresolved.empty() && a.indirect_tail.empty());
        CHECK_EQ(a.state_at(c0), Analysis::ArmHead);
        CHECK_EQ(a.state_at(c1), Analysis::ArmHead);
        CHECK_EQ(a.state_at(c2), Analysis::ThumbHead);
        CHECK_EQ(a.state_at(dflt), Analysis::ArmHead);
        CHECK_EQ(a.state_at(t + 12), Analysis::Data);
        CHECK_EQ(a.state_at(t + 20), Analysis::Data);
        CHECK(a.functions.size() == 1);  // case labels are not functions
        CHECK_EQ(a.insns_thumb, uint64_t(1));

        // a table word that is not code makes the table unresolved instead of guessing
        p.put32(t + 16, 0x12345678);
        Analysis u = analyze(p.img, Options{false, false, false});
        CHECK(u.tables.empty());
        CHECK_EQ(u.unresolved.size(), size_t(1));
        CHECK_EQ(u.state_at(c1), Analysis::Unseen);
    }

    // 5. addls pc,pc,r0,lsl #2 followed by a table of unconditional branches; bound by the compare.
    {
        Prog p;
        const uint32_t t = kBase;
        const uint32_t c0 = kBase + 0x40, c1 = kBase + 0x50, dflt = kBase + 0x60;
        p.code(t, {cmp_imm(0, 1), kAddLsPcPc, b(t + 8, dflt), b(t + 12, c0), b(t + 16, c1)});
        p.code(c0, {kBxLr});
        p.code(c1, {kBxLr});
        p.code(dflt, {kBxLr});
        Analysis a = analyze(p.img, Options{false, false, false});
        CHECK_EQ(a.tables.size(), size_t(1));
        if (!a.tables.empty()) CHECK(a.tables[0].entries == 2 && a.tables[0].kind == TableKind::AddPcPc && a.tables[0].base == t + 12);
        CHECK(a.state_at(c0) == Analysis::ArmHead && a.state_at(c1) == Analysis::ArmHead && a.state_at(dflt) == Analysis::ArmHead);
        CHECK(a.unresolved.empty());
    }

    // 6. Table through a base register (ldr r1,=table ; ldr r1,[r1,r0,lsl #2] ; bx r1) and the `bhi default` bound.
    {
        Prog p;
        const uint32_t t = kBase, pool = kBase + 0x30, table = p.ro_base(), c0 = kBase + 0x40, c1 = kBase + 0x50, dflt = kBase + 0x60;
        p.code(t, {cmp_imm(0, 1), b(t + 4, dflt, 0x8) /* bhi default */, ldr_lit(1, t + 8, pool),
                   0xE7911100 /* ldr r1, [r1, r0, lsl #2] */, bx(1)});
        p.put32(pool, table);
        p.put32(table, c0);
        p.put32(table + 4, c1);
        p.code(c0, {kBxLr});
        p.code(c1, {kBxLr});
        p.code(dflt, {kBxLr});
        Analysis a = analyze(p.img, Options{false, false, false});
        CHECK_EQ(a.tables.size(), size_t(1));
        if (!a.tables.empty()) CHECK(a.tables[0].base == table && a.tables[0].entries == 2 && a.tables[0].kind == TableKind::LdrBx && a.tables[0].bounded);
        CHECK(a.state_at(c0) == Analysis::ArmHead && a.state_at(c1) == Analysis::ArmHead && a.state_at(dflt) == Analysis::ArmHead);
        CHECK(a.unresolved.empty() && a.indirect_tail.empty());
    }

    // 7. Interworking: BLX imm ARM->Thumb, Thumb BL/BLX pair, BX through a literal; state follows the instruction set.
    {
        Prog p;
        const uint32_t tf = kBase + 0x40, af = kBase + 0x60, pool = kBase + 0x30, tg = kBase + 0x80;
        p.code(kBase, {blx(kBase, tf), ldr_lit(0, kBase + 4, pool), bx(0, 0xE)});
        p.put32(pool, tg | 1);
        uint16_t pair[2];
        t_bl(tf + 2, tf + 0x10, pair);  // a Thumb BL to another Thumb function (call, recorded)
        p.tcode(tf, {kTPush, pair[0], pair[1]});
        t_bl(tf + 6, af, pair, true);   // Thumb BLX to the ARM function
        p.tcode(tf + 6, {pair[0], pair[1], kTPop});
        p.tcode(tf + 0x10, {kTPush, kTPop});
        p.code(af, {kPushLr, kPopPc});
        p.tcode(tg, {kTPush, kTBxLr});
        Analysis a = analyze(p.img, Options{true, false, false});
        CHECK(origin_is(a, tf, Origin::Call, true));
        CHECK(origin_is(a, tf + 0x10, Origin::Call, true));
        CHECK(origin_is(a, af, Origin::Call, false));
        CHECK(origin_is(a, tg, Origin::LiteralPool, true));
        CHECK_EQ(a.state_at(tf), Analysis::ThumbHead);
        CHECK_EQ(a.state_at(tf + 2), Analysis::ThumbHead);  // BL pair is one instruction
        CHECK_EQ(a.state_at(tf + 4), Analysis::Interior);
        CHECK_EQ(a.state_at(af), Analysis::ArmHead);
        CHECK(a.stops.empty());
        CHECK(a.insns_thumb == 4 + 2 + 2 && a.insns_arm == 3 + 2);
    }

    // 8. Undecodable words reached by control flow are reported, not hidden; a path stops there.
    {
        Prog p;
        p.code(kBase, {bl(kBase, kBase + 0x20), kUndef, kBxLr});
        p.code(kBase + 0x20, {kBxLr});
        p.code(kBase + 0x40, {b(kBase + 0x40, kBase + 0x4000)});  // branch out of the segment
        p.code(kBase + 0x50, {kNop});                              // falls into the undefined filler
        Analysis a = analyze(p.img, Options{false, false, false});
        CHECK_EQ(count_stops(a, StopKind::Undecodable), size_t(1));
        CHECK(a.stops.size() == 1 && a.stops[0].addr == kBase + 4 && a.stops[0].from == kBase && a.stops[0].after_call);
        // from an unreached region nothing is reported
        Prog q;
        q.code(kBase, {b(kBase, kBase + 0x4000)});
        Analysis o = analyze(q.img, Options{false, false, false});
        CHECK_EQ(count_stops(o, StopKind::OutsideCode), size_t(1));
        CHECK_EQ(o.stops[0].addr, uint32_t(kBase + 0x4000));
        // a branch into the middle of a BL pair is an overlap (the pair is one instruction), not a second decode
        Prog r;
        const uint32_t tf = kBase + 0x40, tg = kBase + 0x80;
        uint16_t pair[2];
        t_bl(tf + 2, tf + 0x10, pair);
        r.code(kBase, {blx(kBase, tg), blx(kBase + 4, tf), kBxLr});  // tf is walked first (LIFO), then tg
        r.tcode(tf, {kTPush, pair[0], pair[1], kTPop});
        r.tcode(tf + 0x10, {kTBxLr});
        r.tcode(tg, {t_b(tg, tf + 4)});
        Analysis ov = analyze(r.img, Options{false, false, false});
        CHECK_EQ(count_stops(ov, StopKind::Overlap), size_t(1));
        CHECK(ov.stops.size() == 1 && ov.stops[0].addr == tf + 4 && ov.stops[0].from == tg && ov.stops[0].thumb);
    }

    // 9. Complementary conditional exits end a path: nothing falls through into the literal pool that follows.
    {
        Prog p;
        const uint32_t pool = kBase + 8;
        p.code(kBase, {cmp_imm(0, 0), bx(14, 0x0) /* bxeq lr */, bx(14, 0x1) /* bxne lr */});
        p.put32(kBase + 12, 0x00112233);  // an instruction-looking word the walker must not walk into
        (void)pool;
        Analysis a = analyze(p.img, Options{false, false, false});
        CHECK(a.stops.empty());
        CHECK_EQ(a.state_at(kBase + 12), Analysis::Unseen);
        // without the second exit the fall-through continues into the next word
        Prog q;
        q.code(kBase, {cmp_imm(0, 0), bx(14, 0x0), kUndef});
        Analysis b2 = analyze(q.img, Options{false, false, false});
        CHECK_EQ(count_stops(b2, StopKind::Undecodable), size_t(1));
        // a compare between the two exits changes the flags: the pair does not cover everything
        Prog r;
        r.code(kBase, {cmp_imm(0, 0), bx(14, 0x0), cmp_imm(1, 1), bx(14, 0x1), kUndef});
        Analysis c = analyze(r.img, Options{false, false, false});
        CHECK_EQ(count_stops(c, StopKind::Undecodable), size_t(1));
    }

    // 10. `mov lr,pc ; mov pc,rN` and `add lr,pc,#n ; bx rN` are calls: the code after them is reached and nothing is unresolved.
    {
        Prog p;
        p.code(kBase, {mov_reg(14, 15), mov_reg(15, 1), 0xE3A00007 /* mov r0, #7 */, 0xE28FE000 /* add lr, pc, #0 */, bx(2), kNop, kBxLr});
        // add lr,pc,#0 at +0xC sets lr = +0x14, the word after the bx at +0x10
        Analysis a = analyze(p.img, Options{false, false, false});
        CHECK(a.unresolved.empty());
        CHECK_EQ(a.state_at(kBase + 8), Analysis::ArmHead);   // the instruction after the first idiom
        CHECK_EQ(a.state_at(kBase + 0x14), Analysis::ArmHead);
        CHECK(a.indirect_calls >= 1);
        // `mov lr,pc ; mov pc,r1` where LR is not the return address of the branch is a plain indirect jump
        Prog q;
        q.code(kBase, {mov_reg(14, 15), kNop, mov_reg(15, 1), kNop});
        Analysis b2 = analyze(q.img, Options{false, false, false});
        CHECK_EQ(b2.unresolved.size() + b2.indirect_tail.size(), size_t(1));
    }

    // 11. Indirect branches that are not tables: through a loaded pointer (tail call), a copy of LR (return), or unknown.
    {
        Prog p;
        p.code(kBase, {0xE5901000 /* ldr r1, [r0] */, 0xE5911008 /* ldr r1, [r1, #8] */, bx(1)});
        p.code(kBase + 0x20, {mov_reg(6, 14), kNop, mov_reg(15, 6)});
        p.code(kBase + 0x40, {mov_reg(15, 3)});
        p.put32(p.ro_base(), kBase + 0x20);
        p.put32(p.ro_base() + 4, kBase + 0x40);
        Analysis a = analyze(p.img);
        CHECK_EQ(a.indirect_tail.size(), size_t(1));
        CHECK(a.indirect_tail[0] == kBase + 8);
        CHECK_EQ(a.unresolved.size(), size_t(1));
        CHECK(a.unresolved[0] == kBase + 0x40);
        CHECK_EQ(a.state_at(kBase + 0x28), Analysis::ArmHead);  // the return through the copy ends the path quietly
    }

    // 12. Prologue scan: unreferenced code starting with push {..,lr} is found only when it decodes cleanly.
    {
        Prog p;
        p.code(kBase, {kBxLr});
        p.code(kBase + 0x100, {kPushLr, bl(kBase + 0x104, kBase + 0x140), kPopPc});
        p.code(kBase + 0x140, {kBxLr});
        p.code(kBase + 0x200, {kPushLr, kUndef});
        p.tcode(kBase + 0x300, {kTPush, kTNop, kTPop});
        Analysis a = analyze(p.img);
        CHECK(origin_is(a, kBase + 0x100, Origin::PrologueScan));
        CHECK(origin_is(a, kBase + 0x140, Origin::Call));
        CHECK(origin_is(a, kBase + 0x300, Origin::PrologueScan, true));
        CHECK(find(a, kBase + 0x200) == nullptr);
        CHECK_EQ(a.rejected[unsigned(Origin::PrologueScan)], uint64_t(1));
        CHECK(a.rejects.size() == 1 && a.rejects[0].addr == kBase + 0x200);
        Analysis n = analyze(p.img, Options{true, true, false});
        CHECK(find(n, kBase + 0x100) == nullptr);
    }

    // 12b. Leaf scan: unreferenced code right after the end of a path, unconditional first instruction, clean closure.
    {
        Prog p;
        const uint32_t mov1 = 0xE3A00001, moveq1 = 0x03A00001;
        p.code(kBase, {bl(kBase, kBase + 0x7c), bl(kBase + 4, kBase + 0xfc), bl(kBase + 8, kBase + 0x2fc), kBxLr});
        p.code(kBase + 0x10, {mov1, kBxLr});                // found: follows the entry's return
        p.code(kBase + 0x7c, {kBxLr});
        p.code(kBase + 0x80, {moveq1, kBxLr});             // conditional first instruction: a pool word or data, refused
        p.code(kBase + 0xfc, {kBxLr});
        p.code(kBase + 0x100, {mov1, kUndef});             // does not decode cleanly: refused and counted
        p.code(kBase + 0x1fc, {mov1});
        p.code(kBase + 0x200, {mov1, kBxLr});              // follows an instruction that does not end a path: not a boundary
        p.code(kBase + 0x2fc, {kBxLr});
        p.code(kBase + 0x300, {mov1, bl(kBase + 0x304, kBase + 0x7c), kBxLr});  // a call: the walk may glue the next function on (call that does not return)
        Analysis a = analyze(p.img);
        CHECK(origin_is(a, kBase + 0x10, Origin::LeafScan));
        CHECK(find(a, kBase + 0x80) == nullptr);
        CHECK(find(a, kBase + 0x100) == nullptr);
        CHECK(find(a, kBase + 0x200) == nullptr);
        CHECK(find(a, kBase + 0x300) == nullptr);
        CHECK_EQ(a.rejected[unsigned(Origin::LeafScan)], uint64_t(2));
        Analysis n = analyze(p.img, Options{true, true, false});
        CHECK(find(n, kBase + 0x10) == nullptr);
    }

    // 12d. Offset table: `add r6,pc,#n; ldr r7,[r6,r12,lsl #2]; add pc,r6,r7` with signed offsets from the table; every landing point is a function.
    {
        Prog p;
        const uint32_t mov1 = 0xE3A00001;
        p.code(kBase, {0xE28F6078, 0xE796710C, 0xE086F007});
        p.code(kBase + 0x80, {0x80, 0x88, 0x7FFFFFFF});
        p.code(kBase + 0x100, {mov1, kBxLr});
        p.code(kBase + 0x108, {mov1, kBxLr});
        Analysis a = analyze(p.img);
        CHECK(origin_is(a, kBase + 0x100, Origin::OffsetTable));
        CHECK(origin_is(a, kBase + 0x108, Origin::OffsetTable));
        Analysis n = analyze(p.img, Options{true, false, true});
        CHECK(find(n, kBase + 0x100) == nullptr);
    }

    // 12c. Gap pointer: an unreached word in the executable segment holding the address of unreached code (a function pointer cell).
    {
        Prog p;
        const uint32_t mov1 = 0xE3A00001;
        p.code(kBase, {kBxLr});
        p.code(kBase + 0x20, {kBase + 0x80});            // the cell: nothing reads it as an instruction
        p.code(kBase + 0x40, {kBase + 0x91});            // odd value (Thumb bit) and a target that is not code: ignored
        p.code(kBase + 0x80, {mov1, kBxLr});             // preceded by unseen words, so neither the leaf scan nor a prologue finds it
        p.code(kBase + 0xA0, {kBase + 0x84});            // points into the middle of a function: the target is not a head, refused
        Analysis a = analyze(p.img);
        CHECK(origin_is(a, kBase + 0x80, Origin::GapPointer));
        CHECK(find(a, kBase + 0x84) == nullptr);
        Analysis n = analyze(p.img, Options{true, false, true});
        CHECK(find(n, kBase + 0x80) == nullptr);
    }

    // 13. A direct call followed by data is a call that does not return: recorded, but it does not sink a speculative function.
    {
        Prog p;
        const uint32_t fn = kBase + 0x40, callee = kBase + 0x80;
        p.code(kBase, {kBxLr});
        p.code(fn, {kPushLr, bl(fn + 4, callee), kUndef});
        p.code(callee, {kBxLr});
        p.put32(p.ro_base(), fn);
        Analysis a = analyze(p.img, Options{false, true, false});
        CHECK(origin_is(a, fn, Origin::DataPointer));
        CHECK(a.stops.size() == 1 && a.stops[0].after_call && a.stops[0].kind == StopKind::Undecodable);
        // ... but an indirect call followed by garbage does
        Prog q;
        q.code(kBase, {kBxLr});
        q.code(fn, {kPushLr, 0xE12FFF32 /* blx r2 */, kUndef});
        q.put32(q.ro_base(), fn);
        Analysis b2 = analyze(q.img, Options{false, true, false});
        CHECK(find(b2, fn) == nullptr);
    }

    // 14. ExitProcess / ExitThread (svc 3, 9) never return: the data after them does not sink a speculative function, and
    // the LR idiom sites are exported for the code generator.
    {
        Prog p;
        const uint32_t fn = kBase + 0x40;
        p.code(kBase, {kBxLr});
        p.code(fn, {kPushLr, 0xEF000009 /* svc 9 */, 0x0FFFE000 /* pool data */});
        p.put32(p.ro_base(), fn);
        Analysis a = analyze(p.img, Options{false, true, false});
        CHECK(origin_is(a, fn, Origin::DataPointer));
        CHECK(a.stops.empty());
        // svc 0x42 does return: the same shape is refused
        Prog q;
        q.code(kBase, {kBxLr});
        q.code(fn, {kPushLr, 0xEF000042 /* svc 0x42 */, kUndef});
        q.put32(q.ro_base(), fn);
        CHECK(find(analyze(q.img, Options{false, true, false}), fn) == nullptr);
        // mov lr,pc; mov pc,r1 is a call site
        Prog r;
        r.code(kBase, {kPushLr, 0xE1A0E00F /* mov lr, pc */, 0xE1A0F001 /* mov pc, r1 */, kPopPc});
        Analysis c = analyze(r.img);
        CHECK_EQ(c.lr_calls.size(), size_t(1));
        CHECK(c.lr_calls.count(kBase + 8));
    }

    // 15. A static constructor list: a loop calling [Rb] + Rb for each word between two PC-relative bounds. The constructors are
    // reachable only through the table.
    {
        Prog p;
        const uint32_t f1 = kBase + 0x100, f2 = kBase + 0x140, table = kBase + 0x40;
        p.code(kBase, {0xE92D4070 /* push {r4-r6, lr} */, ldr_lit(4, kBase + 4, kBase + 0x38), 0xE08F4004 /* add r4, pc, r4 */,
                       ldr_lit(5, kBase + 0xC, kBase + 0x3C), 0xE08F5005 /* add r5, pc, r5 */, b(kBase + 0x14, kBase + 0x2C),
                       0xE5940000 /* ldr r0, [r4] */, 0xE28FE004 /* add lr, pc, #4 */, 0xE0800004 /* add r0, r0, r4 */,
                       0xE1A0F000 /* mov pc, r0 */, 0xE2844004 /* add r4, r4, #4 */, 0xE1540005 /* cmp r4, r5 */,
                       b(kBase + 0x30, kBase + 0x18, 0x1), 0xE8BD8070 /* pop {r4-r6, pc} */});
        p.put32(kBase + 0x38, table - (kBase + 8 + 8));       // add r4,pc,r4 is at +8: pc = +16
        p.put32(kBase + 0x3C, table + 8 - (kBase + 0x10 + 8));  // two entries
        p.put32(table, f1 - table);
        p.put32(table + 4, f2 - (table + 4));
        p.code(f1, {0xE3A00001 /* mov r0, #1 */, kBxLr});
        p.code(f2, {0xE3A00002 /* mov r0, #2 */, kBxLr});
        Analysis a = analyze(p.img);
        CHECK(origin_is(a, f1, Origin::InitTable));
        CHECK(origin_is(a, f2, Origin::InitTable));
        CHECK_EQ(a.functions.size(), size_t(3));
        CHECK(a.state_at(table) == Analysis::Data && a.state_at(table + 4) == Analysis::Data);
        CHECK(a.lr_calls.count(kBase + 0x24));
        // with data pointers switched off nothing is guessed
        CHECK_EQ(analyze(p.img, Options{true, false, true}).functions.size(), size_t(1));
    }

    // 16. A leaf function passed through a literal pool (callback) has no push of LR: accepted when it decodes cleanly and the
    // word before ends a path; refused when it runs into undecodable data.
    {
        Prog p;
        const uint32_t leaf = kBase + 0x40, bad = kBase + 0x80;
        p.code(kBase, {ldr_lit(0, kBase, kBase + 0x20), ldr_lit(1, kBase + 4, kBase + 0x24), kBxLr});
        p.put32(kBase + 0x20, leaf);
        p.put32(kBase + 0x24, bad);
        p.code(leaf - 4, {kBxLr});
        p.code(leaf, {0xE3A00001 /* mov r0, #1 */, kBxLr});
        p.code(bad - 4, {kBxLr});
        p.code(bad, {0xE3A00001, kUndef});
        // a pool word that is the address of another pool word: decodes as a conditional instruction, never a function
        const uint32_t pool2 = kBase + 0x60;
        p.put32(kBase + 0x28, pool2);
        p.put32(pool2 - 4, 0x0050b7ac);
        p.put32(pool2, 0x0057fc4c);
        p.put32(pool2 + 4, kBxLr);
        p.code(kBase, {ldr_lit(0, kBase, kBase + 0x20), ldr_lit(1, kBase + 4, kBase + 0x24), ldr_lit(2, kBase + 8, kBase + 0x28), kBxLr});
        Analysis a = analyze(p.img);
        CHECK(origin_is(a, leaf, Origin::LiteralPool));
        CHECK(find(a, bad) == nullptr);
        CHECK(find(a, pool2) == nullptr);
        CHECK_EQ(a.rejected[unsigned(Origin::LiteralPool)], uint64_t(1));
    }

    // 16b. `add lr,pc,#4; beq A; bne B`: shared code that ends in `mov pc,lr` returns to the end of the pair, inside the function. The
    // first branch records the continuation, the second is an ordinary LR call.
    {
        Prog p;
        const uint32_t A = kBase + 0x40, B = kBase + 0x50;
        p.code(kBase, {kPushLr, cmp_imm(1, 0), 0xE28FE004 /* add lr, pc, #4 */, b(kBase + 12, A, 0x0), b(kBase + 16, B, 0x1),
                       0xE2800064 /* add r0, r0, #100 */, kPopPc});
        p.code(A, {0xE2800001 /* add r0, r0, #1 */, 0xE1A0F00E /* mov pc, lr */});
        p.code(B, {0xE2800002 /* add r0, r0, #2 */, 0xE1A0F00E /* mov pc, lr */});
        Analysis a = analyze(p.img);
        CHECK_EQ(a.lr_conts.size(), size_t(1));
        CHECK_EQ(a.lr_conts.at(kBase + 12), kBase + 20);  // beq A: A is inline, its mov pc,lr goes to the end of the pair
        CHECK_EQ(a.lr_calls.size(), size_t(1));           // bne B: the next instruction is the return address, a call
        CHECK(a.lr_calls.count(kBase + 16));
        CHECK(find(a, B) != nullptr && find(a, A) == nullptr);
        // a call between the write of LR and the branch overwrote it
        Prog q;
        q.code(kBase, {kPushLr, 0xE28FE004, bl(kBase + 8, kBase + 0x40), b(kBase + 12, A, 0x0), 0xE2800064, kPopPc});
        q.code(A, {0xE1A0F00E});
        q.code(kBase + 0x40, {kBxLr});
        CHECK(analyze(q.img).lr_conts.empty());
        // LR set to data: not a continuation
        Prog r;
        r.code(kBase, {kPushLr, 0xE28FE010 /* add lr, pc, #16 */, b(kBase + 8, A, 0x0), 0xE2800064, kPopPc});
        r.put32(kBase + 0x18, 0x0FFFE000);
        r.code(A, {0xE1A0F00E});
        CHECK(analyze(r.img).lr_conts.empty());
    }

    // 16c. A function whose last instructions set LR to code of its own and then run into another function's entry: the setting
    // instruction owns the continuation (the next function returns there). Without the write nothing is recorded.
    {
        Prog p;
        const uint32_t F = kBase + 0x40, G = F + 8, cont = F + 0x10;
        p.code(kBase, {kPushLr, bl(kBase + 4, F), bl(kBase + 8, G), kPopPc});
        p.code(F, {0xE28FE008 /* add lr, pc, #8 */, 0xE1A00000 /* nop */});
        p.code(G, {0xE1A01001 /* mov r1, r1 */, 0xE1A02002, 0xE2800001 /* add r0, r0, #1 (cont) */, kBxLr});
        Analysis a = analyze(p.img);
        CHECK_EQ(a.lr_conts.count(F), size_t(1));
        if (a.lr_conts.count(F)) CHECK_EQ(a.lr_conts.at(F), cont);
        CHECK(find(a, F) != nullptr && find(a, G) != nullptr);
        Prog q;
        q.code(kBase, {kPushLr, bl(kBase + 4, F), bl(kBase + 8, G), kPopPc});
        q.code(F, {0xE1A00000, 0xE1A00000});
        q.code(G, {0xE1A01001, 0xE1A02002, 0xE2800001, kBxLr});
        CHECK(analyze(q.img).lr_conts.empty());
    }

    // 16d. A pointer in data to a function that follows a padding nop: the nop is where a caller enters, the push is where the table
    // points; both are functions. A pointer to the middle of straight-line code is refused.
    {
        Prog p;
        const uint32_t pad = kBase + 0x40, fn = pad + 4, mid = kBase + 0x80;
        p.code(kBase, {kPushLr, bl(kBase + 4, pad), bl(kBase + 8, mid), kPopPc});
        p.code(pad, {0xE1A00000 /* mov r0, r0 */, 0xE92D4070 /* push {r4-r6, lr} */, 0xE1A04000 /* mov r4, r0 */, 0xE8BD8070 /* pop {r4-r6, pc} */});
        p.code(mid, {0xE92D4070, 0xE1A04000, 0xE2800001, 0xE2800002 /* straight-line code ... */, 0xE8BD8070});
        p.put32(p.ro_base(), fn);
        p.put32(p.ro_base() + 4, mid + 8);  // the middle of a function
        Analysis a = analyze(p.img);
        CHECK(find(a, pad) != nullptr);
        CHECK(find(a, fn) != nullptr);
        CHECK(find(a, mid + 8) == nullptr);
    }

    // 17. Stats on an empty image and without executable segment do not crash.
    {
        Image none;
        Analysis a = analyze(none);
        CHECK(a.functions.empty());
    }
    return check_result();
}
