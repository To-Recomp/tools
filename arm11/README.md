# arm11

ARM11 front end for static recompilation of Nintendo 3DS games: container reader, ARM/Thumb decoder and disassembler, function discovery, and the `arm11-analyze` command line. Project-agnostic: it knows the ARMv6K + VFPv2 architecture and the plain 3DS containers, no game.

Status: front end only. Code generation and the 3DS runtime (SVC and service HLE, GPU) do not exist yet; the decoder keeps what they will need (see [Decoder](#decoder)).

C++17, no dependencies. Plain (decrypted) content only: **there is no decryption code here and there never will be.** An NCCH whose NoCrypto flag is not set is refused with a message asking for decrypted content produced by third-party tools on your own machine.

## Build and test

```
cmake -S arm11 -B /var/tmp/arm11-build
cmake --build /var/tmp/arm11-build -j4
ctest --test-dir /var/tmp/arm11-build --output-on-failure
```

Tests use synthetic images only: hand-worked and independently assembled encodings, an LZ round trip against a reference compressor written in the test, NCSD/NCCH/ExeFS parsing on images the tests build, hand-assembled programs for function discovery, and the CLI on a synthetic `.3ds`. No game data is needed or stored.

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
3. **Speculative functions** (strict walk, rolled back on failure): literal-pool words and words in ro/data that point into the executable segment; for ARM, data pointers need only a plausible boundary (the word before is data, unseen or ends a path), Thumb and literal-pool pointers need a `push {..,lr}` prologue; then unreached `stmdb sp!,{..,lr}` / Thumb `push {r4-r7,lr}` / `mov ip,sp` starts. Jump-table words are case labels, not function pointers. A direct call followed by data is a call that does not return (or consumes inline data): it ends the path without failing the guess.
4. The passes repeat until nothing changes.

Indirect branches whose target register comes from a load (`ldr Rx,[Rn,..]`, virtual calls, threaded dispatch) or follows a frame tear-down are counted apart from the unresolved ones.

## Glossary

- **Image**: the process as loaded: text, ro and data (with bss) at the ExHeader addresses.
- **Executable segment**: the text region; the only region function discovery walks.
- **Head / interior**: the first halfword of a decoded instruction (ARM or Thumb) versus a halfword inside it. A path that lands on an interior or on a head of the other instruction set is an *overlap*.
- **Pool word**: data in the executable segment, found through `ldr Rd,[pc,#n]` or a table. A path that reaches one is *data reached*.
- **Stop**: the end of a path that is not a return, unconditional branch or trap: undecodable word, data reached, overlap, or leaving the segment. `after_call` marks a stop reached by falling through a direct call.
- **Origin**: why a function is known: entry, call, literal pool, data pointer, prologue scan.
- **Speculative function**: a candidate from a pointer or a prologue; accepted only if its whole closure decodes without a stop (calls that do not return excepted).
- **Rejected**: a refused candidate with its first problem.
- **LR call idiom**: `mov lr,pc` or `add lr,pc,#n` right before a branch that sets LR to the next instruction.

## Limits

- Only plain NCCH. No CIA, 3DSX, ELF, RomFS, no ACI parsing beyond the program id, no New3DS-only ExHeader flags.
- No Thumb-2 and no NEON (neither exists in ARMv6K). VFP short-vector mode (FPSCR LEN/STRIDE) is decoded as scalar; code that uses it needs the runtime to honour FPSCR.
- Discovery finds what control flow, literal pools, data pointers and prologues reveal. Code reached only by arithmetic on addresses, leaf functions never referenced, and replicated library routines with computed jumps (`add pc,Rn,Rm` offsets, `movle pc,Rn` over a PC-relative table) stay unresolved and are listed.
- Calls that do not return and call inline data after them are recognised only when the data is unreachable as code or already marked as a pool.
- A fall-through into data after a `nop` (a weak-symbol thunk) is not recognised and decodes a few data words as instructions.
- The ARM idiom `mov lr,pc; mov pc,Rn` is resolved by the analysis, not by the decoder; the decoder reports the `mov pc,Rn` as `IndirectBranch`.

## What the next phase needs

- Code generation: per-instruction semantics from `Insn` (it carries every field), flag-setting and condition semantics, shifter carry-out, PC reads (`addr + 8` ARM, `addr + 4` Thumb), interworking on branch and on loads to PC, the LR call idiom as a fused call, jump tables from `Analysis::tables`, a decision for functions the analysis missed (a fallback interpreter or a dispatcher over `Analysis::functions`).
- Runtime: SVC dispatch (`Analysis::svc` lists the numbers reached), the thread-local storage pointer read with `mrc p15,0,Rt,c13,c0,3` (command buffers), barriers and cache maintenance (`mcr p15` forms listed by `--svc`), service HLE, memory layout from the ExHeader (heap, linear heap, stack size), exclusive monitor for LDREX/STREX, VFPv2 state.
