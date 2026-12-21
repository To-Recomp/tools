// SPDX-License-Identifier: GPL-3.0-or-later
// Instruction semantics of generated code, family by family: reads e2e_cases.txt (functions assembled with llvm-mc, inputs, expected
// outputs recorded from and re-checked against Unicorn's ARM1176 model by reference/reference.py, plus hand-worked cases), generates C++
// for all functions at once, compiles it and runs every case.
#include <map>
#include <regex>

#include "e2e.hpp"

using namespace tasm;

namespace {

constexpr uint32_t kFnBase = 0x00101000, kFnStep = 0x100, kSentinel = 0x00180000, kSp = 0x310000;

struct Fn {
    std::string name;
    bool thumb = false;
    std::vector<std::string> words;  // hex chunks as in the file
    uint32_t addr = 0;
};
struct Case {
    int line = 0;
    std::string fn, inputs, expected;
};

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char ch : s) {
        if (ch == sep) out.push_back(cur), cur.clear();
        else cur.push_back(ch);
    }
    out.push_back(cur);
    return out;
}
std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
std::vector<std::string> tokens(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char ch : s + " ") {
        if (ch == ' ') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(ch);
        }
    }
    return out;
}

}  // namespace

int main() {
    // ---- read the case file
    std::ifstream f(std::string(ARM11_TEST_DATA) + "/e2e_cases.txt");
    if (!f) {
        std::fprintf(stderr, "cannot open e2e_cases.txt\n");
        return 1;
    }
    std::vector<Fn> fns;
    std::map<std::string, size_t> index;
    std::vector<Case> cases;
    const std::regex comment(R"(\s\s+# ?.*$)");
    std::string raw;
    int lineno = 0;
    while (std::getline(f, raw)) {
        lineno++;
        const std::string line = trim(std::regex_replace(raw, comment, ""));
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("fn ", 0) == 0) {
            auto t = tokens(line);
            Fn fn;
            fn.name = t[1];
            fn.thumb = t[2] == "thumb";
            fn.addr = kFnBase + kFnStep * uint32_t(fns.size());
            index[fn.name] = fns.size();
            fns.push_back(fn);
        } else if (line.rfind("case ", 0) == 0) {
            auto parts = split(line.substr(5), '|');
            Case c;
            c.line = lineno;
            c.fn = trim(parts[0]);
            c.inputs = parts.size() > 1 ? trim(parts[1]) : "";
            c.expected = parts.size() > 2 ? trim(parts[2]).substr(2) : "";  // after "->"
            cases.push_back(c);
        } else {
            fns.back().words.push_back(trim(line.substr(0, line.find('|'))));
        }
    }

    // ---- build the program: entry stub that calls every function (so the analysis finds them), then the functions
    Prog p(0x1000 + kFnStep * uint32_t(fns.size()), 0x100);
    uint32_t stub = kBase;
    for (const Fn& fn : fns) {
        if (fn.thumb) p.put32(stub, blx(stub, fn.addr));
        else p.put32(stub, bl(stub, fn.addr));
        stub += 4;
    }
    p.put32(stub, kBxLr);
    for (const Fn& fn : fns) {
        uint32_t a = fn.addr;
        for (const std::string& w : fn.words) {
            if (!fn.thumb) {
                p.put32(a, uint32_t(std::stoul(w, nullptr, 16)));
                a += 4;
            } else {
                for (size_t i = 0; i + 4 <= w.size(); i += 4, a += 2) p.put16(a, uint16_t(std::stoul(w.substr(i, 4), nullptr, 16)));
            }
        }
    }

    e2e::Program prog;
    std::string log;
    arm11::GenOptions opt;
    if (!prog.build(p, opt, log)) {
        std::fprintf(stderr, "generated code does not build cleanly:\n%s\n", log.c_str());
        return 1;
    }
    CHECK_EQ(prog.gen.stats.functions, uint64_t(fns.size() + 1));
    CHECK_EQ(prog.gen.stats.stubs, uint64_t(0));

    // ---- run the cases
    for (const Case& c : cases) {
        auto it = index.find(c.fn);
        if (it == index.end()) {
            std::fprintf(stderr, "line %d: unknown function %s\n", c.line, c.fn.c_str());
            check_failures()++;
            continue;
        }
        const Fn& fn = fns[it->second];
        std::map<std::string, uint32_t> init, want;
        for (int i = 0; i < 15; i++) init["r" + std::to_string(i)] = 0;
        init["r13"] = kSp;
        init["r14"] = kSentinel | (fn.thumb ? 1 : 0);
        for (const char* k : {"n", "z", "c", "v", "q", "ge"}) init[k] = 0;
        bool vfp = false;
        for (const std::string& t : tokens(c.inputs + " " + c.expected)) {
            if (t[0] == 's' && std::isdigit(static_cast<unsigned char>(t[1])) || t.rfind("fpscr", 0) == 0 || t == "vfp") vfp = true;
        }
        std::string req = "run " + [&] { char b[16]; std::snprintf(b, sizeof b, "%x", fn.addr | (fn.thumb ? 1 : 0)); return std::string(b); }() + " r14=" +
                          [&] { char b[16]; std::snprintf(b, sizeof b, "%x", kSentinel | (fn.thumb ? 1 : 0)); return std::string(b); }() + (vfp ? " vfp" : "");
        for (const std::string& t : tokens(c.inputs)) {
            req += " " + t;
            const size_t eq = t.find('=');
            if (eq != std::string::npos && t.rfind("m:", 0) != 0) init[t.substr(0, eq)] = uint32_t(std::stoull(t.substr(eq + 1), nullptr, 16));
        }
        for (int i = 0; i < 32 && vfp; i++) init.emplace("s" + std::to_string(i), 0);
        if (vfp) init.emplace("fpscr", 0);
        want = init;
        for (const std::string& t : tokens(c.expected)) {
            const size_t eq = t.find('=');
            want[t.substr(0, eq)] = uint32_t(std::stoull(t.substr(eq + 1), nullptr, 16));
        }
        const std::string reply = prog.run(req);
        if (reply.rfind("ok", 0) != 0) {
            std::fprintf(stderr, "line %d (%s | %s): %s\n", c.line, c.fn.c_str(), c.inputs.c_str(), reply.c_str());
            check_failures()++;
            continue;
        }
        for (const auto& kv : want) {
            uint32_t got;
            if (!e2e::field(reply, kv.first, got) || got != kv.second) {
                std::fprintf(stderr, "line %d (%s | %s): %s = %08x, expected %08x\n", c.line, c.fn.c_str(), c.inputs.c_str(), kv.first.c_str(), e2e::field(reply, kv.first, got) ? got : 0xDEADDEAD,
                             kv.second);
                check_failures()++;
            }
        }
    }
    std::printf("%zu functions, %zu cases\n", fns.size(), cases.size());
    return check_result();
}
