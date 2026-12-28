// SPDX-License-Identifier: GPL-3.0-or-later
// ctrhle: high-level emulation of the 3DS system services a title talks to over IPC (srv:, APT:U, err:f, fs:USER, hid:USER, gsp::Gpu, cfg:u,
// ptm:u, ac:u, dsp::DSP, ...). Project-agnostic: command ids and parameters follow the public 3dbrew.org documentation of each service;
// nothing here knows a game. The library never touches guest memory or kernel objects itself: it goes through `Env`, so the services are
// driven in tests by synthetic IPC command buffers and in 3ds-run by the host kernel.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "arm11/container.hpp"
#include "ctrhle/compat.hpp"
#include "ctrhle/input.hpp"
#include "ctrhle/gpu_backend.hpp"
#include "ctrhle/pica.hpp"

namespace ctrhle {

// ---- results ------------------------------------------------------------------------------------------------------------------

// 3dbrew "Error codes": description in bits 0-9, module 10-17, summary 21-26, level 27-31.
constexpr uint32_t mk_result(uint32_t level, uint32_t summary, uint32_t module, uint32_t desc) { return level << 27 | summary << 21 | module << 10 | desc; }

namespace res {
constexpr uint32_t Success = 0;
// srv (module 25): 3dbrew "Error codes", description 5, 6, 7
constexpr uint32_t SrvInvalidNameLength = mk_result(27, 8, 25, 5);  // 0xD9006405
constexpr uint32_t SrvAccessDenied = mk_result(27, 7, 25, 6);       // 0xD8E06406: also what a service the title may not use answers
constexpr uint32_t SrvNameMismatch = mk_result(27, 8, 25, 7);       // 0xD9006407
constexpr uint32_t SrvNotRegistered = mk_result(26, 2, 25, 1);      // 0xD0406401: nothing registered under that name (yet)
constexpr uint32_t InvalidCommandHeader = mk_result(27, 8, 6, 47);  // 0xD900182F, description 47 "Invalid command header (OS)"
constexpr uint32_t InvalidHandle = 0xD8E007F7;                      // kernel
constexpr uint32_t BadAddress = 0xE0E01BF5;
constexpr uint32_t OutOfRange = mk_result(28, 7, 1, 1021);          // Common 1021 "Out of range" (kernel module)
// applet (module 51)
constexpr uint32_t AptNoParameter = mk_result(25, 4, 51, 1018);     // 0xC880CFFA: no parameter pending
constexpr uint32_t AptNotInitialized = mk_result(25, 5, 51, 1016);  // Common 1016 "Not initialized", summary "Invalid state"
constexpr uint32_t AptAlreadyInitialized = mk_result(25, 5, 51, 1017);
constexpr uint32_t AptNotSupported = mk_result(25, 6, 51, 1012);    // Common 1012 "Not implemented", summary "Not supported"
// fs (module 17)
constexpr uint32_t FsArchiveNotMounted = mk_result(25, 4, 17, 101);  // 0xC8804465, range 100-179 "Not found"
constexpr uint32_t FsNotFormatted = mk_result(25, 5, 17, 340);       // 0xC8A04554 "not formatted": the title formats the archive and opens it again
constexpr uint32_t FsMediaNotFound = mk_result(25, 4, 17, 130);      // range 130-179 "Media not found": no SD card
constexpr uint32_t FsNotFound = mk_result(25, 4, 17, 120);           // 0xC8804478 "Title/object not found"
constexpr uint32_t FsFileAlreadyExists = mk_result(25, 1, 17, 180);  // 0xC82044B4, range 180-199 "Exists already" (Citra's values)
constexpr uint32_t FsDirAlreadyExists = mk_result(25, 1, 17, 190);   // 0xC82044BE
constexpr uint32_t FsNotEnoughSpace = mk_result(25, 3, 17, 210);     // 0xC86044D2, range 200-219 "Not enough space"
constexpr uint32_t FsDirNotEmpty = mk_result(25, 7, 17, 240);        // [INFERENCE] 3dbrew lists no description for it; inside "Unacceptable" 230-339
constexpr uint32_t FsInvalidPath = mk_result(25, 7, 17, 702);
constexpr uint32_t FsInvalidOpenFlags = mk_result(25, 7, 17, 230);   // 230 "Invalid open-flags / permissions"
constexpr uint32_t FsNotSupported = mk_result(25, 6, 17, 760);       // range 760-779 "Not supported"
constexpr uint32_t FsAccessDenied = mk_result(25, 7, 17, 630);       // range 630-660 "Access denied"
constexpr uint32_t FsNotInitialized = mk_result(25, 5, 17, 730);     // range 730-749 "Not initialized"
}  // namespace res

// ---- IPC ----------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kCmdBufferOffset = 0x80;     // from the thread local storage
constexpr uint32_t kStaticBufferOffset = 0x180; // static buffer descriptors of the caller (receive side), from the TLS
constexpr uint32_t kMsgWords = 64;

constexpr uint32_t make_header(uint32_t id, uint32_t normal, uint32_t translate) { return id << 16 | (normal & 0x3F) << 6 | (translate & 0x3F); }
// Translate descriptors (3dbrew "IPC")
constexpr uint32_t desc_pid() { return 0x20; }                                      // "Current process ID" descriptor
constexpr uint32_t desc_copy_handles(uint32_t n) { return (n - 1) << 26; }          // copy handle(s)
constexpr uint32_t desc_move_handles(uint32_t n) { return (n - 1) << 26 | 0x10; }
constexpr uint32_t desc_static_buffer(uint32_t size, uint32_t id) { return size << 14 | id << 10 | 2; }
constexpr uint32_t desc_buffer_write(uint32_t size) { return size << 4 | 0xC; }     // mapped buffer the callee writes into
constexpr uint32_t desc_buffer_read(uint32_t size) { return size << 4 | 0x8; }

struct Msg {
    uint32_t w[kMsgWords] = {};
    uint32_t id() const { return w[0] >> 16; }
    uint32_t normal() const { return w[0] >> 6 & 0x3F; }
    uint32_t translate() const { return w[0] & 0x3F; }
};

class Service;
class Hle;
class Srv;
class Gsp;
class Hid;
class Apt;
class Dsp;

// An open connection: what a session handle in the guest's table refers to.
struct Session {
    std::string name;  // port or service name, or a label for a file/directory object
    std::shared_ptr<Service> service;
};

// What the HLE needs from the process it serves. Handles are values of the guest's handle table.
class Env {
public:
    virtual ~Env() = default;
    // guest memory, host side (permissions ignored); false when a page is not mapped
    virtual bool read(uint32_t addr, void* dst, uint32_t n) = 0;
    virtual bool write(uint32_t addr, const void* src, uint32_t n) = 0;
    // kernel objects handed to the guest
    virtual uint32_t create_event(bool sticky, const std::string& label) = 0;
    virtual uint32_t create_mutex(const std::string& label) = 0;
    virtual uint32_t create_semaphore(int32_t initial, int32_t max, const std::string& label) = 0;
    virtual uint32_t create_shared_memory(uint32_t size, const std::string& label) = 0;  // the guest maps it with svcMapMemoryBlock
    virtual uint32_t create_session(std::shared_ptr<Session> s) = 0;
    virtual uint8_t* shared_memory(uint32_t handle, uint32_t* size) = 0;                 // host bytes of a block created above
    // guest or HLE created objects
    virtual void signal_event(uint32_t handle) = 0;
    virtual void clear_event(uint32_t handle) = 0;
    virtual void release_semaphore(uint32_t handle, int32_t count) = 0;
    virtual uint32_t process_id() = 0;
    virtual uint64_t ticks() = 0;  // ARM11 system ticks, 268 111 856 Hz
    // the title is to stop (err:f): the host unwinds the calling thread once the reply is written
    virtual void exit_process(int code) = 0;
    virtual void log(const std::string& line) = 0;
};

struct Call {
    Hle& hle;
    Env& env;
    uint32_t tls;
    const Msg& in;
    Msg& out;
    uint32_t id() const { return in.id(); }
    // Writes the reply header and the result word. `normal` counts the result word.
    void reply(uint32_t normal, uint32_t translate, uint32_t result = res::Success) const {
        out.w[0] = make_header(in.id(), normal, translate);
        out.w[1] = result;
    }
    // Result-only reply
    void done(uint32_t result = res::Success) const { reply(1, 0, result); }
    uint64_t u64(uint32_t i) const { return uint64_t(in.w[i + 1]) << 32 | in.w[i]; }
    // The static buffer descriptor pair of the caller (receive side) number `n`: {descriptor, address} at TLS+0x180
    bool static_buffer(uint32_t n, uint32_t& addr, uint32_t& size) const;
};

class Service {
public:
    virtual ~Service() = default;
    virtual const char* name() const = 0;
    virtual void handle(Call& c) = 0;
};

// A service whose commands are registered by id.
class TableService : public Service {
public:
    void handle(Call& c) override;

protected:
    struct Entry {
        std::string name;
        std::function<void(Call&)> fn;
    };
    void cmd(uint32_t id, const char* name, std::function<void(Call&)> fn) { table_[id] = Entry{name, std::move(fn)}; }
    std::map<uint32_t, Entry> table_;
    Hle* hle_ = nullptr;
};

// ---- the title ----------------------------------------------------------------------------------------------------------------

struct Title {
    uint64_t program_id = 0;
    std::string product_code;                           // "CTR-P-AABE"
    std::shared_ptr<const arm11::Source> source;        // the plain NCSD or NCCH
    arm11::NcchInfo ncch;                               // of the executable NCCH inside `source`
    std::vector<arm11::ExeFsFile> exefs;
    uint64_t save_data_size = 0;                        // ExHeader save data size: the capacity of the save archive (0: 1 MiB)
    std::string save_dir;                               // host directory of the save-data archive (created on demand); empty: no save data
    std::vector<std::string> allowed_services;          // empty: all that exist; otherwise the ExHeader service access list
};

struct Config {
    Title title;
    bool trace = false;         // log every request and reply (words of the command buffer)
    std::string trace_ipc;      // like `trace` for the requests of the services whose name starts with this text (e.g. "fs:USER"), nothing else
    double clock_speed = 1.0;   // the display and DSP clocks run this many times faster than the console (a fast-forward for tests; guest tick counters stay in real time)
    bool vblank_thread = true;  // a 60 Hz host thread raises the display interrupts (tests call Hle::vblank() themselves)
    pica::BackendFactoryFn gpu_backend;  // the GPU backend below the register file (gpu_backend.hpp); empty: the software model
    pica::BackendFactoryFn gpu_shadow;   // with a factory: a second GPU model runs beside the first on the same commands and is compared with it (pica_shadow.hpp)
    std::string gpu_shadow_dir;          // where the shadow keeps the frames that differ most
};

struct RequestRecord {
    std::string service;
    uint32_t id;
    std::string name;  // empty when the command is not implemented
    uint64_t count = 0;
};

class Hle {
public:
    Hle(Env& env, Config cfg);
    ~Hle();
    Hle(const Hle&) = delete;
    Hle& operator=(const Hle&) = delete;

    // The port a title connects to with svcConnectToPort ("srv:", "err:f"); null when there is none of that name.
    std::shared_ptr<Session> connect_port(const std::string& name);
    // Services the request in the command buffer at tls+0x80 of the calling thread and writes the reply there.
    void handle_request(Session& s, uint32_t tls);
    // Raises the display interrupts of one 60 Hz frame (PDC0, PDC1) and the HID update.
    void vblank();
    // One DSP audio frame (4.889 ms): the sources advance, the audio pipe interrupt is raised. Driven by the same thread (tests call it themselves).
    void audio_frame();
    // The LCD as the title last handed it over (screen 0 top 400x240, 1 bottom 320x240); false before the first framebuffer.
    bool screenshot(uint32_t screen, pica::Image& img);
    // The input (keys, circle pad, touch, motion) the title sees from the next input sample on (see ctrhle/input.hpp; InputMixer merges sources).
    void set_input(const Input& in);
    // Audio: the DSP's final mix, 160 stereo pairs (interleaved s16 at 32 728.5 Hz) per call, once per audio frame while the DSP runs, on the frame thread.
    // Without a sink nothing is decoded or mixed. See DspModel for what is modelled.
    void set_audio_sink(std::function<void(const int16_t* stereo, uint32_t frames)> sink);
    // Debugging aid: `tap` gets the ADTS data of every AAC decode request the title makes on the DSP binary pipe (see DspModel).
    void set_aac_tap(std::function<void(const uint8_t* data, uint32_t size)> tap);
    // Logs the next `n` GPU draws in detail (target, viewport, state, the first vertices).
    void log_draws(uint32_t n);
    // Saves the render target as a PNG after every logged draw that wrote pixels (set before the run).
    void set_gpu_dump_dir(const std::string& dir);
    // Worker threads of the GPU model besides the one that submits a command list (see pica::Gpu::set_worker_threads); set before the run.
    void set_gpu_threads(unsigned n);
    // Draws the LCD screens through the GPU backend's own output (see pica::GpuBackend::present); `rects` are the top and bottom screen in output pixels.
    // False: the backend has none, read the screens with screenshot().
    bool present_screens(const pica::PresentRect rects[2], uint32_t out_width, uint32_t out_height, pica::Image* capture = nullptr);
    const char* gpu_backend_name() const;
    // How many GX display transfers the title has issued so far: its frames, whatever the speed of the model (a title sends one per screen it draws).
    uint64_t display_transfers() const;
    // The 60 Hz display interrupts raised so far: the console's clock (guest seconds are this over 60), which follows the speed of the model.
    uint64_t vblanks() const { return vblanks_; }
    // Changes the speed of the display and DSP clocks while the title runs (`Config::clock_speed` sets the start value; control `speed`).
    void set_clock_speed(double speed) { clock_speed_ = speed > 0 ? speed : 1.0; }
    // One line of GPU statistics, with the features a draw asked for that the model does not implement.
    std::string gpu_summary();
    // What only the GPU backend counts (surface write-backs by reason, programs compiled, draws left to the software model); empty for the software model.
    std::string gpu_backend_summary();
    // The comparison of the shadow GPU with the first (Config::gpu_shadow); empty without one.
    std::string gpu_shadow_summary();
    std::string dsp_summary();

    Env& env() { return env_; }
    const Config& config() const { return cfg_; }
    // The services and commands requested so far, in the order of their first request.
    std::vector<RequestRecord> requests() const;
    void note_request(const std::string& service, uint32_t id, const std::string& name);
    void log(const std::string& s) { env_.log(s); }
    void logf(const char* fmt, ...) CTRHLE_PRINTF_LIKE(2, 3);

    // the service registry (srv:GetServiceHandle)
    std::shared_ptr<Service> find_service(const std::string& name);
    bool service_known(const std::string& name) const;
    // srv notifications
    void publish_notification(uint32_t id);       // takes the service lock
    void publish_notification_locked(uint32_t id);

    // services that others reach into
    Gsp& gsp() { return *gsp_; }
    Hid& hid() { return *hid_; }
    Apt& apt() { return *apt_; }
    Dsp& dsp() { return *dsp_; }
    void register_srv(const std::shared_ptr<Srv>& s);  // a srv: session that can be sent notifications
    std::mutex& mutex() { return mu_; }

private:
    Env& env_;
    Config cfg_;
    std::mutex mu_;  // all service state but the DSP's: guest threads and the frame thread
    std::mutex dsp_mu_;  // the DSP's: its audio frames must not wait for a command list the GPU model is drawing under mu_
    mutable std::mutex req_mu_;  // requests_, request_index_
    std::map<std::string, std::shared_ptr<Service>> services_;
    std::vector<RequestRecord> requests_;
    std::map<std::pair<std::string, uint32_t>, size_t> request_index_;
    std::vector<std::weak_ptr<Srv>> srv_sessions_;
    std::shared_ptr<Gsp> gsp_;
    std::shared_ptr<Hid> hid_;
    std::shared_ptr<Apt> apt_;
    std::shared_ptr<Dsp> dsp_;
    std::thread frame_thread_, audio_thread_;
    std::mutex stop_mu_;
    std::condition_variable stop_cv_;
    std::atomic<double> clock_speed_{1.0};
    std::atomic<uint64_t> vblanks_{0};
    bool stop_ = false;
};

// Service factories (one per file), used by Hle's constructor.
std::shared_ptr<Service> make_errf(Hle&);
std::shared_ptr<Service> make_cfg(Hle&);
std::shared_ptr<Service> make_ptm(Hle&);
std::shared_ptr<Service> make_ac(Hle&);
std::shared_ptr<Service> make_ndm(Hle&);
std::shared_ptr<Service> make_y2r(Hle&);
std::shared_ptr<Service> make_fs(Hle&);

}  // namespace ctrhle
