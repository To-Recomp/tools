// SPDX-License-Identifier: GPL-3.0-or-later
// Thumb decoder: encodings produced by an independent assembler (llvm-mc, thumbv6k), expected text reviewed against its output, plus
// hand-worked branch, BL/BLX pair and control-flow cases.
#include "arm11/insn.hpp"
#include "check.hpp"

using namespace arm11;

namespace {

struct Case {
    uint16_t hw;
    const char* text;
};

const Case kCases[] = {
    {0x0088, "lsls r0, r1, #2"},
    {0x081a, "lsrs r2, r3, #32"},
    {0x11ec, "asrs r4, r5, #7"},
    {0x1888, "adds r0, r1, r2"},
    {0x1b63, "subs r3, r4, r5"},
    {0x1dc8, "adds r0, r1, #7"},
    {0x1e5a, "subs r2, r3, #1"},
    {0x20c8, "movs r0, #0xc8"},
    {0x2920, "cmp r1, #0x20"},
    {0x3205, "adds r2, r2, #5"},
    {0x3bff, "subs r3, r3, #0xff"},
    {0x4008, "ands r0, r0, r1"},
    {0x405a, "eors r2, r2, r3"},
    {0x4088, "lsls r0, r0, r1"},
    {0x40da, "lsrs r2, r2, r3"},
    {0x412c, "asrs r4, r4, r5"},
    {0x4148, "adcs r0, r0, r1"},
    {0x419a, "sbcs r2, r2, r3"},
    {0x41ec, "rors r4, r4, r5"},
    {0x423e, "tst r6, r7"},
    {0x4248, "rsbs r0, r1, #0"},
    {0x429a, "cmp r2, r3"},
    {0x42ec, "cmn r4, r5"},
    {0x4308, "orrs r0, r0, r1"},
    {0x435a, "muls r2, r3, r2"},
    {0x43ac, "bics r4, r4, r5"},
    {0x43fe, "mvns r6, r7"},
    {0x44c8, "add r8, r8, r9"},
    {0x4450, "add r0, r0, r10"},
    {0x4588, "cmp r8, r1"},
    {0x4548, "cmp r0, r9"},
    {0x4688, "mov r8, r1"},
    {0x4648, "mov r0, r9"},
    {0x46f7, "mov pc, lr"},
    {0x469f, "mov pc, r3"},
    {0x448f, "add pc, pc, r1"},
    {0x4770, "bx lr"},
    {0x4718, "bx r3"},
    {0x4760, "bx r12"},
    {0x4802, "ldr r0, [pc, #8] ; 0x0000100c"},
    {0x50d1, "str r1, [r2, r3]"},
    {0x52d1, "strh r1, [r2, r3]"},
    {0x54d1, "strb r1, [r2, r3]"},
    {0x56d1, "ldrsb r1, [r2, r3]"},
    {0x58d1, "ldr r1, [r2, r3]"},
    {0x5ad1, "ldrh r1, [r2, r3]"},
    {0x5cd1, "ldrb r1, [r2, r3]"},
    {0x5ed1, "ldrsh r1, [r2, r3]"},
    {0x6048, "str r0, [r1, #4]"},
    {0x6fc8, "ldr r0, [r1, #0x7c]"},
    {0x77c8, "strb r0, [r1, #0x1f]"},
    {0x7948, "ldrb r0, [r1, #5]"},
    {0x87c8, "strh r0, [r1, #0x3e]"},
    {0x8848, "ldrh r0, [r1, #2]"},
    {0x9004, "str r0, [sp, #0x10]"},
    {0x99ff, "ldr r1, [sp, #0x3fc]"},
    {0xa902, "add r1, sp, #8"},
    {0xb003, "add sp, sp, #0xc"},
    {0xb0ff, "sub sp, sp, #0x1fc"},
    {0xb208, "sxth r0, r1"},
    {0xb25a, "sxtb r2, r3"},
    {0xb2ac, "uxth r4, r5"},
    {0xb2fe, "uxtb r6, r7"},
    {0xba08, "rev r0, r1"},
    {0xba5a, "rev16 r2, r3"},
    {0xbaec, "revsh r4, r5"},
    {0xb530, "push {r4, r5, lr}"},
    {0xb403, "push {r0, r1}"},
    {0xbd30, "pop {r4, r5, pc}"},
    {0xbc01, "pop {r0}"},
    {0xc006, "stmia r0!, {r1, r2}"},
    {0xcb30, "ldmia r3!, {r4, r5}"},
    {0xc803, "ldmia r0, {r0, r1}"},
    {0xb662, "cpsie i"},
    {0xb673, "cpsid if"},
    {0xb658, "setend be"},
    {0xb650, "setend le"},
    {0xbe12, "bkpt #0x12"},
    {0x46c0, "mov r8, r8"},
    {0xdf1e, "svc #0x1e"}
};

Insn dec(uint16_t h, uint32_t addr = 0x100000, uint16_t h2 = 0) { return decode_thumb(h, h2, addr); }

}  // namespace

int main() {
    for (const Case& c : kCases) {
        Insn i = decode_thumb(c.hw, 0, 0x1000);
        if (format(i) != c.text) {
            std::fprintf(stderr, "%04x: '%s', expected '%s'\n", c.hw, format(i).c_str(), c.text);
            check_failures()++;
        }
        CHECK(i.thumb && i.size == 2);
    }

    // add rd, pc, #imm (ADR) and the ARMv6K hint instructions: not accepted by the reference assembler's Thumb-1 mode, hand-worked
    CHECK_STR(dec(0xA004, 0x1000), "add r0, pc, #0x10 ; 0x00001014");
    CHECK_STR(dec(0xA004, 0x1002), "add r0, pc, #0x10 ; 0x00001014");  // the base is word aligned
    CHECK(dec(0xBF00).op == Op::Nop && dec(0xBF10).op == Op::Yield && dec(0xBF20).op == Op::Wfe && dec(0xBF30).op == Op::Wfi && dec(0xBF40).op == Op::Sev);
    CHECK(!dec(0xBF08).valid());  // IT does not exist in ARMv6K
    CHECK(!dec(0xB100).valid());  // CBZ neither
    CHECK(!dec(0xDE00).valid());  // UDF
    CHECK(dec(0x47A0).op == Op::BlxReg && dec(0x47A0).flow == Flow::IndirectCall);

    // ldr rd, [pc, #imm]: the base is (addr + 4) & ~3
    {
        Insn i = dec(0x4802, 0x1002);  // ldr r0, [pc, #8]
        CHECK(i.has_lit && i.lit == 0x1004 + 8);
        i = dec(0x4802, 0x1000);
        CHECK(i.lit == 0x1004 + 8);
    }
    // conditional and unconditional branches: offset = imm * 2 from addr + 4
    {
        Insn i = dec(0xD002, 0x1000);  // beq +4 -> 0x1008
        CHECK(i.op == Op::B && i.cond == 0 && i.target == 0x1008 && i.target_thumb && i.flow == Flow::Branch && !i.terminates());
        i = dec(0xD1FE, 0x1000);  // bne . (offset -4 + 4 = 0)
        CHECK(i.target == 0x1000 && i.cond == 1);
        i = dec(0xE7FE, 0x1000);  // b .
        CHECK(i.target == 0x1000 && i.terminates() && i.cond == kCondAl);
        i = dec(0xE002, 0x1000);  // b +4+4
        CHECK(i.target == 0x1008);
        i = dec(0xDF1E, 0x1000);
        CHECK(i.op == Op::Svc && i.imm == 0x1E && i.flow == Flow::Svc);
    }
    // BL / BLX pair: first halfword F000 | hi11, second F800 | lo11 (BL) or E800 | lo11 (BLX); both are one 4-byte instruction
    {
        Insn i = dec(0xF001, 0x1000, 0xF800);  // bl: offset = (1 << 12) -> 0x1000 + 4 + 0x1000
        CHECK(i.size == 4 && i.op == Op::Bl && i.flow == Flow::Call && i.target == 0x2004 && i.target_thumb);
        i = dec(0xF7FF, 0x1000, 0xFFFE);  // offset -4 -> 0x1000 + 4 - 4
        CHECK(i.op == Op::Bl && i.target == 0x1000);
        i = dec(0xF000, 0x1000, 0xF801);  // lo11 = 1 -> +2
        CHECK(i.target == 0x1006);
        i = dec(0xF002, 0x1000, 0xE800);  // blx: (0x1004 + 0x2000) & ~3, ARM state
        CHECK(i.op == Op::Blx && i.target == 0x3004 && !i.target_thumb && i.flow == Flow::Call);
        i = dec(0xF002, 0x1002, 0xE802);  // blx: (0x1006 + 0x2004) & ~3 = 0x300A & ~3
        CHECK(i.op == Op::Blx && i.target == 0x3008);
        CHECK(!dec(0xF000, 0x1000, 0xE801).valid());  // BLX suffix with bit 0 set
        CHECK(!dec(0xF000, 0x1000, 0x2000).valid());  // prefix without suffix
        CHECK(!dec(0xF800).valid());                  // lone suffix
        CHECK(dec(0xF000, 0x1000, 0x2000).size == 2);
        CHECK_STR(dec(0xF001, 0x1000, 0xF800), "bl 0x00002004");
    }
    // returns and indirect branches
    CHECK(dec(0x4770).flow == Flow::Return);          // bx lr
    CHECK(dec(0x4718).flow == Flow::IndirectBranch);  // bx r3
    CHECK(dec(0xBD10).flow == Flow::Return);          // pop {r4, pc}
    CHECK(dec(0xBC10).flow == Flow::Next);            // pop {r4}
    CHECK(dec(0x46F7).flow == Flow::Return);          // mov pc, lr
    CHECK(dec(0x469F).flow == Flow::IndirectBranch);  // mov pc, r3
    CHECK(dec(0x448F).flow == Flow::IndirectBranch);  // add pc, r1
    CHECK(dec(0xBE12).flow == Flow::Trap);
    {
        Insn i = dec(0x4778, 0x1002);  // bx pc: (0x1002 + 4) & ~3, ARM state
        CHECK(i.op == Op::Bx && i.flow == Flow::Branch && i.target == 0x1004 && !i.target_thumb);
    }
    // push/pop share the ARM load/store-multiple form
    {
        Insn i = dec(0xB5F0);  // push {r4-r7, lr}
        CHECK(i.op == Op::Stm && i.rn == kSp && i.wb && i.pre && !i.up && i.reglist == 0x40F0);
        i = dec(0xBDF0);
        CHECK(i.op == Op::Ldm && i.wb && !i.pre && i.up && i.reglist == 0x80F0);
    }
    return check_result();
}
