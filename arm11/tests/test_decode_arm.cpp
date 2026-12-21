// SPDX-License-Identifier: GPL-3.0-or-later
// ARM decoder: encodings produced by an independent assembler (llvm-mc, armv6k + vfp2) and the expected text reviewed against its
// canonical output, plus hand-worked control-flow classification.
#include "arm11/insn.hpp"
#include "check.hpp"

using namespace arm11;

namespace {

struct Case {
    uint32_t word;
    const char* text;
};

const Case kCases[] = {
    {0xe0810002, "add r0, r1, r2"},
    {0xe29100ff, "adds r0, r1, #0xff"},
    {0x00843105, "addeq r3, r4, r5, lsl #2"},
    {0xe2400fff, "sub r0, r0, #0x3fc"},
    {0xe0721043, "rsbs r1, r2, r3, asr #32"},
    {0xe0021473, "and r1, r2, r3, ror r4"},
    {0xe38654ff, "orr r5, r6, #0xff000000"},
    {0xe3c00001, "bic r0, r0, #1"},
    {0xe0287069, "eor r7, r8, r9, rrx"},
    {0xe0a10002, "adc r0, r1, r2"},
    {0xe0c10002, "sbc r0, r1, r2"},
    {0xe0e10002, "rsc r0, r1, r2"},
    {0xe3100001, "tst r0, #1"},
    {0xe1310002, "teq r1, r2"},
    {0xe3530010, "cmp r3, #0x10"},
    {0xe1740225, "cmn r4, r5, lsr #4"},
    {0xe3a00000, "mov r0, #0"},
    {0xe1b01182, "lsls r1, r2, #3"},
    {0xe3e020ff, "mvn r2, #0xff"},
    {0xe1a0f00e, "mov pc, lr"},
    {0x11a00001, "movne r0, r1"},
    {0xe0000291, "mul r0, r1, r2"},
    {0xe0130594, "muls r3, r4, r5"},
    {0xe0203291, "mla r0, r1, r2, r3"},
    {0xe0810392, "umull r0, r1, r2, r3"},
    {0xe0e54796, "smlal r4, r5, r6, r7"},
    {0xe0410392, "umaal r0, r1, r2, r3"},
    {0xe1003281, "smlabb r0, r1, r2, r3"},
    {0xe16406a5, "smultb r4, r5, r6"},
    {0xe12032c1, "smlawt r0, r1, r2, r3"},
    {0xe12002a1, "smulwb r0, r1, r2"},
    {0xe14103c2, "smlalbt r0, r1, r2, r3"},
    {0xe7003211, "smlad r0, r1, r2, r3"},
    {0xe700f231, "smuadx r0, r1, r2"},
    {0xe7003251, "smlsd r0, r1, r2, r3"},
    {0xe700f251, "smusd r0, r1, r2"},
    {0xe7410312, "smlald r0, r1, r2, r3"},
    {0xe7410372, "smlsldx r0, r1, r2, r3"},
    {0xe7503211, "smmla r0, r1, r2, r3"},
    {0xe750f231, "smmulr r0, r1, r2"},
    {0xe75032d1, "smmls r0, r1, r2, r3"},
    {0xe780f211, "usad8 r0, r1, r2"},
    {0xe7803211, "usada8 r0, r1, r2, r3"},
    {0xe1020051, "qadd r0, r1, r2"},
    {0xe1220051, "qsub r0, r1, r2"},
    {0xe1420051, "qdadd r0, r1, r2"},
    {0xe1620051, "qdsub r0, r1, r2"},
    {0xe6a70011, "ssat r0, #8, r1"},
    {0xe6af0211, "ssat r0, #16, r1, lsl #4"},
    {0xe6e501d1, "usat r0, #5, r1, asr #3"},
    {0xe6a70f31, "ssat16 r0, #8, r1"},
    {0xe6e80f31, "usat16 r0, #8, r1"},
    {0xe6810412, "pkhbt r0, r1, r2, lsl #8"},
    {0xe6810852, "pkhtb r0, r1, r2, asr #16"},
    {0xe6810fb2, "sel r0, r1, r2"},
    {0xe16f0f11, "clz r0, r1"},
    {0xe6bf0f31, "rev r0, r1"},
    {0xe6bf0fb1, "rev16 r0, r1"},
    {0xe6ff0fb1, "revsh r0, r1"},
    {0xe6af0071, "sxtb r0, r1"},
    {0xe6bf0471, "sxth r0, r1, ror #8"},
    {0xe68f0871, "sxtb16 r0, r1, ror #16"},
    {0xe6ef0c71, "uxtb r0, r1, ror #24"},
    {0xe6ff0071, "uxth r0, r1"},
    {0xe6cf0071, "uxtb16 r0, r1"},
    {0xe6a10072, "sxtab r0, r1, r2"},
    {0xe6b10472, "sxtah r0, r1, r2, ror #8"},
    {0xe6810072, "sxtab16 r0, r1, r2"},
    {0xe6e10872, "uxtab r0, r1, r2, ror #16"},
    {0xe6f10072, "uxtah r0, r1, r2"},
    {0xe6c10072, "uxtab16 r0, r1, r2"},
    {0xe6110f12, "sadd16 r0, r1, r2"},
    {0xe6110f32, "sasx r0, r1, r2"},
    {0xe6110f52, "ssax r0, r1, r2"},
    {0xe6110f72, "ssub16 r0, r1, r2"},
    {0xe6110f92, "sadd8 r0, r1, r2"},
    {0xe6110ff2, "ssub8 r0, r1, r2"},
    {0xe6210f12, "qadd16 r0, r1, r2"},
    {0xe6310f12, "shadd16 r0, r1, r2"},
    {0xe6510f12, "uadd16 r0, r1, r2"},
    {0xe6610f32, "uqasx r0, r1, r2"},
    {0xe6710f52, "uhsax r0, r1, r2"},
    {0xe6510ff2, "usub8 r0, r1, r2"},
    {0xe5910000, "ldr r0, [r1]"},
    {0xe5910004, "ldr r0, [r1, #4]"},
    {0xe5310004, "ldr r0, [r1, #-4]!"},
    {0xe4910008, "ldr r0, [r1], #8"},
    {0xe7910102, "ldr r0, [r1, r2, lsl #2]"},
    {0xe7310002, "ldr r0, [r1, -r2]!"},
    {0xe5d10001, "ldrb r0, [r1, #1]"},
    {0xe6c10002, "strb r0, [r1], r2"},
    {0xe52d0004, "str r0, [sp, #-4]!"},
    {0xe49df004, "ldr pc, [sp], #4"},
    {0xe4b10004, "ldrt r0, [r1], #4"},
    {0xe4e10001, "strbt r0, [r1], #1"},
    {0xe1d100b2, "ldrh r0, [r1, #2]"},
    {0xe19100d2, "ldrsb r0, [r1, r2]"},
    {0xe05100f2, "ldrsh r0, [r1], #-2"},
    {0xe1e100b6, "strh r0, [r1, #6]!"},
    {0xe1c200d8, "ldrd r0, r1, [r2, #8]"},
    {0xe04420f8, "strd r2, r3, [r4], #-8"},
    {0xe890000e, "ldmia r0, {r1-r3}"},
    {0xe8b000f0, "ldmia r0!, {r4-r7}"},
    {0xe92d4ff0, "push {r4-r11, lr}"},
    {0xe8bd8ff0, "pop {r4-r11, pc}"},
    {0xe9800002, "stmib r0, {r1}"},
    {0xe8100006, "ldmda r0, {r1, r2}"},
    {0xe8d00006, "ldmia r0, {r1, r2}^"},
    {0xe1020091, "swp r0, r1, [r2]"},
    {0xe1420091, "swpb r0, r1, [r2]"},
    {0xe1910f9f, "ldrex r0, [r1]"},
    {0xe1820f91, "strex r0, r1, [r2]"},
    {0xe1d10f9f, "ldrexb r0, [r1]"},
    {0xe1c20f91, "strexb r0, r1, [r2]"},
    {0xe1f10f9f, "ldrexh r0, [r1]"},
    {0xe1e20f91, "strexh r0, r1, [r2]"},
    {0xe1b20f9f, "ldrexd r0, r1, [r2]"},
    {0xe1a40f92, "strexd r0, r2, r3, [r4]"},
    {0xf57ff01f, "clrex"},
    {0xf5d0f004, "pld [r0, #4]"},
    {0xf7d1f002, "pld [r1, r2]"},
    {0xe12fff1e, "bx lr"},
    {0xe12fff13, "bx r3"},
    {0x012fff1c, "bxeq r12"},
    {0xe12fff34, "blx r4"},
    {0xe12fff25, "bxj r5"},
    {0xe1212374, "bkpt #0x1234"},
    {0xef123456, "svc #0x123456"},
    {0xef00001e, "svc #0x1e"},
    {0xe320f000, "nop"},
    {0xe320f001, "yield"},
    {0xe320f002, "wfe"},
    {0xe320f003, "wfi"},
    {0xe320f004, "sev"},
    {0xe10f0000, "mrs r0, cpsr"},
    {0xe14f1000, "mrs r1, spsr"},
    {0xe129f000, "msr cpsr_fc, r0"},
    {0xe16ff001, "msr spsr_fsxc, r1"},
    {0xe328f20f, "msr cpsr_f, #0xf0000000"},
    {0xf10800c0, "cpsie if"},
    {0xf10c0100, "cpsid a"},
    {0xf10a0093, "cpsie i, #19"},
    {0xf1010200, "setend be"},
    {0xf1010000, "setend le"},
    {0xf96d0513, "srsdb sp!, #19"},
    {0xf8b00a00, "rfeia r0!"},
    {0xee1d0f70, "mrc p15, 0, r0, c13, c0, 3"},
    {0xee071fba, "mcr p15, 0, r1, c7, c10, 5"},
    {0xee10ff10, "mrc p15, 0, apsr_nzcv, c0, c0, 0"},
    {0xee132ea4, "cdp p14, 1, c2, c3, c4, 5"},
    {0xec410f12, "mcrr p15, 1, r0, r1, c2"},
    {0xec543f25, "mrrc p15, 2, r3, r4, c5"},
    {0xed915e02, "ldc p14, c5, [r1, #8]"},
    {0xed215e02, "stc p14, c5, [r1, #-8]!"},
    {0xee300a81, "vadd.f32 s0, s1, s2"},
    {0xee310b42, "vsub.f64 d0, d1, d2"},
    {0xee621a22, "vmul.f32 s3, s4, s5"},
    {0xee843b05, "vdiv.f64 d3, d4, d5"},
    {0xee200ac1, "vnmul.f32 s0, s1, s2"},
    {0xee000a81, "vmla.f32 s0, s1, s2"},
    {0xee010b42, "vmls.f64 d0, d1, d2"},
    {0xee100ac1, "vnmla.f32 s0, s1, s2"},
    {0xee110b02, "vnmls.f64 d0, d1, d2"},
    {0xeeb00a60, "vmov.f32 s0, s1"},
    {0xeeb00bc1, "vabs.f64 d0, d1"},
    {0xeeb11a61, "vneg.f32 s2, s3"},
    {0xeeb14bc5, "vsqrt.f64 d4, d5"},
    {0xeeb40a60, "vcmp.f32 s0, s1"},
    {0xeeb40bc1, "vcmpe.f64 d0, d1"},
    {0xeeb51a40, "vcmp.f32 s2, #0.0"},
    {0xeeb53bc0, "vcmpe.f64 d3, #0.0"},
    {0xeeb70ae0, "vcvt.f64.f32 d0, s1"},
    {0xeeb70bc1, "vcvt.f32.f64 s0, d1"},
    {0xeeb80ae0, "vcvt.f32.s32 s0, s1"},
    {0xeeb80b41, "vcvt.f64.u32 d0, s2"},
    {0xeebd0ae0, "vcvt.s32.f32 s0, s1"},
    {0xeebc0bc1, "vcvt.u32.f64 s0, d1"},
    {0xeebd0a60, "vcvtr.s32.f32 s0, s1"},
    {0xeebc0b41, "vcvtr.u32.f64 s0, d1"},
    {0xee100a90, "vmov r0, s1"},
    {0xee013a10, "vmov s2, r3"},
    {0xee012b10, "vmov.32 d1[0], r2"},
    {0xee332b10, "vmov.32 r2, d3[1]"},
    {0xec510b12, "vmov r0, r1, d2"},
    {0xec454b13, "vmov d3, r4, r5"},
    {0xec510a11, "vmov r0, r1, s2, s3"},
    {0xec432a12, "vmov s4, s5, r2, r3"},
    {0xeef10a10, "vmrs r0, fpscr"},
    {0xeef1fa10, "vmrs apsr_nzcv, fpscr"},
    {0xeee11a10, "vmsr fpscr, r1"},
    {0xeef82a10, "vmrs r2, fpexc"},
    {0xeee83a10, "vmsr fpexc, r3"},
    {0xeef00a10, "vmrs r0, fpsid"},
    {0xed910a01, "vldr s0, [r1, #4]"},
    {0xed121b02, "vldr d1, [r2, #-8]"},
    {0xed831a00, "vstr s2, [r3]"},
    {0xed8d4b04, "vstr d4, [sp, #16]"},
    {0xec900a04, "vldmia r0, {s0, s1, s2, s3}"},
    {0xeca10b08, "vstmia r1!, {d0, d1, d2, d3}"},
    {0xed2d8b10, "vpush {d8, d9, d10, d11, d12, d13, d14, d15}"},
    {0xed2d8a10, "vpush {s16, s17, s18, s19, s20, s21, s22, s23, s24, s25, s26, s27, s28, s29, s30, s31}"},
    {0xecbd8b04, "vpop {d8, d9}"},
    {0xecb2ab02, "vldmia r2!, {d10}"}
};

Insn dec(uint32_t w, uint32_t addr = 0x100000) { return decode_arm(w, addr); }

}  // namespace

int main() {
    for (const Case& c : kCases) {
        Insn i = dec(c.word, 0x1000);
        if (format(i) != c.text) {
            std::fprintf(stderr, "%08x: '%s', expected '%s'\n", c.word, format(i).c_str(), c.text);
            check_failures()++;
        }
    }

    // --- control flow: direct branches (offset = imm24 * 4 + 8)
    {
        Insn i = dec(0xEB000002, 0x100000);  // bl +8+8
        CHECK(i.op == Op::Bl && i.flow == Flow::Call && i.has_target && i.target == 0x100010 && !i.target_thumb && !i.conditional());
        i = dec(0xEAFFFFFE, 0x100000);  // b .  (offset -8)
        CHECK(i.op == Op::B && i.flow == Flow::Branch && i.target == 0x100000 && i.terminates());
        i = dec(0x1AFFFFFC, 0x100010);  // bne .-8
        CHECK(i.op == Op::B && i.flow == Flow::Branch && i.cond == 1 && i.target == 0x100008 && i.conditional() && !i.terminates());
        i = dec(0xFA000001, 0x100000);  // blx to Thumb, H = 0: 0x100000 + 8 + 4
        CHECK(i.op == Op::Blx && i.flow == Flow::Call && i.target == 0x10000C && i.target_thumb);
        i = dec(0xFB000001, 0x100000);  // H = 1 adds 2
        CHECK(i.target == 0x10000E && i.target_thumb);
        CHECK_STR(dec(0xFB000001, 0x100000), "blx 0x0010000e");
    }
    // --- control flow: returns and indirect branches
    CHECK(dec(0xE12FFF1E).flow == Flow::Return);                                   // bx lr
    CHECK(dec(0xE12FFF13).flow == Flow::IndirectBranch && dec(0xE12FFF13).writes_pc);  // bx r3
    CHECK(dec(0xE12FFF33).flow == Flow::IndirectCall);                             // blx r3
    CHECK(dec(0xE1A0F00E).flow == Flow::Return);                                   // mov pc, lr
    CHECK(dec(0xE1A0F001).flow == Flow::IndirectBranch);                           // mov pc, r1
    CHECK(dec(0xE8BD8010).flow == Flow::Return);                                   // pop {r4, pc}
    CHECK(dec(0xE49DF004).flow == Flow::Return);                                   // ldr pc, [sp], #4
    CHECK(dec(0xE49DF014).flow == Flow::Return);                                   // ldr pc, [sp], #20
    CHECK(dec(0xE8BD0010).flow == Flow::Next);                                     // pop {r4}
    CHECK(dec(0xE59FF000).flow == Flow::IndirectBranch && dec(0xE59FF000, 0x1000).lit == 0x1008);  // ldr pc, [pc]
    CHECK(dec(0xE08FF102).flow == Flow::IndirectBranch);                           // add pc, pc, r2, lsl #2
    CHECK(dec(0x012FFF1E).flow == Flow::Return && dec(0x012FFF1E).conditional() && !dec(0x012FFF1E).terminates());  // bxeq lr
    CHECK(dec(0xEF000000).flow == Flow::Svc && !dec(0xEF000000).terminates());
    CHECK(dec(0xE1200070).flow == Flow::Trap);                                     // bkpt #0
    CHECK(dec(0xE3A00000).flow == Flow::Next && !dec(0xE3A00000).writes_pc);

    // --- PC-relative literal addresses
    {
        Insn i = dec(0xE59F0014, 0x2000);  // ldr r0, [pc, #20]
        CHECK(i.has_lit && i.lit == 0x2000 + 8 + 20);
        i = dec(0xE51F0004, 0x2000);  // ldr r0, [pc, #-4]
        CHECK(i.has_lit && i.lit == 0x2004);
        i = dec(0xE28F1010, 0x2000);  // add r1, pc, #16 (adr)
        CHECK(i.has_lit && i.lit == 0x2018 && i.op == Op::Add);
        i = dec(0xE24F1008, 0x2000);  // sub r1, pc, #8
        CHECK(i.has_lit && i.lit == 0x2000);
        CHECK(!dec(0xE5910000).has_lit);
    }
    // --- rejected encodings (undefined on ARMv6K or with should-be-zero fields set)
    CHECK(!dec(0xE3000000).valid());   // movw (ARMv6T2)
    CHECK(!dec(0xE7E10052).valid());   // ubfx (ARMv6T2)
    CHECK(!dec(0xE7F000F0).valid());   // permanently undefined
    CHECK(!dec(0xE1A01002 | 0x10000).valid());   // mov with Rn != 0
    CHECK(!dec(0xE1500012 | 0x1000).valid());    // cmp with Rd != 0
    CHECK(!dec(0xE1C110F1).valid());   // strd with odd Rt
    CHECK(!dec(0xEEE70A10).valid());   // vmsr to an unknown system register
    CHECK(!dec(0xF0000000).valid());
    CHECK(!dec(0xE6FF0F7F).valid());   // rbit-like space (ARMv6T2)
    return check_result();
}
