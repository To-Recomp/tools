// SPDX-License-Identifier: GPL-3.0-or-later
// Decoded ARMv6K instruction (ARM, Thumb-1 and the Thumb BL/BLX pair, VFPv2) with its control-flow classification.
// The structure is what a later code generator consumes; the disassembler only formats it.
#pragma once
#include <cstdint>
#include <string>

namespace arm11 {

// X(Enumerator, "mnemonic")
#define ARM11_OPS(X)                                                                                                                   \
    X(Undefined, "undefined")                                                                                                          \
    /* data processing; Thumb shifts, NEG and register ALU forms decode to these (Mov with a shifted operand, Rsb #0) */              \
    X(And, "and") X(Eor, "eor") X(Sub, "sub") X(Rsb, "rsb") X(Add, "add") X(Adc, "adc") X(Sbc, "sbc") X(Rsc, "rsc")                    \
    X(Tst, "tst") X(Teq, "teq") X(Cmp, "cmp") X(Cmn, "cmn") X(Orr, "orr") X(Mov, "mov") X(Bic, "bic") X(Mvn, "mvn")                    \
    /* multiplies */                                                                                                                   \
    X(Mul, "mul") X(Mla, "mla") X(Umull, "umull") X(Umlal, "umlal") X(Smull, "smull") X(Smlal, "smlal") X(Umaal, "umaal")              \
    X(Smla, "smla") X(Smul, "smul") X(Smlaw, "smlaw") X(Smulw, "smulw") X(Smlalxy, "smlal")                                            \
    X(Smlad, "smlad") X(Smuad, "smuad") X(Smlsd, "smlsd") X(Smusd, "smusd") X(Smlald, "smlald") X(Smlsld, "smlsld")                    \
    X(Smmla, "smmla") X(Smmul, "smmul") X(Smmls, "smmls") X(Usad8, "usad8") X(Usada8, "usada8")                                        \
    /* saturating, packing, extend, byte reverse, select */                                                                            \
    X(Qadd, "qadd") X(Qsub, "qsub") X(Qdadd, "qdadd") X(Qdsub, "qdsub") X(Ssat, "ssat") X(Usat, "usat") X(Ssat16, "ssat16")           \
    X(Usat16, "usat16") X(Pkhbt, "pkhbt") X(Pkhtb, "pkhtb") X(Sel, "sel") X(Clz, "clz")                                                \
    X(Rev, "rev") X(Rev16, "rev16") X(Revsh, "revsh")                                                                                  \
    X(Sxtb, "sxtb") X(Sxth, "sxth") X(Sxtb16, "sxtb16") X(Uxtb, "uxtb") X(Uxth, "uxth") X(Uxtb16, "uxtb16")                            \
    X(Sxtab, "sxtab") X(Sxtah, "sxtah") X(Sxtab16, "sxtab16") X(Uxtab, "uxtab") X(Uxtah, "uxtah") X(Uxtab16, "uxtab16")                \
    X(ParAddSub, "parallel") /* aux = prefix (ParPrefix), aux2 = operation (ParOp) */                                                  \
    /* loads and stores */                                                                                                             \
    X(Ldr, "ldr") X(Ldrb, "ldrb") X(Ldrh, "ldrh") X(Ldrsb, "ldrsb") X(Ldrsh, "ldrsh") X(Ldrd, "ldrd")                                  \
    X(Str, "str") X(Strb, "strb") X(Strh, "strh") X(Strd, "strd") X(Ldm, "ldm") X(Stm, "stm") X(Swp, "swp") X(Swpb, "swpb")            \
    X(Ldrex, "ldrex") X(Ldrexb, "ldrexb") X(Ldrexh, "ldrexh") X(Ldrexd, "ldrexd")                                                      \
    X(Strex, "strex") X(Strexb, "strexb") X(Strexh, "strexh") X(Strexd, "strexd") X(Clrex, "clrex") X(Pld, "pld")                      \
    /* branches */                                                                                                                     \
    X(B, "b") X(Bl, "bl") X(Blx, "blx") /* Blx: immediate form */ X(BlxReg, "blx") X(Bx, "bx") X(Bxj, "bxj")                            \
    X(Svc, "svc") X(Bkpt, "bkpt")                                                                                                      \
    /* status, hints */                                                                                                                \
    X(Mrs, "mrs") X(Msr, "msr") X(Cps, "cps") X(Setend, "setend") X(Srs, "srs") X(Rfe, "rfe")                                          \
    X(Nop, "nop") X(Yield, "yield") X(Wfe, "wfe") X(Wfi, "wfi") X(Sev, "sev")                                                          \
    /* coprocessors (CP15 system control, generic) */                                                                                  \
    X(Cdp, "cdp") X(Mcr, "mcr") X(Mrc, "mrc") X(Mcrr, "mcrr") X(Mrrc, "mrrc") X(Ldc, "ldc") X(Stc, "stc")                              \
    /* VFPv2 (coprocessors 10 and 11) */                                                                                               \
    X(Vmla, "vmla") X(Vmls, "vmls") X(Vnmla, "vnmla") X(Vnmls, "vnmls") X(Vmul, "vmul") X(Vnmul, "vnmul") X(Vadd, "vadd")             \
    X(Vsub, "vsub") X(Vdiv, "vdiv") X(Vmov, "vmov") X(Vabs, "vabs") X(Vneg, "vneg") X(Vsqrt, "vsqrt") X(Vcmp, "vcmp")                  \
    X(Vcmpe, "vcmpe") X(VcvtFF, "vcvt") /* f64<->f32 */ X(VcvtFI, "vcvt") /* int -> float, aux=1 signed */                             \
    X(VcvtIF, "vcvt") /* float -> int, aux=1 signed, aux2=1 round to zero */                                                           \
    X(VmovCS, "vmov") /* core <-> single, aux=1 to core */ X(VmovCD, "vmov") /* core <-> half of a double, aux = half, aux2 = 1 to core */ \
    X(VmovCC2D, "vmov") /* two cores <-> double, aux2 = 1 to core */ X(VmovCC2S, "vmov") /* two cores <-> two singles */              \
    X(Vmrs, "vmrs") X(Vmsr, "vmsr") X(Vldr, "vldr") X(Vstr, "vstr") X(Vldm, "vldm") X(Vstm, "vstm")

enum class Op : uint8_t {
#define X(e, s) e,
    ARM11_OPS(X)
#undef X
};

const char* op_name(Op op);

enum class Flow : uint8_t {
    Next,            // falls through (the only flow of an instruction whose condition may fail)
    Branch,          // direct branch, target known
    Call,            // direct call (BL, BLX imm), target known; control comes back to the next instruction
    IndirectBranch,  // BX Rm, MOV PC, LDR PC, ADD PC, LDM with PC (not a return)
    IndirectCall,    // BLX Rm
    Return,          // BX LR, MOV PC,LR, POP {..,PC}, LDM SP!,{..,PC}, LDR PC,[SP],#4
    Svc,             // supervisor call, falls through
    Trap,            // BKPT: no fall-through assumed
};

enum class Shift : uint8_t { Lsl, Lsr, Asr, Ror, Rrx };
enum class Opnd : uint8_t { None, Imm, Reg, RegReg };  // second operand / memory offset kind
enum class ParPrefix : uint8_t { S, Q, SH, U, UQ, UH };
enum class ParOp : uint8_t { Add16, Asx, Sax, Sub16, Add8, Sub8 };

constexpr uint8_t kCondAl = 14;
constexpr uint8_t kCondNv = 15;  // the unconditional instruction space (BLX imm, CPS, SRS, RFE, PLD, SETEND, CLREX)

constexpr uint8_t kSp = 13, kLr = 14, kPc = 15;

struct Insn {
    uint32_t addr = 0;
    uint32_t raw = 0;  // Thumb: first halfword | second << 16 for the 4-byte BL/BLX pair
    uint8_t size = 4;
    bool thumb = false;
    Op op = Op::Undefined;
    uint8_t cond = kCondAl;
    Flow flow = Flow::Next;

    // Control flow. `target` is valid when has_target; target_thumb tells the state at the target (low bit stripped).
    bool has_target = false;
    bool target_thumb = false;
    uint32_t target = 0;
    bool writes_pc = false;  // the instruction can set PC (any Flow other than Next/Svc)

    // Operands. Meaning per instruction family:
    //  data processing: rd, rn, op2 (Imm: imm | Reg: rm, shift, shamt | RegReg: rm, shift, rs)
    //  loads/stores: rd = Rt, rn base, offset = op2 (Imm: imm | Reg: rm, shift, shamt), up/pre/wb; Ldrd/Strd rd = first of pair
    //  Ldm/Stm: rn, reglist, pre/up/wb, user (the ^ suffix)
    //  Mul/Mla: rd, rm, rs, ra (accumulate);  long multiplies: rd = RdLo, ra = RdHi, rm, rs
    //  Ldrex/Strex: rd = status (Strex) or Rt, rm = Rt (Strex), rn base
    uint8_t rd = 0, rn = 0, rm = 0, rs = 0, ra = 0;
    Opnd op2 = Opnd::None;
    Shift shift = Shift::Lsl;
    uint8_t shamt = 0;
    uint32_t imm = 0;     // immediate operand, branch offset for B/BL, SVC/BKPT number, saturation bit
    bool s = false;       // sets flags (Thumb: implicit by encoding; reported as in UAL, outside an IT block)
    bool pre = false, up = true, wb = false;
    bool user = false;    // LDRT/STRT family, LDM/STM ^
    bool dbl = false;     // VFP double precision
    uint16_t reglist = 0;
    uint8_t aux = 0, aux2 = 0;                // see Op comments
    uint8_t cp = 0, opc1 = 0, opc2 = 0;       // coprocessor number and opcodes; rd/rn/rm hold Rt/CRn/CRm for Mcr/Mrc/Cdp
    bool has_lit = false;                     // PC-relative load or address: `lit` is the address read / computed
    uint32_t lit = 0;

    bool conditional() const { return cond != kCondAl && cond != kCondNv; }
    bool valid() const { return op != Op::Undefined; }
    // SVC 0x03 (ExitProcess) and 0x09 (ExitThread) never return (3dbrew "SVC"): code after them is data or another function.
    bool exits() const { return op == Op::Svc && !conditional() && (imm == 3 || imm == 9); }
    // Ends the straight-line path when unconditional.
    bool terminates() const {
        return !conditional() && (flow == Flow::Branch || flow == Flow::IndirectBranch || flow == Flow::Return || flow == Flow::Trap);
    }
};

// Decode one ARM instruction word at `addr`. Never throws; unknown encodings give Op::Undefined.
Insn decode_arm(uint32_t word, uint32_t addr);

// Decode one Thumb instruction at `addr`. `hw2` is the following halfword (used only by the 4-byte BL/BLX pair).
Insn decode_thumb(uint16_t hw1, uint16_t hw2, uint32_t addr);

// UAL-style text, e.g. "addeq r0, r1, r2, lsl #2" / "ldr r0, [pc, #8] ; =0x00100010".
std::string format(const Insn& i);

}  // namespace arm11
