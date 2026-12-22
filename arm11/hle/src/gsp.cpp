// SPDX-License-Identifier: GPL-3.0-or-later
// gsp::Gpu (3dbrew "GSPGPU", "GSP Shared Memory"). The service layer is complete enough for a title to start rendering: rendering right,
// interrupt relay queue and shared memory, GX command queue, framebuffer info, display interrupts at 60 Hz, command acknowledgements.
// The GX commands run on the PICA200 model (ctrhle/pica.hpp) synchronously while the title's TriggerCmdReqQueue is handled; the interrupt the real
// GPU raises when it is done follows at once (MemoryFill: PSC0/PSC1, DisplayTransfer and TextureCopy: PPF, ProcessCommandList: P3D, RequestDma: DMA).
// The first command of each kind is logged with its parameters (all of them with --trace).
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

// Physical memory of the GPU as the process sees it: VRAM at 0x18000000 is mapped at 0x1F000000, the linear heap at 0x14000000 is the start of FCRAM
// at 0x20000000 (3dbrew "Memory layout"; the application memory region starts at the beginning of FCRAM here).
namespace {
bool p2v(uint32_t p, uint32_t& v) {
    if (p >= 0x20000000 && p < 0x28000000) return v = p - 0x20000000 + 0x14000000, true;
    if (p >= 0x18000000 && p < 0x18600000) return v = p - 0x18000000 + 0x1F000000, true;
    return false;
}
bool v2p(uint32_t v, uint32_t& p) {
    if (v >= 0x14000000 && v < 0x1C000000) return p = v - 0x14000000 + 0x20000000, true;
    if (v >= 0x1F000000 && v < 0x1F600000) return p = v - 0x1F000000 + 0x18000000, true;
    return false;
}
}  // namespace

struct Gsp::PhysMem : pica::PhysicalMemory {
    Env& env;
    explicit PhysMem(Env& e) : env(e) {}
    bool contiguous(uint32_t p, uint32_t n, uint32_t& v) const {
        uint32_t e;
        return n && p2v(p, v) && p2v(p + n - 1, e) && e - v == n - 1;
    }
    bool read(uint32_t p, void* d, uint32_t n) override {
        uint32_t v;
        return n == 0 || (contiguous(p, n, v) && env.read(v, d, n));
    }
    bool write(uint32_t p, const void* s, uint32_t n) override {
        uint32_t v;
        return n == 0 || (contiguous(p, n, v) && env.write(v, s, n));
    }
};

Gsp::~Gsp() = default;

bool Gsp::read_screen(uint32_t screen, pica::Image& img) {
    if (screen > 1 || !fb_[screen].left) return false;
    uint32_t p;
    if (!v2p(fb_[screen].left, p)) return false;
    gpu_->flush_to_memory(p, fb_[screen].stride * (screen == 0 ? 400 : 320));  // a backend that keeps the screen on the host writes it back for the reader
    if (!pica::read_lcd_framebuffer(*phys_, p, pica::PixelFormat(std::min<uint32_t>(fb_[screen].format & 7, 4)), fb_[screen].stride, screen == 0 ? 400 : 320, 240, img)) return false;
    img.address = fb_[screen].left, img.stride = fb_[screen].stride, img.format = fb_[screen].format;
    return true;
}

void Gsp::screen_refs(pica::ScreenRef refs[2]) const {
    for (uint32_t screen = 0; screen < 2; screen++) {
        uint32_t p;
        if (!fb_[screen].left || !v2p(fb_[screen].left, p)) continue;
        refs[screen] = pica::ScreenRef{true, p, fb_[screen].stride, screen == 0 ? 400u : 320u, 240u, pica::PixelFormat(std::min<uint32_t>(fb_[screen].format & 7, 4))};
    }
}

std::string Gsp::shadow_summary() const { return shadow_ ? shadow_->summary() : std::string(); }

std::string Gsp::gpu_summary() const {
    const pica::Stats& s = gpu_->stats();
    char b[1600];
    std::snprintf(b, sizeof b,
                  "gpu: %llu command lists, %llu register writes, %llu draws (%llu indexed), %llu vertices, %llu triangles (%llu clipped), %llu fragments, %llu shader runs "
                  "(%llu steps, %llu faults), %llu geometry draws, %llu geometry shader runs, %llu fills, %llu display transfers, %llu texture copies",
                  (unsigned long long)s.lists, (unsigned long long)s.register_writes, (unsigned long long)s.draws, (unsigned long long)s.indexed_draws,
                  (unsigned long long)s.vertices, (unsigned long long)s.triangles, (unsigned long long)s.triangles_clipped, (unsigned long long)s.fragments,
                  (unsigned long long)s.shader_invocations, (unsigned long long)s.shader_steps, (unsigned long long)s.shader_faults,
                  (unsigned long long)s.geometry_draws, (unsigned long long)s.geometry_runs, (unsigned long long)s.fills,
                  (unsigned long long)s.display_transfers, (unsigned long long)s.texture_copies);
    std::string r = b;
    std::snprintf(b, sizeof b,
                  "; gpu fate: draws %llu = %llu empty + %llu no target + %llu bad buffer + %llu assembled; triangles %llu = %llu non-finite + %llu clipped away + %llu degenerate + %llu culled "
                  "+ %llu outside the screen/scissor + %llu without covered pixel + %llu drawn; fragments %llu = %llu excluded by the scissor + %llu alpha test + %llu stencil + %llu depth "
                  "+ %llu colour mask + %llu written (%llu black, %llu alpha 0)",
                  (unsigned long long)s.draws, (unsigned long long)s.draws_empty, (unsigned long long)s.draws_no_target, (unsigned long long)s.draws_bad_buffer,
                  (unsigned long long)s.draws_assembled, (unsigned long long)s.triangles_in, (unsigned long long)s.tri_nonfinite, (unsigned long long)s.tri_clip_dropped,
                  (unsigned long long)s.tri_degenerate, (unsigned long long)s.tri_culled, (unsigned long long)s.tri_outside, (unsigned long long)s.tri_no_coverage,
                  (unsigned long long)(s.triangles_in - s.tri_nonfinite - s.tri_clip_dropped - s.tri_degenerate - s.tri_culled - s.tri_outside - s.tri_no_coverage),
                  (unsigned long long)s.fragments, (unsigned long long)s.frag_scissor, (unsigned long long)s.frag_alpha, (unsigned long long)s.frag_stencil,
                  (unsigned long long)s.frag_depth, (unsigned long long)s.frag_no_color_write, (unsigned long long)s.frag_written, (unsigned long long)s.frag_written_black,
                  (unsigned long long)s.frag_written_transparent);
    r += b;
    {
        char t[320];
        std::snprintf(t, sizeof t, "; time in draws %.1f s (render targets %.1f, vertex shading %.1f, pixels %.1f on several threads + %.1f on one, the rest %.1f), in fills/transfers/copies %.1f s",
                      double(s.draw_ns) / 1e9, double(s.target_ns) / 1e9, double(s.vertex_ns) / 1e9, double(s.pixels_parallel_ns) / 1e9, double(s.pixels_serial_ns) / 1e9,
                      double(s.draw_ns - std::min(s.draw_ns, s.target_ns + s.vertex_ns + s.pixels_parallel_ns + s.pixels_serial_ns)) / 1e9, double(s.blit_ns) / 1e9);
        r += t;
    }
    for (const auto& u : s.unsupported) r += "; not implemented: " + u.first + " x" + std::to_string(u.second);
    return r;
}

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
        fb_[screen] = Fb{left, right, rd32(e + 12), fmt};
        if ((left != fb_seen_[screen][0] || fmt != fb_seen_[screen][1]) && fb_logged_ < 6) {
            fb_logged_++;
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
    const bool log = hle_->config().trace || (id < 32 && !(gx_seen_ >> id & 1));
    if (id < 32) gx_seen_ |= 1u << id;
    uint32_t a, b;
    switch (id) {
        case 0: {  // RequestDma: [1] source, [2] destination, [3] size (virtual addresses): a plain copy
            if (log) hle_->logf("hle: gx RequestDma src 0x%08x dst 0x%08x size 0x%x flush %u", w[1], w[2], w[3], w[7]);
            std::vector<uint8_t> buf(w[3]);
            if (v2p(w[1], a)) gpu_->flush_to_memory(a, w[3]);  // the source may be a surface the backend holds on the host
            if (!hle_->env().read(w[1], buf.data(), w[3]) || !hle_->env().write(w[2], buf.data(), w[3])) hle_->logf("hle: gx RequestDma outside mapped memory ignored");
            else if (v2p(w[2], a)) gpu_->memory_changed(a, w[3]), shadow_ ? shadow_->gpu().memory_changed(a, w[3]) : void();
            queue_interrupt(client, DMA);
            break;
        }
        case 1:
            if (log) hle_->logf("hle: gx ProcessCommandList buffer 0x%08x size 0x%x update gas %u flush %u", w[1], w[2], w[3], w[7]);
            if (v2p(w[1], a)) gpu_->process_command_list(a, w[2]), shadow_ ? shadow_->gpu().process_command_list(a, w[2]) : void();
            else hle_->logf("hle: gx ProcessCommandList buffer 0x%08x is not GPU memory: ignored", w[1]);
            queue_interrupt(client, P3D);
            break;
        case 2:  // MemoryFill: two buffers, [1] start [2] value [3] end, [4] start [5] value [6] end, [7] controls (16 bits each)
            if (log) hle_->logf("hle: gx MemoryFill buf0 0x%08x-0x%08x value 0x%08x, buf1 0x%08x-0x%08x value 0x%08x, control 0x%08x", w[1], w[3], w[2], w[4], w[6], w[5], w[7]);
            for (int k = 0; k < 2; k++) {
                const uint32_t s0 = w[1 + 3 * k], v = w[2 + 3 * k], e0 = w[3 + 3 * k], ctl = k ? w[7] >> 16 : w[7] & 0xFFFF;
                if (!s0) continue;
                if (v2p(s0, a) && v2p(e0 - 1, b)) {
                    const pica::MemoryFill f{a, b + 1, v, bool(ctl >> 8 & 1), bool(ctl >> 9 & 1)};
                    gpu_->memory_fill(f);
                    if (shadow_) shadow_->gpu().memory_fill(f);
                }
                else hle_->logf("hle: gx MemoryFill range 0x%08x-0x%08x is not GPU memory: ignored", s0, e0);
                queue_interrupt(client, k ? PSC1 : PSC0);
            }
            break;
        case 3: {  // DisplayTransfer
            transfers_.fetch_add(1, std::memory_order_relaxed);
            if (log) hle_->logf("hle: gx DisplayTransfer src 0x%08x dst 0x%08x in dim 0x%08x out dim 0x%08x flags 0x%08x", w[1], w[2], w[3], w[4], w[5]);
            if (v2p(w[1], a) && v2p(w[2], b)) {
                const pica::DisplayTransfer t{a, b, w[3] & 0xFFFF, w[3] >> 16, w[4] & 0xFFFF, w[4] >> 16, w[5]};
                gpu_->display_transfer(t);
                if (shadow_) shadow_->gpu().display_transfer(t), shadow_->compare(t);
            }
            else hle_->logf("hle: gx DisplayTransfer addresses are not GPU memory: ignored");
            queue_interrupt(client, PPF);
            break;
        }
        case 4:  // TextureCopy: [1] source, [2] destination, [3] size, [4] input width (low) and gap (high), [5] output width and gap, [6] flags
            if (log) hle_->logf("hle: gx TextureCopy src 0x%08x dst 0x%08x size 0x%x in 0x%08x out 0x%08x flags 0x%08x", w[1], w[2], w[3], w[4], w[5], w[6]);
            if (v2p(w[1], a) && v2p(w[2], b)) {
                const pica::TextureCopy t{a, b, w[3], w[4] & 0xFFFF, w[4] >> 16, w[5] & 0xFFFF, w[5] >> 16};
                gpu_->texture_copy(t);
                if (shadow_) shadow_->gpu().texture_copy(t);
            }
            else hle_->logf("hle: gx TextureCopy addresses are not GPU memory: ignored");
            queue_interrupt(client, PPF);
            break;
        case 5:  // FlushCacheRegions: the caches are not modelled
            if (log) hle_->logf("hle: gx FlushCacheRegions 0x%08x+0x%x 0x%08x+0x%x 0x%08x+0x%x", w[1], w[2], w[3], w[4], w[5], w[6]);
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
    phys_ = std::make_unique<PhysMem>(h.env());
    gpu_ = std::make_unique<pica::Gpu>(*phys_, [this](const std::string& l) { hle_->log(l); }, h.config().gpu_backend);
    gpu_->set_verbose(h.config().trace);
    if (h.config().gpu_shadow) shadow_ = std::make_unique<pica::GpuShadow>(*phys_, h.config().gpu_shadow, [this](const std::string& l) { hle_->log(l); }, h.config().gpu_shadow_dir);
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
    // [1] address, [2] size, [3] descriptor, [4] process. The caches are not modelled; the call is where a title says it is about to read or has written
    // memory the GPU shares, so a backend that keeps surfaces on the host writes them back here.
    for (const auto& n : {std::pair<uint32_t, const char*>{0x0008, "FlushDataCache"}, {0x0009, "InvalidateDataCache"}, {0x001F, "StoreDataCache"}})
        cmd(n.first, n.second, [this](Call& c) {
            uint32_t p;
            if (c.in.w[2] && v2p(c.in.w[1], p)) gpu_->flush_to_memory(p, c.in.w[2]);
            c.done();
        });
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
