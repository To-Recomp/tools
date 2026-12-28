// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "internal.hpp"

namespace ctrhle {

bool Call::static_buffer(uint32_t n, uint32_t& addr, uint32_t& size) const {
    uint32_t d[2];
    if (!env.read(tls + kStaticBufferOffset + 8 * n, d, 8)) return false;
    if ((d[0] & 0xF) != 2) return false;  // not a static buffer descriptor
    size = d[0] >> 14;
    addr = d[1];
    return true;
}

void TableService::handle(Call& c) {
    auto it = table_.find(c.id());
    if (it == table_.end()) {
        hle_->note_request(name(), c.id(), "");
        std::string words;
        char b[16];
        for (uint32_t i = 1; i <= c.in.normal() + c.in.translate() && i < 16; i++) {
            std::snprintf(b, sizeof b, " %08x", c.in.w[i]);
            words += b;
        }
        hle_->logf("hle: %s command 0x%04x not implemented (header %08x):%s", name(), c.id(), c.in.w[0], words.c_str());
        c.out.w[0] = make_header(c.id(), 1, 0);
        c.out.w[1] = res::InvalidCommandHeader;
        return;
    }
    hle_->note_request(name(), c.id(), it->second.name);
    it->second.fn(c);
}

void Hle::logf(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    env_.log(buf);
}

void Hle::note_request(const std::string& service, uint32_t id, const std::string& name) {
    std::lock_guard<std::mutex> g(req_mu_);
    auto key = std::make_pair(service, id);
    auto it = request_index_.find(key);
    if (it == request_index_.end()) {
        request_index_[key] = requests_.size();
        requests_.push_back(RequestRecord{service, id, name, 1});
        logf("hle: first request %s 0x%04x %s", service.c_str(), id, name.empty() ? "(not implemented)" : name.c_str());
    } else {
        requests_[it->second].count++;
    }
}

std::vector<RequestRecord> Hle::requests() const {
    std::lock_guard<std::mutex> g(req_mu_);
    return requests_;
}

void Hle::register_srv(const std::shared_ptr<Srv>& s) { srv_sessions_.push_back(s); }

void Hle::publish_notification_locked(uint32_t id) {
    for (auto& w : srv_sessions_)
        if (auto s = w.lock()) s->notify(id);
}

void Hle::publish_notification(uint32_t id) {
    std::lock_guard<std::mutex> g(mu_);
    publish_notification_locked(id);
}

bool Hle::service_known(const std::string& name) const { return services_.count(name) != 0; }

std::shared_ptr<Service> Hle::find_service(const std::string& name) {
    auto it = services_.find(name);
    return it == services_.end() ? nullptr : it->second;
}

Hle::Hle(Env& env, Config cfg) : env_(env), cfg_(std::move(cfg)) {
    auto apt = std::make_shared<Apt>(*this);
    apt_ = apt;
    gsp_ = std::make_shared<Gsp>(*this);
    hid_ = std::make_shared<Hid>(*this);
    services_["APT:U"] = services_["APT:S"] = services_["APT:A"] = apt;
    services_["gsp::Gpu"] = gsp_;
    services_["hid:USER"] = hid_;
    services_["fs:USER"] = make_fs(*this);
    services_["err:f"] = make_errf(*this);
    services_["cfg:u"] = make_cfg(*this);
    services_["ptm:u"] = make_ptm(*this);
    services_["ac:u"] = make_ac(*this);
    dsp_ = std::make_shared<Dsp>(*this);
    services_["dsp::DSP"] = dsp_;
    services_["ndm:u"] = make_ndm(*this);
    services_["y2r:u"] = make_y2r(*this);
    clock_speed_ = cfg_.clock_speed > 0 ? cfg_.clock_speed : 1.0;
    if (cfg_.vblank_thread) {
        // Two host threads, one per clock: the display interrupts at 60 Hz (vblank takes the lock the GPU model holds for a whole command list, a
        // tenth of a second) and the DSP audio frames (160 samples at 32 728.5 Hz, which the DSP's own lock keeps independent of the GPU). One
        // thread for both made the audio frames late by every draw and then run in a burst.
        using clock = std::chrono::steady_clock;
        auto run_clock = [this](std::chrono::nanoseconds period, std::chrono::nanoseconds max_behind, void (Hle::*tick)()) {
            std::unique_lock<std::mutex> lk(stop_mu_);
            auto next = clock::now() + std::chrono::nanoseconds(int64_t(double(period.count()) / clock_speed_));
            while (!stop_) {
                if (stop_cv_.wait_until(lk, next, [this] { return stop_; })) break;
                lk.unlock();
                (this->*tick)();
                lk.lock();
                next += std::chrono::nanoseconds(int64_t(double(period.count()) / clock_speed_));
                // a clock that fell further behind than `max_behind` (the host did not schedule it) goes on from now
                if (clock::now() - next > max_behind) next = clock::now();
            }
        };
        // the periods of the console; run_clock divides them by the current speed at every tick
        const auto kVblank = std::chrono::nanoseconds(16666667);
        const auto kAudio = std::chrono::nanoseconds(int64_t(double(uint64_t(dsp::kFrameTicks) * 1000000000ull / 268111856ull)));
        frame_thread_ = std::thread(run_clock, kVblank, std::chrono::nanoseconds::max(), &Hle::vblank);
        audio_thread_ = std::thread(run_clock, kAudio, 8 * kAudio, &Hle::audio_frame);
    }
}

Hle::~Hle() {
    {
        std::lock_guard<std::mutex> g(stop_mu_);
        stop_ = true;
    }
    stop_cv_.notify_all();
    if (frame_thread_.joinable()) frame_thread_.join();
    if (audio_thread_.joinable()) audio_thread_.join();
}

void Hle::vblank() {
    vblanks_++;
    std::lock_guard<std::mutex> g(mu_);
    gsp_->vblank();
    hid_->update();
}

void Hle::set_audio_sink(std::function<void(const int16_t*, uint32_t)> sink) {
    std::lock_guard<std::mutex> g(dsp_mu_);
    dsp_->set_audio_sink(std::move(sink));
}

void Hle::set_aac_tap(std::function<void(const uint8_t*, uint32_t)> tap) {
    std::lock_guard<std::mutex> g(dsp_mu_);
    dsp_->model_mut().on_aac_request = std::move(tap);
}

void Hle::set_input(const Input& in) {
    std::lock_guard<std::mutex> g(mu_);
    hid_->set_input(in);
}

bool Hle::screenshot(uint32_t screen, pica::Image& img) {
    std::lock_guard<std::mutex> g(mu_);
    return gsp_->read_screen(screen, img);
}

bool Hle::present_screens(const pica::PresentRect rects[2], uint32_t out_width, uint32_t out_height, pica::Image* capture) {
    // the framebuffer info is read under the lock; the drawing is not, so that the guest keeps submitting command lists meanwhile
    pica::ScreenRef refs[2];
    {
        std::lock_guard<std::mutex> g(mu_);
        gsp_->screen_refs(refs);
    }
    return gsp_->gpu().present(refs, rects, out_width, out_height, capture);
}

const char* Hle::gpu_backend_name() const { return gsp_->gpu().backend_name(); }

void Hle::set_gpu_dump_dir(const std::string& d) { gsp_->set_gpu_dump_dir(d); }
void Hle::set_gpu_threads(unsigned n) { gsp_->gpu().set_worker_threads(n); }
uint64_t Hle::display_transfers() const { return gsp_->transfers(); }
void Hle::log_draws(uint32_t n) { gsp_->log_draws(n); }  // no lock: an atomic, and the GPU model holds the lock for a whole command list

std::string Hle::gpu_summary() {
    std::lock_guard<std::mutex> g(mu_);
    return gsp_->gpu_summary();
}

std::string Hle::gpu_backend_summary() {
    std::lock_guard<std::mutex> g(mu_);
    return gsp_->gpu().backend_summary();
}

std::string Hle::gpu_shadow_summary() {
    std::lock_guard<std::mutex> g(mu_);
    return gsp_->shadow_summary();
}

std::string Hle::dsp_summary() {
    std::lock_guard<std::mutex> g(dsp_mu_);
    return dsp_->model().describe();
}

void Hle::audio_frame() {
    std::lock_guard<std::mutex> g(dsp_mu_);
    dsp_->audio_frame();
}

std::shared_ptr<Session> Hle::connect_port(const std::string& name) {
    if (name == "srv:") {
        auto srv = std::make_shared<Srv>(*this);
        {
            std::lock_guard<std::mutex> g(mu_);
            register_srv(srv);
        }
        return std::make_shared<Session>(Session{name, srv});
    }
    if (name == "err:f") return std::make_shared<Session>(Session{name, find_service("err:f")});
    return nullptr;
}

void Hle::handle_request(Session& s, uint32_t tls) {
    Msg in, out;
    if (!env_.read(tls + kCmdBufferOffset, in.w, sizeof in.w)) {
        // the thread's command buffer is not mapped: nothing can be answered
        logf("hle: command buffer of the calling thread is not readable (tls 0x%08x)", tls);
        return;
    }
    {
        std::lock_guard<std::mutex> g(s.service.get() == dsp_.get() ? dsp_mu_ : mu_);
        Call c{*this, env_, tls, in, out};
        s.service->handle(c);
    }
    const uint32_t words = 1 + out.normal() + out.translate();
    if (cfg_.trace || (!cfg_.trace_ipc.empty() && s.name.compare(0, cfg_.trace_ipc.size(), cfg_.trace_ipc) == 0)) {
        std::string rq, rp;
        char b[16];
        for (uint32_t i = 0; i < 1 + in.normal() + in.translate() && i < kMsgWords; i++) std::snprintf(b, sizeof b, " %08x", in.w[i]), rq += b;
        for (uint32_t i = 0; i < words && i < kMsgWords; i++) std::snprintf(b, sizeof b, " %08x", out.w[i]), rp += b;
        logf("ipc %s request%s -> reply%s", s.name.c_str(), rq.c_str(), rp.c_str());
    }
    env_.write(tls + kCmdBufferOffset, out.w, 4 * std::min<uint32_t>(words, kMsgWords));
}

}  // namespace ctrhle
