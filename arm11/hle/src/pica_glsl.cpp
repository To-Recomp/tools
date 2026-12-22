// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200 to GLSL translation: see ctrhle/pica_glsl.hpp.
#include "ctrhle/pica_glsl.hpp"

#include "ctrhle/compat.hpp"
#include "pica_regs.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <vector>

namespace ctrhle::pica::glsl {

namespace {

std::string fmt(const char* f, ...) CTRHLE_PRINTF_LIKE(1, 2);
std::string fmt(const char* f, ...) {
    char b[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}

// ---- vertex shader ---------------------------------------------------------------------------------------------------------------

const char* kVertexPrologue =
    "#version 330 core\n"
    "uniform vec4 u_c[96];\n"
    "uniform ivec4 u_i[4];\n"
    "uniform int u_b;\n"
    "uniform vec4 u_vp;\n"
    "uniform vec2 u_z;\n"
    "float pmul1(float a, float b) { return (a == 0.0 || b == 0.0) ? 0.0 : a * b; }\n"
    "vec4 pmul(vec4 a, vec4 b) { return vec4(pmul1(a.x, b.x), pmul1(a.y, b.y), pmul1(a.z, b.z), pmul1(a.w, b.w)); }\n"
    "float pdot3(vec4 a, vec4 b) { vec4 m = pmul(a, b); return (m.x + m.y) + m.z; }\n"
    "float pdot4(vec4 a, vec4 b) { vec4 m = pmul(a, b); return ((m.x + m.y) + m.z) + m.w; }\n"
    "float prcp(float x) { return x == 0.0 ? uintBitsToFloat(0x7F800000u) : 1.0 / x; }\n"
    "float prsq(float x) { return x == 0.0 ? uintBitsToFloat(0x7F800000u) : (x < 0.0 ? uintBitsToFloat(0x7FC00000u) : inversesqrt(x)); }\n"
    "int pint(float x) { return (isnan(x) || isinf(x)) ? 0 : int(x); }\n"
    "vec4 rdc(int base, int off) { if (off < -128 || off > 127) off = 0; int i = (base + off) & 0x7F; return i > 95 ? vec4(1.0) : u_c[i]; }\n"
    "vec4 r[16];\n"
    "vec4 o[16];\n"
    "ivec2 ar = ivec2(0);\n"
    "int al = 0;\n"
    "bvec2 cmp = bvec2(false);\n"
    "bool g_end = false;\n";

struct Translator {
    const VertexShaderSpec& spec;
    const ShaderSetup& s;
    std::string error;
    uint32_t inputs = 0;
    // subroutines: (target, length) -> emitted body; calls between them, to refuse recursion
    std::map<std::pair<uint32_t, uint32_t>, std::string> subs;
    std::vector<std::pair<uint32_t, uint32_t>> pending;
    std::map<std::pair<uint32_t, uint32_t>, std::set<std::pair<uint32_t, uint32_t>>> calls;
    std::pair<uint32_t, uint32_t> current{0xFFFFFFFF, 0};
    int loop_id = 0;

    explicit Translator(const VertexShaderSpec& sp) : spec(sp), s(*sp.setup) {}

    bool fail(const std::string& why) {
        if (error.empty()) error = why;
        return false;
    }

    // operands ---------------------------------------------------------------------------------------------------------------------
    std::string reg(uint32_t raw, uint32_t idx, bool rel) {
        if (raw < 0x10) {
            inputs |= 1u << raw;
            return fmt("v%u", raw);
        }
        if (raw < 0x20) return fmt("r[%u]", raw - 0x10);
        const uint32_t c = raw - 0x20;
        if (rel && idx >= 1 && idx <= 3) return fmt("rdc(%u, %s)", c, idx == 1 ? "ar.x" : idx == 2 ? "ar.y" : "al");
        return fmt("u_c[%u]", c);
    }
    static std::string swz(const std::string& e, uint32_t sel, bool neg) {
        std::string r = neg ? "-" : "";
        r += "(" + e + ")";
        if (sel != 0x1B) {
            r += ".";
            for (int i = 0; i < 4; i++) r += "xyzw"[sel >> (6 - 2 * i) & 3];
        }
        return r;
    }
    static std::string dst(uint32_t d) { return d < 0x10 ? fmt("o[%u]", d) : fmt("r[%u]", d & 0xF); }
    std::string write(uint32_t d, uint32_t mask, const std::string& v) {
        if (!mask) return "";
        if (mask == 0xF) return dst(d) + " = " + v + ";";
        std::string m;
        for (int i = 0; i < 4; i++)
            if (mask & (8 >> i)) m += "xyzw"[i];
        return dst(d) + "." + m + " = (" + v + ")." + m + ";";
    }
    static std::string cond(uint32_t op, bool refx, bool refy) {
        const std::string x = refx ? "cmp.x" : "!cmp.x", y = refy ? "cmp.y" : "!cmp.y";
        switch (op) {
            case 0: return "(" + x + " || " + y + ")";
            case 1: return "(" + x + " && " + y + ")";
            case 2: return x;
            default: return y;
        }
    }
    static std::string ubool(uint32_t id) { return fmt("((u_b >> %u & 1) != 0)", id); }
    static std::string compare(uint32_t op, const char* a, const char* b) {
        switch (op) {
            case 0: return fmt("%s == %s", a, b);
            case 1: return fmt("%s != %s", a, b);
            case 2: return fmt("%s < %s", a, b);
            case 3: return fmt("%s <= %s", a, b);
            case 4: return fmt("%s > %s", a, b);
            case 5: return fmt("%s >= %s", a, b);
            case 6: return fmt("(%s < %s || %s > %s)", a, b, a, b);
            default: return fmt("(%s <= %s || %s >= %s)", a, b, a, b);
        }
    }

    // arithmetic ---------------------------------------------------------------------------------------------------------------------
    void alu(std::string& out, const std::string& pad, uint32_t w, uint32_t op) {
        const bool inverted = op == OP_DPHI || op == OP_DSTI || op == OP_SGEI || op == OP_SLTI;
        const uint32_t d = w >> 21 & 0x1F, desc = s.swizzle[w & 0x7F], mask = desc & 0xF;
        const bool unary = op == OP_EX2 || op == OP_LG2 || op == OP_LITP || op == OP_FLR || op == OP_RCP || op == OP_RSQ || op == OP_MOVA || op == OP_MOV;
        std::string a, b = "vec4(0.0)";
        if (inverted) {
            a = swz(reg(w >> 14 & 0x1F, 0, false), desc >> 5 & 0xFF, desc >> 4 & 1);
            b = swz(reg(w >> 7 & 0x7F, w >> 19 & 3, true), desc >> 14 & 0xFF, desc >> 13 & 1);
        } else {
            a = swz(reg(w >> 12 & 0x7F, w >> 19 & 3, true), desc >> 5 & 0xFF, desc >> 4 & 1);
            if (!unary) b = swz(reg(w >> 7 & 0x1F, 0, false), desc >> 14 & 0xFF, desc >> 13 & 1);
        }
        std::string res, pre;
        switch (op) {
            case OP_ADD: res = "a + b"; break;
            case OP_DP3: res = "vec4(pdot3(a, b))"; break;
            case OP_DP4: res = "vec4(pdot4(a, b))"; break;
            case OP_DPH:
            case OP_DPHI: res = "vec4(pdot4(vec4(a.xyz, 1.0), b))"; break;
            case OP_DST:
            case OP_DSTI: res = "vec4(1.0, pmul1(a.y, b.y), a.z, b.w)"; break;
            case OP_EX2: res = "vec4(exp2(a.x))"; break;
            case OP_LG2: res = "vec4(log2(a.x))"; break;
            case OP_LITP:
                pre = "cmp = bvec2(a.x >= 0.0, a.w >= 0.0); ";
                res = "vec4(max(a.x, 0.0), clamp(a.y, -127.9961, 127.9961), 0.0, max(a.w, 0.0))";
                break;
            case OP_MUL: res = "pmul(a, b)"; break;
            case OP_SGE:
            case OP_SGEI: res = "vec4(greaterThanEqual(a, b))"; break;
            case OP_SLT:
            case OP_SLTI: res = "vec4(lessThan(a, b))"; break;
            case OP_FLR: res = "floor(a)"; break;
            case OP_MAX: res = "vec4(a.x > b.x ? a.x : b.x, a.y > b.y ? a.y : b.y, a.z > b.z ? a.z : b.z, a.w > b.w ? a.w : b.w)"; break;
            case OP_MIN: res = "vec4(a.x < b.x ? a.x : b.x, a.y < b.y ? a.y : b.y, a.z < b.z ? a.z : b.z, a.w < b.w ? a.w : b.w)"; break;
            case OP_RCP: res = "vec4(prcp(a.x))"; break;
            case OP_RSQ: res = "vec4(prsq(a.x))"; break;
            case OP_MOV: res = "a"; break;
            case OP_MOVA:
                out += pad + "{ vec4 a = " + a + ";";
                if (mask & 8) out += " ar.x = pint(a.x);";
                if (mask & 4) out += " ar.y = pint(a.y);";
                out += " }\n";
                return;
            default: res = "vec4(0.0)"; break;  // an operation code the model does not know writes zero
        }
        if (!mask && pre.empty()) return;
        out += pad + "{ vec4 a = " + a + "; vec4 b = " + b + "; " + pre + write(d, mask, res) + " }\n";
    }

    void mad(std::string& out, const std::string& pad, uint32_t w) {
        const bool inverted = (w >> 29) == 6;
        const uint32_t d = w >> 24 & 0x1F, desc = s.swizzle[w & 0x1F], mask = desc & 0xF;
        const std::string a = swz(reg(w >> 17 & 0x1F, 0, false), desc >> 5 & 0xFF, desc >> 4 & 1);
        std::string b, c;
        if (inverted) {
            b = swz(reg(w >> 12 & 0x1F, 0, false), desc >> 14 & 0xFF, desc >> 13 & 1);
            c = swz(reg(w >> 5 & 0x7F, w >> 22 & 3, true), desc >> 23 & 0xFF, desc >> 22 & 1);
        } else {
            b = swz(reg(w >> 10 & 0x7F, w >> 22 & 3, true), desc >> 14 & 0xFF, desc >> 13 & 1);
            c = swz(reg(w >> 5 & 0x1F, 0, false), desc >> 23 & 0xFF, desc >> 22 & 1);
        }
        if (!mask) return;
        out += pad + "{ " + write(d, mask, "pmul(" + a + ", " + b + ") + " + c) + " }\n";
    }

    // control flow: the same structured recursion as the interpreter, emitted as GLSL ---------------------------------------------------------
    static std::string stop(bool in_loop) { return in_loop ? "break;" : "return;"; }

    bool call(std::string& out, const std::string& pad, uint32_t target, uint32_t num, const std::string& guard) {
        const auto key = std::make_pair(target, num);
        if (!subs.count(key) && std::find(pending.begin(), pending.end(), key) == pending.end()) pending.push_back(key);
        calls[current].insert(key);
        const std::string call_stmt = fmt("sub_%u_%u(); if (g_end) return;", target, num);
        out += pad + (guard.empty() ? call_stmt : "if (" + guard + ") { " + call_stmt + " }") + "\n";
        return true;
    }

    bool block(std::string& out, uint32_t pc, uint32_t end, bool in_loop, int depth) {
        const std::string pad(size_t(depth) * 2 + 2, ' ');
        if (depth > 24) return fail("control flow nested too deeply");
        while (pc < end && pc < kMaxProgram) {
            const uint32_t w = s.program[pc], op = w >> 26;
            const uint32_t num = w & 0xFF, dstw = w >> 10 & 0xFFF, id = w >> 22 & 0xF;
            const bool refx = w >> 25 & 1, refy = w >> 24 & 1;
            const uint32_t condop = w >> 22 & 3;
            switch (op) {
                case OP_NOP: case OP_SETEMIT: case OP_EMIT: pc++; continue;  // no geometry emitter in a vertex shader
                case OP_END:
                    out += pad + (current.first == 0xFFFFFFFF ? "return;\n" : "g_end = true; return;\n");
                    return true;
                case OP_BREAK:
                    out += pad + stop(in_loop) + "\n";
                    return true;
                case OP_BREAKC:
                    out += pad + "if (" + cond(condop, refx, refy) + ") { " + stop(in_loop) + " }\n";
                    pc++;
                    continue;
                case OP_CALL: if (!call(out, pad, dstw, num, "")) return false; pc++; continue;
                case OP_CALLC: if (!call(out, pad, dstw, num, cond(condop, refx, refy))) return false; pc++; continue;
                case OP_CALLU: if (!call(out, pad, dstw, num, ubool(id))) return false; pc++; continue;
                case OP_IFU:
                case OP_IFC: {
                    if (dstw + num <= pc) return fail(fmt("if at %u ends before it starts", pc));
                    out += pad + "if (" + (op == OP_IFC ? cond(condop, refx, refy) : ubool(id)) + ") {\n";
                    if (!block(out, pc + 1, dstw, in_loop, depth + 1)) return false;
                    if (num) {
                        out += pad + "} else {\n";
                        if (!block(out, dstw, dstw + num, in_loop, depth + 1)) return false;
                    }
                    out += pad + "}\n";
                    pc = dstw + num;
                    continue;
                }
                case OP_LOOP: {
                    if (dstw + 1 <= pc) return fail(fmt("loop at %u ends before it starts", pc));
                    const int n = loop_id++;
                    out += pad + fmt("for (int it%d = 0, al%d = u_i[%u].y; it%d <= u_i[%u].x; it%d++, al%d = (al%d + u_i[%u].z) & 0xFF) {\n", n, n, id & 3, n, id & 3, n, n, n, id & 3);
                    out += pad + fmt("  al = al%d;\n", n);
                    if (!block(out, pc + 1, dstw + 1, true, depth + 1)) return false;
                    out += pad + "}\n";
                    pc = dstw + 1;
                    continue;
                }
                case OP_JMPC:
                case OP_JMPU: {
                    // a forward jump skips the instructions up to its target: they run when the jump is not taken
                    const std::string taken = op == OP_JMPC ? cond(condop, refx, refy) : ((num & 1) ? "!" + ubool(id) : ubool(id));
                    if (dstw <= pc || dstw > end) return fail(fmt("jump from %u to %u is not a forward jump inside its block", pc, dstw));
                    out += pad + "if (!(" + taken + ")) {\n";
                    if (!block(out, pc + 1, dstw, in_loop, depth + 1)) return false;
                    out += pad + "}\n";
                    pc = dstw;
                    continue;
                }
                case OP_CMP: case OP_CMP + 1: {
                    const uint32_t desc = s.swizzle[w & 0x7F];
                    const std::string a = swz(reg(w >> 12 & 0x7F, w >> 19 & 3, true), desc >> 5 & 0xFF, desc >> 4 & 1);
                    const std::string b = swz(reg(w >> 7 & 0x1F, 0, false), desc >> 14 & 0xFF, desc >> 13 & 1);
                    out += pad + "{ vec4 a = " + a + "; vec4 b = " + b + "; cmp = bvec2(" + compare(w >> 24 & 7, "a.x", "b.x") + ", " + compare(w >> 21 & 7, "a.y", "b.y") + "); }\n";
                    pc++;
                    continue;
                }
                default: break;
            }
            if ((w >> 29) >= 6) mad(out, pad, w);
            else alu(out, pad, w, op);
            pc++;
        }
        if (pc > end && pc < kMaxProgram + 0x1000) return fail(fmt("a control structure reaches past the end of its block (%u > %u)", pc, end));
        return true;
    }

    bool has_cycle() const {
        // depth-first search over the call graph
        std::map<std::pair<uint32_t, uint32_t>, int> color;
        std::function<bool(const std::pair<uint32_t, uint32_t>&)> visit = [&](const std::pair<uint32_t, uint32_t>& k) {
            color[k] = 1;
            const auto it = calls.find(k);
            if (it != calls.end())
                for (const auto& n : it->second) {
                    if (color[n] == 1) return true;
                    if (color[n] == 0 && visit(n)) return true;
                }
            color[k] = 2;
            return false;
        };
        return visit({0xFFFFFFFF, 0});
    }
};

}  // namespace

VertexShader translate_vertex_shader(const VertexShaderSpec& spec) {
    VertexShader r;
    Translator t(spec);
    std::string main_body;
    t.current = {0xFFFFFFFF, 0};
    if (!t.block(main_body, spec.setup->main_offset, kMaxProgram, false, 0)) {
        r.error = t.error;
        return r;
    }
    // the subroutines the program calls (each emitted once, whatever the number of calls)
    std::vector<std::pair<uint32_t, uint32_t>> order;
    while (!t.pending.empty()) {
        const auto key = t.pending.back();
        t.pending.pop_back();
        if (t.subs.count(key)) continue;
        t.current = key;
        std::string body;
        if (!t.block(body, key.first, key.first + key.second, false, 0)) {
            r.error = t.error;
            return r;
        }
        t.subs[key] = body;
        order.push_back(key);
    }
    t.current = {0xFFFFFFFF, 0};
    if (t.has_cycle()) {
        r.error = "recursive subroutine call";
        return r;
    }
    std::string src = kVertexPrologue;
    for (uint32_t i = 0; i < 16; i++)
        if (t.inputs >> i & 1) src += fmt("in vec4 v%u;\n", i);
    const bool raw = spec.raw_outputs;
    if (raw) {
        for (uint32_t i = 0; i < 16; i++)
            if (spec.output_mask >> i & 1) src += fmt("out vec4 o%u;\n", i), r.outputs |= 1u << i;
    } else {
        src += "out vec4 f_color;\nout vec2 f_tc0;\nout vec2 f_tc1;\nout vec2 f_tc2;\nnoperspective out float f_zn;\n";
    }
    for (const auto& k : order) src += fmt("void sub_%u_%u();\n", k.first, k.second);
    for (const auto& k : order) src += fmt("void sub_%u_%u() {\n", k.first, k.second) + t.subs[k] + "}\n";
    src += "void run() {\n  for (int i = 0; i < 16; i++) { r[i] = vec4(0.0); o[i] = vec4(0.0); }\n" + main_body + "}\n";
    src += "void main() {\n  run();\n";
    if (raw) {
        for (uint32_t i = 0; i < 16; i++)
            if (spec.output_mask >> i & 1) src += fmt("  o%u = o[%u];\n", i, i);
        src += "  gl_Position = vec4(0.0);\n";
    } else {
        src += "  vec4 pos = vec4(0.0), col = vec4(0.0);\n  vec2 tc0 = vec2(0.0), tc1 = vec2(0.0), tc2 = vec2(0.0);\n";
        uint32_t n = 0;
        for (uint32_t reg = 0; reg < 16; reg++) {
            if (!(spec.output_mask >> reg & 1)) continue;
            if (n < spec.out_total && n < 7) {
                for (uint32_t c = 0; c < 4; c++) {
                    const uint32_t sem = spec.out_map[n] >> (8 * c) & 0x1F;
                    const char comp = "xyzw"[c];
                    if (sem < 4) src += fmt("  pos.%c = o[%u].%c;\n", "xyzw"[sem], reg, comp);
                    else if (sem >= 8 && sem < 12) src += fmt("  col.%c = o[%u].%c;\n", "xyzw"[sem - 8], reg, comp);
                    else if (sem == 12 || sem == 13) src += fmt("  tc0.%c = o[%u].%c;\n", "xy"[sem - 12], reg, comp);
                    else if (sem == 14 || sem == 15) src += fmt("  tc1.%c = o[%u].%c;\n", "xy"[sem - 14], reg, comp);
                    else if (sem == 22 || sem == 23) src += fmt("  tc2.%c = o[%u].%c;\n", "xy"[sem - 22], reg, comp);
                }
            }
            n++;
        }
        src +=
            "  f_color = clamp(col, 0.0, 1.0);\n  f_tc0 = tc0;\n  f_tc1 = tc1;\n  f_tc2 = tc2;\n  f_zn = pos.z / pos.w;\n"
            "  gl_Position = vec4(pos.x * u_vp.x + pos.w * u_vp.y, pos.y * u_vp.z + pos.w * u_vp.w, pos.z * u_z.x + pos.w * u_z.y, pos.w);\n"
            "  gl_ClipDistance[0] = pos.z + pos.w;\n";
    }
    src += "}\n";
    r.source = std::move(src);
    r.inputs = t.inputs;
    r.ok = true;
    return r;
}

// ---- fragment shader -------------------------------------------------------------------------------------------------------------

std::string FragmentKey::serialize() const {
    std::string s;
    auto put = [&s](const void* p, size_t n) { s.append(static_cast<const char*>(p), n); };
    put(unit_samples, 3), put(unit_coord, 3), put(&units_needed, 1);
    for (const Stage& st : stage) {
        put(st.csrc, 3), put(st.cmod, 3), put(st.asrc, 3), put(st.amod, 3);
        put(&st.cop, 1), put(&st.aop, 1), put(&st.cscale, 1), put(&st.ascale, 1), put(&st.pass, 1);
    }
    put(&tev_count, 1), put(&tev_update, 2);
    put(&alpha_test, 1), put(&alpha_func, 1), put(&fog_mode, 1), put(&fog_flip, 1), put(&wbuffer, 1), put(&scissor_exclude, 1);
    return s;
}

namespace {

std::string source_expr(uint32_t sel, uint32_t stage, const FragmentKey& k) {
    switch (sel) {
        case 0: return "primary";
        case 3: case 4: case 5: return (k.units_needed >> (sel - 3) & 1) ? fmt("tex%u", sel - 3) : "ivec4(0)";
        case 13: return "bufv";
        case 14: return fmt("u_tevc[%u]", stage);
        case 15: return "outv";
        default: return "ivec4(0)";  // lighting colours, procedural texture, unused numbers
    }
}

// the colour operand of a combiner stage as an ivec3 (3dbrew "GPUREG_TEXENV_i_OPERAND")
std::string color_operand(const std::string& c, uint32_t mod) {
    switch (mod) {
        case 1: return "(ivec3(255) - " + c + ".rgb)";
        case 2: return "ivec3(" + c + ".a)";
        case 3: return "ivec3(255 - " + c + ".a)";
        case 4: return "ivec3(" + c + ".r)";
        case 5: return "ivec3(255 - " + c + ".r)";
        case 8: return "ivec3(" + c + ".g)";
        case 9: return "ivec3(255 - " + c + ".g)";
        case 12: return "ivec3(" + c + ".b)";
        case 13: return "ivec3(255 - " + c + ".b)";
        default: return c + ".rgb";
    }
}
std::string alpha_operand(const std::string& c, uint32_t mod) {
    switch (mod) {
        case 1: return "(255 - " + c + ".a)";
        case 2: return c + ".r";
        case 3: return "(255 - " + c + ".r)";
        case 4: return c + ".g";
        case 5: return "(255 - " + c + ".g)";
        case 6: return c + ".b";
        case 7: return "(255 - " + c + ".b)";
        default: return c + ".a";
    }
}
// the combine functions of the combiner stage on three ints or ivec3 (`k` is the constant 255 of the type)
std::string combine(uint32_t op, const std::string& a, const std::string& b, const std::string& c, bool vec) {
    const std::string k = vec ? "ivec3(255)" : "255";
    auto sat = [](const std::string& x) { return "clamp(" + x + ", 0, 255)"; };
    switch (op) {
        case 1: return "(" + a + " * " + b + " / 255)";
        case 2: return sat(a + " + " + b);
        case 3: return sat(a + " + " + b + " - " + (vec ? "ivec3(128)" : "128"));
        case 4: return "((" + a + " * " + c + " + " + b + " * (" + k + " - " + c + ")) / 255)";
        case 5: return "max(" + a + " - " + b + ", 0)";
        case 8: return sat(a + " * " + b + " / 255 + " + c);
        case 9: return "(" + sat(a + " + " + b) + " * " + c + " / 255)";
        default: return a;
    }
}
const char* compare_op(uint32_t f) {  // 0 (never) and 1 (always) are not operators: the caller handles them
    static const char* ops[8] = {"", "", "==", "!=", "<", "<=", ">", ">="};
    return ops[f & 7];
}

}  // namespace

std::string generate_fragment_shader(const FragmentKey& k) {
    std::string s =
        "#version 330 core\n"
        "in vec4 f_color;\nin vec2 f_tc0;\nin vec2 f_tc1;\nin vec2 f_tc2;\nnoperspective in float f_zn;\n"
        "uniform sampler2D u_tex0;\nuniform sampler2D u_tex1;\nuniform sampler2D u_tex2;\n"
        "uniform ivec4 u_tevc[6];\nuniform ivec4 u_tevbuf;\nuniform int u_aref;\nuniform ivec3 u_fogc;\nuniform vec2 u_fogls;\nuniform vec2 u_fogtab[128];\n"
        "uniform vec2 u_zs;\nuniform ivec4 u_sc;\n"
        "layout(location = 0) out vec4 fragColor;\n"
        "int tobyte(float x) { return int(clamp(x, 0.0, 1.0) * 255.0 + 0.5); }\n"
        "void main() {\n";
    s += "  ivec4 primary = ivec4(clamp(f_color, 0.0, 1.0) * 255.0 + 0.5);\n";
    for (int u = 0; u < 3; u++)
        if (k.units_needed >> u & 1) {
            if (k.unit_samples[u]) s += fmt("  ivec4 tex%d = ivec4(texture(u_tex%d, f_tc%u) * 255.0 + 0.5);\n", u, u, k.unit_coord[u]);
            else s += fmt("  ivec4 tex%d = ivec4(0, 0, 0, 255);\n", u);
        }
    s += "  ivec4 outv = ivec4(0), bufv = ivec4(0), nextv = u_tevbuf;\n";
    for (uint32_t i = 0; i < k.tev_count && i < 6; i++) {
        const FragmentKey::Stage& st = k.stage[i];
        s += fmt("  // stage %u\n", i);
        if (!st.pass) {
            static const uint32_t inputs[10] = {1, 3, 3, 3, 7, 3, 3, 3, 7, 7};
            const uint32_t cuse = st.cop < 10 ? inputs[st.cop] : 1, ause = st.cop == 7 ? 0 : (st.aop < 10 ? inputs[st.aop] : 1);
            s += "  {\n";
            std::string cin[3], ain[3];
            for (int j = 0; j < 3; j++) {
                cin[j] = fmt("c%d", j), ain[j] = fmt("a%d", j);
                if (cuse >> j & 1) s += "    ivec3 " + cin[j] + " = " + color_operand(source_expr(st.csrc[j], i, k), st.cmod[j]) + ";\n";
                else cin[j] = "ivec3(0)";
                if (ause >> j & 1) s += "    int " + ain[j] + " = " + alpha_operand(source_expr(st.asrc[j], i, k), st.amod[j]) + ";\n";
                else ain[j] = "0";
            }
            if (st.cop == 6 || st.cop == 7)
                s += "    int dp = (" + cin[0] + ".x * 2 - 255) * (" + cin[1] + ".x * 2 - 255) + (" + cin[0] + ".y * 2 - 255) * (" + cin[1] + ".y * 2 - 255) + (" + cin[0] +
                     ".z * 2 - 255) * (" + cin[1] + ".z * 2 - 255);\n    ivec3 cr = ivec3(clamp(dp / 255, 0, 255));\n";
            else
                s += "    ivec3 cr = " + combine(st.cop, cin[0], cin[1], cin[2], true) + ";\n";
            s += "    int ar = " + (st.cop == 7 ? std::string("cr.x") : combine(st.aop, ain[0], ain[1], ain[2], false)) + ";\n";
            s += fmt("    outv = ivec4(clamp(cr * %u, 0, 255), clamp(ar * %u, 0, 255));\n", unsigned(st.cscale), unsigned(st.ascale));
            s += "  }\n";
        }
        s += "  bufv = nextv;\n";
        if (i < 4) {
            if (k.tev_update >> i & 1) s += "  nextv.rgb = outv.rgb;\n";
            if (k.tev_update >> (4 + i) & 1) s += "  nextv.a = outv.a;\n";
        }
    }
    if (k.wbuffer) {
        s += "  float depthv = clamp((f_zn * u_zs.x + u_zs.y) / gl_FragCoord.w, 0.0, 1.0);\n  gl_FragDepth = depthv;\n";
    } else if (k.fog_mode) {
        s += "  float depthv = gl_FragCoord.z;\n";
    }
    if (k.alpha_test) {
        if (k.alpha_func == 0) s += "  discard;\n";  // never passes
        else if (k.alpha_func != 1) s += fmt("  if (!(outv.a %s u_aref)) discard;\n", compare_op(k.alpha_func));
    }
    if (k.fog_mode) {
        s += k.fog_flip ? "  float fd = 1.0 - depthv;\n" : "  float fd = depthv;\n";
        if (k.fog_mode == 1) {
            s += "  float ff = u_fogls.x * fd + u_fogls.y;\n";
        } else {
            s += "  float fidx = fd * 128.0;\n  int fi = fidx >= 127.0 ? 127 : (fidx > 0.0 ? int(fidx) : 0);\n  float ff = u_fogtab[fi].x + u_fogtab[fi].y * (fidx - float(fi));\n";
        }
        s += "  int fg = tobyte(ff);\n  outv.rgb = (outv.rgb * fg + u_fogc * (255 - fg) + 127) / 255;\n";
    }
    if (k.scissor_exclude)
        s += "  if (gl_FragCoord.x >= float(u_sc.x) && gl_FragCoord.x < float(u_sc.z) && gl_FragCoord.y >= float(u_sc.y) && gl_FragCoord.y < float(u_sc.w)) discard;\n";
    s += "  fragColor = vec4(outv) / 255.0;\n}\n";
    return s;
}

FragmentKey decode_fragment_key(const uint32_t* R, const uint8_t unit_samples[3]) {
    FragmentKey k;
    const uint32_t main = R[R_TEX_MAIN];
    for (uint32_t u = 0; u < 3; u++) {
        k.unit_samples[u] = (main >> u & 1) && unit_samples[u];
        k.unit_coord[u] = uint8_t((u == 2 && (main >> 13 & 1)) ? 1 : u);
    }
    static const uint32_t stage_reg[6] = {R_TEV0, R_TEV1, R_TEV2, R_TEV3, R_TEV4, R_TEV5};
    static const uint32_t inputs[10] = {1, 3, 3, 3, 7, 3, 3, 3, 7, 7};
    uint32_t needed = 0;
    for (uint32_t i = 0; i < 6; i++) {
        const uint32_t* r = &R[stage_reg[i]];
        const uint32_t src = r[0], mod = r[1], ops = r[2], scl = r[4];
        FragmentKey::Stage& st = k.stage[i];
        for (int j = 0; j < 3; j++) {
            st.csrc[j] = uint8_t(bits(src, 4 * j, 4)), st.cmod[j] = uint8_t(bits(mod, 4 * j, 4));
            st.asrc[j] = uint8_t(bits(src, 16 + 4 * j, 4)), st.amod[j] = uint8_t(bits(mod, 12 + 4 * j, 3));
        }
        st.cop = uint8_t(bits(ops, 0, 4)), st.aop = uint8_t(bits(ops, 16, 4));
        st.cscale = uint8_t(bits(scl, 0, 2) < 3 ? 1 << bits(scl, 0, 2) : 1), st.ascale = uint8_t(bits(scl, 16, 2) < 3 ? 1 << bits(scl, 16, 2) : 1);
        st.pass = st.csrc[0] == 15 && st.cmod[0] == 0 && st.cop == 0 && st.asrc[0] == 15 && st.amod[0] == 0 && st.aop == 0 && st.cscale == 1 && st.ascale == 1;
        if (!st.pass) {
            k.tev_count = uint8_t(i + 1);
            const uint32_t cuse = st.cop < 10 ? inputs[st.cop] : 1, ause = st.cop == 7 ? 0 : (st.aop < 10 ? inputs[st.aop] : 1);
            for (int j = 0; j < 3; j++) {
                if ((cuse >> j & 1) && st.csrc[j] >= 3 && st.csrc[j] <= 5) needed |= 1u << (st.csrc[j] - 3);
                if ((ause >> j & 1) && st.asrc[j] >= 3 && st.asrc[j] <= 5) needed |= 1u << (st.asrc[j] - 3);
            }
        }
    }
    k.units_needed = uint8_t(needed & main & 7);
    k.tev_update = uint16_t(bits(R[R_FOG_MODE], 8, 8));
    const uint32_t at = R[R_OM + 4];
    k.alpha_test = at & 1, k.alpha_func = uint8_t(bits(at, 4, 3));
    const uint32_t fog = bits(R[R_FOG_MODE], 0, 3);
    k.fog_mode = fog == 1 ? 1 : fog == 5 ? 2 : 0;
    k.fog_flip = k.fog_mode && bits(R[R_FOG_MODE], 16, 1);
    k.wbuffer = bits(R[R_DEPTHMAP], 0, 1) == 0;
    k.scissor_exclude = bits(R[R_SCISSOR], 0, 2) == 1;
    return k;
}

}  // namespace ctrhle::pica::glsl
