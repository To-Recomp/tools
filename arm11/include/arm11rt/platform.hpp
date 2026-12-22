// SPDX-License-Identifier: GPL-3.0-or-later
// arm11rt: the operating system and compiler specifics of the runtime and of 3ds-run behind one small interface, so that the rest of
// the code is plain C++17 (std::thread, std::atomic, std::filesystem) and builds with GCC, Clang and MSVC, on Linux and Windows:
//  - branch hints and the printf format attribute,
//  - anonymous zero-filled virtual memory (the guest page tables and the guest's own memory) and page-aligned blocks,
//  - sequentially consistent atomics on raw guest memory (the exclusive monitor and the arbiter work on bytes the runtime does not own as
//    std::atomic objects).
// On Linux and macOS the functions are the calls the runtime always made (mmap with MAP_NORESERVE, posix_memalign, the __atomic builtins).
#pragma once
#include <cstddef>
#include <cstdint>

#if defined(__GNUC__) || defined(__clang__)
#define ARM11_LIKELY(x) __builtin_expect(!!(x), 1)
#define ARM11_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define ARM11_PRINTF_LIKE(fmt, first) __attribute__((format(printf, fmt, first)))
#else
#define ARM11_LIKELY(x) (x)
#define ARM11_UNLIKELY(x) (x)
#define ARM11_PRINTF_LIKE(fmt, first)
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define ARM11_MSVC_ATOMICS 1
#endif

namespace arm11rt::plat {

// Read/write memory of `bytes`, zero-filled, committed lazily where the system allows it. nullptr when the system refuses.
void* reserve_zeroed(size_t bytes);
// Gives back what reserve_zeroed returned (`bytes` as given there).
void release(void* p, size_t bytes);

// Makes the pages of [p, p + bytes) (page aligned, inside one reserve_zeroed block) zero-filled again and lets the system take the memory back.
void discard(void* p, size_t bytes);

// `bytes` of zero-filled memory aligned to `align` (a power of two, at least sizeof(void*)); nullptr when the system refuses.
void* alloc_aligned_zeroed(size_t align, size_t bytes);
void free_aligned(void* p);

#ifdef ARM11_MSVC_ATOMICS
namespace detail {
template <class T> inline T cas(T* p, T expected, T desired) {
    if constexpr (sizeof(T) == 1) return T(_InterlockedCompareExchange8(reinterpret_cast<char*>(p), char(desired), char(expected)));
    else if constexpr (sizeof(T) == 2) return T(_InterlockedCompareExchange16(reinterpret_cast<short*>(p), short(desired), short(expected)));
    else if constexpr (sizeof(T) == 4) return T(_InterlockedCompareExchange(reinterpret_cast<long*>(p), long(desired), long(expected)));
    else return T(_InterlockedCompareExchange64(reinterpret_cast<__int64*>(p), __int64(desired), __int64(expected)));
}
template <class T> inline T xchg(T* p, T v) {
    if constexpr (sizeof(T) == 1) return T(_InterlockedExchange8(reinterpret_cast<char*>(p), char(v)));
    else if constexpr (sizeof(T) == 2) return T(_InterlockedExchange16(reinterpret_cast<short*>(p), short(v)));
    else if constexpr (sizeof(T) == 4) return T(_InterlockedExchange(reinterpret_cast<long*>(p), long(v)));
    else return T(_InterlockedExchange64(reinterpret_cast<__int64*>(p), __int64(v)));
}
}  // namespace detail
#endif

// 1, 2, 4 or 8 byte unsigned T at a naturally aligned address; all sequentially consistent.
template <class T> inline T atomic_load(T* p) {
#ifdef ARM11_MSVC_ATOMICS
    return detail::cas<T>(p, T(0), T(0));
#else
    return __atomic_load_n(p, __ATOMIC_SEQ_CST);
#endif
}

// Compare and swap; on failure `expected` receives the value found (as __atomic_compare_exchange_n does).
template <class T> inline bool atomic_cas(T* p, T& expected, T desired) {
#ifdef ARM11_MSVC_ATOMICS
    const T found = detail::cas<T>(p, expected, desired);
    if (found == expected) return true;
    expected = found;
    return false;
#else
    return __atomic_compare_exchange_n(p, &expected, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
#endif
}

template <class T> inline T atomic_exchange(T* p, T v) {
#ifdef ARM11_MSVC_ATOMICS
    return detail::xchg<T>(p, v);
#else
    return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);
#endif
}

}  // namespace arm11rt::plat
