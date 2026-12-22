// SPDX-License-Identifier: GPL-3.0-or-later
#include "arm11rt/platform.hpp"

#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <malloc.h>
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace arm11rt::plat {

#ifdef _WIN32

// VirtualAlloc hands out zero-filled pages, committed on first touch only as far as the commit charge goes: the guest's 1 GiB-wide
// tables are small, and the guest's own blocks are the size the guest asked for.
void* reserve_zeroed(size_t bytes) { return VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); }

void release(void* p, size_t) { VirtualFree(p, 0, MEM_RELEASE); }

// Decommitted and committed again, the pages come back zero-filled and the physical memory is returned in between.
void discard(void* p, size_t bytes) {
    if (VirtualFree(p, bytes, MEM_DECOMMIT)) VirtualAlloc(p, bytes, MEM_COMMIT, PAGE_READWRITE);
    else std::memset(p, 0, bytes);
}

void* alloc_aligned_zeroed(size_t align, size_t bytes) {
    void* p = _aligned_malloc(bytes, align);
    if (p) std::memset(p, 0, bytes);
    return p;
}

void free_aligned(void* p) { _aligned_free(p); }

#else

void* reserve_zeroed(size_t bytes) {
    void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
}

void release(void* p, size_t bytes) { munmap(p, bytes); }

void discard(void* p, size_t bytes) { madvise(p, bytes, MADV_DONTNEED); }

void* alloc_aligned_zeroed(size_t align, size_t bytes) {
    void* p = nullptr;
    if (posix_memalign(&p, align, bytes) != 0) return nullptr;
    std::memset(p, 0, bytes);
    return p;
}

void free_aligned(void* p) { std::free(p); }

#endif

}  // namespace arm11rt::plat
