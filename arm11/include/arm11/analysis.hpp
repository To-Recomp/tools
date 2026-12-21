// SPDX-License-Identifier: GPL-3.0-or-later
// Function discovery on a loaded ARM11 image: recursive descent from the entry point plus speculative functions that must
// decode cleanly. Nothing here knows a game; the only inputs are the image and its executable segment.
#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "arm11/container.hpp"
#include "arm11/insn.hpp"

namespace arm11 {

enum class Origin : uint8_t {
    Entry,        // process entry point
    Call,         // target of BL / BLX reached by control flow
    LiteralPool,  // word in a literal pool (LDR Rd,[PC,#n]) or ADR result pointing at a prologue
    DataPointer,  // word in ro/data pointing at a prologue (vtables, callback tables)
    PrologueScan, // unreached code starting with a push of LR
    InitTable,    // entry of a table of position-relative code offsets called in a loop (static constructors)
    LeafScan,     // unreached code right after the end of a function or a pool, unconditional first instruction, decodes cleanly (leaf functions called through pointers)
    OffsetTable,  // target of a table of signed offsets from the table's own address (`sub Rb,pc,#n; ldr Rt,[Rb,Rx,lsl #2]; add pc,Rb,Rt`)
    GapPointer,   // unreached word inside the executable segment (a cell read through a pointer to it) holding the address of unreached code
    Count
};
const char* origin_name(Origin o);

struct Function {
    uint32_t addr = 0;
    bool thumb = false;
    Origin origin = Origin::Call;
};

enum class TableKind : uint8_t { LdrPcPc, AddPcPc, LdrPcBase, LdrBx };

struct JumpTable {
    uint32_t site = 0;   // the indirect branch
    uint32_t base = 0;   // address of the table
    uint32_t entries = 0;
    TableKind kind = TableKind::LdrPcPc;
    bool bounded = true;  // the entry count came from a CMP before the branch
};

// Why a path stopped without a valid continuation.
enum class StopKind : uint8_t {
    Undecodable,    // the word does not decode as an ARMv6K instruction
    DataReached,    // control flow reached a known literal pool / table word
    Overlap,        // control flow reached the middle of an instruction, or the other instruction set
    OutsideCode,    // branch or fall-through left the executable segment or is misaligned
    LeafCall,       // a call inside a leaf-scan candidate (only refusals record this: a call may not return and glue two functions together)
};
const char* stop_name(StopKind k);

struct Stop {
    uint32_t addr = 0;
    uint32_t from = 0;  // address of the instruction whose flow led here (the previous instruction or the branch)
    bool thumb = false;
    StopKind kind = StopKind::Undecodable;
    bool after_call = false;  // reached by falling through a BL/BLX (a call that probably does not return)
};

struct Rejected {  // a speculative function that was refused, with the first problem found
    uint32_t addr = 0;
    Origin origin = Origin::Call;
    Stop why;
};

struct Options {
    bool pool_pointers = true;   // literal-pool and ADR candidates
    bool data_pointers = true;   // pointers in ro/data
    bool prologue_scan = true;   // unreached prologues and clean leaf functions in the executable segment
};

struct Analysis {
    std::map<uint32_t, Function> functions;  // by address
    std::vector<JumpTable> tables;
    std::set<uint32_t> lr_calls;             // branches (B, BX, MOV PC, LDR PC ...) preceded by MOV LR,PC / ADD LR,PC,#n: calls whose return address is the next instruction
    std::map<uint32_t, uint32_t> lr_conts;   // branches after which LR holds an address inside the function that is not the next instruction (`add lr,pc,#4; beq A; bne B`, `add lr,pc,#n; ..; add pc,Rn,Rm`): branch -> that address. Code shared by the targets returns there through LR
    std::vector<uint32_t> unresolved;        // indirect branches whose targets are unknown (site addresses), switch-like
    std::vector<uint32_t> indirect_tail;     // unknown-target indirect branches right after the frame was torn down: tail calls through a pointer
    std::vector<Stop> stops;                 // every path end that is not a normal terminator
    std::vector<Rejected> rejects;           // speculative functions refused in the last pass
    uint64_t insns_arm = 0, insns_thumb = 0;  // distinct instructions reached
    uint64_t code_bytes = 0;                  // bytes of the executable segment covered by those instructions
    uint64_t pool_words = 0;                  // literal-pool and table words recognised as data
    uint64_t indirect_calls = 0;              // BLX Rm sites reached
    uint64_t calls_outside = 0;               // BL/BLX whose target is outside the executable segment
    std::map<uint32_t, uint64_t> svc;         // SVC immediate -> reached sites
    std::map<std::string, uint64_t> cp_ops;   // coprocessor transfers by form, e.g. "mrc p15, 0, c13, c0, 3" -> reached sites
    uint64_t rejected[unsigned(Origin::Count)] = {};  // speculative functions refused (not decodable cleanly)
    uint64_t text_bytes = 0;
    uint32_t text_base = 0;
    std::vector<uint8_t> state;  // per halfword of the executable segment, see state_at()

    enum State : uint8_t { Unseen = 0, ArmHead = 1, ThumbHead = 2, Interior = 3, Data = 4 };
    State state_at(uint32_t addr) const;
};

Analysis analyze(const Image& img, const Options& opt = {});

}  // namespace arm11
