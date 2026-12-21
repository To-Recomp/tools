// SPDX-License-Identifier: GPL-3.0-or-later
// gsp::Gpu (3dbrew "GSPGPU", "GSP Shared Memory"). The service layer is complete enough for a title to start rendering: rendering right,
// interrupt relay queue and shared memory, GX command queue, framebuffer info, display interrupts at 60 Hz, command acknowledgements.
// What the GPU does with a GX command is NOT implemented: every command is logged with its parameters, accepted, and answered with the
// interrupt the real GPU raises when it is done (MemoryFill: PSC0/PSC1, DisplayTransfer and TextureCopy: PPF, ProcessCommandList: P3D,
// RequestDma: DMA). No memory is filled, copied or drawn and nothing is displayed.
#include <cstring>

#include "internal.hpp"

namespace ctrhle {

namespace {
constexpr uint32_t kShmSize = 0x1000;
constexpr uint32_t kQueueStride = 0x40;       // interrupt queue of client n at n * 0x40
constexpr uint32_t kFbBase = 0x200, kFbStride = 0x80;
constexpr uint32_t kGxBase = 0x800, kGxStride = 0x200, kGxEntries = 15, kGxEntrySize = 0x20, kGxHeader = 0x20;
const char* gx_name(uint32_t id) {
    static const char* n[] = {"RequestDma", "ProcessCommandList", "MemoryFill", "DisplayTransfer", "TextureCopy", "FlushCacheRegions"};
    return id < 6 ? n[id] : "unknown";
}
}  // namespace

bool Gsp::shm_ready() { return shm_ != nullptr; }

void Gsp::signal_all() {
    for (uint32_t i = 0; i < clients_; i++)
        if (events_[i]) hle_->env().signal_event(events_[i]);
}

void Gsp::queue_interrupt(uint32_t client, Interrupt i) {
    if (!shm_ready() || client >= clients_) return;
    uint8_t* q = shm_ + client * kQueueStride;
    const bool pdc = i == PDC0 || i == PDC1;
    const uint32_t limit = pdc ? 0x20 : 0x34;
    const uint8_t count = q[1];
    if (count >= limit) {
        if (pdc) {
            if (!(q[3] & 1)) {
                uint8_t* missed = q + (i == PDC0 ? 4 : 8);
                wr32(missed, rd32(missed) + 1);
            }
        } else {
            q[2] = 1;
        }
        return;
    }
    if (pdc && (q[3] & 1)) return;  // the client asked to skip PDC interrupts
    q[0xC + (q[0] + count) % 0x34] = i;
    q[1] = uint8_t(count + 1);
}

void Gsp::take_framebuffer_info(uint32_t client) {
    for (uint32_t screen = 0; screen < 2; screen++) {
        uint8_t* hdr = shm_ + kFbBase + screen * 0x40 + client * kFbStride;
        if (!(hdr[1] & 1)) continue;
        const uint8_t* e = hdr + 4 + (hdr[0] & 1) * 0x1C;  // the entry the client wrote: header index selects it
        const uint32_t left = rd32(e + 4), right = rd32(e + 8), fmt = rd32(e + 16);
        if (left != fb_seen_[screen][0] || fmt != fb_seen_[screen][1]) {
            hle_->logf("hle: gsp framebuffer info %s screen: left 0x%08x right 0x%08x stride %u format 0x%x", screen ? "bottom" : "top", left, right, rd32(e + 12), fmt);
            fb_seen_[screen][0] = left;
            fb_seen_[screen][1] = fmt;
        }
        hdr[1] &= ~1;
    }
}

void Gsp::vblank() {
    if (!shm_ready()) return;
    frames_++;
    for (uint32_t i = 0; i < clients_; i++) {
        take_framebuffer_info(i);
        queue_interrupt(i, PDC0);
        queue_interrupt(i, PDC1);
    }
    signal_all();
}

void Gsp::gx_command(uint32_t client, const uint32_t* w) {
    const uint32_t id = w[0] & 0xFF;
    gx_commands_++;
    switch (id) {
        case 0:
            hle_->logf("hle: gx RequestDma src 0x%08x dst 0x%08x size 0x%x flush %u", w[1], w[2], w[3], w[7]);
            queue_interrupt(client, DMA);
            break;
        case 1:
            hle_->logf("hle: gx ProcessCommandList buffer 0x%08x size 0x%x update gas %u flush %u", w[1], w[2], w[3], w[7]);
            queue_interrupt(client, P3D);
            break;
        case 2:
            hle_->logf("hle: gx MemoryFill buf0 0x%08x-0x%08x value 0x%08x, buf1 0x%08x-0x%08x value 0x%08x, control 0x%08x", w[1], w[3], w[2], w[4], w[6], w[5], w[7]);
            if (w[1]) queue_interrupt(client, PSC0);
            if (w[4]) queue_interrupt(client, PSC1);
            break;
        case 3:
            hle_->logf("hle: gx DisplayTransfer src 0x%08x dst 0x%08x in dim 0x%08x out dim 0x%08x flags 0x%08x", w[1], w[2], w[3], w[4], w[5]);
            queue_interrupt(client, PPF);
            break;
        case 4:
            hle_->logf("hle: gx TextureCopy src 0x%08x dst 0x%08x size 0x%x in 0x%08x out 0x%08x flags 0x%08x", w[1], w[2], w[3], w[4], w[5], w[6]);
            queue_interrupt(client, PPF);
            break;
        case 5:
            hle_->logf("hle: gx FlushCacheRegions 0x%08x+0x%x 0x%08x+0x%x 0x%08x+0x%x", w[1], w[2], w[3], w[4], w[5], w[6]);
            break;
        default:
            hle_->logf("hle: gx command 0x%02x unknown: %08x %08x %08x %08x %08x %08x %08x %08x", id, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
            break;
    }
}

void Gsp::process_queue(uint32_t client) {
    uint8_t* q = shm_ + kGxBase + client * kGxStride;
    while (q[1] > 0 && !(q[3] & 1)) {
        const uint8_t index = q[0];
        uint32_t w[8];
        for (int i = 0; i < 8; i++) w[i] = rd32(q + kGxHeader + (index % kGxEntries) * kGxEntrySize + 4 * i);
        q[0] = uint8_t((index + 1) % kGxEntries);
        q[1]--;
        if (!right_) {  // without the rendering right the commands do nothing
            hle_->logf("hle: gx %s ignored: the process does not hold the GPU right", gx_name(w[0] & 0xFF));
            continue;
        }
        gx_command(client, w);
        if (w[0] >> 16 & 1) break;  // "stop processing further commands" in the header
    }
}

Gsp::Gsp(Hle& h) {
    hle_ = &h;
    cmd(0x0013, "RegisterInterruptRelayQueue", [this](Call& c) {  // [1] flags, [2] descriptor, [3] event. Reply: result, thread index, descriptor, shared memory
        if (clients_ >= kMaxClients) return c.done(res::OutOfRange);
        if (!shm_handle_) {
            shm_handle_ = c.env.create_shared_memory(kShmSize, "gsp shared memory");
            shm_ = c.env.shared_memory(shm_handle_, nullptr);
        }
        const uint32_t client = clients_++;
        events_[client] = c.in.w[3];
        c.reply(2, 2);
        c.out.w[2] = client;
        c.out.w[3] = desc_copy_handles(1);
        c.out.w[4] = shm_handle_;
    });
    cmd(0x0014, "UnregisterInterruptRelayQueue", [this](Call& c) {
        if (clients_) clients_--;
        c.done();
    });
    cmd(0x0015, "TryAcquireRight", [this](Call& c) {
        right_ = true;
        c.done();
    });
    cmd(0x0016, "AcquireRight", [this](Call& c) {  // [1] flag, [2] descriptor, [3] process handle
        right_ = true;
        c.done();
    });
    cmd(0x0017, "ReleaseRight", [this](Call& c) {
        right_ = false;
        c.done();
    });
    cmd(0x0008, "FlushDataCache", [](Call& c) { c.done(); });       // [1] address, [2] size, [3] descriptor, [4] process
    cmd(0x0009, "InvalidateDataCache", [](Call& c) { c.done(); });
    cmd(0x001F, "StoreDataCache", [](Call& c) { c.done(); });
    cmd(0x000C, "TriggerCmdReqQueue", [this](Call& c) {
        if (shm_ready())
            for (uint32_t i = 0; i < clients_; i++) process_queue(i);
        signal_all();
        c.done();
    });
    cmd(0x0005, "SetBufferSwap", [this](Call& c) {  // [1] screen, [2..8] framebuffer info: active, left, right, stride, format, select, attribute
        hle_->logf("hle: gsp SetBufferSwap screen %u: active %u left 0x%08x right 0x%08x stride %u format 0x%x", c.in.w[1], c.in.w[2], c.in.w[3], c.in.w[4], c.in.w[5], c.in.w[6]);
        c.done();
    });
    cmd(0x000B, "SetLcdForceBlack", [](Call& c) { c.done(); });
    cmd(0x0001, "WriteHWRegs", [this](Call& c) {  // [1] register offset, [2] size, [3] descriptor, [4] address
        const uint32_t off = c.in.w[1], size = c.in.w[2];
        if ((off & 3) || (size & 3) || size > 0x80) return c.done(res::OutOfRange);
        for (uint32_t i = 0; i < size / 4; i++) {
            uint32_t v;
            if (!c.env.read(c.in.w[4] + 4 * i, &v, 4)) return c.done(res::BadAddress);
            regs_[off + 4 * i] = v;
            hle_->logf("hle: gsp WriteHWRegs 0x%04x = 0x%08x", off + 4 * i, v);
        }
        c.done();
    });
    cmd(0x0004, "ReadHWRegs", [this](Call& c) {  // [1] offset, [2] size. Reply: result, descriptor, address (the registers written before, else 0)
        const uint32_t off = c.in.w[1], size = c.in.w[2];
        if ((off & 3) || (size & 3) || size > 0x80) return c.done(res::OutOfRange);
        uint32_t addr = 0, cap = 0;
        c.static_buffer(0, addr, cap);
        for (uint32_t i = 0; i < size / 4; i++) {
            const auto it = regs_.find(off + 4 * i);
            const uint32_t v = it == regs_.end() ? 0 : it->second;
            if (addr && 4 * i + 4 <= cap) c.env.write(addr + 4 * i, &v, 4);
        }
        c.reply(1, 2);
        c.out.w[2] = desc_static_buffer(size, 0);
        c.out.w[3] = addr;
    });
    cmd(0x0011, "SetPerfLogMode", [](Call& c) { c.done(); });
    cmd(0x001C, "SetLedForceOff", [](Call& c) { c.done(); });
    cmd(0x001E, "SetInternalPriorities", [](Call& c) { c.done(); });
}

}  // namespace ctrhle
