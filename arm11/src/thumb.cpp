// SPDX-License-Identifier: GPL-3.0-or-later
// Thumb decoder for ARMv6K: the 16-bit Thumb-1 set (plus the ARMv6 additions CPS, SETEND, SXT/UXT, REV, BKPT, BLX Rm, hints)
// and the BL/BLX pair as one 4-byte instruction. There is no IT block and no other 32-bit encoding in ARMv6K.
#include "arm11/insn.hpp"
#include "decode_util.hpp"

namespace arm11 {
namespace {
using namespace detail;

Insn alu_imm(Insn i, Op op, uint32_t rd, uint32_t rn, uint32_t imm, bool s) {
    i.op = op, i.rd = uint8_t(rd), i.rn = uint8_t(rn), i.op2 = Opnd::Imm, i.imm = imm, i.s = s;
    return i;
}

Insn alu_reg(Insn i, Op op, uint32_t rd, uint32_t rn, uint32_t rm, bool s) {
    i.op = op, i.rd = uint8_t(rd), i.rn = uint8_t(rn), i.rm = uint8_t(rm), i.op2 = Opnd::Reg, i.s = s;
    return i;
}

Insn mem_imm(Insn i, Op op, uint32_t rt, uint32_t rn, uint32_t off) {
    i.op = op, i.rd = uint8_t(rt), i.rn = uint8_t(rn), i.op2 = Opnd::Imm, i.imm = off, i.pre = true, i.up = true;
    return i;
}

Insn misc16(Insn i, uint16_t h) {
    if ((h & 0xFF00) == 0xB000) {
        return alu_imm(i, bit(h, 7) ? Op::Sub : Op::Add, kSp, kSp, bits(h, 6, 0) * 4, false);
    }
    if ((h & 0xFF00) == 0xB200) {
        static const Op ops[4] = {Op::Sxth, Op::Sxtb, Op::Uxth, Op::Uxtb};
        i.op = ops[bits(h, 7, 6)];
        i.rd = bits(h, 2, 0);
        i.rm = bits(h, 5, 3);
        return i;
    }
    if ((h & 0xFFE8) == 0xB660) {  // CPSIE / CPSID
        i.op = Op::Cps;
        i.aux = bit(h, 4) ? 3 : 2;
        i.aux2 = bits(h, 2, 0);
        return i;
    }
    if ((h & 0xFFF7) == 0xB650) {
        i.op = Op::Setend;
        i.aux = bit(h, 3);
        return i;
    }
    if ((h & 0xF600) == 0xB400) {  // PUSH / POP
        const bool pop = bit(h, 11);
        i.op = pop ? Op::Ldm : Op::Stm;
        i.rn = kSp;
        i.wb = true;
        i.pre = !pop;
        i.up = pop;
        i.reglist = uint16_t(bits(h, 7, 0) | (bit(h, 8) ? (pop ? 0x8000 : 0x4000) : 0));
        if (!i.reglist) return undefined(i);
        if (pop && (i.reglist & 0x8000)) set_pc_write(i, true);
        return i;
    }
    if ((h & 0xFF00) == 0xBA00) {
        const uint32_t k = bits(h, 7, 6);
        if (k == 2) return undefined(i);
        i.op = k == 0 ? Op::Rev : k == 1 ? Op::Rev16 : Op::Revsh;
        i.rd = bits(h, 2, 0);
        i.rm = bits(h, 5, 3);
        return i;
    }
    if ((h & 0xFF00) == 0xBE00) {
        i.op = Op::Bkpt;
        i.imm = bits(h, 7, 0);
        i.flow = Flow::Trap;
        return i;
    }
    if ((h & 0xFF0F) == 0xBF00) {
        static const Op hints[5] = {Op::Nop, Op::Yield, Op::Wfe, Op::Wfi, Op::Sev};
        const uint32_t k = bits(h, 7, 4);
        if (k > 4) return undefined(i);
        i.op = hints[k];
        return i;
    }
    return undefined(i);
}

}  // namespace

Insn decode_thumb(uint16_t h, uint16_t h2, uint32_t addr) {
    Insn i = start(h, addr, 2, true);
    switch (h >> 13) {
        case 0: {  // shifts, add/sub
            if (bits(h, 12, 11) != 3) {
                i.op = Op::Mov;
                i.rd = bits(h, 2, 0);
                i.rm = bits(h, 5, 3);
                i.op2 = Opnd::Reg;
                i.s = true;
                i.shift = Shift(bits(h, 12, 11));
                i.shamt = bits(h, 10, 6);
                if (!i.shamt && i.shift != Shift::Lsl) i.shamt = 32;
                return i;
            }
            const Op op = bit(h, 9) ? Op::Sub : Op::Add;
            if (bit(h, 10)) return alu_imm(i, op, bits(h, 2, 0), bits(h, 5, 3), bits(h, 8, 6), true);
            return alu_reg(i, op, bits(h, 2, 0), bits(h, 5, 3), bits(h, 8, 6), true);
        }
        case 1: {
            static const Op ops[4] = {Op::Mov, Op::Cmp, Op::Add, Op::Sub};
            const Op op = ops[bits(h, 12, 11)];
            const uint32_t rd = bits(h, 10, 8);
            Insn r = alu_imm(i, op, rd, rd, bits(h, 7, 0), true);
            if (op == Op::Mov) r.rn = 0;
            if (op == Op::Cmp) r.rd = 0;
            return r;
        }
        case 2: {
            if (bits(h, 12, 10) == 0) {  // 010000 ALU
                static const Op ops[16] = {Op::And, Op::Eor, Op::Mov, Op::Mov, Op::Mov, Op::Adc, Op::Sbc, Op::Mov,
                                           Op::Tst, Op::Rsb, Op::Cmp, Op::Cmn, Op::Orr, Op::Mul, Op::Bic, Op::Mvn};
                const uint32_t k = bits(h, 9, 6), rd = bits(h, 2, 0), rs = bits(h, 5, 3);
                i.op = ops[k];
                i.s = true;
                switch (k) {
                    case 2: case 3: case 4: case 7:  // LSL LSR ASR ROR by register
                        i.rd = uint8_t(rd), i.rm = uint8_t(rd), i.rs = uint8_t(rs), i.op2 = Opnd::RegReg;
                        i.shift = k == 2 ? Shift::Lsl : k == 3 ? Shift::Lsr : k == 4 ? Shift::Asr : Shift::Ror;
                        return i;
                    case 9: return alu_imm(i, Op::Rsb, rd, rs, 0, true);  // NEG
                    case 13: i.rd = uint8_t(rd), i.rm = uint8_t(rs), i.rs = uint8_t(rd); return i;  // MUL Rd = Rm * Rd
                    case 8: case 10: case 11: return alu_reg(i, i.op, 0, rd, rs, true);
                    case 15: return alu_reg(i, i.op, rd, 0, rs, true);
                    default: return alu_reg(i, i.op, rd, rd, rs, true);
                }
            }
            if (bits(h, 12, 10) == 1) {  // 010001 hi registers, BX
                const uint32_t rd = bits(h, 2, 0) | (bit(h, 7) << 3), rm = bits(h, 6, 3);
                switch (bits(h, 9, 8)) {
                    case 0: {
                        Insn r = alu_reg(i, Op::Add, rd, rd, rm, false);
                        if (rd == kPc) set_pc_write(r, false);
                        return r;
                    }
                    case 1: return alu_reg(i, Op::Cmp, 0, rd, rm, true);
                    case 2: {
                        Insn r = alu_reg(i, Op::Mov, rd, 0, rm, false);
                        if (rd == kPc) set_pc_write(r, rm == kLr);
                        return r;
                    }
                    default:
                        if (bits(h, 2, 0)) return undefined(i);
                        i.rm = uint8_t(rm);
                        if (bit(h, 7)) {
                            i.op = Op::BlxReg;
                            if (rm == kPc) return undefined(i);
                            i.flow = Flow::IndirectCall;
                            i.writes_pc = true;
                            return i;
                        }
                        i.op = Op::Bx;
                        if (rm == kPc) {  // BX PC: continue in ARM state at the next word-aligned address
                            set_branch(i, Flow::Branch, (addr + 4) & ~3u, false);
                            return i;
                        }
                        i.flow = rm == kLr ? Flow::Return : Flow::IndirectBranch;
                        i.writes_pc = true;
                        return i;
                }
            }
            if (!bit(h, 12)) {  // 01001 LDR literal
                Insn r = mem_imm(i, Op::Ldr, bits(h, 10, 8), kPc, bits(h, 7, 0) * 4);
                r.has_lit = true;
                r.lit = ((addr + 4) & ~3u) + r.imm;
                return r;
            }
            // 0101 register offset
            static const Op ops[8] = {Op::Str, Op::Strh, Op::Strb, Op::Ldrsb, Op::Ldr, Op::Ldrh, Op::Ldrb, Op::Ldrsh};
            i.op = ops[bits(h, 11, 9)];
            i.rd = bits(h, 2, 0), i.rn = bits(h, 5, 3), i.rm = bits(h, 8, 6);
            i.op2 = Opnd::Reg, i.pre = true, i.up = true;
            return i;
        }
        case 3: {  // 011 immediate offset word/byte
            const bool B = bit(h, 12), L = bit(h, 11);
            const Op op = L ? (B ? Op::Ldrb : Op::Ldr) : (B ? Op::Strb : Op::Str);
            return mem_imm(i, op, bits(h, 2, 0), bits(h, 5, 3), bits(h, 10, 6) * (B ? 1 : 4));
        }
        case 4: {
            if (!bit(h, 12)) return mem_imm(i, bit(h, 11) ? Op::Ldrh : Op::Strh, bits(h, 2, 0), bits(h, 5, 3), bits(h, 10, 6) * 2);
            return mem_imm(i, bit(h, 11) ? Op::Ldr : Op::Str, bits(h, 10, 8), kSp, bits(h, 7, 0) * 4);  // SP relative
        }
        case 5: {
            if (!bit(h, 12)) {  // 1010 ADD Rd, PC/SP, #imm
                const uint32_t rd = bits(h, 10, 8), imm = bits(h, 7, 0) * 4;
                if (bit(h, 11)) return alu_imm(i, Op::Add, rd, kSp, imm, false);
                Insn r = alu_imm(i, Op::Add, rd, kPc, imm, false);
                r.has_lit = true;
                r.lit = ((addr + 4) & ~3u) + imm;
                return r;
            }
            return misc16(i, h);
        }
        case 6: {
            if (!bit(h, 12)) {  // LDMIA / STMIA
                const bool L = bit(h, 11);
                i.op = L ? Op::Ldm : Op::Stm;
                i.rn = bits(h, 10, 8);
                i.pre = false, i.up = true;
                i.reglist = uint16_t(bits(h, 7, 0));
                i.wb = !(L && (i.reglist >> i.rn & 1));
                if (!i.reglist) return undefined(i);
                return i;
            }
            const uint32_t c = bits(h, 11, 8);
            if (c == 14) return undefined(i);
            if (c == 15) {
                i.op = Op::Svc;
                i.imm = bits(h, 7, 0);
                i.flow = Flow::Svc;
                return i;
            }
            i.op = Op::B;
            i.cond = uint8_t(c);
            i.imm = uint32_t(sext(bits(h, 7, 0), 8) * 2);
            set_branch(i, Flow::Branch, addr + 4 + i.imm, true);
            return i;
        }
        default: {  // 111
            const uint32_t t = bits(h, 12, 11);
            if (t == 0) {
                i.op = Op::B;
                i.imm = uint32_t(sext(bits(h, 10, 0), 11) * 2);
                set_branch(i, Flow::Branch, addr + 4 + i.imm, true);
                return i;
            }
            if (t == 2) {  // 11110 BL prefix
                const uint32_t t2 = h2 >> 11;
                if (t2 != 0x1F && t2 != 0x1D) return undefined(i);
                const bool blx = t2 == 0x1D;
                if (blx && (h2 & 1)) return undefined(i);
                i.size = 4;
                i.raw = h | uint32_t(h2) << 16;
                const int32_t off = sext(bits(h, 10, 0) << 11 | bits(h2, 10, 0), 22) * 2;
                uint32_t target = addr + 4 + uint32_t(off);
                i.imm = uint32_t(off);
                if (blx) {
                    i.op = Op::Blx;
                    set_branch(i, Flow::Call, target & ~3u, false);
                } else {
                    i.op = Op::Bl;
                    set_branch(i, Flow::Call, target, true);
                }
                return i;
            }
            return undefined(i);  // lone BL suffix / BLX suffix
        }
    }
}

}  // namespace arm11
