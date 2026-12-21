# 0001: ARM11 front end as a library with a structured decoder

Status: accepted

## Context

The Tales of the Abyss 3DS release (and later 3DS games) need a static-recompilation front end for the ARM11 (ARMv6K, VFPv2). The collection already has PS2 and GameCube front ends of the same shape; the 3DS one must be reusable by every 3DS project. Constraints from the collection: nothing game-derived in git, no decryption code or keys, players supply decrypted content.

## Decision

- **Location and language**: `tools/arm11/`, C++17 library plus the `arm11-analyze` CLI, CMake and ctest, as the PS2 tools are.
- **Input**: plain NCSD/NCCH only. An NCCH without the NoCrypto flag is refused with a pointer to third-party decryption tools. The container reader takes a `Source` (file or memory), so the 2 GiB cartridge image is never read whole and tests use synthetic images.
- **Decoder output is a structure, not text.** `Insn` carries operation, condition, operands and a control-flow class (`Next`, `Branch`, `Call`, `IndirectBranch`, `IndirectCall`, `Return`, `Svc`, `Trap`) with the target and its instruction set; the disassembler only formats it. Code generation will consume the same structure.
- **ARMv6K strictly.** ARMv6T2/ARMv7 encodings, Thumb-2, IT blocks, and encodings with should-be-zero fields set decode as undefined. Garbage therefore fails to decode early, which is what makes speculative discovery safe. Two deliberate extensions: D16-D31 operands (runtime code that saves them exists) and the FLDMX/FSTMX form.
- **Discovery by transactions.** A speculative function (literal-pool or data pointer, prologue) is walked in a journaled mode; any undecodable word, data word, overlap with another instruction or leaving the segment rolls the whole closure back. The committed walk records the same events as *stops* instead, so the statistics say exactly what control flow reached.
- **Idioms live in the analysis.** `mov lr,pc` before an indirect branch, returns through a copy of LR, complementary conditional exits and jump-table shapes are recognised in `analysis.cpp`, from the instruction ring of the current path, not in the decoder: the decoder stays a pure function of one word.
- **Hashes, not extracted files.** `info` prints SHA-256 of `.code` (as stored and decompressed) so executables are compared without writing them out; ExeFS file hashes are verified as an integrity check. SHA-256 is implemented here (it is not a cipher or key).
- **Verification.** Synthetic tests only in git. The decoder was cross-checked outside the repository against an independent assembler/disassembler (llvm-mc, Capstone) over every Thumb halfword, millions of random ARM words and a real executable, and the hand-worked tables in the tests use encodings from that assembler.

## Consequences

- Another front end for a different ARM core would reuse the container-free parts (decoder, analysis) by providing an `Image`.
- The decoder does not resolve call idioms; code generation must use the analysis result (or repeat its pattern) rather than the instruction flow alone.
- Anything discovery cannot see (code reached by arithmetic on addresses) needs a runtime fallback in the code generator's design; the analysis lists what it could not resolve.
