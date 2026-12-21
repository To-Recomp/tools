# arm11

ARM11 front end and back end for static recompilation of Nintendo 3DS games: container reader, ARM/Thumb decoder and disassembler, function discovery (`arm11-analyze`), a C++ code generator (`arm11-gen`), the runtime library the generated code uses (`arm11rt`) and a minimal host that runs it (`3ds-run`). Project-agnostic: it knows the ARMv6K + VFPv2 architecture and the plain 3DS containers, no game.

Status: phases 1 (front end) and 2 (code generation, runtime, a minimal honest SVC set) are done. Services (HLE of `srv:`, `fs:USER`, ...), GPU (PICA200) and audio do not exist yet: [what is missing](#limits).

C++17, no dependencies. Plain (decrypted) content only: **there is no decryption code here and there never will be.** An NCCH whose NoCrypto flag is not set is refused with a message asking for decrypted content produced by third-party tools on your own machine.

## Build and test

```
cmake -S arm11 -B /var/tmp/arm11-build
cmake --build /var/tmp/arm11-build -j4
ctest --test-dir /var/tmp/arm11-build --output-on-failure
```

Tests use synthetic images only; see [Tests](#tests). They need a C++17 compiler at run time (the generated code is compiled by the tests) and take under a minute. No game data is needed or stored.

## Command line

```
arm11-analyze info      <image> [--partition N]
arm11-analyze disasm    <image> [--partition N] [--from ADDR] [--count N] [--thumb]
arm11-analyze functions <image> [--partition N] [--list] [--stops] [--unresolved] [--tables]
                                [--gaps] [--rejected] [--svc] [--no-pool] [--no-data] [--no-scan]
```

`<image>` is a decrypted NCSD (`.3ds`, `.cci`) or NCCH (`.cxi`).

- `info`: partitions, product code, program id, NCCH flags, ExHeader (code flag, text/ro/data addresses, pages, sizes, bss), ExeFS files with a check of each SHA-256 against the ExeFS header, the SHA-256 of `.code` as stored and decompressed, the loader image. Compare executables by these hashes.
- `disasm`: UAL-style listing from `--from` (default the entry point). An odd `--from` or `--thumb` selects Thumb.
- `functions`: statistics, in the style of `ps2-analyze`:
  - functions by origin, with the number of speculative guesses refused;
  - instructions reached (ARM, Thumb) and the share of the executable segment they cover;
  - jump tables resolved, unresolved indirect jumps, indirect calls, SVC and coprocessor forms reached;
  - every path end that is not a normal terminator, by kind; the *invalid words reached* line counts undecodable words only.
  - `--list` prints each function (`addr A|T origin`); `--stops`, `--unresolved`, `--tables`, `--gaps` (unreached ranges), `--rejected` (refused guesses with the first problem found) and `--svc` print the details.

## Container reading

```
NCSD (.3ds/.cci)  ->  first executable NCCH partition (or --partition N)
NCCH              ->  header (flags, ExeFS/RomFS offsets), ExHeader at +0x200
ExHeader          ->  text/ro/data address, pages, size; bss; compress flag
ExeFS             ->  10 file headers, SHA-256 per file; `.code`
.code             ->  backward LZ77 when the ExHeader flag is set
```

Formats follow 3dbrew.org (NCSD, NCCH, NCCH/Extended Header, ExeFS). The compressed `.code` is the backward LZ77 described in `include/arm11/lzback.hpp`; the decoder was checked against real files by two independent facts: the decompressed length equals the ExHeader pages, and the result decodes as ARM code. The decompressed `.code` holds text, ro and data each padded to its pages; the loader image maps them at the ExHeader addresses (code base `0x00100000` typical) and zero-fills the bss after the data pages. The entry point is the first word of text, ARM state.

## Decoder

`decode_arm(word, addr)` and `decode_thumb(hw1, hw2, addr)` return an `Insn`: operation, condition, registers, operand kind, shift, immediate, addressing flags, register list, coprocessor fields, the PC-relative literal address, and a control-flow classification:

| `Flow` | meaning |
| --- | --- |
| `Next` | falls through (every instruction whose condition may fail has this as its only certain flow) |
| `Branch`, `Call` | direct, `target` and `target_thumb` set (BLX with an immediate switches state) |
| `IndirectBranch`, `IndirectCall` | `BX Rm`, `MOV PC,Rm`, `LDR PC,[..]`, `ADD PC,..`, `LDM` with PC; `BLX Rm` |
| `Return` | `BX LR`, `MOV PC,LR`, `POP {..,PC}`, `LDM SP!,{..,PC}`, `LDR PC,[SP],#n` |
| `Svc`, `Trap` | supervisor call (falls through), `BKPT` |

`terminates()` is true only for an unconditional instruction that ends the straight line. `writes_pc` marks every instruction that can set PC.

Covered: ARMv6K ARM (data processing, multiplies including the DSP ones, UMAAL, SMLAD family, SMMUL family, USAD8, saturating, PKH, SEL, SSAT/USAT, SXT/UXT and accumulate forms, REV, parallel add/subtract, LDREX/STREX B/H/D, CLREX, SWP, LDRD/STRD, LDM/STM, SRS/RFE, CPS, SETEND, MRS/MSR, PLD, hints, SVC, BKPT, CLZ, BLX/BXJ), CP15 and generic coprocessor transfers, VFPv2 (arithmetic, compare, conversions, core transfers, FPSCR/FPEXC/FPSID, VLDR/VSTR, VLDM/VSTM including the FLDMX form), and Thumb-1 with the ARMv6 additions (CPS, SETEND, SXT/UXT, REV, BKPT, BLX Rm, NOP/YIELD/WFE/WFI/SEV) and the BL/BLX pair as one 4-byte instruction. ARMv6K has no IT block and no other 32-bit Thumb encoding: those decode as undefined, as do ARMv6T2/ARMv7 instructions (MOVW, MOVT, BFI, UBFX, LDRHT...) and encodings with should-be-zero fields set. Doubles accept D16-D31 because the runtime library of some executables contains code that saves them (the registers do not exist on VFPv2).

## Function discovery

Recursive descent from the entry point, one *transaction* per speculative function so that a guess that reaches an undecodable word, the middle of another instruction, or data is rolled back completely:

1. **Descent**: direct branches and calls (state from the instruction: BLX switches, `BX`/`LDR PC` with a literal, Thumb `BX PC`), conditional execution, literal-pool words marked as data, `mov lr,pc` / `add lr,pc,#n` before an indirect branch or branch treated as a call (the continuation is reached), complementary conditional exits (`bxeq lr; bxne lr`) ending the path, returns through a copy of LR.
2. **Jump tables** (ARMv6 has no `TBB`): `ldrls pc,[pc,Rx,lsl #2]` (words, Thumb by the low bit), `addls pc,pc,Rx,lsl #2` (branch table), and a base register loaded from a literal or `adr` with `ldr Rt,[Rb,Rx,lsl #2]` before `bx/mov pc,Rt`. The count comes from the `cmp Rx,#N` and its HI/LS/CS/CC condition; unbounded tables are scanned while entries look like code pointers. Anything else is reported, never guessed.
3. **Speculative functions** (strict walk, rolled back on failure): literal-pool words and words in ro/data that point into the executable segment; for ARM, literal-pool and data pointers need only a plausible boundary (the word before is data, unseen or ends a path; a literal-pool pointer must also point at an unconditional instruction, which keeps pool words that are addresses of other pool words out), Thumb pointers need a `push {..,lr}` prologue; then unreached `stmdb sp!,{..,lr}` / Thumb `push {r4-r7,lr}` / `mov ip,sp` starts. Jump-table words are case labels, not function pointers. A direct call followed by data is a call that does not return (or consumes inline data): it ends the path without failing the guess.
4. **Static constructor lists** (`--no-data` switches them off): a loop that calls `[Rb] + Rb` for every word between two PC-relative bounds (`ldr Rt,[Rb]; add lr,pc,#4; add Rt,Rt,Rb; mov pc,Rt; add Rb,Rb,#4; cmp Rb,Rc; bne`, the bounds set up as `add Rb,pc,Rx` with `Rx` a literal) gives every word's target as a function (origin `init-table`) and marks the words as data. Without it the constructors are reachable only through the table, and the generated code stops at the first one.
5. **Leaf scan**: leaf functions that nothing references directly (methods called through relative-offset tables or constructor/destructor pointers built at run time) have no prologue. An unreached word-aligned address that follows data or an instruction ending a path, with an unconditional first instruction, is tried as a function with a strict walk that refuses any call (a call that does not return would glue the next function on). Origin `leaf-scan`.
6. The passes repeat until nothing changes.

Indirect branches whose target register comes from a load (`ldr Rx,[Rn,..]`, virtual calls, threaded dispatch) or follows a frame tear-down are counted apart from the unresolved ones.

## Code generation

```
arm11-gen <image> <out-dir> [--namespace NAME] [--partition N] [--insns-per-file N] [--track-pc] [--no-comments]
```

Loads `<image>` like `arm11-analyze`, runs the analysis and writes into `<out-dir>`:

| file | content |
| --- | --- |
| `arm11_decls.hpp` | the prototype of every function and `NAME::program` |
| `arm11_gen_NNNN.cpp` | the functions, about `--insns-per-file` instructions (default 6000) per file |
| `arm11_program.cpp` | the function table (sorted by `address | thumb`), the entry point, the text range, the SHA-256 of the decompressed `.code` |
| `main.cpp` | `int main(argc, argv) { return arm11host::run(argc, argv, NAME::program); }` |
| `CMakeLists.txt` | builds `3ds-run`: `cmake -S <out-dir> -B <build> -DARM11_ROOT=<this directory>` (`-DARM11_GEN_OPT=-O0` for a quick build; the default is `-O1`) |

The output is deterministic and compiles warning-free with `-Wall -Wextra`. **It is a translation of the executable you gave it: keep it out of version control and do not distribute it.** The decisions behind the output are in [ADR 0002](../docs/adr/0002-arm11-generated-code-model.md); in short:

- one C++ function per analysed function over `arm11rt::Cpu&`, every instruction a block of calls into the inline semantics of `arm11rt/ops.hpp` with constant operands;
- condition codes as `if`, flags as `Cpu` fields, shifter carry-out for the flag-setting logical operations, PC reads as constants, interworking on BX/BLX/`LDR PC`/`LDM` with PC;
- `bl`/`blx` and the idiom `mov lr,pc; mov pc,Rn` (also `bx`, `ldr pc`, `b`) as calls, returns as C++ returns, indirect branches through the runtime dispatcher with a check for "this is a return through a copy of LR";
- jump tables resolved by the analysis as `switch`, addresses the analysis did not reach as stubs that fault with the address;
- LDM/STM in the four modes with write-back, LDREX/STREX/CLREX (B, H, D), SWP, saturating and media instructions (Q flag, GE flags, SEL, PKH, SXT/UXT and the accumulate forms, REV, parallel add/subtract, SMLAD family, SMMUL family, USAD8), VFPv2 scalar arithmetic, compare, conversion, register transfers and VLDR/VSTR/VLDM/VSTM, `mrs`/`msr` of the flags, CP15 thread registers and barriers, SVC as a runtime call.

## Runtime (arm11rt)

Static library, `include/arm11rt/` and `runtime/`. `Cpu` (registers, flags, VFP, `tls` = CP15 `c13,c0,3`, `tpidrurw` = `c13,c0,2`, exclusive monitor, the guest call stack of return addresses, poll budget), `Memory` (a 4 GiB map in 4 KiB pages with separate read and write page tables, so a store to the text segment or to an unmapped page is a `Fault`), `System` (function table lookup, SVC handler table of `std::function`, `trace`, `stop`, `poll_hook`), the dispatcher (`call`, `icall_key`, `tail_key`, `is_return`), and the instruction semantics. A guest error (data abort, undefined instruction, call to an address that is not a recompiled function, unimplemented SVC, BKPT, unsupported privileged instruction) is an `arm11rt::Fault` whose message has the thread, registers and the guest call stack.

Memory map of the process (3dbrew "Memory layout"), built by the host from the ExHeader: text, ro, data (with bss) at their addresses with their permissions, the main stack ending at `0x10000000`, heap at `0x08000000`, linear heap at `0x14000000` (both through `svcControlMemory`), configuration memory `0x1FF80000` (read-only, zero except application memory type and size), shared page `0x1FF81000`, thread local storage slots of 0x200 bytes from `0x1FF82000` (command buffer at `+0x80`).

## 3ds-run

```
3ds-run <image> [--partition N] [--trace] [--lenient] [--timeout SECONDS]
```

Built from the generated project (above). Loads the same plain NCSD/NCCH the code was generated from (refuses another executable: the SHA-256 of `.code` is checked), maps the segments, runs the entry point on a host thread with `r0..r15 = 0`, `sp = 0x10000000`. `--trace` logs every SVC with its arguments and results and every function entry (stderr, a lot); `--lenient` logs an unimplemented SVC (`svc 0x38 (GetResourceLimit) is not implemented (answered with an error): r0=...`) and answers it with result `0xD8E007ED` so that the title goes on, to see how far it gets; `--timeout` stops the process after that long (status 124). Exit status: the code of `svcExitProcess`; 124 timeout; 70 guest fault; 2 usage or load error. Guest text from `svcOutputDebugString` goes to stdout, everything else to stderr.

SVCs implemented (arguments and results as the 3dbrew register tables): `ControlMemory` (commit, free, protect; heap and linear heap), `QueryMemory`, `ExitProcess`, `CreateThread` (a host thread per guest thread, own TLS slot), `ExitThread`, `SleepThread`, `CreateMutex`, `ReleaseMutex`, `CreateSemaphore`, `ReleaseSemaphore`, `CreateEvent` (one-shot, sticky, pulse), `SignalEvent`, `ClearEvent`, `CreateAddressArbiter`, `ArbitrateAddress` (signal, wait-if-less-than, decrement-and-wait, with and without timeout), `GetResourceLimit` (the current process only), `GetResourceLimitLimitValues`, `GetResourceLimitCurrentValues` (the limits are the host's choice, 64 MiB commit and generous object counts; the current values are real: bytes committed, live threads, live handles of each kind), `DuplicateHandle`, `CloseHandle`, `WaitSynchronization1`, `WaitSynchronizationN` (any and all), `GetSystemTick` (host clock scaled to 268.111856 MHz), `GetThreadId`, `OutputDebugString`, `Break`, `ConnectToPort`, `SendSyncRequest`. Every other SVC is a fault that names it and prints `r0-r4` (or is answered with an error under `--lenient`).

Services are **not** emulated. `ConnectToPort("srv:")` succeeds and `srv:RegisterClient` is acknowledged so that a title goes on to ask for services by name; everything else is reported and refused:

- `svcConnectToPort` of any other name: `3ds-run: service not implemented: <name> (svcConnectToPort)` and result `0xD88007FA`;
- `svcSendSyncRequest` on the `srv:` session (other than RegisterClient), reported with the command header and the request words: `service not implemented: srv: GetServiceHandle "fs:USER" (svcSendSyncRequest) command header 00050100 (command 0x0005, 4 normal + 0 translate words): ...`, and the reply in the command buffer carries result `0xD88007FA`.

That log is the to-do list for service HLE: run the title, read which services it asks for, in order.

## Tests

`ctest` runs, besides the front end tests:

- `arm11_e2e_cases`: `tests/e2e_cases.txt` holds 408 small functions (one instruction family each, assembled with llvm-mc: data processing with every shift form and condition, multiplies, DSP and media, saturation, parallel arithmetic, loads and stores in every addressing mode, LDM/STM, exclusives, status register, VFP, Thumb) and 3 599 cases with inputs and the expected registers, flags and memory. The test generates C++ for all of them, compiles it with `-Wall -Wextra -Werror`, runs every case in a fresh process and compares; registers and flags not listed in a case must be unchanged.
- `arm11_e2e_flow`: assembled programs (`tests/flow_programs.s`) for control flow with hand-worked results: loops, calls, recursion, the `mov lr,pc` idiom with register, memory, `bx` and direct-branch targets, `blx`, Thumb loops and ARM/Thumb calls both ways, the three jump table shapes, tail calls (direct, through a copy of LR, through a pointer), fall-through between functions, conditional returns and calls, SVC dispatch, CP15 thread registers and barriers, poll points, and the fatal errors (call to a non-function, BKPT, data after a non-returning call). Run twice: default options, and many small translation units with `--track-pc`.
- `arm11_host_*`: `arm11-gen` and the host library end to end on synthetic NCCH images (`tests/host_programs/*.s`): debug output, tick, sleep, ControlMemory/QueryMemory, mutex, semaphore, event, handles, TLS; three threads incrementing one word with LDREX/STREX; the address arbiter; the `srv:` and `ac:u` log; an unimplemented SVC, with and without `--lenient`; `--timeout` on an endless loop; a call to an unknown address; refusal of another executable.
- `arm11_gen_cli`: `arm11-gen` usage, refusals, `--namespace`, output files, and the generated CMake project built and run.

**Cross-check against a reference.** `tests/reference/reference.py` records and re-checks the expected values of `e2e_cases.txt` in Unicorn (QEMU's ARM1176 model, ARMv6K + VFPv2) and re-assembles every encoding with llvm-mc (`reference.py check` reports 0 mismatches). It is not run in CI (it needs `pip install unicorn` and LLVM): the committed file carries the recorded values. `tests/reference/make_cases.py` writes the source of the case file; `assemble_flow.py` assembles the `.s` programs into the `.inc` files the tests include. Where the reference and the ARM Architecture Reference Manual differ the generated code follows the manual and the case is left out (QEMU sets Q in SMLAD when the sum of the two products alone overflows; the manual only when the total does); `yield`, FPEXC access and `sev` are refused by Unicorn in user mode and are tested by hand in the flow programs or not at all. Behaviour that Unicorn cannot show (CP15 thread registers, SVC, calls) is covered by the hand-worked tests above.

## Glossary

- **Image**: the process as loaded: text, ro and data (with bss) at the ExHeader addresses.
- **Executable segment**: the text region; the only region function discovery walks.
- **Head / interior**: the first halfword of a decoded instruction (ARM or Thumb) versus a halfword inside it. A path that lands on an interior or on a head of the other instruction set is an *overlap*.
- **Pool word**: data in the executable segment, found through `ldr Rd,[pc,#n]` or a table. A path that reaches one is *data reached*.
- **Stop**: the end of a path that is not a return, unconditional branch or trap: undecodable word, data reached, overlap, or leaving the segment. `after_call` marks a stop reached by falling through a direct call.
- **Origin**: why a function is known: entry, call, literal pool, data pointer, prologue scan, init table, leaf scan.
- **Speculative function**: a candidate from a pointer or a prologue; accepted only if its whole closure decodes without a stop (calls that do not return excepted).
- **Rejected**: a refused candidate with its first problem.
- **LR call idiom**: `mov lr,pc` or `add lr,pc,#n` right before a branch that sets LR to the next instruction. `Analysis::lr_calls` lists the branch sites.
- **Function key**: the address of a function with bit 0 set for Thumb; what the function table and the dispatcher are indexed by.
- **Node**: one instruction, stub or function-to-function transfer of a function being generated; the generator walks the nodes reachable from the entry.
- **Stub**: a node for an address the analysis marked as data, never reached, or that does not decode; the generated code faults there with the address.
- **Frame**: one entry of `Cpu::ra`, the return address (LR value) of a guest call; an indirect branch to the current frame's return address is a return.
- **Poll point**: function entry and backward branch; where `--timeout` and `--trace` take effect.
- **Fault**: the host exception that reports a guest error (`arm11rt::Fault`).

## Limits

- Only plain NCCH. No CIA, 3DSX, ELF, RomFS, no ACI parsing beyond the program id, no New3DS-only ExHeader flags.
- No Thumb-2 and no NEON (neither exists in ARMv6K). VFP short-vector mode (FPSCR LEN/STRIDE) is decoded as scalar; code that uses it needs the runtime to honour FPSCR.
- Discovery finds what control flow, literal pools, data pointers, static constructor lists and prologues reveal.  Code reached only by arithmetic on addresses, leaf functions never referenced, and replicated library routines with computed jumps (`add pc,Rn,Rm` offsets, `movle pc,Rn` over a PC-relative table) stay unresolved and are listed.
- Calls that do not return and call inline data after them are recognised only when the data is unreachable as code or already marked as a pool.
- A fall-through into data after a `nop` (a weak-symbol thunk) is not recognised and decodes a few data words as instructions.
- The ARM idiom `mov lr,pc; mov pc,Rn` is resolved by the analysis, not by the decoder; the decoder reports the `mov pc,Rn` as `IndirectBranch`. The analysis exports the sites in `Analysis::lr_calls`. `svc 3` and `svc 9` (ExitProcess, ExitThread) end a path: what follows is data or another function.

Code generation and runtime:

- A function returns to its C++ caller. Code that returns by other means (`setjmp`/`longjmp`, coroutines on LR, a stack unwound by hand) is not supported; an indirect branch to an address that is not a recompiled function entry is a fault naming the address. There is no interpreter fallback, so every function the analysis missed (see `--unresolved`, `--gaps`) shows up as such a fault at run time.
- VFP: rounding to nearest (conversions honour FPSCR RMODE), flush-to-zero and default-NaN mode are not emulated, short-vector mode (FPSCR LEN/STRIDE) is refused, the cumulative exception flags come from the host FPU (underflow is detected after rounding on x86, before on ARM), `vmrs` of FPSID/FPINST is refused.
- LDREX/STREX: host compare-and-swap on the loaded value; ABA goes unnoticed. Exclusive and SWP accesses must be aligned.
- Privileged instructions (`cps`, `srs`, `rfe`, `msr`/`mrs` of SPSR, S-bit PC writes, CP15 forms other than the thread registers and barriers) are faults, not emulated. `LDRT`/`STRT` and `LDM ^` behave as the plain forms; there is one mode.
- No flush of the instruction cache is needed or emulated (barriers and cache maintenance are a host memory fence).
- The host is Linux/POSIX with GCC or Clang (uses `mmap`, `__atomic` builtins, `__int128`).

3ds-run:

- One process, no scheduler: guest priorities and processor ids are ignored, threads are host threads that run in parallel. Handle values, result codes of error paths other than those named in the source, and the `WaitSynchronizationN` wait-all index are approximations of the kernel's. No timers, address arbiters, shared memory blocks, `MapMemory`, process or resource limit objects, and no `svcSendSyncRequest` to anything but the `srv:` stub.
- The configuration page is zero except the application memory type and size (64 MiB); the shared page is zero. A title that reads the firmware or kernel version gets 0.
- Memory limits of the application are not enforced (the heap and linear heap are unbounded).
- Initial registers are all zero: the real loader passes none that this host knows of.

## What the next phase needs (services, GPU, audio)

- Service HLE for what the title asks (run `3ds-run` and read the `service not implemented` lines: the next phase's to-do list), starting with `srv:` itself (GetServiceHandle, notifications), `fs:USER` (RomFS and save data through the host file system), `apt:`, `hid:`, `gsp::Gpu`, `cfg:`, `ac:`, `dsp::DSP`, as they appear.
- The memory blocks the services hand out (shared memory for `hid:`, `gsp::Gpu` and `dsp::DSP`) and the address arbiter (`svcArbitrateAddress`, used by lock implementations), timers, `svcDuplicateHandle`.
- GPU: the PICA200 command processor and shaders (a host graphics API behind GSP), the LCD framebuffers; audio: the DSP.
- Missed functions: an interpreter fallback or more discovery for the dispatcher faults the analysis leaves.
