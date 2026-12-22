// SPDX-License-Identifier: GPL-3.0-or-later
// dsp::DSP (3dbrew "DSP Services"). The service keeps the title's events and semaphores and carries the pipes and the audio frames of the
// DspModel (ctrhle/dsp_model.hpp), which is what a title expects of the DSP firmware; the firmware itself (the component the title loads
// with LoadComponent) is never read or run.
#include "ctrhle/dsp_model.hpp"
#include "internal.hpp"

namespace ctrhle {

namespace {
constexpr uint32_t kDspBase = 0x1FF00000;
}

// DSP memory lives in the process as a mapping at 0x1FF00000.
struct Dsp::Mem : DspMemory {
    Env& env;
    explicit Mem(Env& e) : env(e) {}
    bool read(uint32_t off, void* d, uint32_t n) override { return off + n <= dsp::kMemorySize && env.read(kDspBase + off, d, n); }
    bool write(uint32_t off, const void* s, uint32_t n) override { return off + n <= dsp::kMemorySize && env.write(kDspBase + off, s, n); }
};

Dsp::~Dsp() = default;

void Dsp::audio_frame() { model_->tick(); }
const DspModel& Dsp::model() const { return *model_; }
DspModel& Dsp::model_mut() { return *model_; }

// Buffers are in physical memory; FCRAM from 0x20000000 is the process's linear heap from 0x14000000.
void Dsp::set_audio_sink(std::function<void(const int16_t*, uint32_t)> sink) {
    model_->on_audio = std::move(sink);
}

Dsp::Dsp(Hle& h) {
    hle_ = &h;
    mem_ = std::make_unique<Mem>(h.env());
    model_ = std::make_unique<DspModel>(*mem_);
    Env& env = h.env();
    model_->read_physical = [&env](uint32_t p, void* d, uint32_t n) { return p >= 0x20000000 && uint64_t(p) + n <= 0x28000000 && env.read(p - 0x20000000 + 0x14000000, d, n); };
    model_->write_physical = [&env](uint32_t p, const void* s, uint32_t n) { return p >= 0x20000000 && uint64_t(p) + n <= 0x28000000 && env.write(p - 0x20000000 + 0x14000000, s, n); };
    model_->on_interrupt = [this](dsp::InterruptType t, dsp::PipeId p) {
        const uint32_t i = uint32_t(t), ch = t == dsp::InterruptType::Pipe ? uint32_t(p) : 0;
        if (events_[i][ch]) hle_->env().signal_event(events_[i][ch]);
    };

    cmd(0x0001, "RecvData", [this](Call& c) {  // [1] register
        if (c.in.w[1] != 0) return c.done(res::OutOfRange);
        c.reply(2, 0);
        c.out.w[2] = model_->recv_data();
    });
    cmd(0x0002, "RecvDataIsReady", [this](Call& c) {
        if (c.in.w[1] != 0) return c.done(res::OutOfRange);
        c.reply(2, 0);
        c.out.w[2] = model_->recv_data_ready();
    });
    cmd(0x0003, "SendData", [](Call& c) { c.done(); });  // [1] register, [2] value: the firmware has no command registers to act on here
    cmd(0x0004, "SendDataIsEmpty", [](Call& c) {
        c.reply(2, 0);
        c.out.w[2] = 1;
    });
    cmd(0x0015, "RegisterInterruptEvents", [this](Call& c) {  // [1] interrupt (0, 1, 2 = pipe), [2] channel (the pipe), [3] descriptor, [4] event handle (0 unregisters)
        const uint32_t i = c.in.w[1], ch = i == 2 ? c.in.w[2] : 0;
        hle_->logf("hle: dsp RegisterInterruptEvents interrupt %u channel %u event 0x%x", i, c.in.w[2], c.in.w[4]);
        if (i > 2 || ch >= 4) return c.done(res::OutOfRange);
        events_[i][ch] = c.in.w[4];
        c.done();
    });
    cmd(0x0016, "GetSemaphoreEventHandle", [this](Call& c) {
        if (!sem_event_) sem_event_ = c.env.create_event(false, "dsp semaphore");
        c.reply(1, 2);
        c.out.w[2] = desc_copy_handles(1);
        c.out.w[3] = sem_event_;
    });
    cmd(0x0017, "SetSemaphoreMask", [this](Call& c) {
        sem_mask_ = uint16_t(c.in.w[1]);
        c.done();
    });
    cmd(0x0007, "SetSemaphore", [this](Call& c) {  // the DSP side of the semaphore is not run: the value is only remembered
        sem_ = uint16_t(c.in.w[1]);
        c.done();
    });
    cmd(0x0009, "ClearSemaphore", [this](Call& c) {
        sem_ &= uint16_t(~c.in.w[1]);
        c.done();
    });
    cmd(0x000A, "MaskSemaphore", [this](Call& c) {
        sem_mask_ = uint16_t(c.in.w[1]);
        c.done();
    });
    cmd(0x000C, "ConvertProcessAddressFromDspDram", [](Call& c) {  // [1] DSP word address -> process address
        c.reply(2, 0);
        c.out.w[2] = kDspVaddr + c.in.w[1] * 2;
    });
    cmd(0x0011, "LoadComponent", [this](Call& c) {  // [1] size, [2] program mask, [3] data mask, [4] descriptor, [5] address
        hle_->logf("hle: dsp LoadComponent size 0x%x: reported as loaded, the DSP program is not run (the model stands in for it)", c.in.w[1]);
        c.reply(2, 2);
        c.out.w[2] = 1;
        c.out.w[3] = c.in.w[4];
        c.out.w[4] = c.in.w[5];
    });
    cmd(0x0012, "UnloadComponent", [](Call& c) { c.done(); });
    cmd(0x0013, "FlushDataCache", [](Call& c) { c.done(); });
    cmd(0x0014, "InvalidateDCache", [](Call& c) { c.done(); });
    cmd(0x000D, "WriteProcessPipe", [this](Call& c) {  // [1] pipe, [2] size, [3] descriptor, [4] address
        const uint32_t pipe = c.in.w[1], size = std::min(c.in.w[2], 0x40u);
        uint8_t b[0x40] = {};
        if (pipe >= 4) return c.done(res::OutOfRange);
        if (size && !c.env.read(c.in.w[4], b, size)) return c.done(res::BadAddress);
        std::string bytes;
        char hx[8];
        for (uint32_t i = 0; i < size; i++) std::snprintf(hx, sizeof hx, " %02x", b[i]), bytes += hx;
        hle_->logf("hle: dsp WriteProcessPipe pipe %u, %u bytes:%s", pipe, c.in.w[2], bytes.c_str());
        model_->pipe_write(dsp::PipeId(pipe), b, size);
        c.done();
    });
    auto pipe_read = [this](Call& c) {  // [1] pipe, [2] peer, [3] size (16 bits); the data goes to the caller's static buffer 0
        const uint32_t pipe = c.in.w[1];
        if (pipe >= 4) return c.done(res::OutOfRange);
        uint32_t addr = 0, cap = 0;
        if (!c.static_buffer(0, addr, cap)) return c.done(res::BadAddress);
        const auto d = model_->pipe_read(pipe, std::min<uint32_t>(c.in.w[3] & 0xFFFF, cap));
        if (!d.empty() && !c.env.write(addr, d.data(), uint32_t(d.size()))) return c.done(res::BadAddress);
        c.reply(2, 2);
        c.out.w[2] = uint32_t(d.size());
        c.out.w[3] = desc_static_buffer(uint32_t(d.size()), 0);
        c.out.w[4] = addr;
    };
    cmd(0x000E, "ReadPipe", pipe_read);
    cmd(0x0010, "ReadPipeIfPossible", pipe_read);
    cmd(0x000F, "GetPipeReadableSize", [this](Call& c) {  // [1] pipe, [2] unknown
        if (c.in.w[1] >= 4) return c.done(res::OutOfRange);
        c.reply(2, 0);
        c.out.w[2] = model_->pipe_readable(c.in.w[1]);
    });
    cmd(0x001F, "GetHeadphoneStatus", [](Call& c) {
        c.reply(2, 0);
        c.out.w[2] = 0;
    });
}

}  // namespace ctrhle
