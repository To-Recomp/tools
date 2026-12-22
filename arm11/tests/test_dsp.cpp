// SPDX-License-Identifier: GPL-3.0-or-later
// DspModel: the audio pipe protocol, the double-buffered shared memory regions and the source bookkeeping, against a flat DSP memory.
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

int main() {
    test_layout();
    test_pipe_protocol();
    test_shutdown_sleep_timing();
    test_binary_pipe();
    test_source_bookkeeping();
    test_queue_and_loop();
    test_embedded_buffer_position_keeps_queue();
    test_consumption_rate();
    test_buffers_play_in_id_order();
    test_region_choice_wraps();
    return check_result();
}
