# 0004: Functions that use LR as data are emitted as regions; the interpreter fallback stays rejected

Status: accepted

## Context

[0002](0002-arm11-generated-code-model.md) turns every function into a C++ function and every guest call into a C++ call: a function returns to its C++ caller. Hand-written assembly breaks that. The video decoder of the US *Tales of the Abyss* faulted after eleven seconds, not on code the analysis missed but on control flow the model cannot express:

- `add lr,pc,#n; beq A; bne B`: one LR for two branches, shared code `A` ends in `mov pc,lr` and returns into the *same* function.
- LR computed in two steps (`add lr,pc,#0x80; add lr,lr,#0x38`) to an address in the middle of another function, then a dispatch `add pc,Rn,Rm` into code that returns there.
- `add lr,pc,#0xc; push {..,lr}; b shared`: the shared code pops the continuation from the stack; the setter and the code that pops it are different functions.
- A callee that returns to an address it popped, not to LR (`pop {..,pc}` of a frame the caller pushed).

An interpreter fallback (the option 0002 and 0003 reject) would fix this too, but only by executing ARM from the image at run time with a second implementation of every instruction. The instruction semantics already exist as the runtime headers the generator calls; the missing piece is architectural control flow, which the generator can emit for exactly the functions that need it.

## Decision

1. **Detection** (analysis, `Analysis::lr_conts`): a branch, a return, or the end of a path that runs into an already known function entry, with LR set earlier on the path by `mov lr,pc` / `add lr,pc,#n` (plus `add/sub lr,lr,#m`, unconditional, no call in between) to an address that is not the one after the branch. The map has the address of the branch (or of the setting instruction for the fall-into-a-function case) and the continuation, which the walk follows. The adjacent forms stay `lr_calls` (ADR 0002).
2. **Regions**: the functions that contain such a site, grouped when their entries are less than 0x2000 bytes apart, are emitted as one C++ function `rg_NNNN(Cpu&, uint32_t np)` with every instruction a label. Inside it PC and LR are plain values: a call to a function of the region is `c.r[14] = ret; goto label`, a return or an indirect branch is `np = target; goto Ldispatch`, and `Ldispatch` is a `switch` over all addresses of the region. The entry symbols `fa_XXXXXXXX` of the members are wrappers that call the region with their address.
3. **Leaving a region**: `np` equal to the return address of the C++ caller (`c.ra[depth-1]`, checked before the switch so that a nested region returns to the frame that called it) returns, recording the address in `Cpu::rv`. Any other address outside the region is a function: it runs as a call with the current LR as its return address, and the region goes on at `Cpu::rv`, the address where that function really returned to.
4. **`Cpu::rv`**: every guest return in generated code stores the address it returned to before the C++ return. Ordinary callers ignore it. A region compares it with the expected return address after each call it makes outside itself, and a callee that popped a frame holding another address is followed correctly.
5. Tests: `flow_programs.s` has one function per idiom (conditional pair, LR far from the branch, shared code with a flag-changing return, shared tail dispatch, a callee that pops the continuation, two-step LR, setter that runs into the next function); `test_analysis` checks the recorded continuations and the cases that must not be recorded (call between the write and the branch, LR set to data).

## Consequences

- A function with such a site is generated once, in a region, and everything else is unchanged and as fast as before. In the US executable 18 functions in 4 regions are affected.
- A guest transfer to an address that is neither inside a region nor a function entry is still a fault naming the address, in both modes. If a title needs real interpretation (code generated at run time, a continuation in the middle of a function that no write of LR reveals), the fallback is still to be written; the region model is not a step towards it.
- Detection looks at the last 12 instructions of a path. A continuation set further back, or loaded from memory without being stored on the same path, is not found.
- The switch of a region has a case per instruction: regions are meant for a few functions, not for the whole executable.
