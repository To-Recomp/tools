// SPDX-License-Identifier: GPL-3.0-or-later
#include <sys/mman.h>

#include <algorithm>
#include <cstring>

#include "arm11rt/cpu.hpp"

namespace arm11rt {
namespace {

void* reserve(size_t bytes) {
    void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) throw std::runtime_error("arm11rt: cannot reserve the guest page tables");
    return p;
}

constexpr uint8_t kMapped = 0x80;
constexpr uint8_t kExternal = 0x20;  // the page is host memory owned by someone else (a shared memory block)

bool span_ok(uint32_t addr, uint32_t size) { return uint64_t(addr) + size <= (uint64_t(1) << 32); }

}  // namespace

Memory::Memory() {
    rd_ = static_cast<uint8_t**>(reserve(sizeof(uint8_t*) * kPageCount));
    wr_ = static_cast<uint8_t**>(reserve(sizeof(uint8_t*) * kPageCount));
    host_ = static_cast<uint8_t**>(reserve(sizeof(uint8_t*) * kPageCount));
    perm_ = static_cast<uint8_t*>(reserve(kPageCount));
    state_ = static_cast<uint32_t*>(reserve(sizeof(uint32_t) * kPageCount));
}

Memory::~Memory() {
    for (auto& b : blocks_) munmap(b.first, b.second);
    munmap(rd_, sizeof(uint8_t*) * kPageCount);
    munmap(wr_, sizeof(uint8_t*) * kPageCount);
    munmap(host_, sizeof(uint8_t*) * kPageCount);
    munmap(perm_, kPageCount);
    munmap(state_, sizeof(uint32_t) * kPageCount);
}

void Memory::set_perm_locked(uint32_t page, uint8_t perm) {
    perm_[page] = uint8_t((perm & 7) | kMapped | (perm_[page] & kExternal));
    rd_[page] = (perm & PermR) ? host_[page] : nullptr;
    wr_[page] = (perm & PermW) ? host_[page] : nullptr;
}

bool Memory::map(uint32_t addr, uint32_t size, uint8_t perm, uint32_t state) {
    if (!size || (addr & (kPageSize - 1)) || !span_ok(addr, size)) return false;
    size = (size + kPageSize - 1) & ~(kPageSize - 1);
    if (!span_ok(addr, size)) return false;
    std::lock_guard<std::mutex> g(mu_);
    const uint32_t first = addr >> kPageShift, n = size >> kPageShift;
    for (uint32_t i = 0; i < n; i++)
        if (perm_[first + i] & kMapped) return false;
    void* block = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (block == MAP_FAILED) return false;
    blocks_.emplace_back(block, size);
    for (uint32_t i = 0; i < n; i++) {
        host_[first + i] = static_cast<uint8_t*>(block) + size_t(i) * kPageSize;
        state_[first + i] = state;
        set_perm_locked(first + i, perm);
    }
    return true;
}

bool Memory::map_external(uint32_t addr, uint8_t* host, uint32_t size, uint8_t perm, uint32_t state) {
    if (!size || !host || (addr & (kPageSize - 1)) || !span_ok(addr, size)) return false;
    size = (size + kPageSize - 1) & ~(kPageSize - 1);
    if (!span_ok(addr, size)) return false;
    std::lock_guard<std::mutex> g(mu_);
    const uint32_t first = addr >> kPageShift, n = size >> kPageShift;
    for (uint32_t i = 0; i < n; i++)
        if (perm_[first + i] & kMapped) return false;
    for (uint32_t i = 0; i < n; i++) {
        host_[first + i] = host + size_t(i) * kPageSize;
        state_[first + i] = state;
        perm_[first + i] = kExternal;
        set_perm_locked(first + i, perm);
    }
    return true;
}

bool Memory::unmap(uint32_t addr, uint32_t size) {
    if ((addr & (kPageSize - 1)) || !span_ok(addr, size)) return false;
    size = (size + kPageSize - 1) & ~(kPageSize - 1);
    std::lock_guard<std::mutex> g(mu_);
    const uint32_t first = addr >> kPageShift, n = size >> kPageShift;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t p = first + i;
        if (!(perm_[p] & kMapped)) continue;
        if (!(perm_[p] & kExternal)) madvise(host_[p], kPageSize, MADV_DONTNEED);  // zero-filled again if the host block is ever reused; the OS reclaims it now
        rd_[p] = wr_[p] = host_[p] = nullptr;
        perm_[p] = 0;
        state_[p] = 0;
    }
    return true;
}

bool Memory::protect(uint32_t addr, uint32_t size, uint8_t perm) {
    if ((addr & (kPageSize - 1)) || !span_ok(addr, size)) return false;
    size = (size + kPageSize - 1) & ~(kPageSize - 1);
    std::lock_guard<std::mutex> g(mu_);
    const uint32_t first = addr >> kPageShift, n = size >> kPageShift;
    for (uint32_t i = 0; i < n; i++)
        if (!(perm_[first + i] & kMapped)) return false;
    for (uint32_t i = 0; i < n; i++) set_perm_locked(first + i, perm);
    return true;
}

bool Memory::is_mapped(uint32_t addr) const { return perm_[addr >> kPageShift] & kMapped; }

bool Memory::range_mapped(uint32_t addr, uint32_t size) const {
    if (!size) return true;
    if (!span_ok(addr, size)) return false;
    for (uint64_t p = addr >> kPageShift; p <= (uint64_t(addr) + size - 1) >> kPageShift; p++)
        if (!(perm_[p] & kMapped)) return false;
    return true;
}

bool Memory::range_free(uint32_t addr, uint32_t size) const {
    if (!size) return true;
    if (!span_ok(addr, size)) return false;
    for (uint64_t p = addr >> kPageShift; p <= (uint64_t(addr) + size - 1) >> kPageShift; p++)
        if (perm_[p] & kMapped) return false;
    return true;
}

MemInfo Memory::query(uint32_t addr) const {
    const uint32_t page = addr >> kPageShift;
    const bool mapped = perm_[page] & kMapped;
    auto same = [&](uint32_t q) {
        if (mapped) return perm_[q] == perm_[page] && state_[q] == state_[page];
        return !(perm_[q] & kMapped);
    };
    uint32_t lo = page, hi = page;
    while (lo > 0 && same(lo - 1)) lo--;
    while (hi + 1 < kPageCount && same(hi + 1)) hi++;
    MemInfo m;
    m.base = lo << kPageShift;
    m.size = uint32_t((uint64_t(hi - lo + 1)) << kPageShift);  // 0 when the run covers all 4 GiB: not reachable in practice
    m.perm = mapped ? uint8_t(perm_[page] & 7) : 0;
    m.state = mapped ? state_[page] : 0;
    return m;
}

bool Memory::read(uint32_t addr, void* dst, uint32_t n) const {
    uint8_t* out = static_cast<uint8_t*>(dst);
    while (n) {
        uint8_t* h = host_[addr >> kPageShift];
        if (!h) return false;
        const uint32_t off = addr & (kPageSize - 1), k = std::min(n, kPageSize - off);
        std::memcpy(out, h + off, k);
        out += k, addr += k, n -= k;
    }
    return true;
}

bool Memory::write(uint32_t addr, const void* src, uint32_t n) {
    const uint8_t* in = static_cast<const uint8_t*>(src);
    while (n) {
        uint8_t* h = host_[addr >> kPageShift];
        if (!h) return false;
        const uint32_t off = addr & (kPageSize - 1), k = std::min(n, kPageSize - off);
        std::memcpy(h + off, in, k);
        in += k, addr += k, n -= k;
    }
    return true;
}

bool Memory::read_cstr(uint32_t addr, std::string& out, uint32_t max) const {
    out.clear();
    for (uint32_t i = 0; i < max; i++) {
        uint8_t* h = host_[(addr + i) >> kPageShift];
        if (!h) return false;
        const char ch = char(h[(addr + i) & (kPageSize - 1)]);
        if (!ch) return true;
        out.push_back(ch);
    }
    return true;
}

}  // namespace arm11rt
