# tools

to-recomp/tools

Recompilation tools we write ourselves, such as a 65816 static recompiler for the SNES. Tools we only fork keep their original name and live as separate forks in the organization.

## Tools

- [`sdk-identify/`](sdk-identify/): names Dolphin SDK functions of a stripped GameCube DOL (Python).
- [`arm11/`](arm11/): ARM11 (ARMv6K, VFPv2) tooling for Nintendo 3DS static recompilation: container reader, ARM/Thumb decoder and disassembler, function discovery (`arm11-analyze`), C++ code generator (`arm11-gen`), runtime library (`arm11rt`) and a minimal host (`3ds-run`) (C++17, CMake). Decision records: [`docs/adr/0001-arm11-front-end.md`](docs/adr/0001-arm11-front-end.md), [`docs/adr/0002-arm11-generated-code-model.md`](docs/adr/0002-arm11-generated-code-model.md).

Not affiliated with or endorsed by Bandai Namco Entertainment, Sony Interactive Entertainment, Nintendo or any game publisher or developer. This project contains no game files; you bring your own copy of the game.

## AI assistance

This project is developed with the help of AI coding assistants (large language models). A large part of the code, tests, documentation and issues is written by AI agents; the maintainer directs the work and reviews it. The result can still contain mistakes: check what matters to you before relying on it. Generated code is under the same licence as the rest of the repository.

License: GPL v3 (`LICENSE`). Contributions: `CONTRIBUTING.md`.
