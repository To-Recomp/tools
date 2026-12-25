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

Windows (Visual Studio 2022 or Build Tools, from a Developer prompt; `-DARM11_FETCH_SDL=ON` downloads and builds SDL3 when it is not installed):

```
cmake -S arm11 -B build
cmake --build build --config Release -j 4
ctest --test-dir build -C Release --output-on-failure
```

The tests that build the generated code (`arm11_e2e_*`, `arm11_host_*`, `arm11_gen_cli`) run on Linux and Windows with the compiler CMake chose (GCC, Clang, MSVC; warnings are errors): `arm11_e2e_*` build the generated code with a throwaway CMake project (`tests/e2e_util.hpp`) and talk to the result over its standard input and output (fork and pipes on POSIX, `CreateProcess` and pipes on Windows); `arm11_host_*` generate and build their 3ds-run when the tests are built (targets `host_prog_<name>`) and run it on the synthetic image.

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
5a. **Offset tables**: `sub Rb,pc,#n; ldr Rt,[Rb,Rx,lsl #2]; add pc,Rb,Rt` (signed offsets from the table's own address, as codecs write them): every entry that lands on code is a function (origin `offset-table`), the table words are data.
5. **Gap pointers**: an unreached word inside the executable segment that holds the address of unreached code (function pointer cells kept between functions, read through a pointer to the cell) is tried as a function (origin `gap-pointer`, strict walk). 
6. **Leaf scan**: leaf functions that nothing references directly (methods called through relative-offset tables or constructor/destructor pointers built at run time) have no prologue. An unreached word-aligned address that follows data or an instruction ending a path, with an unconditional first instruction, is tried as a function with a strict walk that refuses any call (a call that does not return would glue the next function on). Origin `leaf-scan`.
7. The passes repeat until nothing changes.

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

SVCs implemented (arguments and results as the 3dbrew register tables): `ControlMemory` (commit, free, protect; heap and linear heap), `QueryMemory`, `ExitProcess`, `CreateThread` (a host thread per guest thread, own TLS slot), `ExitThread`, `SleepThread`, `CreateMutex`, `ReleaseMutex`, `CreateSemaphore`, `ReleaseSemaphore`, `CreateEvent` (one-shot, sticky, pulse), `SignalEvent`, `ClearEvent`, `CreateTimer`, `SetTimer`, `CancelTimer`, `ClearTimer` (one-shot and sticky; a pulse timer behaves as one-shot; expiry is noticed by waiters within 1 ms), `GetProcessId`, `CreateAddressArbiter`, `ArbitrateAddress` (signal, wait-if-less-than, decrement-and-wait, with and without timeout), `GetResourceLimit` (the current process only), `GetResourceLimitLimitValues`, `GetResourceLimitCurrentValues` (the limits are the host's choice, 64 MiB commit and generous object counts; the current values are real: bytes committed, live threads, live handles of each kind), `DuplicateHandle`, `CloseHandle`, `WaitSynchronization1`, `WaitSynchronizationN` (any and all), `GetSystemTick` (host clock scaled to 268.111856 MHz), `GetThreadId`, `OutputDebugString`, `Break`, `ConnectToPort`, `SendSyncRequest`. Every other SVC is a fault that names it and prints `r0-r4` (or is answered with an error under `--lenient`).

Services are answered by `ctrhle` (below). `svcConnectToPort` serves `srv:` and `err:f`; any other port name is `3ds-run: service not implemented: <name> (svcConnectToPort)` with result `0xD88007FA`. `--save-dir DIR` is the host directory of the save-data archive; `--trace` also logs every IPC request and reply. At exit 3ds-run logs `hle: summary ...`: the services and commands the title requested, in the order of their first request, with counts. Exit status 71: the title called `err:f ThrowFatalError`.

## Service HLE (ctrhle)

`hle/`, a library that knows neither the runtime nor a game: it talks to the process through the `Env` interface (guest memory, kernel objects, events) and is driven in the tests by synthetic IPC command buffers. Command ids and parameters follow the 3dbrew pages of each service. `Hle::handle_request` reads the command buffer at TLS+0x80, dispatches by command id and writes the reply; an unknown command is logged and answered with `0xD900182F` (invalid command header); the first request of every command is logged.

| service | what is real | what is not |
| --- | --- | --- |
| `srv:` | RegisterClient (required before GetServiceHandle, else `0xD8E06406`), GetServiceHandle with name length (`0xD9006405`) and embedded NUL (`0xD9006407`) checks, the title's service access list (`Title::allowed_services`), EnableNotification semaphore, Subscribe/Unsubscribe/ReceiveNotification/PublishToSubscriber, IsServiceRegistered | RegisterService/RegisterPort. A service that does not exist here (`soc:U`, `nwm::*`, `news:*`, ...) answers `0xD8E06406` and logs `service unavailable` |
| `APT:U/S/A` | GetLockHandle, Initialize (notification and resume events), Enable, Receive/GlanceParameter, SendParameter to itself, InquireNotification, NotifyToWait, CPU time limit, startup argument, PrepareToCloseApplication/CloseApplication; the state machine Idle, Initialized, Enabled (Wakeup parameter queued, resume event signalled), Running (Wakeup received), Closing | library/system applets, jumps, sleep, shared font (answers not supported), AppletUtility (undocumented: input logged, output zero) |
| `err:f` | ThrowFatalError: the error (type, result with level/summary/module/description, pc, message or exception registers) is logged and the process stops, exit status 71 | the error screen |
| `fs:USER` | Initialize, OpenFile, OpenFileDirectly, OpenArchive, CloseArchive, file Read/Write/GetSize/SetSize/Flush/Close; archive SelfNCCH: RomFS (level 3 of the IVFC image, as fs shows it) and ExeFS files from the player's plain NCCH; archive SaveData (`hle/src/save_archive.hpp`): a host directory (`--save-dir`: `formatted` holds the format, `files/` the tree), unformatted until FormatSaveData or FormatThisUserSaveData (`0xC8A04554`, "not formatted"), GetFormatInfo, CreateFile (fixed size), DeleteFile, RenameFile, CreateDirectory, DeleteDirectory (empty only), DeleteDirectoryRecursively, RenameDirectory, OpenDirectory with FSDir Read/Close (entries of 0x228 bytes: UTF-16 name, 8.3 name, directory flag, size), OpenFile modes (read 1, write 2, create 4: a missing file is made with create only, neither read nor write is refused, read needs the read flag, write the write flag), GetFreeBytes, ControlArchive action 0 (commit), a capacity from the ExHeader's save data size (files take whole blocks; a create, write or SetSize past it answers `0xC86044D2` not enough space); a write past a file's end grows it | no rollback of uncommitted changes (every write reaches the host file at once; commit only checks the archive is there), the directory and file counts of the format are stored and reported, not enforced, timestamps, every other archive (`0xC8804465` not mounted; SDMC `0xC8804482` media not found) |
| `hid:USER` | GetIPCHandles, the shared memory block (3dbrew "HID Shared Memory"): pad ring (held, pressed, released, circle pad, keys 28-31 from the circle pad position), touch ring (pixel and raw entries), accelerometer and gyroscope rings (sampled once enabled), five events; EnableAccelerometer/Gyroscope, GetGyroscopeLowRawToDpsCoefficient and CalibrateParam, GetSoundVolume. One update per display frame | input comes from `ctrhle::Input` (`Hle::set_input`, `InputMixer` merges sources); motion is zero unless a source sets it; the debug pad (retail units have none) and the 3D slider (0.0) are not written |
| `gsp::Gpu` | AcquireRight/ReleaseRight, RegisterInterruptRelayQueue with the shared memory, TriggerCmdReqQueue, FlushDataCache, WriteHWRegs/ReadHWRegs (a register file), SetBufferSwap, PDC0/PDC1 at 60 Hz, framebuffer info per screen; every GX command runs on the PICA200 model (below) and raises its completion interrupt at once | no cache model, no asynchronous GPU timing, the right eye is not read |
| `cfg:u` | region from the product code, language, a few config blocks (country, language, EULA, sound output mode, the stereo display settings `0x00050005` that a title divides by), system model | other blocks answer an error; the console-unique hash is derived from the program id |
| `ptm:u`, `ac:u`, `ndm:u` | battery full, charger in, shell open; no network connection; nothing to suspend | |
| `dsp::DSP` | the DSP model (`hle/include/ctrhle/dsp_model.hpp`, below): audio pipe protocol (initialize, shutdown, wake up, sleep with the firmware's reply delay), the 15-structure table of both double-buffered regions, a frame every 4.889 ms (pipe interrupt), source bookkeeping, binary pipe codec handshake, interrupt events, DSP-to-ARM register 0 | no DSP code runs (LoadComponent only reports "loaded"), nothing is decoded or mixed: the final mix and intermediate mixes stay silent, AAC decode requests on the binary pipe are served by the decoder below, AAC encode requests are answered with an error, semaphores only keep their bits |
| `y2r:u` | every command of libctru's wrapper: formats, rotation, block alignment, dithering flags, line width and lines, coefficients (four standard sets), alpha, the plane/receive buffers with transfer unit and gap, `SetConversionParams`, the transfer-end event, and the conversion itself (`ctrhle/y2r.hpp`: all five input formats, four output formats, rotation per 8-line strip, lines or 8x8 blocks), done in one go at StartConversion | dithering is stored but not applied; the conversion finishes instantly (no busy time); `PingProcess` answers 0 |

Results follow the 3dbrew error code layout (`mk_result`). Tests: `test_hle` (every service through synthetic command buffers, 3ds-run end to end in `arm11_host_hle_*`).

## PICA200 GPU (software)

`hle/include/ctrhle/pica.hpp`, `pica_shader.hpp`, `png.hpp`: project-agnostic, physical addresses through `PhysicalMemory`. Implemented: the command list interpreter (byte masks, consecutive writes, nested buffers), the vertex pipeline (attribute loaders, formats, fixed attributes, index buffers), the shader interpreter (the full instruction set of 3dbrew including EMIT/SETEMIT, uniforms, relative addressing, call/if/loop, results rounded to the 24-bit register format), the geometry shader stage (point, variable-primitive and fixed-primitive input modes, the unit's own register bank, shared code while VSH_COM_MODE is 0, winding flag), primitive assembly (list, strip, fan, shader), near-plane clipping, viewport, a rasterizer with perspective-correct attributes, three texture units (nearest and bilinear filtering, mipmaps with level of detail from the coordinate gradients, RGBA8 .. A4, ETC1/ETC1A4, wrap modes, border), six texture environment stages with the combiner buffer, alpha/stencil/depth tests (D16/D24/D24S8), blending, logic ops, write masks, tiled colour and depth targets, GX MemoryFill, DisplayTransfer (all formats, flip, crop, scaling, tiled/linear) and TextureCopy, LCD framebuffer readback and a PNG writer. `3ds-run --screenshot N FILE` writes `FILE-top.png` and `FILE-bottom.png` N seconds after the start; `--peek ADDR N` logs guest words; at a timeout `3ds-run` dumps every thread (last SVC, objects waited on, guest call chain) and the address arbiter waiters; `--trace` also logs every draw.

**Not implemented** (each logged once with a count in the exit summary): fragment lighting, procedural textures, gas and shadow rendering, cube/projective texture types (drawn as 2D), user clip planes, GPU timing (the vertex cache is a per-draw cache of distinct indices, not the hardware's FIFO) and the 4/8/4-deep call/if/loop stack limits. The rounding mode of the 24-bit float and the mip level choice (nearest = round to nearest level) are inferred, not confirmed on hardware. Primitive mode 3 ("shader") without a geometry shader in use is a plain triangle list; real geometry shader input modes have only been exercised by hand-assembled programs in unit tests, no title run has used one. ETC1 byte order and the Rec.601 constants follow public emulator documentation and are checked only by unit tests, not against hardware.

### Speed

A draw is shaded in three stages, none of which makes the image depend on the number of threads (`test_pica_scenes` compares random scenes at 0 and 5 worker threads, byte for byte, and `bench_pica scene` measures them; `--gpu-threads N`, default the host's cores up to 8 less one):

1. **Vertices**: the vertex shader runs once per *distinct* index of the draw (as the console's vertex cache does), every vertex from clear registers, on the thread pool for large draws.
2. **Setup**: culling, bounding box and fill rule per triangle, in draw order, on the calling thread; the triangles are collected, not shaded.
3. **Pixels**: the triangles are binned into 32x32 tiles of the target and each tile is shaded by one thread, its triangles in draw order. The register state a fragment reads (combiner stages, blend, depth, stencil, masks) is decoded once per draw; without an alpha test the depth and stencil tests run before the textures are sampled and the combiners run, and only the texture units a combiner stage reads are sampled.

### Debugging aids

`3ds-run` options for finding why a frame is wrong (all stderr, none of them changes the run):

- the exit summary and every `--screenshot` print `gpu fate`: where every draw, triangle and fragment went, each counted under one reason (draws: empty, no render target, bad buffer, assembled; triangles: non-finite coordinates, clipped away, degenerate, culled, outside the screen or scissor, covering no pixel, drawn; fragments: excluded by the scissor, alpha test, stencil, depth, colour write mask, written, of which black). A scene that draws nothing shows up as "non-finite" or "outside" instead of a black screen with no explanation;
- `--gpu-draws AT N` logs the next N draws from AT seconds on (render target, viewport, depth range, cull, texture, blend, depth test, texenv, the first vertices after the vertex shader, and the draw's own fate line); `--gpu-dump-dir DIR` also writes the render target as `DIR/draw-NNNNNN.png` after every logged draw that wrote pixels (a frame's build-up, one image per draw; stored as the GPU holds it: rotated by 90 degrees);
- `--trap-invalid AT N` logs the next N invalid VFP operations (a NaN made from numbers: `0/0`, `0*inf`, `inf-inf`, `sqrt(-x)`) with the thread, the operands and the guest call chain: the first place a NaN enters a game's own float code;
- `--gpu-threads N` sets the number of worker threads of the GPU model (default: the host's cores up to 8, less one; 0 = single thread). The image does not depend on it.
- `--peek ADDR N` also takes `*ADDR+OFF` (the words at the pointer stored at ADDR); `--dump ADDR LEN FILE` writes guest memory at the end.

Threads: guest threads run one at a time on the one application core (the baton in `host/src/kernel.hpp`), switching when a thread sleeps, waits, is inside a service call (the service runs on other cores of the console, and the GPU model draws a whole command list there) or at a slow poll; `--parallel` restores true parallel execution. `ArbitrateAddress` compares and decrements the guest word atomically against the guest's own LDREX/STREX; a plain read and write leaked a title's lock for ever. An object that several threads wait for (WaitSynchronization on an event, semaphore, mutex or timer) goes to the waiter of the highest priority, equal priorities in the order they began to wait, and `ArbitrateAddress` signal wakes its waiters the same way (as the kernel does; the host used to wake all of them and let the first to take the lock win, or wake in arrival order). Releasing a semaphore past its maximum answers `0xE0E01BFD` (out of range).

## PICA200 GPU (host backend, OpenGL)

`--gpu auto|software|gl` chooses the backend below the register file (`ctrhle::pica::GpuBackend`, ADR [0006](../docs/adr/0006-host-gpu-backend.md)). **`auto` is the default**: the OpenGL backend when the run has a `--window` and an OpenGL 3.3 core context can be made, the software model otherwise (no window, no SDL3 in the build, no context): one line on stderr says which and why (`3ds-run: --gpu auto: using the software renderer: no window (--window)`). A window that cannot get an OpenGL context is replaced by one for the software model. `software` is the reference and always available; `gl` is explicit: without a context (or without SDL3) it is an error and exits 2, with or without `--window` (without a window the backend draws into a hidden one). `--gpu-compare` keeps `software` as the drawing backend unless `--gpu` says otherwise. `gl` runs the PICA200 on OpenGL 3.3 core through SDL3 (built when CMake finds SDL3; `3ds-run --gpu gl` without it says so and exits 2): a draw's vertex program is translated to GLSL (`hle/include/ctrhle/pica_glsl.hpp`, pure functions: `test_pica_glsl` checks the generated text without a GPU), the fragment pipeline is generated per combination of combiner stages, alpha test, fog and depth mode, and the render targets are host textures bound to guest addresses that are written back to guest memory only when something can read it (a screenshot, a DMA or transfer from it, `FlushDataCache`/`InvalidateDataCache` over it). With `--window` the two screens are drawn by the backend straight from the display transfer's host image (no CPU copy of the frame; the layout and scale of the window as before); without it the backend has a hidden window of its own (`SDL_VIDEODRIVER=offscreen` needs no display server). A draw the host path cannot make (a geometry shader, a vertex program with a backward jump or a recursive call) is drawn by the software model on the same memory and logged once per reason; the exit summary adds a `gl:` line (draws on the host, by the software model, write-backs by reason, uploads, programs compiled, the features the draws used).

Not implemented, as in the software model and logged the same way: fragment lighting, procedural textures, gas and shadow modes, texture types other than 2D, wrap modes 4 to 7.

- `--gpu-compare DIR` (`ctrhle/pica_shadow.hpp`): verification on a real title. The chosen backend (normally `software`) draws as usual; the OpenGL backend draws the same commands beside it into an overlay of memory that the title never sees, and after every display transfer the two LCD images are compared byte by byte (equal, within 2, within 8, further off); the totals are logged at the end and the frames that differ most are written to DIR as PNGs (software, host, difference x8; `-`: none).
- `--window-screenshot N FILE` (with `--window`): what the window shows N seconds (or `300f`: frames, the GX display transfers the title has issued) after the start; the log line says the second and frame it was taken at, as a PNG (with `gl`, the pixels before the swap).
- `CTRHLE_GL_DEBUG=1`: `glGetError` after every operation of the backend (a round trip each; a debugging aid).

Tests (`ctest`): `arm11_pica_glsl` (text, always), `arm11_pica_gl` and `arm11_window_gl` (they need a context: CTest sets `SDL_VIDEODRIVER=offscreen`; exit code 77 = skipped when there is none; both also pass on Mesa's llvmpipe with `LIBGL_ALWAYS_SOFTWARE=1`).

## DSP model

`DspModel` (`ctrhle/dsp_model.hpp`) is what an application expects of the DSP firmware, from the public documentation (3dbrew "DSP Services", the structure layout of the Citra family): it is **not** the firmware and no DSP binary is read. DSP memory is 0x80000 bytes at `0x1FF00000`; the application-visible data is two regions of 0x8000 bytes at `+0x50000` and `+0x70000` (DSP word address `0x8000 + offset / 2`, the second region `| 0x10000`). The audio pipe answers an *initialize* with the count (15) and the DSP word address of each structure in this order: frame counter (the last `u16` of a region), source configuration (24 x 192 bytes), source status (24 x 12), ADPCM coefficients, DSP configuration, DSP status, final mix, intermediate mix, compressor, debug, surround filters and IIRs. The title converts each address (and the second region's) with `ConvertProcessAddressFromDspDram` (30 calls), writes configuration into one region and raises that region's frame counter; every audio frame (160 samples at 32 728.5 Hz = 1 310 720 ticks) the model reads the region with the higher counter (wraparound handled), clears the dirty flags it consumed, advances every enabled source by `160 * rate` samples through its buffer queue (embedded buffer, four queued buffers, loops, reset and partial reset, play position, sync count) and writes the status (enabled, current/last buffer id, position, sync count) into the other region, then signals the audio pipe interrupt. Shutdown and sleep take effect at the next frame and are answered two and three frames later with interrupt 0, as the firmware does. The binary pipe takes the 32-byte AAC codec messages: initialize, shutdown and the state commands are echoed with result 0; decode/encode requests are answered with result 1.

Source playback follows the Citra family's observed firmware behaviour: a source consumes `rate x 160` input samples per frame whatever the sample format (buffer lengths are in samples); the buffers of the four queue slots and the embedded buffer are played **in order of their id** (serial number arithmetic), not of arrival, because an application hands the embedded buffer and the slots over in different frames; the play position that comes with an embedded buffer is where that buffer starts (it does not rewind the buffer being played); only a buffer that came through the queue slots raises "current buffer id changed"; a source that runs out of buffers is disabled and reports buffer id 0, the one it finished in "last buffer id". The DSP has its own lock (`dsp_mu_`): the other services run under one lock and the GPU model draws a command list under it, which used to hold the audio frames back for the length of a frame and starve the application's audio thread. A title that tracks its queue by buffer ids treats an id it does not know as "everything queued is finished"; a queue that is wrong by more than its ring size makes it hand over more and more, until its movie demuxer has no memory left. **The current-buffer notification is kept for the application**: "current buffer id changed" stays in the status until the application has finished a frame of its own (its frame counter moved), and it names the buffer that plays then. The title frees the buffers it handed over only when that notification comes (the ring of its wave-buffer nodes is reused afterwards); a one-frame flag that the next frame overwrote, because the application was late, left a node queued, the title queued it again and its audio thread walked a list that ran into itself for ever (the stall of the field scene after about six minutes). The exit summary says how often the application finished a frame and how many notifications were kept (measured with the audio frames on the same thread as the display interrupts, before they got their own: the application had finished a frame after 71 000 of 164 000 audio frames, 10 900 notifications were kept, and the stall did not occur in 800 s; without the rule it occurred in each of three runs of 560 to 900 s). The display interrupts (60 Hz) and the audio frames run on two host threads, so a long GPU draw does not delay the audio clock; an audio clock more than 8 frames late goes on from now instead of making the frames up in a burst.

**AAC** (binary pipe, pipe 3; 3dbrew "DSP AAC Decoder"): a 32-byte message holds codec `u16` (1 decode AAC, 2 encode AAC), command `u16` (0 init, 1 decode/encode, 2 shutdown, 3 load state, 4 save state), result `u32` and 24 bytes of parameters. A decode request carries the physical address and size of ADTS data and the physical addresses for the PCM16 of channel 0 and channel 1; the reply carries the sampling rate as an enum (0 48000, 1 44100, 2 32000, 3 24000, 4 22050, 5 16000, 6 12000, 7 11025, 8 8000), the channel count, the request's size and the samples decoded per channel. The model decodes every ADTS frame in the data with `ctrhle::aac::Decoder` (`ctrhle/aac.hpp`, [ADR 0005](../docs/adr/0005-aac-decoder.md)), keeps the decoder's overlap from request to request, forgets it at init and at the audio pipe's initialize, and writes the PCM through `DspModel::write_physical` (served whether or not an audio sink is attached). A request that decodes nothing (not ADTS, a feature the decoder lacks, an address outside memory, a sampling rate the enum lacks) is answered with result 1 and counted (`aac_errors()`, `describe()`); AAC encoding is answered with result 1.

**Audio** (only with a sink: `3ds-run --wav FILE` or `--audio`, `--window` implies it): the sources are decoded (PCM8, PCM16, DSP-ADPCM with the coefficients and history the application sets), resampled linearly by the rate multiplier (as many input samples per frame as the bookkeeping consumes), and mixed into stereo with the mix 0 front gains; buffer chains and loops follow the queue. The 160 stereo pairs per audio frame go to the sink at 32 728 Hz (`Hle::set_audio_sink`): a WAV writer (header kept current, so a killed run leaves a valid file) and an SDL3 audio stream that never holds more than 250 ms. **Not implemented**: the simple and biquad filters, the polyphase table (played as linear), mixes 1 and 2 (delay and reverb), the rear channels, master volume, the compressor, the surround filters, AAC. The title stalled in front of this for 10-20 s because the first version never produced frames and put the frame counter where the title owns it.

## Input and window

`3ds-run` takes input from the command line and, with `--window`, from a window:

- `--press KEY AT DURATION`, `--stick X Y AT DURATION` (circle pad -156..156, y up) and `--touch X Y AT DURATION` (bottom screen pixel, 0..319 x 0..239) hold the input for DURATION seconds from AT seconds after the start (`InputScript`, `host/include/arm11host/frontend.hpp`).
- `--script FILE` reads the same events from a text file (repeatable, merged with the options): one event per line, `press KEY AT DURATION`, `stick X Y AT DURATION` or `touch X Y AT DURATION`, optionally followed by `every PERIOD until END` (repeats from AT at PERIOD seconds while the start is not after END); `#` starts a comment. Times are seconds of wall clock since the start of the run (the title is paced by the speed of the model, so a script is timed against the machine it was written on: tap a key repeatedly rather than once). A malformed line is refused with its number. The format knows nothing about a game; the scripts for a title belong with that title's configuration.
- `--control FILE` reads live input from FILE as it grows, for driving a title by hand: `echo "press A 0.3" >> FILE`. A duration in frames (`press A 27f`) starts the input a few frames from now and the run prints the accepted line as a script line with its frame (`control: press A 1003f 27f`), so a hand-driven session can be copied into a `--script` file that replays the same on any machine. Lines: `press KEY DURATION`, `stick X Y DURATION`, `touch X Y DURATION` (held from now), `shot FILE` (with `--window`: a PNG of the next frame; with `--gpu gl` the pixels before the swap), `play FILE` (a script written in frames, started now), `stats`, `quit`, and three guest-memory aids for finding out how a title keeps its state: `peek ADDR WORDS` (log guest words), `poke ADDR VALUE` (write one 32-bit word: a debugging aid that changes the run, e.g. to set a story flag or a map number; it is not replayable from a frame script, so say so wherever a result depends on it) and `dump ADDR BYTES FILE` (write guest memory to a file; two dumps of different states, diffed, show where a flag lives; keep the files out of version control, they are game data). `peek` and `waitmem` also take `*ADDR+OFF` (the word at the pointer stored at ADDR, plus OFF: a global that points to an object, then a field), and the control file can **wait**: `wait 600f` holds the file for a number of frames (or seconds), `waitmem ADDR|*ADDR+OFF VALUE TIMEOUT [quit]` holds it until the guest word equals VALUE (a milestone such as "the map index is the courtyard"), and when TIMEOUT passes it logs `waitmem TIMEOUT` with the word's value, and with `quit` ends the run with exit status 4 (`--window` runs). `watch ADDR|*ADDR+OFF` logs every change of a word with its frame (`watch *0x4f5578+0x3dc: 0x00000049 at frame 120311`). The inputs already started go on while the file waits, and `play FILE` after a wait starts a frame script from the moment the milestone was reached: a control file of `waitmem` and `play` lines is a **flow** that replays on a machine of any speed, where a plain frame script drifts (loads and battles take another number of frames). Numbers take `0x` or decimal. `#` comments; a bad line is logged and skipped. It is a source of its own in `InputMixer`, merged with scripts and the window. (`parse_control_line` in `host/src/frontend.cpp`, tested in `test_frontend`.)
- `--window [SCALE]` opens the two screens (top 400x240 above bottom 320x240) in an SDL3 window (`host/include/arm11host/window.hpp`; built when CMake finds SDL3, `-DARM11_SDL=OFF` to skip it). Keyboard: arrow keys circle pad, `T F G H` D-pad, `A S Z X` = A B X Y, `Q W` = L R, `1 2` = ZL ZR, Enter = Start, Backspace = Select. Game controller: left stick circle pad (radial dead zone 0.15), D-pad, buttons by position on the pad (east A, south B, north X, west Y), shoulders L R, triggers ZL ZR, Start, Back = Select; the controller never moves a pointer, it drives the game's own selection. Mouse: the left button touches the bottom screen under the pointer; a drag that leaves the screen holds the edge. Ctrl+Escape or closing the window ends the run.
- `--dump-aac FILE` appends the ADTS data of every AAC decode request on the DSP binary pipe to FILE (a debugging aid: the file is the title's audio, keep it out of version control; `ffprobe` and `ffmpeg` read it as it is).
- `--speed X` (up to 16) runs the display and DSP clocks X times faster than the console: a fast-forward for scripted test runs (`--mute`: the audio is out of pace). Game logic follows the display clock, so a title plays faster in wall time; loads and other host-time costs do not shrink, so a frame script written at speed 1 can drift at a higher speed (use a flow with `waitmem`).
- `--wav FILE` writes the DSP's final mix as a 16-bit stereo 32 728 Hz WAV file; `--audio` plays it (SDL3), `--window` plays it too unless `--mute`.
- Sources are merged by `ctrhle::InputMixer` (keys OR-ed, the larger circle pad deflection, the touch of the highest source, motion summed), so a script and a window can be used together.

## Tests

`ctest` runs, besides the front end tests:

- `arm11_audio`: the WAV writer (header, sizes, a cut-short file stays valid) and the SDL audio stream on the dummy driver. `arm11_dsp` also covers the decoders (PCM8/16, ADPCM against an independent encoder) and the mix (rate, gains, stereo, clipping, buffer chains, loops, ADPCM source).
- `arm11_frontend`, `arm11_window`: the script over time, the screen layout and touch mapping, the controller model; the SDL window on the dummy video driver with synthetic keyboard, game controller and mouse events (only when SDL3 is found).

- `arm11_pica_scenes`: random scenes (`tests/pica_scene.hpp`: indexed meshes of small and large triangles, up to three texture units in several formats, wrap modes and filters, combiner stages, blending, logic ops, alpha/depth/stencil tests, fog, scissor, culling, D16/D24/D24S8) drawn with no and with five worker threads: target memory and statistics must match, and the vertex cache must have saved shader runs.
- `arm11_pica_glsl`, `arm11_pica_gl`, `arm11_window_gl`: the PICA to GLSL translation as text; the host backend against the software model on hand-built scenes (byte-identical or within the tolerances written in the test), random scenes, display transfers, lazy write-back, the software fallback, the shadow, every vertex instruction family and control structure against the interpreter; the window's pixels against the LCD image from memory.
- `arm11_pica_shader`, `arm11_pica_gpu`: every shader instruction family, float formats, control flow; pixel codecs, tiling, fills, transfers, ETC1, a triangle through a complete command list, PNG.
- `arm11_aac`: the AAC-LC decoder against a reference of the standard's formulas, on streams a small encoder in the test builds (every spectral codebook and escape lengths, all 13 sampling rates, both window shapes, start/short/stop sequences with every grouping, pulses, TNS in all coefficient forms and both directions, M/S, intensity, noise substitution energy, skipped elements, refusals) and the DSP binary pipe's decode request (response layout, two frames per request, history across requests, init, stereo, failures).
- `arm11_dsp`, `arm11_y2r`: the DSP model (pipe protocol, timing of shutdown/sleep, region choice with wraparound, source queue/loop/reset bookkeeping, binary pipe) and the Y2R conversion (formula, plane layouts, output formats, pixel order for linear, 8x8, 180/90/270).
- `arm11_e2e_cases`: `tests/e2e_cases.txt` holds 408 small functions (one instruction family each, assembled with llvm-mc: data processing with every shift form and condition, multiplies, DSP and media, saturation, parallel arithmetic, loads and stores in every addressing mode, LDM/STM, exclusives, status register, VFP, Thumb) and 3 599 cases with inputs and the expected registers, flags and memory. The test generates C++ for all of them, compiles it with `-Wall -Wextra -Werror`, runs every case in a fresh process and compares; registers and flags not listed in a case must be unchanged.
- `arm11_e2e_flow`: assembled programs (`tests/flow_programs.s`) for control flow with hand-worked results: loops, calls, recursion, the `mov lr,pc` idiom with register, memory, `bx` and direct-branch targets, `blx`, Thumb loops and ARM/Thumb calls both ways, the three jump table shapes, tail calls (direct, through a copy of LR, through a pointer), fall-through between functions, conditional returns and calls, SVC dispatch, CP15 thread registers and barriers, poll points, and the fatal errors (call to a non-function, BKPT, data after a non-returning call). Run twice: default options, and many small translation units with `--track-pc`.
- `arm11_host_*` (`wake_order`: who a semaphore release and an arbiter signal wake, by priority; `arbiter`; `threads`; `syscore`; ...): `arm11-gen` and the host library end to end on synthetic NCCH images (`tests/host_programs/*.s`): debug output, tick, sleep, ControlMemory/QueryMemory, mutex, semaphore, event, handles, TLS; three threads incrementing one word with LDREX/STREX; the address arbiter; the `srv:` and `ac:u` log; an unimplemented SVC, with and without `--lenient`; `--timeout` on an endless loop; a call to an unknown address; refusal of another executable.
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
- No Thumb-2 and no NEON (neither exists in ARMv6K). VFP short-vector mode (FPSCR LEN/STRIDE) is decoded as scalar; the generated code honours FPSCR at run time (`vfp_vector`).
- Discovery finds what control flow, literal pools, data pointers, static constructor lists and prologues reveal.  Code reached only by arithmetic on addresses, leaf functions never referenced, and replicated library routines with computed jumps (`add pc,Rn,Rm` offsets, `movle pc,Rn` over a PC-relative table) stay unresolved and are listed.
- Calls that do not return and call inline data after them are recognised only when the data is unreachable as code or already marked as a pool.
- A fall-through into data after a `nop` (a weak-symbol thunk) is not recognised and decodes a few data words as instructions.
- The ARM idiom `mov lr,pc; mov pc,Rn` is resolved by the analysis, not by the decoder; the decoder reports the `mov pc,Rn` as `IndirectBranch`. The analysis exports the sites in `Analysis::lr_calls`. `svc 3` and `svc 9` (ExitProcess, ExitThread) end a path: what follows is data or another function.

Code generation and runtime:

- A function returns to its C++ caller. Code that returns by other means (`setjmp`/`longjmp`, coroutines on LR, a stack unwound by hand) is not supported; an indirect branch to an address that is not a recompiled function entry is a fault naming the address. Functions that use LR as data (shared code that returns through an LR set inside the function, a callee that pops its return address) are emitted as regions with architectural control flow (ADR 0004). There is no interpreter fallback, so every function the analysis missed (see `--unresolved`, `--gaps`) shows up as such a fault at run time.
- VFP: rounding to nearest (conversions honour FPSCR RMODE), flush-to-zero and default-NaN mode are not emulated, short vectors (FPSCR LEN/STRIDE) are supported for the data-processing and copy instructions (the reference model QEMU takes STRIDE=0b11 as 4, so the stride-2 form has no recorded case), the cumulative exception flags come from the host FPU (underflow is detected after rounding on x86, before on ARM), `vmrs` of FPSID/FPINST is refused.
- LDREX/STREX: host compare-and-swap on the loaded value; ABA goes unnoticed. Exclusive and SWP accesses must be aligned.
- Privileged instructions (`cps`, `srs`, `rfe`, `msr`/`mrs` of SPSR, S-bit PC writes, CP15 forms other than the thread registers and barriers) are faults, not emulated. `LDRT`/`STRT` and `LDM ^` behave as the plain forms; there is one mode.
- No flush of the instruction cache is needed or emulated (barriers and cache maintenance are a host memory fence).
- The host is Linux or Windows (x86-64) with GCC, Clang or MSVC. What differs between systems is in `include/arm11rt/platform.hpp` and `runtime/platform.cpp` (virtual memory, aligned blocks, the atomics on guest memory, branch hints); the rest is C++17 (`std::thread`, `std::atomic`, `std::filesystem`). Windows: the executables embed a manifest that makes the process code page UTF-8 (Windows 10 1903 or later), and the save archive closes a file stream before it deletes or moves the file (Windows cannot). Not tried: macOS, 32-bit hosts, big-endian hosts.

3ds-run:

- One process, no scheduler: guest priorities and processor ids are ignored, threads are host threads that run in parallel. Handle values, result codes of error paths other than those named in the source, and the `WaitSynchronizationN` wait-all index are approximations of the kernel's. No `MapMemory` or process objects; shared memory blocks are only those the services hand out (`svcMapMemoryBlock`).
- The configuration page is zero except the application memory type and size (64 MiB); the shared page is zero. A title that reads the firmware or kernel version gets 0.
- Memory limits of the application are not enforced (the heap and linear heap are unbounded).
- Initial registers are all zero: the real loader passes none that this host knows of.

## What the next phase needs (GPU, audio)

- GPU: done in software (the reference) and on OpenGL (ADR 0006); open: fragment lighting, procedural textures, gas and shadow modes, the geometry stage on the host, upscaling, Vulkan.
- Audio: AAC decoding is done (ADR 0005); the mixing gaps are listed under DSP model.
- The services the title asks next (run `3ds-run` and read `hle: first request` / `service unavailable` lines).
- Missed functions: there is still no interpreter fallback (ADR 0003, 0004); a dispatcher fault names the address.
