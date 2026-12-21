// SPDX-License-Identifier: GPL-3.0-or-later
// ARM (32-bit) decoder: ARMv6K, VFPv2, CP15 and generic coprocessor transfers.
#include "arm11/insn.hpp"
#include "decode_util.hpp"

namespace arm11 {

const char* op_name(Op op) {
    static const char* names[] = {
#define X(e, s) s,
        ARM11_OPS(X)
#undef X
    };
    return names[unsigned(op)];
}

namespace {
using namespace detail;

bool writes_rd(Op op) { return op != Op::Tst && op != Op::Teq && op != Op::Cmp && op != Op::Cmn; }

Insn data_processing(Insn i, uint32_t w) {
    static const Op ops[16] = {Op::And, Op::Eor, Op::Sub, Op::Rsb, Op::Add, Op::Adc, Op::Sbc, Op::Rsc,
                               Op::Tst, Op::Teq, Op::Cmp, Op::Cmn, Op::Orr, Op::Mov, Op::Bic, Op::Mvn};
    i.op = ops[bits(w, 24, 21)];
    i.s = bit(w, 20);
    i.rn = bits(w, 19, 16);
    i.rd = bits(w, 15, 12);
    if (!writes_rd(i.op) && !i.s) return undefined(i);  // the misc space; handled by the caller
    if (bit(w, 25)) {
        i.op2 = Opnd::Imm;
        i.imm = ror32(bits(w, 7, 0), 2 * bits(w, 11, 8));
    } else {
        i.rm = bits(w, 3, 0);
        i.shift = Shift(bits(w, 6, 5));
        if (bit(w, 4)) {
            if (bit(w, 7)) return undefined(i);
            i.op2 = Opnd::RegReg;
            i.rs = bits(w, 11, 8);
        } else {
            i.op2 = Opnd::Reg;
            i.shamt = bits(w, 11, 7);
            if (i.shamt == 0 && i.shift != Shift::Lsl) {
                if (i.shift == Shift::Ror) i.shift = Shift::Rrx;
                else i.shamt = 32;
            }
        }
    }
    // SBZ fields: Rn of MOV/MVN, Rd of the compares
    if ((i.op == Op::Mov || i.op == Op::Mvn) && i.rn) return undefined(i);
    if (!writes_rd(i.op) && i.rd) return undefined(i);
    if (writes_rd(i.op) && i.rd == kPc) {
        const bool ret = i.op == Op::Mov && i.op2 == Opnd::Reg && i.rm == kLr && i.shift == Shift::Lsl && i.shamt == 0;
        // SUBS PC, LR, #n is the exception return
        const bool eret = i.s && i.op == Op::Sub && i.rn == kLr && i.op2 == Opnd::Imm;
        set_pc_write(i, ret || eret);
    }
    if (i.op2 == Opnd::Imm && i.rn == kPc && (i.op == Op::Add || i.op == Op::Sub)) {  // ADR
        i.has_lit = true;
        i.lit = i.op == Op::Add ? i.addr + 8 + i.imm : i.addr + 8 - i.imm;
    }
    return i;
}

Insn load_store(Insn i, uint32_t w, bool reg_form) {
    const bool P = bit(w, 24), U = bit(w, 23), B = bit(w, 22), W = bit(w, 21), L = bit(w, 20);
    i.op = L ? (B ? Op::Ldrb : Op::Ldr) : (B ? Op::Strb : Op::Str);
    i.rn = bits(w, 19, 16);
    i.rd = bits(w, 15, 12);
    i.pre = P;
    i.up = U;
    i.wb = P ? W : true;
    i.user = !P && W;
    if (reg_form) {
        i.op2 = Opnd::Reg;
        i.rm = bits(w, 3, 0);
        i.shift = Shift(bits(w, 6, 5));
        i.shamt = bits(w, 11, 7);
        if (i.shamt == 0 && i.shift != Shift::Lsl) {
            if (i.shift == Shift::Ror) i.shift = Shift::Rrx;
            else i.shamt = 32;
        }
    } else {
        i.op2 = Opnd::Imm;
        i.imm = bits(w, 11, 0);
    }
    if (!reg_form && i.rn == kPc && P && !i.wb) {
        i.has_lit = true;
        i.lit = i.addr + 8 + (U ? i.imm : 0u) - (U ? 0u : i.imm);
    }
    if (L && i.rd == kPc && !B) {
        // LDR PC,[SP],#n pops the return address (n = 4 is POP {PC}); everything else is an indirect branch (and interworks on ARMv5+)
        const bool pop = i.rn == kSp && !P && U && !reg_form;
        set_pc_write(i, pop);
    }
    return i;
}

Insn load_store_extra(Insn i, uint32_t w) {
    const bool P = bit(w, 24), U = bit(w, 23), I = bit(w, 22), W = bit(w, 21), L = bit(w, 20);
    const uint32_t sh = bits(w, 6, 5);
    if (!P && W) return undefined(i);
    if (L) {
        i.op = sh == 1 ? Op::Ldrh : sh == 2 ? Op::Ldrsb : Op::Ldrsh;
    } else {
        i.op = sh == 1 ? Op::Strh : sh == 2 ? Op::Ldrd : Op::Strd;
    }
    i.rn = bits(w, 19, 16);
    i.rd = bits(w, 15, 12);
    if ((i.op == Op::Ldrd || i.op == Op::Strd) && ((i.rd & 1) || i.rd == 14)) return undefined(i);
    i.pre = P;
    i.up = U;
    i.wb = P ? W : true;
    if (I) {
        i.op2 = Opnd::Imm;
        i.imm = bits(w, 11, 8) << 4 | bits(w, 3, 0);
    } else {
        if (bits(w, 11, 8)) return undefined(i);
        i.op2 = Opnd::Reg;
        i.rm = bits(w, 3, 0);
    }
    if (I && i.rn == kPc && P && !i.wb) {
        i.has_lit = true;
        i.lit = i.addr + 8 + (U ? i.imm : 0u) - (U ? 0u : i.imm);
    }
    return i;
}

Insn load_store_multiple(Insn i, uint32_t w) {
    const bool L = bit(w, 20);
    i.op = L ? Op::Ldm : Op::Stm;
    i.pre = bit(w, 24);
    i.up = bit(w, 23);
    i.user = bit(w, 22);
    i.wb = bit(w, 21);
    i.rn = bits(w, 19, 16);
    i.reglist = uint16_t(w);
    if (!i.reglist) return undefined(i);
    if (L && (i.reglist & 0x8000)) set_pc_write(i, i.rn == kSp);
    return i;
}

Insn multiply_family(Insn i, uint32_t w) {
    // bits 7:4 == 1001
    if ((w & 0x0FC000F0) == 0x00000090) {
        i.op = bit(w, 21) ? Op::Mla : Op::Mul;
        i.s = bit(w, 20);
        i.rd = bits(w, 19, 16);
        i.ra = bits(w, 15, 12);
        i.rs = bits(w, 11, 8);
        i.rm = bits(w, 3, 0);
        if (i.op == Op::Mul) i.ra = 0;
        return i;
    }
    if ((w & 0x0FF000F0) == 0x00400090) {
        i.op = Op::Umaal;
        i.rd = bits(w, 15, 12);
        i.ra = bits(w, 19, 16);
        i.rs = bits(w, 11, 8);
        i.rm = bits(w, 3, 0);
        return i;
    }
    if ((w & 0x0F8000F0) == 0x00800090) {
        static const Op ops[4] = {Op::Umull, Op::Umlal, Op::Smull, Op::Smlal};
        i.op = ops[bits(w, 22, 21)];
        i.s = bit(w, 20);
        i.rd = bits(w, 15, 12);
        i.ra = bits(w, 19, 16);
        i.rs = bits(w, 11, 8);
        i.rm = bits(w, 3, 0);
        return i;
    }
    if ((w & 0x0FB00FF0) == 0x01000090) {
        i.op = bit(w, 22) ? Op::Swpb : Op::Swp;
        i.rn = bits(w, 19, 16);
        i.rd = bits(w, 15, 12);
        i.rm = bits(w, 3, 0);
        return i;
    }
    if ((w & 0x0F800FF0) == 0x01800F90) {  // exclusive
        const uint32_t size = bits(w, 22, 21);
        const bool L = bit(w, 20);
        static const Op ld[4] = {Op::Ldrex, Op::Ldrexd, Op::Ldrexb, Op::Ldrexh};
        static const Op st[4] = {Op::Strex, Op::Strexd, Op::Strexb, Op::Strexh};
        i.op = L ? ld[size] : st[size];
        i.rn = bits(w, 19, 16);
        i.rd = bits(w, 15, 12);
        if (L) {
            if (bits(w, 3, 0) != 15) return undefined(i);
        } else {
            i.rm = bits(w, 3, 0);
        }
        if (size == 1 && (((L ? i.rd : i.rm) & 1) || (L ? i.rd : i.rm) == 14)) return undefined(i);
        return i;
    }
    return undefined(i);
}

Insn misc(Insn i, uint32_t w) {
    // bits 27:23 == 00010, bit 20 == 0
    if (bit(w, 7)) {  // DSP multiplies, bit 4 == 0
        if (bit(w, 4)) return undefined(i);
        i.rd = bits(w, 19, 16);
        i.ra = bits(w, 15, 12);
        i.rs = bits(w, 11, 8);
        i.rm = bits(w, 3, 0);
        i.aux = bit(w, 5);   // x
        i.aux2 = bit(w, 6);  // y
        switch (bits(w, 22, 21)) {
            case 0: i.op = Op::Smla; break;
            case 1:
                i.op = i.aux ? Op::Smulw : Op::Smlaw;  // x selects SMULWy
                i.aux = 0;
                i.aux2 = bit(w, 6);
                if (i.op == Op::Smulw) i.ra = 0;
                break;
            case 2:  // SMLALxy: RdHi = 19:16, RdLo = 15:12
                i.op = Op::Smlalxy;
                i.rd = bits(w, 15, 12);
                i.ra = bits(w, 19, 16);
                break;
            default: i.op = Op::Smul; i.ra = 0; break;
        }
        return i;
    }
    if (!bit(w, 4)) {
        if ((w & 0x0FFFFFF0) == 0x012FFF20) {
            i.op = Op::Bxj;
            i.rm = bits(w, 3, 0);
            i.flow = Flow::IndirectBranch;
            i.writes_pc = true;
            return i;
        }
        if ((w & 0x0FBF0FFF) == 0x010F0000) {
            i.op = Op::Mrs;
            i.rd = bits(w, 15, 12);
            i.aux = bit(w, 22);  // SPSR
            return i;
        }
        if ((w & 0x0FB0FFF0) == 0x0120F000) {
            i.op = Op::Msr;
            i.rm = bits(w, 3, 0);
            i.aux = bit(w, 22);
            i.aux2 = bits(w, 19, 16);  // field mask
            i.op2 = Opnd::Reg;
            return i;
        }
        return undefined(i);
    }
    // bit 4 == 1, bit 7 == 0
    i.rm = bits(w, 3, 0);
    if ((w & 0x0FFFFFF0) == 0x012FFF10) {
        i.op = Op::Bx;
        i.flow = i.rm == kLr ? Flow::Return : Flow::IndirectBranch;
        i.writes_pc = true;
        return i;
    }
    if ((w & 0x0FFFFFF0) == 0x012FFF30) {
        i.op = Op::BlxReg;
        i.flow = Flow::IndirectCall;
        i.writes_pc = true;
        return i;
    }
    if ((w & 0x0FFF0FF0) == 0x016F0F10) {
        i.op = Op::Clz;
        i.rd = bits(w, 15, 12);
        return i;
    }
    if ((w & 0x0F900FF0) == 0x01000050) {
        static const Op ops[4] = {Op::Qadd, Op::Qsub, Op::Qdadd, Op::Qdsub};
        i.op = ops[bits(w, 22, 21)];
        i.rd = bits(w, 15, 12);
        i.rn = bits(w, 19, 16);
        return i;
    }
    if ((w & 0x0FF000F0) == 0x01200070) {
        if (i.cond != kCondAl) return undefined(i);
        i.op = Op::Bkpt;
        i.imm = bits(w, 19, 8) << 4 | bits(w, 3, 0);
        i.flow = Flow::Trap;
        i.cond = kCondAl;
        return i;
    }
    return undefined(i);
}

Insn msr_imm_or_hint(Insn i, uint32_t w) {
    if ((w & 0x0FFFFF00) == 0x0320F000) {
        static const Op hints[5] = {Op::Nop, Op::Yield, Op::Wfe, Op::Wfi, Op::Sev};
        uint32_t h = bits(w, 7, 0);
        if (h > 4) return undefined(i);
        i.op = hints[h];
        return i;
    }
    if ((w & 0x0FB0F000) == 0x0320F000 && bits(w, 19, 16) != 0) {
        i.op = Op::Msr;
        i.aux = bit(w, 22);
        i.aux2 = bits(w, 19, 16);
        i.op2 = Opnd::Imm;
        i.imm = ror32(bits(w, 7, 0), 2 * bits(w, 11, 8));
        return i;
    }
    return undefined(i);
}

Insn media(Insn i, uint32_t w) {
    const uint32_t hi = bits(w, 27, 20), lo = bits(w, 7, 4);
    i.rd = bits(w, 15, 12);
    i.rn = bits(w, 19, 16);
    i.rm = bits(w, 3, 0);
    if (hi >= 0x61 && hi <= 0x67 && hi != 0x64 && (lo & 1)) {
        static const int8_t pre[8] = {-1, 0, 1, 2, -1, 3, 4, 5};
        static const int8_t opm[8] = {0, 1, 2, 3, 4, -1, -1, 5};
        const int p = pre[hi & 7], o = opm[(lo >> 1) & 7];
        if (p < 0 || o < 0 || bits(w, 11, 8) != 15) return undefined(i);
        i.op = Op::ParAddSub;
        i.aux = uint8_t(p);
        i.aux2 = uint8_t(o);
        return i;
    }
    auto rotated = [&](Op plain, Op acc) {
        if (bits(w, 9, 8)) return undefined(i);
        i.op = i.rn == 15 ? plain : acc;
        if (i.rn == 15) i.rn = 0;
        i.shamt = uint8_t(bits(w, 11, 10) * 8);
        return i;
    };
    switch (hi) {
        case 0x68:
            if ((lo & 3) == 1) {
                i.op = bit(w, 6) ? Op::Pkhtb : Op::Pkhbt;
                i.op2 = Opnd::Reg;
                i.shift = bit(w, 6) ? Shift::Asr : Shift::Lsl;
                i.shamt = bits(w, 11, 7);
                if (i.op == Op::Pkhtb && !i.shamt) i.shamt = 32;
                return i;
            }
            if (lo == 0xB && bits(w, 11, 8) == 15) { i.op = Op::Sel; return i; }
            if (lo == 7) return rotated(Op::Sxtb16, Op::Sxtab16);
            break;
        case 0x6A: case 0x6B: case 0x6E: case 0x6F: {
            const bool sign = hi < 0x6C;
            if ((lo & 3) == 1) {
                i.op = sign ? Op::Ssat : Op::Usat;
                i.imm = bits(w, 20, 16) + (sign ? 1 : 0);
                i.rn = 0;
                i.op2 = Opnd::Reg;
                i.shift = bit(w, 6) ? Shift::Asr : Shift::Lsl;
                i.shamt = bits(w, 11, 7);
                if (bit(w, 6) && !i.shamt) i.shamt = 32;
                return i;
            }
            if (lo == 3 && bits(w, 11, 8) == 15 && !bit(w, 20)) {
                i.op = sign ? Op::Ssat16 : Op::Usat16;
                i.imm = bits(w, 19, 16) + (sign ? 1 : 0);
                i.rn = 0;
                return i;
            }
            if (hi == 0x6A && lo == 7) return rotated(Op::Sxtb, Op::Sxtab);
            if (hi == 0x6E && lo == 7) return rotated(Op::Uxtb, Op::Uxtab);
            if (hi == 0x6B) {
                if (lo == 3 && bits(w, 11, 8) == 15 && i.rn == 15) { i.op = Op::Rev; i.rn = 0; return i; }
                if (lo == 0xB && bits(w, 11, 8) == 15 && i.rn == 15) { i.op = Op::Rev16; i.rn = 0; return i; }
                if (lo == 7) return rotated(Op::Sxth, Op::Sxtah);
            }
            if (hi == 0x6F) {
                if (lo == 0xB && bits(w, 11, 8) == 15 && i.rn == 15) { i.op = Op::Revsh; i.rn = 0; return i; }
                if (lo == 7) return rotated(Op::Uxth, Op::Uxtah);
            }
            break;
        }
        case 0x6C:
            if (lo == 7) return rotated(Op::Uxtb16, Op::Uxtab16);
            break;
        case 0x70:
            if ((lo & 9) == 1) {
                const bool sub = bit(w, 6);
                i.rd = bits(w, 19, 16);
                i.ra = bits(w, 15, 12);
                i.rs = bits(w, 11, 8);
                i.rn = 0;
                i.aux = bit(w, 5);
                const bool no_acc = i.ra == 15;
                i.op = sub ? (no_acc ? Op::Smusd : Op::Smlsd) : (no_acc ? Op::Smuad : Op::Smlad);
                if (no_acc) i.ra = 0;
                return i;
            }
            break;
        case 0x74:
            if ((lo & 9) == 1) {
                i.op = bit(w, 6) ? Op::Smlsld : Op::Smlald;
                i.rd = bits(w, 15, 12);
                i.ra = bits(w, 19, 16);
                i.rs = bits(w, 11, 8);
                i.rn = 0;
                i.aux = bit(w, 5);
                return i;
            }
            break;
        case 0x75:
            if ((lo & 0xD) == 1 || (lo & 0xD) == 0xD) {
                i.rd = bits(w, 19, 16);
                i.ra = bits(w, 15, 12);
                i.rs = bits(w, 11, 8);
                i.rn = 0;
                i.aux = bit(w, 5);  // round
                if ((lo & 0xD) == 0xD) i.op = Op::Smmls;
                else if (i.ra == 15) { i.op = Op::Smmul; i.ra = 0; }
                else i.op = Op::Smmla;
                return i;
            }
            break;
        case 0x78:
            if (lo == 1) {
                i.rd = bits(w, 19, 16);
                i.ra = bits(w, 15, 12);
                i.rs = bits(w, 11, 8);
                i.rn = 0;
                i.op = i.ra == 15 ? Op::Usad8 : Op::Usada8;
                if (i.ra == 15) i.ra = 0;
                return i;
            }
            break;
        default: break;
    }
    return undefined(i);
}

// ---- coprocessor space (VFPv2 for cp10/cp11) ----

uint8_t sreg(uint32_t v4, uint32_t b) { return uint8_t(v4 << 1 | b); }
uint8_t dreg(uint32_t v4, uint32_t b) { return uint8_t(b << 4 | v4); }

Insn vfp_data(Insn i, uint32_t w) {
    const bool dbl = bit(w, 8);
    i.dbl = dbl;
    const uint32_t vd = bits(w, 15, 12), vn = bits(w, 19, 16), vm = bits(w, 3, 0);
    const uint32_t D = bit(w, 22), N = bit(w, 7), M = bit(w, 5);
    const uint32_t p = bit(w, 23), q = bit(w, 21), r = bit(w, 20), s = bit(w, 6);
    // Double registers use the D/N/M bit as bit 4 (d16-d31 exist in the runtime library code of some executables).
    auto fd = [&](bool d) { return d ? dreg(vd, D) : sreg(vd, D); };
    auto fm = [&](bool d) { return d ? dreg(vm, M) : sreg(vm, M); };
    const uint32_t sel = p << 2 | q << 1 | r;
    if (!(p && q && r)) {
        switch (sel) {
            case 0: i.op = s ? Op::Vmls : Op::Vmla; break;
            case 1: i.op = s ? Op::Vnmla : Op::Vnmls; break;
            case 2: i.op = s ? Op::Vnmul : Op::Vmul; break;
            case 3: i.op = s ? Op::Vsub : Op::Vadd; break;
            case 4:
                if (s) return undefined(i);
                i.op = Op::Vdiv;
                break;
            default: return undefined(i);
        }
        i.rd = fd(dbl), i.rn = dbl ? dreg(vn, N) : sreg(vn, N), i.rm = fm(dbl);
        return i;
    }
    if (!s) return undefined(i);  // VFPv3 constants
    const uint32_t key = vn << 1 | N;
    switch (key) {
        case 0x00: i.op = Op::Vmov; break;
        case 0x01: i.op = Op::Vabs; break;
        case 0x02: i.op = Op::Vneg; break;
        case 0x03: i.op = Op::Vsqrt; break;
        case 0x08: i.op = Op::Vcmp; break;
        case 0x09: i.op = Op::Vcmpe; break;
        case 0x0A: i.op = Op::Vcmp; break;
        case 0x0B: i.op = Op::Vcmpe; break;
        case 0x0F: i.op = Op::VcvtFF; break;
        case 0x10: case 0x11: i.op = Op::VcvtFI; i.aux = key & 1; break;
        case 0x18: case 0x19: i.op = Op::VcvtIF; i.aux = 0; i.aux2 = key & 1; break;
        case 0x1A: case 0x1B: i.op = Op::VcvtIF; i.aux = 1; i.aux2 = key & 1; break;
        default: return undefined(i);
    }
    switch (i.op) {
        case Op::Vcmp: case Op::Vcmpe:
            i.rd = fd(dbl);
            if (key >= 0x0A) {  // compare with zero: Fm must be 0
                if (vm || M) return undefined(i);
                i.op2 = Opnd::None;
                return i;
            }
            i.op2 = Opnd::Reg;
            i.rm = fm(dbl);
            return i;
        case Op::VcvtFF:
            // sz=1: single destination from a double source (vcvt.f32.f64); sz=0: double destination from a single source
            i.aux = dbl ? 0 : 1;  // aux = destination is double
            i.rd = fd(!dbl);
            i.rm = fm(dbl);
            return i;
        case Op::VcvtFI:  // destination Fd (sz), source single
            i.rd = fd(dbl);
            i.rm = sreg(vm, M);
            return i;
        case Op::VcvtIF:  // destination single, source Fm (sz)
            i.rd = sreg(vd, D);
            i.rm = fm(dbl);
            return i;
        default:  // abs/neg/sqrt/mov
            i.rd = fd(dbl);
            i.rm = fm(dbl);
            return i;
    }
}

Insn vfp_transfer(Insn i, uint32_t w) {
    // bits 27:24 == 1110, bit 4 == 1, cp 10/11
    const bool dbl = bit(w, 8);
    const bool L = bit(w, 20);
    const uint32_t opc = bits(w, 23, 21);
    i.rd = bits(w, 15, 12);
    if (bits(w, 3, 0) || bits(w, 6, 5)) return undefined(i);
    if (!dbl && opc == 0) {
        i.op = Op::VmovCS;
        i.rn = sreg(bits(w, 19, 16), bit(w, 7));
        i.aux = L;
        return i;
    }
    if (!dbl && opc == 7) {
        if (bit(w, 7)) return undefined(i);
        i.op = L ? Op::Vmrs : Op::Vmsr;
        i.rn = bits(w, 19, 16);  // FPSID 0, FPSCR 1, FPEXC 8, FPINST 9, FPINST2 10
        if (i.rn != 0 && i.rn != 1 && i.rn != 8 && i.rn != 9 && i.rn != 10) return undefined(i);
        return i;
    }
    if (dbl && (opc >> 1) == 0) {
        i.op = Op::VmovCD;
        i.dbl = true;
        i.rn = dreg(bits(w, 19, 16), bit(w, 7));
        i.aux = opc & 1;
        i.aux2 = L;
        return i;
    }
    return undefined(i);
}

Insn coprocessor(Insn i, uint32_t w) {
    const uint32_t cp = bits(w, 11, 8);
    const bool vfp = cp == 10 || cp == 11;
    i.cp = uint8_t(cp);
    const uint32_t top = bits(w, 27, 24);
    if (top == 0xF) {
        i.op = Op::Svc;
        i.imm = bits(w, 23, 0);
        i.flow = Flow::Svc;
        return i;
    }
    if (top == 0xE) {
        if (vfp) return bit(w, 4) ? vfp_transfer(i, w) : vfp_data(i, w);
        i.rn = bits(w, 19, 16);
        i.rd = bits(w, 15, 12);
        i.rm = bits(w, 3, 0);
        i.opc2 = bits(w, 7, 5);
        if (bit(w, 4)) {
            i.op = bit(w, 20) ? Op::Mrc : Op::Mcr;
            i.opc1 = bits(w, 23, 21);
        } else {
            i.op = Op::Cdp;
            i.opc1 = bits(w, 23, 20);
        }
        return i;
    }
    if (top == 0xC && bits(w, 23, 21) == 2) {  // MCRR / MRRC
        const bool L = bit(w, 20);
        if (vfp) {
            if (bits(w, 7, 6) || !bit(w, 4)) return undefined(i);
            const bool dbl = cp == 11;
            i.dbl = dbl;
            i.op = dbl ? Op::VmovCC2D : Op::VmovCC2S;
            i.aux2 = L;
            i.rd = bits(w, 15, 12);
            i.ra = bits(w, 19, 16);
            if (dbl) i.rm = dreg(bits(w, 3, 0), bit(w, 5));
            else {
                i.rm = sreg(bits(w, 3, 0), bit(w, 5));
                if (i.rm == 31) return undefined(i);
            }
            return i;
        }
        i.op = L ? Op::Mrrc : Op::Mcrr;
        i.opc1 = bits(w, 7, 4);
        i.rd = bits(w, 15, 12);
        i.rn = bits(w, 19, 16);
        i.rm = bits(w, 3, 0);
        return i;
    }
    if (top == 0xC || top == 0xD) {  // LDC/STC, VLDR/VSTR/VLDM/VSTM
        const bool P = bit(w, 24), U = bit(w, 23), Dd = bit(w, 22), W = bit(w, 21), L = bit(w, 20);
        i.rn = bits(w, 19, 16);
        i.pre = P;
        i.up = U;
        i.wb = W;
        if (!vfp) {
            i.op = L ? Op::Ldc : Op::Stc;
            i.rd = bits(w, 15, 12);  // CRd
            i.aux = Dd;
            i.op2 = Opnd::Imm;
            i.imm = bits(w, 7, 0) * 4;
            if (!P && !W && !U) return undefined(i);
            if (!P) i.wb = true;
            return i;
        }
        const bool dbl = cp == 11;
        i.dbl = dbl;
        const uint32_t vd = bits(w, 15, 12);
        i.rd = dbl ? dreg(vd, Dd) : sreg(vd, Dd);
        i.imm = bits(w, 7, 0);
        if (P && !W) {
            i.op = L ? Op::Vldr : Op::Vstr;
            i.imm *= 4;
            i.op2 = Opnd::Imm;
            if (i.rn == kPc && L) {
                i.has_lit = true;
                i.lit = (i.addr & ~3u) + 8 + (U ? i.imm : 0u) - (U ? 0u : i.imm);
            }
            return i;
        }
        const bool ia = !P && U, db = P && !U && W;
        if (!ia && !db) return undefined(i);
        i.op = L ? Op::Vldm : Op::Vstm;
        i.aux = dbl && (i.imm & 1);  // FLDMX/FSTMX: the 'unknown' format with an extra word
        const uint32_t count = dbl ? i.imm / 2 : i.imm;
        if (count == 0 || (dbl && count > 16) || (i.rd + count > 32u)) return undefined(i);
        return i;
    }
    return undefined(i);
}

Insn unconditional(Insn i, uint32_t w) {
    i.cond = kCondNv;
    if ((w & 0xFE000000) == 0xFA000000) {  // BLX immediate
        i.op = Op::Blx;
        const int32_t off = sext(bits(w, 23, 0), 24) * 4 + int32_t(bit(w, 24) ? 2 : 0);
        i.imm = uint32_t(off);
        set_branch(i, Flow::Call, i.addr + 8 + uint32_t(off), true);
        return i;
    }
    if ((w & 0xFFF10020) == 0xF1000000) {  // CPS
        const uint32_t imod = bits(w, 19, 18);
        const bool mmod = bit(w, 17);
        if (bits(w, 15, 9) || bit(w, 16) || (imod == 1) || (!imod && !mmod) || (!mmod && bits(w, 4, 0))) return undefined(i);
        i.op = Op::Cps;
        i.aux = uint8_t(imod);              // 2 enable, 3 disable, 0 mode only
        i.aux2 = uint8_t(bits(w, 8, 6));    // A I F
        i.imm = mmod ? bits(w, 4, 0) + 0x100 : 0;
        return i;
    }
    if ((w & 0xFFFFFDFF) == 0xF1010000) {
        i.op = Op::Setend;
        i.aux = bit(w, 9);
        return i;
    }
    if ((w & 0xFE5FFFE0) == 0xF84D0500) {
        i.op = Op::Srs;
        i.pre = bit(w, 24), i.up = bit(w, 23), i.wb = bit(w, 21);
        i.imm = bits(w, 4, 0);
        return i;
    }
    if ((w & 0xFE50FFFF) == 0xF8100A00) {
        i.op = Op::Rfe;
        i.pre = bit(w, 24), i.up = bit(w, 23), i.wb = bit(w, 21);
        i.rn = bits(w, 19, 16);
        set_pc_write(i, true);
        return i;
    }
    if ((w & 0xFF70F000) == 0xF550F000) {  // PLD immediate
        i.op = Op::Pld;
        i.pre = true;
        i.rn = bits(w, 19, 16);
        i.up = bit(w, 23);
        i.op2 = Opnd::Imm;
        i.imm = bits(w, 11, 0);
        return i;
    }
    if ((w & 0xFF70F010) == 0xF750F000) {  // PLD register
        i.op = Op::Pld;
        i.pre = true;
        i.rn = bits(w, 19, 16);
        i.up = bit(w, 23);
        i.op2 = Opnd::Reg;
        i.rm = bits(w, 3, 0);
        i.shift = Shift(bits(w, 6, 5));
        i.shamt = bits(w, 11, 7);
        if (!i.shamt && i.shift != Shift::Lsl) { if (i.shift == Shift::Ror) i.shift = Shift::Rrx; else i.shamt = 32; }
        return i;
    }
    if (w == 0xF57FF01F) {
        i.op = Op::Clrex;
        return i;
    }
    return undefined(i);
}

}  // namespace

Insn decode_arm(uint32_t w, uint32_t addr) {
    Insn i = start(w, addr, 4, false);
    i.cond = uint8_t(w >> 28);
    if (i.cond == kCondNv) return unconditional(i, w);
    switch (bits(w, 27, 25)) {
        case 0:
            if ((w & 0x90) == 0x90) {
                if (bits(w, 6, 5) == 0) return multiply_family(i, w);
                return load_store_extra(i, w);
            }
            if ((w & 0x01900000) == 0x01000000) return misc(i, w);
            return data_processing(i, w);
        case 1:
            if ((w & 0x01900000) == 0x01000000) return msr_imm_or_hint(i, w);
            return data_processing(i, w);
        case 2: return load_store(i, w, false);
        case 3:
            if (bit(w, 4)) return media(i, w);
            return load_store(i, w, true);
        case 4: return load_store_multiple(i, w);
        case 5: {
            const bool link = bit(w, 24);
            i.op = link ? Op::Bl : Op::B;
            i.imm = uint32_t(sext(bits(w, 23, 0), 24) * 4);
            set_branch(i, link ? Flow::Call : Flow::Branch, addr + 8 + i.imm, false);
            return i;
        }
        default: return coprocessor(i, w);
    }
}

}  // namespace arm11
