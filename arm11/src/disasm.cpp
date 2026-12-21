// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdio>
#include <string>

#include "arm11/insn.hpp"

namespace arm11 {
namespace {

const char* kCond[16] = {"eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "", ""};

std::string reg(unsigned r) {
    static const char* n[16] = {"r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "sp", "lr", "pc"};
    return n[r & 15];
}

std::string hex(uint32_t v) {
    char b[16];
    std::snprintf(b, sizeof b, "0x%08x", v);
    return b;
}

std::string hexs(uint32_t v) {
    char b[16];
    if (v < 10) std::snprintf(b, sizeof b, "%u", v);
    else std::snprintf(b, sizeof b, "0x%x", v);
    return b;
}

std::string imm(uint32_t v) {
    char b[16];
    if (v < 10) std::snprintf(b, sizeof b, "#%u", v);
    else std::snprintf(b, sizeof b, "#0x%x", v);
    return b;
}

std::string shift_name(Shift s) {
    static const char* n[] = {"lsl", "lsr", "asr", "ror", "rrx"};
    return n[unsigned(s)];
}

std::string op2(const Insn& i) {
    switch (i.op2) {
        case Opnd::Imm: return imm(i.imm);
        case Opnd::Reg:
            if (i.shift == Shift::Rrx) return reg(i.rm) + ", rrx";
            if (i.shift == Shift::Lsl && i.shamt == 0) return reg(i.rm);
            return reg(i.rm) + ", " + shift_name(i.shift) + " #" + std::to_string(i.shamt);
        case Opnd::RegReg: return reg(i.rm) + ", " + shift_name(i.shift) + " " + reg(i.rs);
        default: return "";
    }
}

std::string reglist(uint16_t l) {
    std::string s = "{";
    bool first = true;
    for (int r = 0; r < 16; r++) {
        if (!(l >> r & 1)) continue;
        int e = r;
        while (e < 15 && (l >> (e + 1) & 1)) e++;
        if (!first) s += ", ";
        first = false;
        s += reg(r);
        if (e - r >= 2) {
            s += "-" + reg(e);
            r = e;
        } else if (e - r == 1) {
            s += ", " + reg(e);
            r = e;
        }
    }
    return s + "}";
}

std::string vreg(unsigned n, bool dbl) { return std::string(dbl ? "d" : "s") + std::to_string(n); }

std::string vlist(unsigned first, unsigned count, bool dbl) {
    std::string s = "{";
    for (unsigned k = 0; k < count; k++) {
        if (k) s += ", ";
        s += std::string(dbl ? "d" : "s") + std::to_string(first + k);
    }
    return s + "}";
}

std::string mem(const Insn& i) {
    std::string off;
    if (i.op2 == Opnd::Imm) {
        if (i.imm || !i.up) off = ", #" + std::string(i.up ? "" : "-") + hexs(i.imm);
    } else if (i.op2 == Opnd::Reg) {
        off = std::string(", ") + (i.up ? "" : "-") + reg(i.rm);
        if (i.shift == Shift::Rrx) off += ", rrx";
        else if (i.shamt) off += ", " + shift_name(i.shift) + " #" + std::to_string(i.shamt);
    }
    if (i.pre) return "[" + reg(i.rn) + off + "]" + (i.wb ? "!" : "");
    return "[" + reg(i.rn) + "]" + off;
}

std::string vmem(const Insn& i) {
    std::string off;
    if (i.imm || !i.up) off = std::string(", #") + (i.up ? "" : "-") + std::to_string(i.imm);
    return "[" + reg(i.rn) + off + "]";
}

const char* ps_prefix[] = {"s", "q", "sh", "u", "uq", "uh"};
const char* ps_op[] = {"add16", "asx", "sax", "sub16", "add8", "sub8"};

}  // namespace

std::string format(const Insn& i) {
    if (i.op == Op::Undefined) {
        char b[48];
        if (i.size == 2) std::snprintf(b, sizeof b, ".short 0x%04x ; undefined", i.raw & 0xFFFF);
        else std::snprintf(b, sizeof b, ".word 0x%08x ; undefined", i.raw);
        return b;
    }
    const std::string cc = kCond[i.cond & 15];
    std::string m = op_name(i.op);
    std::string ops, note;
    const std::string S = i.s ? "s" : "";
    const std::string R3 = reg(i.rd) + ", " + reg(i.rm) + ", " + reg(i.rs);
    const std::string suffix = i.dbl ? ".f64" : ".f32";
    auto done = [&](const std::string& mn, const std::string& o) { return (o.empty() ? mn : mn + " " + o) + note; };

    switch (i.op) {
        // ---- data processing
        case Op::Tst: case Op::Teq: case Op::Cmp: case Op::Cmn: return done(m + cc, reg(i.rn) + ", " + op2(i));
        case Op::Mov:
            if (i.op2 == Opnd::Reg && i.shift == Shift::Rrx) return done("rrx" + S + cc, reg(i.rd) + ", " + reg(i.rm));
            if (i.op2 == Opnd::Reg && (i.shift != Shift::Lsl || i.shamt))
                return done(shift_name(i.shift) + S + cc, reg(i.rd) + ", " + reg(i.rm) + ", #" + std::to_string(i.shamt));
            if (i.op2 == Opnd::RegReg) return done(shift_name(i.shift) + S + cc, reg(i.rd) + ", " + reg(i.rm) + ", " + reg(i.rs));
            return done(m + S + cc, reg(i.rd) + ", " + op2(i));
        case Op::Mvn: return done(m + S + cc, reg(i.rd) + ", " + op2(i));
        case Op::And: case Op::Eor: case Op::Sub: case Op::Rsb: case Op::Add: case Op::Adc: case Op::Sbc: case Op::Rsc:
        case Op::Orr: case Op::Bic:
            if (i.has_lit) note = " ; " + hex(i.lit);
            return done(m + S + cc, reg(i.rd) + ", " + reg(i.rn) + ", " + op2(i));
        // ---- multiplies
        case Op::Mul: return done(m + S + cc, R3);
        case Op::Mla: return done(m + S + cc, R3 + ", " + reg(i.ra));
        case Op::Umull: case Op::Umlal: case Op::Smull: case Op::Smlal: case Op::Umaal:
            return done(m + S + cc, reg(i.rd) + ", " + reg(i.ra) + ", " + reg(i.rm) + ", " + reg(i.rs));
        case Op::Smla: case Op::Smul:
            m += i.aux ? "t" : "b";
            m += i.aux2 ? "t" : "b";
            return done(m + cc, i.op == Op::Smla ? R3 + ", " + reg(i.ra) : R3);
        case Op::Smlalxy:
            m += i.aux ? "t" : "b";
            m += i.aux2 ? "t" : "b";
            return done(m + cc, reg(i.rd) + ", " + reg(i.ra) + ", " + reg(i.rm) + ", " + reg(i.rs));
        case Op::Smlaw: case Op::Smulw:
            m += i.aux2 ? "t" : "b";
            return done(m + cc, i.op == Op::Smlaw ? R3 + ", " + reg(i.ra) : R3);
        case Op::Smlad: case Op::Smlsd: case Op::Smuad: case Op::Smusd:
            if (i.aux) m += "x";
            return done(m + cc, (i.op == Op::Smlad || i.op == Op::Smlsd) ? R3 + ", " + reg(i.ra) : R3);
        case Op::Smlald: case Op::Smlsld:
            if (i.aux) m += "x";
            return done(m + cc, reg(i.rd) + ", " + reg(i.ra) + ", " + reg(i.rm) + ", " + reg(i.rs));
        case Op::Smmla: case Op::Smmul: case Op::Smmls:
            if (i.aux) m += "r";
            return done(m + cc, i.op == Op::Smmul ? R3 : R3 + ", " + reg(i.ra));
        case Op::Usad8: return done(m + cc, R3);
        case Op::Usada8: return done(m + cc, R3 + ", " + reg(i.ra));
        // ---- saturate, pack, extend, reverse
        case Op::Qadd: case Op::Qsub: case Op::Qdadd: case Op::Qdsub: return done(m + cc, reg(i.rd) + ", " + reg(i.rm) + ", " + reg(i.rn));
        case Op::Ssat: case Op::Usat:
            ops = reg(i.rd) + ", #" + std::to_string(i.imm) + ", " + reg(i.rm);
            if (i.shamt) ops += ", " + shift_name(i.shift) + " #" + std::to_string(i.shamt);
            return done(m + cc, ops);
        case Op::Ssat16: case Op::Usat16: return done(m + cc, reg(i.rd) + ", #" + std::to_string(i.imm) + ", " + reg(i.rm));
        case Op::Pkhbt: case Op::Pkhtb:
            ops = reg(i.rd) + ", " + reg(i.rn) + ", " + reg(i.rm);
            if (i.shamt) ops += ", " + shift_name(i.shift) + " #" + std::to_string(i.shamt);
            return done(m + cc, ops);
        case Op::Sel: return done(m + cc, reg(i.rd) + ", " + reg(i.rn) + ", " + reg(i.rm));
        case Op::Clz: case Op::Rev: case Op::Rev16: case Op::Revsh: return done(m + cc, reg(i.rd) + ", " + reg(i.rm));
        case Op::Sxtb: case Op::Sxth: case Op::Sxtb16: case Op::Uxtb: case Op::Uxth: case Op::Uxtb16:
        case Op::Sxtab: case Op::Sxtah: case Op::Sxtab16: case Op::Uxtab: case Op::Uxtah: case Op::Uxtab16:
            ops = reg(i.rd) + ", ";
            if (i.op >= Op::Sxtab && i.op <= Op::Uxtab16) ops += reg(i.rn) + ", ";
            ops += reg(i.rm);
            if (i.shamt) ops += ", ror #" + std::to_string(i.shamt);
            return done(m + cc, ops);
        case Op::ParAddSub: return done(std::string(ps_prefix[i.aux % 6]) + ps_op[i.aux2 % 6] + cc, reg(i.rd) + ", " + reg(i.rn) + ", " + reg(i.rm));
        // ---- loads and stores
        case Op::Ldr: case Op::Ldrb: case Op::Ldrh: case Op::Ldrsb: case Op::Ldrsh: case Op::Str: case Op::Strb: case Op::Strh:
            if (i.user) m += "t";
            if (i.has_lit) note = " ; " + hex(i.lit);
            return done(m + cc, reg(i.rd) + ", " + mem(i));
        case Op::Ldrd: case Op::Strd: return done(m + cc, reg(i.rd) + ", " + reg(i.rd + 1) + ", " + mem(i));
        case Op::Ldm: case Op::Stm: {
            const bool ld = i.op == Op::Ldm;
            if (i.rn == kSp && i.wb && !i.user && ((ld && !i.pre && i.up) || (!ld && i.pre && !i.up)))
                return done(std::string(ld ? "pop" : "push") + cc, reglist(i.reglist));
            std::string am = i.up ? (i.pre ? "ib" : "ia") : (i.pre ? "db" : "da");
            return done(m + am + cc, reg(i.rn) + (i.wb ? "!" : "") + ", " + reglist(i.reglist) + (i.user ? "^" : ""));
        }
        case Op::Swp: case Op::Swpb: return done(m + cc, reg(i.rd) + ", " + reg(i.rm) + ", [" + reg(i.rn) + "]");
        case Op::Ldrex: case Op::Ldrexb: case Op::Ldrexh: return done(m + cc, reg(i.rd) + ", [" + reg(i.rn) + "]");
        case Op::Ldrexd: return done(m + cc, reg(i.rd) + ", " + reg(i.rd + 1) + ", [" + reg(i.rn) + "]");
        case Op::Strex: case Op::Strexb: case Op::Strexh: return done(m + cc, reg(i.rd) + ", " + reg(i.rm) + ", [" + reg(i.rn) + "]");
        case Op::Strexd: return done(m + cc, reg(i.rd) + ", " + reg(i.rm) + ", " + reg(i.rm + 1) + ", [" + reg(i.rn) + "]");
        case Op::Clrex: return "clrex";
        case Op::Pld: return "pld " + mem(i);
        // ---- branches
        case Op::B: case Op::Bl: return done(m + cc, hex(i.target));
        case Op::Blx: return done("blx", hex(i.target));
        case Op::BlxReg: case Op::Bx: case Op::Bxj: return done(m + cc, reg(i.rm));
        case Op::Svc: case Op::Bkpt: return done(m + cc, "#" + hexs(i.imm));
        // ---- status and hints
        case Op::Mrs: return done(m + cc, reg(i.rd) + (i.aux ? ", spsr" : ", cpsr"));
        case Op::Msr: {
            std::string f = i.aux ? "spsr_" : "cpsr_";
            if (i.aux2 & 8) f += "f";
            if (i.aux2 & 4) f += "s";
            if (i.aux2 & 2) f += "x";
            if (i.aux2 & 1) f += "c";
            return done(m + cc, f + ", " + (i.op2 == Opnd::Imm ? imm(i.imm) : reg(i.rm)));
        }
        case Op::Cps: {
            std::string f;
            if (i.aux2 & 4) f += "a";
            if (i.aux2 & 2) f += "i";
            if (i.aux2 & 1) f += "f";
            std::string t = i.aux == 2 ? "cpsie" : i.aux == 3 ? "cpsid" : "cps";
            if (!f.empty()) t += " " + f;
            if (i.imm & 0x100) t += std::string(f.empty() ? " " : ", ") + "#" + std::to_string(i.imm & 0x1F);
            return t;
        }
        case Op::Setend: return i.aux ? "setend be" : "setend le";
        case Op::Srs: return done(std::string("srs") + (i.up ? (i.pre ? "ib" : "ia") : (i.pre ? "db" : "da")), "sp" + std::string(i.wb ? "!" : "") + ", #" + std::to_string(i.imm));
        case Op::Rfe: return done(std::string("rfe") + (i.up ? (i.pre ? "ib" : "ia") : (i.pre ? "db" : "da")), reg(i.rn) + (i.wb ? "!" : ""));
        case Op::Nop: case Op::Yield: case Op::Wfe: case Op::Wfi: case Op::Sev: return m + cc;
        // ---- coprocessors
        case Op::Mcr: case Op::Mrc:
            return done(m + cc, "p" + std::to_string(i.cp) + ", " + std::to_string(i.opc1) + ", " + (i.rd == 15 && i.op == Op::Mrc ? std::string("apsr_nzcv") : reg(i.rd)) + ", c" +
                                    std::to_string(i.rn) + ", c" + std::to_string(i.rm) + ", " + std::to_string(i.opc2));
        case Op::Cdp:
            return done(m + cc, "p" + std::to_string(i.cp) + ", " + std::to_string(i.opc1) + ", c" + std::to_string(i.rd) + ", c" + std::to_string(i.rn) + ", c" +
                                    std::to_string(i.rm) + ", " + std::to_string(i.opc2));
        case Op::Mcrr: case Op::Mrrc:
            return done(m + cc, "p" + std::to_string(i.cp) + ", " + std::to_string(i.opc1) + ", " + reg(i.rd) + ", " + reg(i.rn) + ", c" + std::to_string(i.rm));
        case Op::Ldc: case Op::Stc:
            return done(m + (i.aux ? "l" : "") + cc, "p" + std::to_string(i.cp) + ", c" + std::to_string(i.rd) + ", [" + reg(i.rn) + (i.imm || !i.up ? ", #" + std::string(i.up ? "" : "-") + hexs(i.imm) : "") + "]" + (i.wb ? "!" : ""));
        // ---- VFP
        case Op::Vmla: case Op::Vmls: case Op::Vnmla: case Op::Vnmls: case Op::Vmul: case Op::Vnmul: case Op::Vadd: case Op::Vsub: case Op::Vdiv:
            return done(m + cc + suffix, vreg(i.rd, i.dbl) + ", " + vreg(i.rn, i.dbl) + ", " + vreg(i.rm, i.dbl));
        case Op::Vmov: case Op::Vabs: case Op::Vneg: case Op::Vsqrt: return done(m + cc + suffix, vreg(i.rd, i.dbl) + ", " + vreg(i.rm, i.dbl));
        case Op::Vcmp: case Op::Vcmpe:
            return done(m + cc + suffix, vreg(i.rd, i.dbl) + ", " + (i.op2 == Opnd::None ? std::string("#0.0") : vreg(i.rm, i.dbl)));
        case Op::VcvtFF:
            return done("vcvt" + cc + (i.aux ? ".f64.f32" : ".f32.f64"), vreg(i.rd, i.aux) + ", " + vreg(i.rm, !i.aux));
        case Op::VcvtFI:
            return done("vcvt" + cc + suffix + (i.aux ? ".s32" : ".u32"), vreg(i.rd, i.dbl) + ", " + vreg(i.rm, false));
        case Op::VcvtIF:
            return done(std::string(i.aux2 ? "vcvt" : "vcvtr") + cc + (i.aux ? ".s32" : ".u32") + suffix, vreg(i.rd, false) + ", " + vreg(i.rm, i.dbl));
        case Op::VmovCS: return done("vmov" + cc, i.aux ? reg(i.rd) + ", " + vreg(i.rn, false) : vreg(i.rn, false) + ", " + reg(i.rd));
        case Op::VmovCD: {
            const std::string d = vreg(i.rn, true) + "[" + std::to_string(i.aux) + "]";
            return done("vmov" + cc + ".32", i.aux2 ? reg(i.rd) + ", " + d : d + ", " + reg(i.rd));
        }
        case Op::VmovCC2D:
            return done("vmov" + cc, i.aux2 ? reg(i.rd) + ", " + reg(i.ra) + ", " + vreg(i.rm, true) : vreg(i.rm, true) + ", " + reg(i.rd) + ", " + reg(i.ra));
        case Op::VmovCC2S: {
            const std::string p = vreg(i.rm, false) + ", " + vreg(i.rm + 1, false);
            return done("vmov" + cc, i.aux2 ? reg(i.rd) + ", " + reg(i.ra) + ", " + p : p + ", " + reg(i.rd) + ", " + reg(i.ra));
        }
        case Op::Vmrs: case Op::Vmsr: {
            const char* sys = i.rn == 0 ? "fpsid" : i.rn == 1 ? "fpscr" : i.rn == 8 ? "fpexc" : i.rn == 9 ? "fpinst" : "fpinst2";
            if (i.op == Op::Vmrs) return done(m + cc, (i.rd == 15 ? std::string("apsr_nzcv") : reg(i.rd)) + ", " + sys);
            return done(m + cc, std::string(sys) + ", " + reg(i.rd));
        }
        case Op::Vldr: case Op::Vstr:
            if (i.has_lit) note = " ; " + hex(i.lit);
            return done(m + cc, vreg(i.rd, i.dbl) + ", " + vmem(i));
        case Op::Vldm: case Op::Vstm: {
            const bool ld = i.op == Op::Vldm;
            const unsigned n = i.dbl ? i.imm / 2 : i.imm;
            const std::string list = vlist(i.rd, n, i.dbl);
            if (!i.aux && i.rn == kSp && i.wb && ((ld && i.up && !i.pre) || (!ld && !i.up && i.pre))) return done(std::string(ld ? "vpop" : "vpush") + cc, list);
            return done(m + (i.up ? "ia" : "db") + (i.aux ? "x" : "") + cc, reg(i.rn) + (i.wb ? "!" : "") + ", " + list);
        }
        default: break;
    }
    return m + cc;
}

}  // namespace arm11
