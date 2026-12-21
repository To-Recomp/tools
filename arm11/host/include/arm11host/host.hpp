// SPDX-License-Identifier: GPL-3.0-or-later
// 3ds-run: the minimal host of generated code. Loads a plain NCCH, maps its segments at the ExHeader addresses, implements a small
// honest set of SVCs and runs the entry point on a host thread. No GPU, no audio, no service emulation.
#pragma once
#include "arm11rt/cpu.hpp"

namespace arm11host {

// 3ds-run <image> [--partition N] [--trace] [--lenient] [--timeout SECONDS]
// Exit status: the process exit code from svcExitProcess; 124 on timeout; 70 on a guest fault; 2 on usage or load errors.
int run(int argc, char** argv, const arm11rt::Program& program);

const char* svc_name(unsigned number);

}  // namespace arm11host
