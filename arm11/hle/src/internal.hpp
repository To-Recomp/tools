// SPDX-License-Identifier: GPL-3.0-or-later
// Service classes that others reach into, and small helpers shared by the service files.
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>

#include "ctrhle/dsp_model.hpp"
#include "ctrhle/hle.hpp"
#include "ctrhle/pica.hpp"
#include "ctrhle/pica_shadow.hpp"

namespace ctrhle {

inline uint32_t rd32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }
inline void wr32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v), p[1] = uint8_t(v >> 8), p[2] = uint8_t(v >> 16), p[3] = uint8_t(v >> 24);
}
inline void wr16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v), p[1] = uint8_t(v >> 8); }
inline void wr64(uint8_t* p, uint64_t v) {
    wr32(p, uint32_t(v));
    wr32(p + 4, uint32_t(v >> 32));
}

// srv: -------------------------------------------------------------------------------------------------------------------------

class Srv : public TableService {
public:
    explicit Srv(Hle& h);
    const char* name() const override { return "srv:"; }
    void notify(uint32_t id);  // the service lock is held by the caller

private:
    bool registered_ = false;
    uint32_t pid_ = 0;
    uint32_t sem_ = 0;  // semaphore handle of EnableNotification
    std::set<uint32_t> subscribed_;
    std::deque<uint32_t> pending_;
};

// APT ------------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kAppIdHomeMenu = 0x101, kAppIdApplication = 0x300;

class Apt : public TableService {
public:
    enum class State { Idle, Initialized, Enabled, Running, Closing };
    struct Param {
        uint32_t sender = 0, signal = 0;
        std::vector<uint8_t> data;
    };
    explicit Apt(Hle& h);
    const char* name() const override { return "APT"; }
    State state() const { return state_; }
    // A system notification for the applet (HOME button, sleep ...): InquireNotification returns it, the notification event is signalled.
    void post_notification(uint32_t type);

private:
    State state_ = State::Idle;
    uint32_t app_id_ = 0, attr_ = 0;
    uint32_t lock_ = 0, notification_event_ = 0, resume_event_ = 0;
    std::deque<Param> params_;
    std::deque<uint32_t> notifications_;
    uint32_t cpu_time_limit_ = 0;
    uint32_t screen_capture_permission_ = 1;
    uint32_t preparation_state_ = 0;
    void receive(Call& c, bool pop);
    void send_param(uint32_t sender, uint32_t signal, const void* data, uint32_t size);
};

// gsp::Gpu -------------------------------------------------------------------------------------------------------------------

class Gsp : public TableService {
public:
    explicit Gsp(Hle& h);
    const char* name() const override { return "gsp::Gpu"; }
    // One display frame: PDC0 and PDC1 interrupts to every registered client, the new framebuffer info is taken over.
    void vblank();
    ~Gsp() override;
    uint64_t gx_commands() const { return gx_commands_; }
    pica::Gpu& gpu() { return *gpu_; }
    // The screen (0 top, 1 bottom) as the LCD shows it now: the active framebuffer the title handed over, read from physical memory.
    bool read_screen(uint32_t screen, pica::Image& img);
    std::string gpu_summary() const;
    std::string shadow_summary() const;
    // Where the two screens are in physical memory (valid = false: no framebuffer yet). Call under the Hle lock.
    void screen_refs(pica::ScreenRef refs[2]) const;
    void log_draws(uint32_t n) { gpu_->log_draws(n); }
    void set_gpu_dump_dir(const std::string& d) { gpu_->set_dump_dir(d); }
    uint64_t frames() const { return frames_; }
    // GX DisplayTransfer commands the title has issued (a frame of its own: what scripted input counts in frames).
    uint64_t transfers() const { return transfers_.load(std::memory_order_relaxed); }

    static constexpr uint32_t kMaxClients = 4;
    enum Interrupt : uint8_t { PSC0 = 0, PSC1 = 1, PDC0 = 2, PDC1 = 3, PPF = 4, P3D = 5, DMA = 6 };

private:
    uint32_t shm_handle_ = 0;
    uint8_t* shm_ = nullptr;
    uint32_t clients_ = 0;
    uint32_t events_[kMaxClients] = {};
    bool right_ = false;
    uint64_t gx_commands_ = 0, frames_ = 0;
    std::atomic<uint64_t> transfers_{0};
    std::map<uint32_t, uint32_t> regs_;  // GPU registers written through WriteHWRegs, read back by ReadHWRegs
    uint32_t fb_seen_[2][3] = {};
    uint32_t fb_logged_ = 0;
    struct Fb {
        uint32_t left = 0, right = 0, stride = 0, format = 0;
    } fb_[2];
    struct PhysMem;
    std::unique_ptr<PhysMem> phys_;
    std::unique_ptr<pica::Gpu> gpu_;
    std::unique_ptr<pica::GpuShadow> shadow_;
    uint32_t gx_seen_ = 0;  // bit n: the log line of GX command n was printed
    bool shm_ready();
    void queue_interrupt(uint32_t client, Interrupt i);
    void signal_all();
    void process_queue(uint32_t client);
    void gx_command(uint32_t client, const uint32_t* w);
    void take_framebuffer_info(uint32_t client);
};

// dsp::DSP -------------------------------------------------------------------------------------------------------------------

class Dsp : public TableService {
public:
    // DSP memory as the process sees it (3dbrew "DSP Services"): 0x1FF00000, data memory from +0x40000, two bytes per DSP word.
    static constexpr uint32_t kDspVaddr = 0x1FF40000;
    explicit Dsp(Hle& h);
    ~Dsp() override;
    const char* name() const override { return "dsp::DSP"; }
    void audio_frame();  // one DSP audio frame elapsed (the service lock is held by the caller)
    const DspModel& model() const;
    DspModel& model_mut();
    // The final mix of every audio frame (160 stereo pairs, interleaved s16, 32 728.5 Hz) goes to `sink`; empty: no audio is rendered. Call with the DSP lock held.
    void set_audio_sink(std::function<void(const int16_t*, uint32_t)> sink);

private:
    struct Mem;
    std::unique_ptr<Mem> mem_;
    std::unique_ptr<DspModel> model_;
    uint32_t events_[3][4] = {};  // interrupt type, pipe
    uint32_t sem_event_ = 0;
    uint16_t sem_ = 0, sem_mask_ = 0;
};

// hid:USER -------------------------------------------------------------------------------------------------------------------

class Hid : public TableService {
public:
    explicit Hid(Hle& h);
    const char* name() const override { return "hid:USER"; }
    void update();  // one input sample into the next entry of each ring (the last `Input`), the events are signalled
    void set_input(const Input& in) { input_ = in; }

private:
    void advance(uint32_t region, uint32_t count, uint32_t& index, uint64_t tick);
    uint32_t shm_handle_ = 0;
    uint8_t* shm_ = nullptr;
    uint32_t events_[5] = {};
    uint32_t pad_index_ = 0, touch_index_ = 0, accel_index_ = 0, gyro_index_ = 0;
    uint32_t previous_ = 0;  // keys held at the previous update
    bool accel_enabled_ = false, gyro_enabled_ = false;
    Input input_;
};

// Parameters read from the guest at an offset of the command buffer, for the path forms fs uses.
bool read_guest_string(Call& c, uint32_t addr, uint32_t bytes, std::string& out);

}  // namespace ctrhle
