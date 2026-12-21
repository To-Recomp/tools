// SPDX-License-Identifier: GPL-3.0-or-later
// Test runner linked with generated code: executes one generated function per request on a fresh process and prints the resulting
// registers. Protocol (stdin, one request per line, one reply per request):
//   run <key> <token>...      key = function address (hex), bit 0 set for Thumb
//   tokens: r0=HEX .. r14=HEX | n= z= c= v= q= (0/1) | ge=HEX | s0=HEX .. s63=HEX | fpscr=HEX | tls=HEX | m:ADDR=HEX (word before)
//           | d:ADDR (print the word after) | vfp (print s0-s31 and fpscr)
//   reply: "ok r0=.. r1=.. ... r14=.. n=. z=. c=. v=. q=. ge=. polls=N [d:ADDR=..]..." or "fault <message>"
// SVC 0x42 is implemented as r0 += r1; every other SVC is not implemented.
// argv[1] = raw bytes of the executable segment (mapped at 0x00100000), the generated namespace is arm11gen.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <vector>

#include "arm11_decls.hpp"
#include "arm11rt/ops.hpp"

using namespace arm11rt;

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    std::ifstream f(argv[1], std::ios::binary);
    std::vector<uint8_t> text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream in(line);
        std::string cmd, key_s;
        in >> cmd >> key_s;
        if (cmd != "run") return 3;
        System sys;
        sys.load_program(arm11gen::program);
        unsigned polls = 0;
        sys.poll_hook = [&polls](Cpu&) { polls++; };
        sys.svc_handlers[0x42] = [](Cpu& c, uint32_t) { c.r[0] = c.r[0] + c.r[1]; };  // test SVC: r0 += r1
        sys.mem.map(0x00100000, uint32_t(text.size()), PermR | PermX, 4);
        sys.mem.write(0x00100000, text.data(), uint32_t(text.size()));
        sys.mem.map(0x00200000, 0x10000, PermR | PermW, 5);
        sys.mem.map(0x00300000, 0x20000, PermR | PermW, 5);
        std::unique_ptr<Cpu> cpu = sys.new_cpu(0);
        Cpu& c = *cpu;
        c.r[13] = 0x00310000;
        std::vector<uint32_t> dumps;
        bool vfp = false;
        std::string tok;
        while (in >> tok) {
            if (tok == "vfp") { vfp = true; continue; }
            if (tok.rfind("d:", 0) == 0) { dumps.push_back(uint32_t(std::strtoul(tok.c_str() + 2, nullptr, 16))); continue; }
            const size_t eq = tok.find('=');
            if (eq == std::string::npos) return 4;
            const std::string k = tok.substr(0, eq);
            const uint32_t v = uint32_t(std::strtoull(tok.c_str() + eq + 1, nullptr, 16));
            if (k[0] == 'r') c.r[std::atoi(k.c_str() + 1)] = v;
            else if (k[0] == 's') c.s[std::atoi(k.c_str() + 1)] = v;
            else if (k == "n") c.nf = uint8_t(v);
            else if (k == "z") c.zf = uint8_t(v);
            else if (k == "c") c.cf = uint8_t(v);
            else if (k == "v") c.vf = uint8_t(v);
            else if (k == "q") c.qf = uint8_t(v);
            else if (k == "ge") c.ge = uint8_t(v);
            else if (k == "fpscr") c.fpscr = v;
            else if (k == "tls") c.tls = v;
            else if (k.rfind("m:", 0) == 0) sys.mem.write(uint32_t(std::strtoul(k.c_str() + 2, nullptr, 16)), &v, 4);
            else return 5;
        }
        std::string reply;
        char buf[64];
        try {
            run_function(c, uint32_t(std::strtoul(key_s.c_str(), nullptr, 16)));
            reply = "ok";
            for (int i = 0; i < 15; i++) {
                std::snprintf(buf, sizeof buf, " r%d=%08x", i, c.r[i]);
                reply += buf;
            }
            std::snprintf(buf, sizeof buf, " n=%d z=%d c=%d v=%d q=%d ge=%x polls=%u", c.nf, c.zf, c.cf, c.vf, c.qf, c.ge, polls);
            reply += buf;
            if (vfp) {
                sync_fpscr(c);
                std::snprintf(buf, sizeof buf, " fpscr=%08x", c.fpscr);
                reply += buf;
                for (int i = 0; i < 32; i++) {
                    std::snprintf(buf, sizeof buf, " s%d=%08x", i, c.s[i]);
                    reply += buf;
                }
            }
            for (uint32_t a : dumps) {
                uint32_t v = 0;
                sys.mem.read(a, &v, 4);
                std::snprintf(buf, sizeof buf, " d:%08x=%08x", a, v);
                reply += buf;
            }
        } catch (const Fault& e) {
            reply = std::string("fault ") + e.what();
            for (char& ch : reply)
                if (ch == '\n') ch = '|';
        }
        std::cout << reply << std::endl;
    }
    return 0;
}
