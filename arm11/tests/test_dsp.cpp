// SPDX-License-Identifier: GPL-3.0-or-later
// DspModel: the audio pipe protocol, the double-buffered shared memory regions and the source bookkeeping, against a flat DSP memory.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "check.hpp"
#include "ctrhle/dsp_model.hpp"

using namespace ctrhle;
using namespace ctrhle::dsp;

namespace {

struct Mem : DspMemory {
    std::vector<uint8_t> m = std::vector<uint8_t>(kMemorySize);
    bool read(uint32_t o, void* d, uint32_t n) override { return o + n <= m.size() && (std::memcpy(d, &m[o], n), true); }
    bool write(uint32_t o, const void* s, uint32_t n) override { return o + n <= m.size() && (std::memcpy(&m[o], s, n), true); }
    uint16_t u16(uint32_t o) const { return uint16_t(m[o] | m[o + 1] << 8); }
    uint32_t u32(uint32_t o) const { return m[o] | m[o + 1] << 8 | m[o + 2] << 16 | uint32_t(m[o + 3]) << 24; }
    void p16(uint32_t o, uint16_t v) { m[o] = uint8_t(v), m[o + 1] = uint8_t(v >> 8); }
    void p32(uint32_t o, uint32_t v) { p16(o, uint16_t(v)), p16(o + 2, uint16_t(v >> 16)); }
    void p32dsp(uint32_t o, uint32_t v) { p32(o, v << 16 | v >> 16); }  // middle-endian: the 16-bit halves swapped
    uint32_t u32dsp(uint32_t o) const { const uint32_t v = u32(o); return v << 16 | v >> 16; }
    uint32_t cfg(uint32_t region, uint32_t src) const { return kRegionOffset[region] + off::SourceConfiguration + src * off::ConfigSize; }
    uint32_t sts(uint32_t region, uint32_t src) const { return kRegionOffset[region] + off::SourceStatus + src * off::StatusSize; }
};

struct Rig {
    Mem mem;
    DspModel dsp{mem};
    std::vector<std::pair<InterruptType, PipeId>> irq;
    Rig() { dsp.on_interrupt = [this](InterruptType t, PipeId p) { irq.emplace_back(t, p); }; }
    void audio(uint8_t cmd) {
        const uint8_t b[4] = {cmd, 0, 0, 0};
        dsp.pipe_write(PipeId::Audio, b, 4);
    }
    void start() { audio(0); }
    size_t count(InterruptType t, PipeId p) const {
        size_t n = 0;
        for (auto& e : irq) n += e.first == t && e.second == p;
        return n;
    }
};

// The application finishes a region by writing its configuration and bumping its frame counter above the other region's.
void present(Rig& r, uint32_t region, uint16_t counter) { r.mem.p16(kRegionOffset[region] + off::FrameCounter, counter); }

void test_layout() {
    // the structure table, in pipe order, as DSP word addresses of region 0
    CHECK_EQ(kStructOffsets[0], uint32_t(0x7FFE));                       // frame counter: the last u16 of the region
    CHECK_EQ(0x8000 + kStructOffsets[1] / 2, uint32_t(0x9E92));          // source configuration
    CHECK_EQ(0x8000 + kStructOffsets[2] / 2, uint32_t(0x8680));          // source status
    CHECK_EQ(0x8000 + kStructOffsets[4] / 2, uint32_t(0x9430));          // DSP configuration
    CHECK_EQ(0x8000 + kStructOffsets[5] / 2, uint32_t(0x8400));          // DSP status
    // sizes tile the region without overlap: 24 sources * 192 bytes, 24 * 12 bytes
    CHECK_EQ(off::SourceConfiguration + kNumSources * off::ConfigSize, off::AdpcmCoefficients);
    CHECK_EQ(off::SourceStatus + kNumSources * off::StatusSize, uint32_t(0xE20));
    CHECK_EQ(kRegionOffset[1] - kRegionOffset[0], uint32_t(0x20000));    // second region: first | 0x10000 as a DSP word address
}

void test_pipe_protocol() {
    Rig r;
    CHECK(r.dsp.state() == State::Off);
    CHECK_EQ(r.dsp.recv_data(), uint16_t(1));
    r.dsp.tick();  // nothing runs while the DSP is off
    CHECK_EQ(r.dsp.frames(), uint64_t(0));
    CHECK_EQ(r.irq.size(), size_t(0));
    r.start();
    CHECK(r.dsp.state() == State::On);
    CHECK_EQ(r.dsp.recv_data(), uint16_t(0));
    CHECK_EQ(r.count(InterruptType::Pipe, PipeId::Audio), size_t(1));  // data on the audio pipe
    CHECK_EQ(r.dsp.pipe_readable(2), 32u);
    auto count = r.dsp.pipe_read(2, 2);
    CHECK_EQ(count.size(), size_t(2));
    CHECK_EQ(count[0], 15);
    auto addrs = r.dsp.pipe_read(2, 100);  // reads stop at what is there
    CHECK_EQ(addrs.size(), size_t(30));
    CHECK_EQ(addrs[0] | addrs[1] << 8, 0xBFFF);
    CHECK_EQ(addrs[2] | addrs[3] << 8, 0x9E92);
    CHECK_EQ(addrs[28] | addrs[29] << 8, 0xAC5C);
    // every audio frame raises the audio pipe interrupt
    r.irq.clear();
    r.dsp.tick();
    r.dsp.tick();
    CHECK_EQ(r.count(InterruptType::Pipe, PipeId::Audio), size_t(2));
    CHECK_EQ(r.dsp.frames(), uint64_t(2));
    // a wrong-sized write is ignored; unknown state change stops the DSP
    const uint8_t two[2] = {1, 0};
    r.dsp.pipe_write(PipeId::Audio, two, 2);
    CHECK(r.dsp.state() == State::On);
    r.audio(9);
    CHECK(r.dsp.state() == State::Off);
}

void test_shutdown_sleep_timing() {
    Rig r;
    r.start();
    r.audio(1);  // shutdown: takes effect at the next frame, the answer register says "not yet" meanwhile
    CHECK_EQ(r.dsp.recv_data(), uint16_t(1));
    CHECK(!r.dsp.recv_data_ready());
    CHECK(r.dsp.state() == State::On);
    r.irq.clear();
    r.dsp.tick();  // the frame is still produced, then the DSP stops
    CHECK_EQ(r.count(InterruptType::Pipe, PipeId::Audio), size_t(1));
    CHECK(r.dsp.state() == State::Off);
    r.dsp.tick();
    CHECK_EQ(r.count(InterruptType::Zero, PipeId::Debug), size_t(0));
    r.dsp.tick();  // two frames after the request the reply is ready and interrupt 0 says so
    CHECK_EQ(r.count(InterruptType::Zero, PipeId::Debug), size_t(1));
    CHECK(r.dsp.recv_data_ready());
    // sleep takes three frames; wake up publishes the structure table again
    r.start();
    r.audio(3);
    r.dsp.tick();
    CHECK(r.dsp.state() == State::Sleeping);
    r.dsp.tick(), r.dsp.tick();
    CHECK(!r.dsp.recv_data_ready());
    r.dsp.tick();  // three frames after the request
    CHECK(r.dsp.recv_data_ready());
    r.dsp.pipe_read(2, 100);
    r.audio(2);
    CHECK(r.dsp.state() == State::On);
    CHECK_EQ(r.dsp.pipe_readable(2), 32u);
}

void test_binary_pipe() {
    Rig r;
    r.start();
    uint8_t req[32] = {1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x20, 0, 0, 0};  // decode AAC, init
    r.irq.clear();
    r.dsp.pipe_write(PipeId::Binary, req, 32);
    CHECK_EQ(r.count(InterruptType::Pipe, PipeId::Binary), size_t(1));
    auto resp = r.dsp.pipe_read(3, 32);
    CHECK_EQ(resp.size(), size_t(32));
    CHECK(std::memcmp(resp.data() + 8, req + 8, 24) == 0);  // parameters echoed
    CHECK_EQ(resp[4], 0);                                   // result: success
    req[2] = 1;                                             // decode a frame: not implemented, answered with an error and counted
    r.dsp.pipe_write(PipeId::Binary, req, 32);
    resp = r.dsp.pipe_read(3, 32);
    CHECK_EQ(resp[4], 1);
    CHECK_EQ(r.dsp.codec_requests(), uint64_t(1));
}

void test_source_bookkeeping() {
    Rig r;
    r.start();
    // region 0 is the one the application wrote (higher counter): source 3 gets an enable, a sync count, a rate of 0.5 and an embedded buffer of
    // 400 samples with id 7
    const uint32_t c = r.mem.cfg(0, 3);
    r.mem.p32(c + 0x00, 1u << 16 | 1u << 18 | 1u << 28 | 1u << 30);  // enable, rate, sync count, embedded buffer dirty
    r.mem.m[c + 0xA0] = 1;
    r.mem.p16(c + 0xA2, 5);
    const float rate = 0.5f;
    uint32_t rb;
    std::memcpy(&rb, &rate, 4);
    r.mem.p32(c + 0x34, rb);
    r.mem.p32dsp(c + 0xAC, 0x20000000);
    r.mem.p32dsp(c + 0xB0, 400);
    r.mem.p16(c + 0xBE, 7);
    present(r, 0, 1);
    r.dsp.tick();
    // the DSP acknowledged the dirty flags in the region it read, and wrote its status into the other region
    CHECK_EQ(r.mem.u32(c), 0u);
    const uint32_t s = r.mem.sts(1, 3);
    CHECK_EQ(r.mem.m[s], 1);                    // enabled
    CHECK_EQ(r.mem.m[s + 1], 0);                // an embedded buffer does not raise "current buffer id changed"
    CHECK_EQ(r.mem.u16(s + 2), 5);              // sync count echoed
    CHECK_EQ(r.mem.u32dsp(s + 4), 80u);         // one frame at rate 0.5: 160 * 0.5 samples
    CHECK_EQ(r.mem.u16(s + 8), 7);              // playing buffer 7
    CHECK_EQ(r.mem.u16(s + 10), 0);             // nothing finished
    // the application hands back region 1: the DSP now reads region 1 (higher counter) and writes region 0; the source keeps playing
    present(r, 1, 2);
    for (int i = 0; i < 4; i++) {  // 80 samples per frame: after 5 frames in total 400 samples are done
        r.dsp.tick();
    }
    const uint32_t s0 = r.mem.sts(0, 3);
    CHECK_EQ(r.mem.u16(s0 + 10), 0);            // the 400th sample was the last of the frame: the DSP finds the queue empty one frame later
    CHECK_EQ(r.mem.m[s0 + 1], 0);               // nothing new started
    CHECK(r.dsp.source(3).queue.empty());
    present(r, 0, 3);
    r.dsp.tick();                               // nothing left to play: the source switches itself off
    const uint32_t s1 = r.mem.sts(1, 3);
    CHECK_EQ(r.mem.m[s1], 0);                   // disabled
    CHECK_EQ(r.mem.m[s1 + 1], 1);               // current buffer id changed (to 0)
    CHECK_EQ(r.mem.u16(s1 + 8), 0);             // no current buffer
    CHECK_EQ(r.mem.u16(s1 + 10), 7);            // the one that finished
    CHECK_EQ(r.mem.u32dsp(s1 + 4), 0u);
    // a source that was never enabled stays idle
    CHECK_EQ(r.mem.m[r.mem.sts(0, 4)], 0);
}

void test_queue_and_loop() {
    Rig r;
    r.start();
    const uint32_t c = r.mem.cfg(0, 0);
    r.mem.p32(c, 1u << 16 | 1u << 19);  // enable, buffer queue
    r.mem.m[c + 0xA0] = 1;
    r.mem.p16(c + 0x4A, 0b101);         // buffers 0 and 2 dirty
    const uint32_t b0 = c + 0x4C, b2 = c + 0x4C + 2 * 20;
    r.mem.p32dsp(b0, 0x1000), r.mem.p32dsp(b0 + 4, 100), r.mem.p16(b0 + 0x10, 11);
    r.mem.p32dsp(b2, 0x2000), r.mem.p32dsp(b2 + 4, 100), r.mem.p16(b2 + 0x10, 12), r.mem.m[b2 + 0xF] = 1;  // buffer 2 loops
    present(r, 0, 1);
    r.dsp.tick();  // rate 1: 160 samples: buffer 11 (100) done, buffer 12 started and 60 in
    CHECK_EQ(r.mem.u16(r.mem.sts(1, 0) + 8), 12);
    CHECK_EQ(r.mem.u32dsp(r.mem.sts(1, 0) + 4), 60u);
    CHECK_EQ(r.mem.u16(r.mem.sts(1, 0) + 10), 0);  // the queue is not empty: no "last buffer" yet
    present(r, 1, 2);
    r.dsp.tick();  // 160 more: the looping buffer wraps and keeps going
    CHECK_EQ(r.dsp.source(0).queue.size(), size_t(1));
    CHECK_EQ(r.mem.u16(r.mem.sts(0, 0) + 10), 0);
    // reset flag drops everything
    const uint32_t c1 = r.mem.cfg(1, 0);
    r.mem.p32(c1, 1u << 29);
    present(r, 1, 3);
    r.dsp.tick();
    CHECK(r.dsp.source(0).queue.empty());
    CHECK(!r.dsp.source(0).enabled);
}

// "Current buffer id changed" is a notification the application acts on once (it frees the buffers before the one now playing). The DSP runs in
// step with an application that keeps up; one that is late must not find the notification overwritten by the next frame's status, so it stays until
// the application has finished a frame of its own, and it then names the buffer that plays at that moment.
void test_buffer_change_notification_waits_for_the_application() {
    Rig r;
    r.start();
    const uint32_t c = r.mem.cfg(0, 0);
    r.mem.p32(c, 1u << 16 | 1u << 19);  // enable, buffer queue: buffers of 100, 100 and 1000 samples, ids 11, 12, 13
    r.mem.m[c + 0xA0] = 1;
    r.mem.p16(c + 0x4A, 0b111);
    const uint32_t len[3] = {100, 100, 1000};
    for (uint32_t b = 0; b < 3; b++) {
        const uint32_t q = c + 0x4C + b * 20;
        r.mem.p32dsp(q, 0x1000 + 0x100 * b), r.mem.p32dsp(q + 4, len[b]), r.mem.p16(q + 0x10, uint16_t(11 + b));
    }
    present(r, 0, 1);
    const uint32_t st = r.mem.sts(1, 0);
    r.dsp.tick();                       // 160 samples: buffer 11 done, buffer 12 started 60 samples ago
    CHECK_EQ(r.mem.m[st + 1], 1);
    CHECK_EQ(r.mem.u16(st + 8), 12);
    r.dsp.tick();                       // the application did not look: buffer 12 ended, buffer 13 plays
    CHECK_EQ(r.mem.m[st + 1], 1);       // still announced
    CHECK_EQ(r.mem.u16(st + 8), 13);    // and it names what plays now
    r.dsp.tick();                       // no new buffer started, the application is still late
    CHECK_EQ(r.mem.m[st + 1], 1);
    CHECK(r.dsp.held() >= 2);
    present(r, 1, 2);                   // the application finished a frame: the notification was seen
    r.dsp.tick();
    const uint32_t st2 = r.mem.sts(0, 0);
    CHECK_EQ(r.mem.m[st2 + 1], 0);
    CHECK_EQ(r.mem.u16(st2 + 8), 13);
    // the notification that the queue ran dry (current buffer 0) is kept the same way
    for (int i = 0; i < 5; i++) r.dsp.tick();  // 1000 samples of buffer 13 are over after seven frames in all
    CHECK(r.dsp.source(0).queue.empty());
    CHECK_EQ(r.mem.m[st2 + 1], 1);
    CHECK_EQ(r.mem.u16(st2 + 8), 0);
    r.dsp.tick(), r.dsp.tick();
    CHECK_EQ(r.mem.m[st2 + 1], 1);
    CHECK_EQ(r.mem.u16(st2 + 10), 13);
    present(r, 0, 3);
    r.dsp.tick();
    CHECK_EQ(r.mem.m[r.mem.sts(1, 0) + 1], 0);
}

// The play position that comes with an embedded buffer is where that buffer starts: it must not rewind the buffer that is playing.
void test_embedded_buffer_position_keeps_queue() {
    Rig r;
    r.start();
    const uint32_t c = r.mem.cfg(0, 0);
    r.mem.p32(c, 1u << 16 | 1u << 19);  // enable, buffer queue: one buffer of 1000 samples
    r.mem.m[c + 0xA0] = 1;
    r.mem.p16(c + 0x4A, 1);
    r.mem.p32dsp(c + 0x4C, 0x1000), r.mem.p32dsp(c + 0x4C + 4, 1000), r.mem.p16(c + 0x4C + 0x10, 1);
    present(r, 0, 1);
    r.dsp.tick();  // announced as a queue buffer
    CHECK_EQ(r.mem.m[r.mem.sts(1, 0) + 1], 1);
    r.dsp.tick();  // 320 samples in
    CHECK_EQ(r.dsp.source(0).position, 320u);
    // an embedded buffer of 500 samples with play position 0 arrives while buffer 1 is playing
    const uint32_t c1 = r.mem.cfg(1, 0);
    r.mem.p32(c1, 1u << 30 | 1u << 21);
    r.mem.p32dsp(c1 + 0xA4, 0);
    r.mem.p32dsp(c1 + 0xAC, 0x2000), r.mem.p32dsp(c1 + 0xB0, 500), r.mem.p16(c1 + 0xBE, 2);
    present(r, 1, 2);
    r.dsp.tick();
    CHECK_EQ(r.dsp.source(0).position, 480u);  // buffer 1 went on from 320, it was not replayed
    CHECK_EQ(r.dsp.source(0).queue.size(), size_t(2));
    CHECK_EQ(r.mem.u16(r.mem.sts(0, 0) + 8), 1);
    // 1020 samples are left (520 of buffer 1, 500 of the embedded one), 160 per frame: seven frames
    int frames = 0;
    while (r.dsp.source(0).finished < 2 && frames < 100) r.dsp.tick(), frames++;
    CHECK_EQ(frames, 7);
    CHECK_EQ(r.dsp.source(0).consumed, uint64_t(1500));
}

// The source consumes one buffer per (length / rate) of audio, in every format: 160 output samples take rate * 160 input samples.
void test_consumption_rate() {
    Rig r;
    r.start();
    const float rate = 1.467f;  // 48 000 Hz in a 32 728 Hz frame clock
    uint32_t rb;
    std::memcpy(&rb, &rate, 4);
    uint32_t counter = 0, id = 1;
    uint64_t handed = 0;
    int region = 0;
    for (int frame = 0; frame < 2000; frame++) {
        const uint32_t c = r.mem.cfg(region, 0);
        if (frame == 0) {
            r.mem.p32(c, 1u << 16 | 1u << 18);
            r.mem.m[c + 0xA0] = 1;
            r.mem.p32(c + 0x34, rb);
        }
        // keep two buffers of 1536 samples queued, as an application that watches the status would
        if (r.dsp.source(0).queue.size() < 2 || frame == 0) {
            uint32_t d = r.mem.u32(c) | 1u << 19;
            r.mem.p32(c, d);
            r.mem.p16(c + 0x4A, 1);
            r.mem.p32dsp(c + 0x4C, 0x1000), r.mem.p32dsp(c + 0x4C + 4, 1536), r.mem.p16(c + 0x4C + 0x10, uint16_t(id++));
            handed += 1536;
        }
        present(r, uint32_t(region), uint16_t(++counter));
        r.dsp.tick();
        region ^= 1;
    }
    // 2000 frames at 1.467 * 160 samples: what the DSP played, give or take the buffer in flight
    const double played = double(r.dsp.source(0).consumed);
    CHECK(played > 2000 * 1.467 * 160 - 2.0);
    CHECK(played < 2000 * 1.467 * 160 + 2.0);
    CHECK(handed >= r.dsp.source(0).consumed);
    CHECK(r.dsp.source(0).queue.size() <= 3);
    CHECK(r.dsp.source(0).enabled);
}

// Buffers are played in id order, not in order of arrival: slots of the queue are read in slot order and the embedded buffer comes separately.
void test_buffers_play_in_id_order() {
    Rig r;
    r.start();
    const uint32_t c = r.mem.cfg(0, 0);
    r.mem.p32(c, 1u << 16 | 1u << 19 | 1u << 30);  // enable, queue, embedded buffer
    r.mem.m[c + 0xA0] = 1;
    r.mem.p32dsp(c + 0xAC, 0x3000), r.mem.p32dsp(c + 0xB0, 100), r.mem.p16(c + 0xBE, 10);  // embedded: id 10
    r.mem.p16(c + 0x4A, 0b0011);
    r.mem.p32dsp(c + 0x4C, 0x1000), r.mem.p32dsp(c + 0x4C + 4, 100), r.mem.p16(c + 0x4C + 0x10, 12);       // slot 0: id 12
    r.mem.p32dsp(c + 0x4C + 20, 0x2000), r.mem.p32dsp(c + 0x4C + 24, 100), r.mem.p16(c + 0x4C + 20 + 0x10, 11);  // slot 1: id 11
    present(r, 0, 1);
    r.dsp.tick();  // 160 samples: buffer 10 and 60 of buffer 11
    CHECK_EQ(r.mem.u16(r.mem.sts(1, 0) + 8), 11);
    CHECK_EQ(r.mem.m[r.mem.sts(1, 0) + 1], 1);
    CHECK_EQ(r.dsp.source(0).queue.size(), size_t(2));
    CHECK_EQ(r.dsp.source(0).queue.front().id, 11);
    // a buffer with an id lower than the ones waiting goes in front of them, but never in front of the one playing
    const uint32_t c1 = r.mem.cfg(1, 0);
    r.mem.p32(c1, 1u << 19);
    r.mem.p16(c1 + 0x4A, 1);
    r.mem.p32dsp(c1 + 0x4C, 0x4000), r.mem.p32dsp(c1 + 0x4C + 4, 100), r.mem.p16(c1 + 0x4C + 0x10, 9);
    present(r, 1, 2);
    r.dsp.tick();
    // 11 (40 samples left) finished, then 9, then 12 started: 9 did not wait behind 12
    CHECK_EQ(r.dsp.source(0).queue.size(), size_t(1));
    CHECK_EQ(r.dsp.source(0).queue.front().id, 12);
    CHECK_EQ(r.dsp.source(0).position, 20u);
    CHECK_EQ(r.dsp.source(0).finished, uint64_t(3));
}

void test_region_choice_wraps() {
    Rig r;
    r.start();
    // 0xFFFF in one region and a small counter in the other: the small one is newer (wraparound)
    const uint32_t c = r.mem.cfg(1, 2);
    r.mem.p32(c, 1u << 28);
    r.mem.p16(c + 0xA2, 9);
    present(r, 0, 0xFFFF);
    present(r, 1, 0);
    r.dsp.tick();
    CHECK_EQ(r.dsp.source(2).sync_count, 9);  // region 1 was read
    CHECK_EQ(r.mem.u32(c), 0u);
}

}  // namespace

// ---- audio: decoding and mixing ---------------------------------------------------------------------------------------------------------

// A reference ADPCM encoder written independently of the decoder: it picks the nibble that comes closest to a target signal with the same filter
// (scale 0, coefficient pair `idx`), so decoding its output must reproduce the closed-loop reconstruction the encoder tracked.
std::vector<uint8_t> adpcm_encode(const std::vector<int>& target, int idx, int scale, const int16_t coef[16], std::vector<int>& expect) {
    std::vector<uint8_t> out;
    int y1 = 0, y2 = 0;
    for (size_t i = 0; i < target.size(); i += 14) {
        out.push_back(uint8_t(idx << 4 | scale));
        uint8_t byte = 0;
        for (size_t k = 0; k < 14; k++) {
            const int want = i + k < target.size() ? target[i + k] : 0;
            int best = 0, best_err = 1 << 30, best_v = 0;
            for (int n = -8; n < 8; n++) {
                const int v = std::clamp(((n * (1 << scale) << 11) + 0x400 + coef[idx * 2] * y1 + coef[idx * 2 + 1] * y2) >> 11, -32768, 32767);
                if (std::abs(v - want) < best_err) best_err = std::abs(v - want), best = n, best_v = v;
            }
            byte = k & 1 ? uint8_t(byte | (best & 15)) : uint8_t((best & 15) << 4);
            if (k & 1) out.push_back(byte);
            y2 = y1, y1 = best_v;
            if (i + k < target.size()) expect.push_back(best_v);
        }
    }
    return out;
}

void test_decoders() {
    // PCM8 scales to 16 bits, PCM16 is little endian, stereo stays interleaved
    const uint8_t p8[] = {0x00, 0x7F, 0x80, 0xFF};
    auto d8 = decode_pcm8(p8, 2, 2);
    CHECK(d8.size() == 4 && d8[0] == 0 && d8[1] == 127 * 256 && d8[2] == -128 * 256 && d8[3] == -256);
    const uint8_t p16[] = {0x34, 0x12, 0x00, 0x80};
    auto d16 = decode_pcm16(p16, 2, 1);
    CHECK(d16.size() == 2 && d16[0] == 0x1234 && d16[1] == -32768);
    // ADPCM with the coefficient pair 0 = (0, 0): every sample is nibble * 2^scale, the first nibble is the high one, nibbles above 7 are negative
    int16_t coef[16] = {};
    int16_t yn[2] = {};
    const uint8_t a0[8] = {0x03, 0x1F, 0x78, 0x80, 0x00, 0x00, 0x00, 0x00};  // scale 3, pair 0
    auto d = decode_adpcm(a0, 14, coef, yn);
    CHECK(d.size() == 14);
    CHECK(d[0] == 1 * 8 && d[1] == -1 * 8 && d[2] == 7 * 8 && d[3] == -8 * 8 && d[4] == -8 * 8 && d[5] == 0);
    // a pair that feeds the previous sample back (coefficient 2048 = 1.0 in 11 bit fixed point): a running sum; the history carries into the next call
    coef[2] = 2048;  // pair 1: c0 = 1.0
    const uint8_t a1[8] = {0x10, 0x11, 0x11, 0x1F, 0x00, 0x00, 0x00, 0x00};  // pair 1, scale 0: +1 +1 +1 +1 +1 -1 ...
    yn[0] = 100, yn[1] = 0;
    d = decode_adpcm(a1, 6, coef, yn);
    CHECK(d.size() == 6 && d[0] == 101 && d[3] == 104 && d[4] == 105 && d[5] == 104);
    CHECK(yn[0] == 104 && yn[1] == 105);
    // clamped to 16 bits
    yn[0] = 32767, yn[1] = 0;
    d = decode_adpcm(a1, 2, coef, yn);
    CHECK(d[0] == 32767 && d[1] == 32767);
    // against the independent encoder: a sine at a coefficient pair that predicts it (2 cos w, -1 in 11 bit fixed point)
    int16_t c2[16] = {};
    const double w = 0.15;
    c2[2] = int16_t(std::lround(2 * std::cos(w) * 2048)), c2[3] = -2048;
    std::vector<int> target, expect;
    for (int i = 0; i < 100; i++) target.push_back(int(3000 * std::sin(w * i)));
    auto enc = adpcm_encode(target, 1, 4, c2, expect);
    int16_t y[2] = {};
    auto dec = decode_adpcm(enc.data(), 100, c2, y);
    CHECK(dec.size() == 100);
    bool same = true;
    double err = 0;
    for (int i = 0; i < 100; i++) same = same && dec[i] == expect[i], err += std::abs(dec[i] - target[i]);
    CHECK(same);
    CHECK(err / 100 < 600);  // the coded signal follows the target (16 nibble levels of 16 each: far from exact, far from silence)
}

struct AudioRig : Rig {
    std::vector<uint8_t> fcram = std::vector<uint8_t>(0x100000);
    std::vector<int16_t> out;  // everything the sink got, stereo interleaved
    AudioRig() {
        dsp.read_physical = [this](uint32_t p, void* d, uint32_t n) {
            if (p < 0x20000000 || uint64_t(p) - 0x20000000 + n > fcram.size()) return false;
            std::memcpy(d, &fcram[p - 0x20000000], n);
            return true;
        };
        dsp.on_audio = [this](const int16_t* s, uint32_t frames) { out.insert(out.end(), s, s + frames * 2); };
        start();
    }
    void pcm16(uint32_t at, const std::vector<int16_t>& v) {
        for (size_t i = 0; i < v.size(); i++) fcram[at + 2 * i] = uint8_t(v[i]), fcram[at + 2 * i + 1] = uint8_t(v[i] >> 8);
    }
    // configures source `i` in region 0 with an embedded buffer and enables it; `flags1`: mono 1 / stereo 2 | format << 2
    void source(uint32_t i, uint32_t addr, uint32_t len, uint16_t flags1, float rate, float gl, float gr, bool loop = false, uint16_t id = 1) {
        const uint32_t c = mem.cfg(0, i);
        mem.p32(c, 1u << 16 | 1u << 18 | 1u << 25 | 1u << 30 | 1u << 0 | 1u << 1);
        mem.m[c + 0xA0] = 1;
        uint32_t b;
        std::memcpy(&b, &rate, 4);
        mem.p32(c + 0x34, b);
        std::memcpy(&b, &gl, 4);
        mem.p32(c + 0x04, b);
        std::memcpy(&b, &gr, 4);
        mem.p32(c + 0x08, b);
        mem.p32dsp(c + 0xAC, addr);
        mem.p32dsp(c + 0xB0, len);
        mem.p16(c + 0xB4, flags1);
        mem.p16(c + 0xBC, loop ? 2 : 0);
        mem.p16(c + 0xBE, id);
    }
    std::vector<int16_t> frame(size_t n) const { return std::vector<int16_t>(out.begin() + long(n) * 320, out.begin() + long(n + 1) * 320); }
};

void test_mix_pcm16() {
    AudioRig r;
    std::vector<int16_t> ramp(400);
    for (int i = 0; i < 400; i++) ramp[i] = int16_t(100 * i);
    r.pcm16(0x1000, ramp);
    r.source(0, 0x20001000, 400, 1 | 1 << 2, 1.0f, 1.0f, 0.5f);  // mono PCM16, rate 1, left gain 1, right gain 0.5
    present(r, 0, 1);
    r.dsp.tick();
    CHECK_EQ(r.out.size(), size_t(320));
    for (int k = 0; k < 160; k++) {
        CHECK_EQ(r.out[2 * k], int16_t(100 * k));          // rate 1, interpolation at whole samples: the input exactly
        CHECK_EQ(r.out[2 * k + 1], int16_t(50 * k));       // gain 0.5 on the right
    }
    present(r, 1, 2);
    r.dsp.tick();  // the next frame continues with samples 160..319
    CHECK_EQ(r.out[320], int16_t(100 * 160));
    CHECK_EQ(r.out[320 + 2 * 159], int16_t(100 * 319));
    present(r, 0, 3);
    r.dsp.tick();  // 80 samples left, then silence
    CHECK_EQ(r.out[640 + 2 * 79], int16_t(100 * 399));
    CHECK_EQ(r.out[640 + 2 * 80], 0);
    CHECK_EQ(r.out[640 + 2 * 159], 0);
    present(r, 1, 4);
    r.dsp.tick();  // finished: silence
    for (int k = 0; k < 320; k++) CHECK_EQ(r.out[960 + k], 0);
}

void test_mix_resample_stereo_pcm8() {
    AudioRig r;
    // stereo PCM8: left 0, 16, 32, ... right the negative; at rate 0.5 every other output sample lies between two inputs
    std::vector<uint8_t> raw;
    for (int i = 0; i < 200; i++) raw.push_back(uint8_t(i)), raw.push_back(uint8_t(-i));
    std::memcpy(&r.fcram[0x2000], raw.data(), raw.size());
    r.source(1, 0x20002000, 200, 2 | 0 << 2, 0.5f, 1.0f, 1.0f);
    present(r, 0, 1);
    r.dsp.tick();
    CHECK_EQ(r.out[2 * 0], 0);
    CHECK_EQ(r.out[2 * 2], 256);             // input sample 1 (value 1 << 8)
    CHECK_EQ(r.out[2 * 1], 128);             // halfway between samples 0 and 1
    CHECK_EQ(r.out[2 * 1 + 1], -128);        // the right channel is its own
    CHECK_EQ(r.out[2 * 40], 20 * 256);
    // the status counted 80 input samples, the output used 80.5 of them (the extra one only interpolates)
    CHECK_EQ(r.mem.u32dsp(r.mem.sts(1, 1) + 4), 80u);
}

void test_mix_two_sources_and_clip() {
    AudioRig r;
    r.pcm16(0x1000, std::vector<int16_t>(300, 20000));
    r.pcm16(0x2000, std::vector<int16_t>(300, 20000));
    r.source(0, 0x20001000, 300, 1 | 1 << 2, 1.0f, 1.0f, 1.0f);
    r.source(2, 0x20002000, 300, 1 | 1 << 2, 1.0f, 1.0f, 0.0f);
    present(r, 0, 1);
    r.dsp.tick();
    CHECK_EQ(r.out[0], 32767);   // 20000 + 20000 clips
    CHECK_EQ(r.out[1], 20000);   // the second source has no right gain
}

void test_mix_buffers_chain_and_loop() {
    {
        AudioRig r;
        std::vector<int16_t> ramp(100);
        for (int i = 0; i < 100; i++) ramp[i] = int16_t(10 * i);
        r.pcm16(0x1000, ramp);
        r.source(0, 0x20001000, 100, 1 | 1 << 2, 1.0f, 1.0f, 1.0f, true);  // looping: after sample 99 comes sample 0 again
        present(r, 0, 1);
        r.dsp.tick();
        for (int k = 0; k < 160; k++) CHECK_EQ(r.out[2 * k], int16_t(10 * (k % 100)));
    }
    {
        AudioRig r;
        r.pcm16(0x1000, std::vector<int16_t>(100, 1000));
        r.pcm16(0x2000, std::vector<int16_t>(100, -2000));
        r.source(0, 0x20001000, 100, 1 | 1 << 2, 1.0f, 1.0f, 1.0f, false, 1);  // the embedded buffer, id 1
        const uint32_t c = r.mem.cfg(0, 0);
        r.mem.p32(c, r.mem.u32(c) | 1u << 19);  // and slot 0 of the queue: 100 samples of -2000, id 2
        r.mem.p16(c + 0x4A, 1);
        r.mem.p32dsp(c + 0x4C, 0x20002000);
        r.mem.p32dsp(c + 0x4C + 4, 100);
        r.mem.p16(c + 0x4C + 0x10, 2);
        present(r, 0, 1);
        r.dsp.tick();
        CHECK_EQ(r.out[2 * 0], 1000);
        CHECK_EQ(r.out[2 * 99], 1000);
        CHECK_EQ(r.out[2 * 100], -2000);  // no gap between the buffers
        CHECK_EQ(r.out[2 * 159], -2000);
    }
}

void test_mix_adpcm_source() {
    AudioRig r;
    int16_t coef[16] = {};
    coef[0] = 2048;  // pair 0: c0 = 1.0 (a running sum)
    std::vector<uint8_t> frames;
    for (int f = 0; f < 3; f++) {
        frames.push_back(0x00 | 0);                  // pair 0, scale 0
        for (int i = 0; i < 7; i++) frames.push_back(0x11);  // +1 +1 per byte: 14 samples of +1
    }
    std::memcpy(&r.fcram[0x3000], frames.data(), frames.size());
    // coefficients of source 0 in the region the DSP reads
    for (int k = 0; k < 16; k++) r.mem.p16(kRegionOffset[0] + off::AdpcmCoefficients + 2 * k, uint16_t(coef[k]));
    r.source(0, 0x20003000, 42, 1 | 2 << 2, 1.0f, 1.0f, 1.0f);
    const uint32_t c = r.mem.cfg(0, 0);
    r.mem.p32(c, r.mem.u32(c) | 1u << 2 | 1u << 3);  // coefficients dirty
    r.mem.p16(c + 0xBC, 1);                           // adpcm_dirty: the history from the configuration (yn = 1000, 0)
    r.mem.p16(c + 0xB8, 1000);
    present(r, 0, 1);
    r.dsp.tick();
    for (int k = 0; k < 42; k++) CHECK_EQ(r.out[2 * k], int16_t(1001 + k));
    CHECK_EQ(r.out[2 * 42], 0);  // the buffer is over
}

int main() {
    test_layout();
    test_pipe_protocol();
    test_shutdown_sleep_timing();
    test_binary_pipe();
    test_source_bookkeeping();
    test_queue_and_loop();
    test_buffer_change_notification_waits_for_the_application();
    test_embedded_buffer_position_keeps_queue();
    test_consumption_rate();
    test_buffers_play_in_id_order();
    test_region_choice_wraps();
    test_decoders();
    test_mix_pcm16();
    test_mix_resample_stereo_pcm8();
    test_mix_two_sources_and_clip();
    test_mix_buffers_chain_and_loop();
    test_mix_adpcm_source();
    return check_result();
}
