// SPDX-License-Identifier: GPL-3.0-or-later
// C++ generator: one C++ function per function found by the analysis, semantics in the arm11rt runtime headers.
// The output is deterministic (same image and options give byte-identical files) and compiles warning-free with -Wall.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "arm11/analysis.hpp"
#include "arm11/container.hpp"
#include "arm11/sha256.hpp"

namespace arm11 {

struct GenOptions {
    std::string ns = "arm11gen";   // C++ namespace of the generated code
    uint32_t insns_per_file = 6000;  // translation units hold about this many instructions
    bool track_pc = false;         // store the address of each instruction in Cpu::pc (faults then name it), at a cost
    bool comments = true;          // disassembly of each instruction as a comment
    std::string program_name;      // free text copied into the program table (the title of the executable)
};

struct GenFile {
    std::string name;
    std::string text;
};

struct GenStats {
    uint64_t functions = 0, instructions = 0;
    uint64_t switches = 0;       // jump tables emitted as switch
    uint64_t lr_calls = 0;       // mov lr,pc idiom calls
    uint64_t tail_nodes = 0;     // places where a function runs into / branches to another function
    uint64_t stubs = 0;          // addresses the walk reached that cannot be translated (data, undecodable, not analysed)
    uint64_t regions = 0, region_functions = 0;  // groups of functions emitted with architectural control flow, and the functions in them
    uint64_t files = 0;
};

struct GenResult {
    std::vector<GenFile> files;  // sources, the CMake file and main.cpp, relative to the output directory
    GenStats stats;
};

// `code_hash`, when given, is stored in the program table; the host refuses to run the code against another executable.
GenResult generate(const Image& img, const Analysis& an, const GenOptions& opt, const Sha256Digest* code_hash = nullptr);

}  // namespace arm11
