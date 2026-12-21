# 0003: Service HLE as a library behind an environment interface; no interpreter fallback

Status: accepted

## Context

A title that runs under `3ds-run` talks to the system modules over IPC (`srv:`, APT, fs, gsp, hid, dsp ...). The services are project-agnostic and documented on 3dbrew; the runtime must not depend on them, and they must be testable without a title.

## Decision

1. `ctrhle` is a separate library. It sees the process only through `ctrhle::Env` (guest memory, creating and signalling events, semaphores, mutexes and shared memory, sessions, process exit, log). `arm11host::Kernel` implements `Env`; the tests implement it with flat memory and a handle table and drive each service with synthetic command buffers.
2. A service is a `TableService`: command id to handler, header counts as documented. Unknown commands are logged and answered `0xD900182F`; each first request is logged, and the host prints the ordered request list at exit. That list is the to-do list of the next service.
3. What is not implemented is said so by the result code: services that do not exist answer as "access denied" (`srv:`), archives that are not provided answer "not mounted" or "media not found", GX commands are logged and acknowledged but not executed (the missing part is named in the README table). Nothing succeeds with made-up data except where a table in the README says "stub" (dsp::DSP) or "fixed value" (cfg hash, fs free bytes).
4. Services that need time (display interrupts, input) run on one 60 Hz host thread started by `Hle`; all service state sits behind one mutex.
5. Missed functions: discovery gets a *leaf scan* (unreferenced, call-free functions after a function end or pool, strict walk, rolled back on failure). Calls are refused in that walk because a call that does not return would glue the next function on. The interpreter fallback stays rejected: a miss is a clear fault with the address, and the remaining misses (functions reached only through computed addresses) are found by running the title.

## Consequences

- Adding a service is one file plus tests; the runtime does not change.
- Handles, result codes outside 3dbrew's tables, and the APT applet manager are approximations of the system's; see the README table.
- Running the title is non-deterministic in thread timing; the request list was identical over repeated runs and across US, EU and JP.

## Amendment: one application core

Guest threads run one at a time (a baton handed over when a thread sleeps, waits or is preempted at a slow poll), not truly in parallel, and `ArbitrateAddress` updates the guest word atomically. Titles are written for one core with a priority scheduler; the baton is first-come-first-served and ignores priorities. `--parallel` restores the old behaviour.
