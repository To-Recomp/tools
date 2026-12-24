// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200 GPU in software: see ctrhle/pica.hpp for what is and is not implemented.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

#include "ctrhle/gpu_backend.hpp"
#include "ctrhle/pica.hpp"
#include "ctrhle/png.hpp"
#include "pica_blit.hpp"
#include "pica_lighting.hpp"
#include "pica_regs.hpp"
#include "pica_vertex.hpp"
#include "pica_texture.hpp"

namespace ctrhle::pica {

namespace {

inline float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

// semantic numbers of the output map (3dbrew "GPU/Internal Registers", register 0x50-0x56): index into Vertex::a
enum { S_POS = 0, S_QUAT = 4, S_COLOR = 8, S_TC0 = 12, S_TC1 = 14, S_TC0W = 16, S_VIEW = 18, S_TC2 = 22, S_COUNT = 24 };

struct Vertex {
    float a[S_COUNT] = {};
};

struct ScreenVertex {
    int64_t x = 0, y = 0;  // 28.4 fixed point in the window
    float z = 0;           // z / w
    float inv_w = 0;
    float a[S_COUNT] = {};  // attributes divided by w
};

struct Target {
    uint32_t color_addr = 0, depth_addr = 0, w = 0, h = 0, cfmt = 0, dfmt = 0;
    bool valid = false, dirty = false;
    std::vector<Rgba> color;     // [y * w + x], y as the rasterizer sees it (the memory row is h - 1 - y)
    std::vector<uint32_t> depth; // 24-bit depth or 16-bit
    std::vector<uint8_t> stencil;
};

PixelFormat color_format(uint32_t f) {  // framebuffer colour format numbering: 0 RGBA8, 1 RGB8, 2 RGB5A1, 3 RGB565, 4 RGBA4
    switch (f) {
        case 0: return PixelFormat::RGBA8;
        case 1: return PixelFormat::RGB8;
        case 2: return PixelFormat::RGB5A1;
        case 3: return PixelFormat::RGB565;
        default: return PixelFormat::RGBA4;
    }
}
uint32_t depth_bytes(uint32_t f) { return f == 0 ? 2 : f == 2 ? 3 : 4; }

bool compare(uint32_t func, uint32_t lhs, uint32_t rhs) {
    switch (func) {
        case 0: return false;
        case 1: return true;
        case 2: return lhs == rhs;
        case 3: return lhs != rhs;
        case 4: return lhs < rhs;
        case 5: return lhs <= rhs;
        case 6: return lhs > rhs;
        default: return lhs >= rhs;
    }
}

}  // namespace

// Runs the tasks of a parallel loop on a few worker threads and the calling one. The rows of a triangle are independent of each other, so the
// image is the same whatever the number of threads.
class TaskPool {
public:
    explicit TaskPool(unsigned workers) {
        for (unsigned i = 0; i < workers; i++) threads_.emplace_back([this] { loop(); });
    }
    ~TaskPool() {
        {
            std::lock_guard<std::mutex> lk(m_);
            quit_ = true;
        }
        cv_.notify_all();
        for (auto& t : threads_) t.join();
    }
    unsigned workers() const { return unsigned(threads_.size()); }
    void run(size_t tasks, const std::function<void(size_t)>& fn) {
        {
            std::lock_guard<std::mutex> lk(m_);
            fn_ = &fn, count_ = tasks, next_ = 0, active_ = 0, generation_++;
        }
        cv_.notify_all();
        work();
        std::unique_lock<std::mutex> lk(m_);
        done_.wait(lk, [&] { return next_ >= count_ && active_ == 0; });
        fn_ = nullptr;
    }

private:
    void work() {
        for (;;) {
            size_t i;
            {
                std::lock_guard<std::mutex> lk(m_);
                if (!fn_ || next_ >= count_) return;
                i = next_++;
                active_++;
            }
            (*fn_)(i);
            {
                std::lock_guard<std::mutex> lk(m_);
                active_--;
            }
            done_.notify_all();
        }
    }
    void loop() {
        uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> lk(m_);
                cv_.wait(lk, [&] { return quit_ || generation_ != seen; });
                if (quit_) return;
                seen = generation_;
            }
            work();
        }
    }
    std::mutex m_;
    std::condition_variable cv_, done_;
    std::vector<std::thread> threads_;
    const std::function<void(size_t)>* fn_ = nullptr;
    size_t count_ = 0, next_ = 0, active_ = 0;
    uint64_t generation_ = 0;
    bool quit_ = false;
};

// The software model: the reference backend (see gpu_backend.hpp).
struct SoftwareBackend final : GpuBackend {
    Gpu& g;
    Target t;
    std::map<uint32_t, std::vector<uint8_t>> tex_cache;  // by physical address and size, dropped at the end of a command list
    std::shared_ptr<const LightingLuts> lut_snapshot_;   // the lighting tables as floats, rebuilt when the title writes one
    uint32_t lut_snapshot_version_ = 0;
    std::map<std::array<uint32_t, 5>, std::unique_ptr<DecodedTexture>> decoded_cache;  // texels of the above decoded once; dropped with it
    void drop_texture_caches() {
        decoded_cache.clear();
        tex_cache.clear();
    }
    std::unique_ptr<TaskPool> pool;                       // created at the first large triangle

    explicit SoftwareBackend(Gpu& gpu) : g(gpu) {}

    const char* name() const override { return "software"; }
    void command_list(bool begin) override {
        if (begin) return;
        store();
        drop_texture_caches();
    }
    void memory_fill(const MemoryFill& f) override { changed(blit_memory_fill(g.mem_, g.log_, f)); }
    void display_transfer(const DisplayTransfer& t) override { changed(blit_display_transfer(g.mem_, g.log_, t)); }
    void texture_copy(const TextureCopy& t) override { changed(blit_texture_copy(g.mem_, g.log_, t)); }
    void memory_changed(uint32_t paddr, uint32_t bytes) override { invalidate(paddr, bytes); }
    void flush_to_memory(uint32_t, uint32_t) override {}  // the target is stored at the end of every command list: memory is always current
    void dump_target(const std::string& dir, uint32_t seq) override { dump_render_target(dir, seq); }
    void set_worker_threads(unsigned n) override {
        pool.reset();
        threads_ = n;
    }
    unsigned worker_threads() const override { return threads_; }
    void changed(const Written& w) {
        if (w.bytes) invalidate(w.addr, w.bytes);
    }

    // render target ---------------------------------------------------------------------------------------------------------------
    void store() {
        flush_jobs();
        if (!t.valid || !t.dirty) return;
        const PixelFormat f = color_format(t.cfmt);
        const uint32_t bpp = bytes_per_pixel(f);
        std::vector<uint8_t> raw(size_t(t.w) * t.h * bpp);
        for (uint32_t y = 0; y < t.h; y++)
            for (uint32_t x = 0; x < t.w; x++) encode_pixel(f, t.color[size_t(y) * t.w + x], &raw[tiled_offset(x, t.h - 1 - y, t.w, bpp)]);
        g.mem_.write(t.color_addr, raw.data(), uint32_t(raw.size()));
        if (t.depth_addr && !t.depth.empty()) {
            const uint32_t db = depth_bytes(t.dfmt);
            std::vector<uint8_t> dr(size_t(t.w) * t.h * db);
            for (uint32_t y = 0; y < t.h; y++)
                for (uint32_t x = 0; x < t.w; x++) {
                    uint8_t* p = &dr[tiled_offset(x, t.h - 1 - y, t.w, db)];
                    const uint32_t d = t.depth[size_t(y) * t.w + x];
                    p[0] = uint8_t(d), p[1] = uint8_t(d >> 8);
                    if (db >= 3) p[2] = uint8_t(d >> 16);
                    if (db == 4) p[3] = t.stencil[size_t(y) * t.w + x];
                }
            g.mem_.write(t.depth_addr, dr.data(), uint32_t(dr.size()));
        }
        t.dirty = false;
        drop_texture_caches();  // what was just written may be a texture the next draw samples
    }

    // debugging aid: the render target as a PNG (see Gpu::set_dump_dir)
    void dump_render_target(const std::string& dir, uint32_t seq) {
        if (!t.valid) return;
        std::vector<uint8_t> rgba(size_t(t.w) * t.h * 4);
        for (size_t i = 0; i < size_t(t.w) * t.h; i++) rgba[4 * i] = t.color[i].r, rgba[4 * i + 1] = t.color[i].g, rgba[4 * i + 2] = t.color[i].b, rgba[4 * i + 3] = 255;
        char name[64];
        std::snprintf(name, sizeof name, "/draw-%06u.png", seq);
        write_png(dir + name, t.w, t.h, rgba.data());
    }

    // the cached render target is stale when memory under it was written by something else (the title clears its depth buffer with a GX fill)
    void invalidate(uint32_t start, uint32_t bytes) {
        flush_jobs();
        if (!t.valid) return;
        auto overlaps = [&](uint32_t a, uint64_t n) { return a < uint64_t(start) + bytes && start < uint64_t(a) + n; };
        const uint64_t cb = uint64_t(t.w) * t.h * bytes_per_pixel(color_format(t.cfmt));
        const uint64_t db = t.depth_addr ? uint64_t(t.w) * t.h * depth_bytes(t.dfmt) : 0;
        if (overlaps(t.color_addr, cb) || (db && overlaps(t.depth_addr, db))) t = Target{};
    }

    static uint64_t since(std::chrono::steady_clock::time_point t0) {
        return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
    }

    bool bind() {
        const uint32_t dim = g.regs_[R_FB_DIM];
        const uint32_t w = bits(dim, 0, 11), h = bits(dim, 12, 10) + 1, cfmt = bits(g.regs_[R_FB_COLOR_FMT], 16, 3), dfmt = bits(g.regs_[R_FB_DEPTH_FMT], 0, 2);
        const uint32_t caddr = bits(g.regs_[R_FB_COLOR_ADDR], 0, 28) * 8, daddr = bits(g.regs_[R_FB_DEPTH_ADDR], 0, 28) * 8;
        if (t.valid && t.color_addr == caddr && t.depth_addr == daddr && t.w == w && t.h == h && t.cfmt == cfmt && t.dfmt == dfmt) return true;
        const auto t_start = std::chrono::steady_clock::now();
        struct Timed {
            uint64_t& sum;
            std::chrono::steady_clock::time_point t0;
            ~Timed() { sum += since(t0); }
        } timed{g.stats_.target_ns, t_start};
        store();
        t = Target{};
        if (!w || !h || w > 1024 || h > 1024 || cfmt > 4 || !caddr) return false;
        t.color_addr = caddr, t.depth_addr = daddr, t.w = w, t.h = h, t.cfmt = cfmt, t.dfmt = dfmt;
        const PixelFormat f = color_format(cfmt);
        const uint32_t bpp = bytes_per_pixel(f);
        std::vector<uint8_t> raw(size_t(w) * h * bpp);
        if (!g.mem_.read(caddr, raw.data(), uint32_t(raw.size()))) {
            g.log_("gpu: colour buffer outside physical memory: draw skipped");
            return false;
        }
        t.color.resize(size_t(w) * h);
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) t.color[size_t(y) * w + x] = decode_pixel(f, &raw[tiled_offset(x, h - 1 - y, w, bpp)]);
        if (daddr && dfmt != 1) {
            const uint32_t db = depth_bytes(dfmt);
            std::vector<uint8_t> dr(size_t(w) * h * db);
            if (g.mem_.read(daddr, dr.data(), uint32_t(dr.size()))) {
                t.depth.resize(size_t(w) * h);
                t.stencil.assign(size_t(w) * h, 0);
                for (uint32_t y = 0; y < h; y++)
                    for (uint32_t x = 0; x < w; x++) {
                        const uint8_t* p = &dr[tiled_offset(x, h - 1 - y, w, db)];
                        uint32_t d = p[0] | p[1] << 8;
                        if (db >= 3) d |= p[2] << 16;
                        t.depth[size_t(y) * w + x] = d;
                        if (db == 4) t.stencil[size_t(y) * w + x] = p[3];
                    }
            }
        }
        t.valid = true;
        return true;
    }

    // vertex input ----------------------------------------------------------------------------------------------------------------
    // the enabled output registers of a shader unit's last run, compacted in register order (what the next stage receives)
    using Attrs = std::array<Vec4, 16>;

    // Runs the vertex shader once for each distinct index (the PICA200 has a vertex cache too): `uniq` holds the outputs in order of first use and
    // `slot[i]` says which one belongs to indices[i]. Every vertex starts from clear registers, so its outputs do not depend on the vertices before it and
    // the vertices can be shaded in any order, on several threads.
    bool run_vertices(const std::vector<uint32_t>& indices, std::vector<Attrs>& uniq, std::vector<uint32_t>& slot) {
        if (indices.empty()) return true;
        uint32_t lo_idx = 0xFFFFFFFF, hi_idx = 0;
        for (uint32_t i : indices) lo_idx = std::min(lo_idx, i), hi_idx = std::max(hi_idx, i);
        std::vector<uint32_t> first;  // the index of each distinct vertex
        std::vector<int32_t> seen(size_t(hi_idx - lo_idx) + 1, -1);
        slot.resize(indices.size());
        for (size_t k = 0; k < indices.size(); k++) {
            int32_t& at = seen[indices[k] - lo_idx];
            if (at < 0) at = int32_t(first.size()), first.push_back(indices[k]);
            slot[k] = uint32_t(at);
        }
        VertexInputs in;
        std::string err;
        if (!load_vertex_inputs(g.regs_, g.mem_, g.default_attr_, first, in, err)) {
            g.log_("gpu: " + err + ": draw skipped");
            return false;
        }
        uniq.resize(first.size());
        auto shade_vertex = [&](size_t k, Attrs& o, ShaderStats& ss) {
            ShaderUnit u;
            for (uint32_t a = 0; a < in.nattr; a++) u.v[in.reg[a]] = in.v[k * in.nattr + a];
            run_shader(g.vs_.setup, u);
            ss.runs++, ss.steps += u.steps, ss.faults += u.faulted;
            uint32_t n = 0;
            for (uint32_t r = 0; r < 16; r++)
                if (g.regs_[R_VS_OUTPUT_MASK] >> r & 1) o[n++] = u.o[r];
        };
        constexpr size_t kChunk = 32;
        ShaderStats total;
        if (first.size() >= 4 * kChunk && workers() > 0) {
            const size_t chunks = (first.size() + kChunk - 1) / kChunk;
            std::vector<ShaderStats> per(chunks);
            pool->run(chunks, [&](size_t c) {
                for (size_t k = c * kChunk; k < std::min(first.size(), (c + 1) * kChunk); k++) shade_vertex(k, uniq[k], per[c]);
            });
            for (const ShaderStats& ss : per) total.runs += ss.runs, total.steps += ss.steps, total.faults += ss.faults;
        } else {
            for (size_t k = 0; k < first.size(); k++) shade_vertex(k, uniq[k], total);
        }
        g.stats_.shader_invocations += total.runs, g.stats_.shader_steps += total.steps, g.stats_.shader_faults += total.faults;
        return true;
    }

    struct ShaderStats {
        uint64_t runs = 0, steps = 0, faults = 0;
    };

    void count_run(const ShaderUnit& u) {
        g.stats_.shader_invocations++;
        g.stats_.shader_steps += u.steps;
        if (u.faulted) g.stats_.shader_faults++;
    }

    // maps the last shader stage's compacted outputs to the rasterizer's attributes through the output semantic map
    Vertex to_vertex(const Vec4* attrs) const {
        Vertex vtx;
        const uint32_t total = bits(g.regs_[R_VS_OUT_TOTAL], 0, 3);
        for (uint32_t o = 0; o < total && o < 7; o++) {
            const uint32_t map_o = g.regs_[R_VS_OUT_ATTR + o];
            for (int c = 0; c < 4; c++) {
                const uint32_t sem = bits(map_o, 8 * c, 5);
                if (sem < S_COUNT) vtx.a[sem] = attrs[o][c];
            }
        }
        for (int c = 0; c < 4; c++) vtx.a[S_COLOR + c] = clamp01(vtx.a[S_COLOR + c]);
        return vtx;
    }

    // primitive assembly (the PICA200's: list, strip, fan, and "shader" = list whose next triangle may be reversed by a geometry shader) ------
    struct Assembler {
        uint32_t topo = 0;
        Vertex buf[2];
        uint32_t index = 0;
        bool strip_ready = false, winding = false;
    };
    void submit(Assembler& a, const Vertex& v) {
        if (a.topo == 1 || a.topo == 2) {
            if (a.strip_ready) triangle(a.buf[0], a.buf[1], v);
            a.buf[a.index] = v;
            if (a.topo == 1) {
                a.strip_ready = a.strip_ready || a.index == 1;
                a.index = !a.index;
            } else {
                a.index = 1;
                a.strip_ready = true;
            }
        } else if (a.index < 2) {
            a.buf[a.index++] = v;
        } else {
            a.index = 0;
            if (a.topo == 3 && a.winding) {
                triangle(a.buf[1], a.buf[0], v);
                a.winding = false;
            } else {
                triangle(a.buf[0], a.buf[1], v);
            }
        }
    }

    // geometry shader stage --------------------------------------------------------------------------------------------------------
    struct GsSink : PrimitiveSink {
        SoftwareBackend& im;
        Assembler& as;
        GsSink(SoftwareBackend& i, Assembler& a) : im(i), as(a) {}
        void emit_vertex(const Vec4* attrs, uint32_t) override { im.submit(as, im.to_vertex(attrs)); }
        void flip_winding() override { as.winding = true; }
    };

    // Feeds the vertex shader outputs `vs_out` to the geometry shader unit by its input mode and assembles what it emits.
    // `counts` (variable-primitive mode) holds, per invocation, the vertex count the index buffer gave.
    void run_geometry(const std::vector<Attrs>& vs_out, const std::vector<uint32_t>& counts, Assembler& as) {
        ShaderSetup& gs = g.gs_.setup;
        GeometryEmitter em;
        GsSink sink(*this, as);
        em.sink = &sink;
        em.output_mask = g.regs_[R_GS_OUTPUT_MASK] & 0xFFFF;
        ShaderUnit u;
        u.emitter = &em;
        const uint32_t vs_n = bits(g.regs_[R_VS_OUT_TOTAL_A], 0, 4) + 1;
        const uint64_t map = uint64_t(g.regs_[R_GS_ATTR_MAP_HI]) << 32 | g.regs_[R_GS_ATTR_MAP_LO];
        const uint32_t mode = bits(g.regs_[R_GSH_MISC0], 0, 8);
        auto run = [&] {
            run_shader(gs, u);
            count_run(u);
            g.stats_.geometry_runs++;
            gs.b |= 1u << 15;  // b15 is set true after every invocation: a program clearing it first can tell the first one of a batch
        };
        if (mode == 0) {  // point: the vertex outputs fill the unit's input registers
            // The input buffer holds in_n attributes (GPUREG_GSH_INPUTBUFFER_CONFIG bits 0-3 + 1, libctru's "input stride"). A vertex adds its vs_n outputs
            // and the unit runs when the buffer is full: 6 inputs and 2 outputs take 3 vertices per run (Citra's geometry_pipeline.cpp). A stride smaller than
            // the vertex shader's output count (a geometry shader that reads only the first attributes) takes in_n attributes of each vertex, one vertex per run.
            const uint32_t in_n = bits(g.regs_[R_GS_INPUT_CFG], 0, 4) + 1;
            const uint32_t per = std::min(vs_n, in_n);
            if (in_n % per) {
                char what[160];
                std::snprintf(what, sizeof what, "geometry shader input of %u attributes is not a multiple of the vertex shader output of %u", in_n, vs_n);
                g.note_unsupported(what);
                return;
            }
            uint32_t filled = 0;
            Vec4 in[16];
            for (const Attrs& a : vs_out) {
                for (uint32_t k = 0; k < per; k++) in[filled + k] = a[k];
                filled += per;
                if (filled < in_n) continue;
                filled = 0;
                for (uint32_t k = 0; k < in_n; k++) u.v[map >> (4 * k) & 0xF] = in[k];
                run();
            }
        } else if (mode == 2) {  // fixed primitive: a constant number of vertices goes to the float uniforms from `start`
            const uint32_t start = bits(g.regs_[R_GSH_MISC0], 16, 8), per = bits(g.regs_[R_GSH_MISC0], 8, 4) + 1;
            if (bits(g.regs_[R_GSH_MISC0], 12, 4) + 1 != vs_n) g.note_unsupported("fixed-primitive geometry shader stride differs from the vertex output size");
            uint32_t got = 0;
            for (const Attrs& a : vs_out) {
                for (uint32_t k = 0; k < vs_n; k++) {
                    const uint32_t slot = start + got * vs_n + k;
                    if (slot < kNumFloatUniforms) gs.f[slot] = a[k];
                }
                if (++got < per) continue;
                got = 0;
                run();
            }
        } else if (mode == 1) {  // variable primitive: the first index of each batch is the vertex count; main vertices keep all attributes
            const uint32_t main_n = bits(g.regs_[R_GSH_MISC1], 0, 5) + 1;
            size_t at = 0;
            for (uint32_t count : counts) {
                for (uint32_t k = 0; k < 4; k++) gs.f[0][k] = float(count);
                uint32_t slot = 1;
                for (uint32_t k = 0; k < count && at < vs_out.size(); k++, at++) {
                    const uint32_t n = k < main_n ? vs_n : 1;
                    for (uint32_t j = 0; j < n; j++, slot++)
                        if (slot < kNumFloatUniforms) gs.f[slot] = vs_out[at][j];
                }
                run();
            }
        } else {
            g.note_unsupported("geometry shader input mode");
        }
    }

    // clipping ----------------------------------------------------------------------------------------------------------------------
    static void lerp(Vertex& r, const Vertex& a, const Vertex& b, float t) {
        for (int i = 0; i < S_COUNT; i++) r.a[i] = a.a[i] + (b.a[i] - a.a[i]) * t;
    }
    // Keeps the part inside the clip volume: z + w >= 0 (the PICA clip volume is -w <= z <= 0; only the near plane matters for what is visible), w > epsilon,
    // and a guard band |x| <= guard * w, |y| <= guard * w well outside the visible area. The guard band is what keeps the 28.4 fixed point coordinates, and the
    // edge functions made of them, inside 64 bits for a triangle that reaches far beyond the screen (a vertex close to w = 0).
    static void clip_polygon(std::vector<Vertex>& poly, float guard) {
        auto dist = [guard](const Vertex& v, int plane) {
            switch (plane) {
                case 0: return v.a[S_POS + 2] + v.a[S_POS + 3];
                case 1: return v.a[S_POS + 3] - 1e-6f;
                case 2: return guard * v.a[S_POS + 3] - v.a[S_POS];
                case 3: return guard * v.a[S_POS + 3] + v.a[S_POS];
                case 4: return guard * v.a[S_POS + 3] - v.a[S_POS + 1];
                default: return guard * v.a[S_POS + 3] + v.a[S_POS + 1];
            }
        };
        for (int plane = 0; plane < 6; plane++) {
            std::vector<Vertex> out;
            const size_t n = poly.size();
            for (size_t i = 0; i < n; i++) {
                const Vertex& a = poly[i];
                const Vertex& b = poly[(i + 1) % n];
                const float da = dist(a, plane), db = dist(b, plane);
                if (da >= 0) out.push_back(a);
                if ((da >= 0) != (db >= 0)) {
                    Vertex m;
                    lerp(m, a, b, da / (da - db));
                    out.push_back(m);
                }
            }
            poly = std::move(out);
            if (poly.size() < 3) return;
        }
    }

    // the guard band in units of w: the screen coordinates stay within about 2^16 pixels of the viewport
    float guard_band() const {
        const float hx = std::fabs(f24_to_f32(g.regs_[R_VP_X])), hy = std::fabs(f24_to_f32(g.regs_[R_VP_Y]));
        return std::clamp(16384.0f / std::max({hx, hy, 1.0f}), 1.0f, 64.0f);
    }

    ScreenVertex to_screen(const Vertex& v) const {
        ScreenVertex s;
        const float hx = f24_to_f32(g.regs_[R_VP_X]), hy = f24_to_f32(g.regs_[R_VP_Y]);
        const float inv_w = 1.0f / v.a[S_POS + 3];
        const float cx = float(bits(g.regs_[R_VP_CORNER], 0, 10)), cy = float(bits(g.regs_[R_VP_CORNER], 16, 10));
        s.x = int64_t(std::lround(((v.a[S_POS] * inv_w + 1.0f) * hx + cx) * 16.0f));
        s.y = int64_t(std::lround(((v.a[S_POS + 1] * inv_w + 1.0f) * hy + cy) * 16.0f));
        s.z = v.a[S_POS + 2] * inv_w;
        s.inv_w = inv_w;
        for (const int i : kFragmentAttrs) s.a[i] = v.a[i] * inv_w;
        return s;
    }

    // triangle ----------------------------------------------------------------------------------------------------------------------
    static int64_t edge(const ScreenVertex& a, const ScreenVertex& b, int64_t px, int64_t py) { return (b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x); }
    static bool top_left(const ScreenVertex& a, const ScreenVertex& b) {
        const int64_t dx = b.x - a.x, dy = b.y - a.y;
        return dy < 0 || (dy == 0 && dx < 0);
    }

    void triangle(const Vertex& v0, const Vertex& v1, const Vertex& v2) {
        g.stats_.triangles_in++;
        const float guard = guard_band();
        bool inside = true, finite = true;
        for (const Vertex* v : {&v0, &v1, &v2}) {
            inside = inside && v->a[S_POS + 2] + v->a[S_POS + 3] >= 0 && v->a[S_POS + 3] > 1e-6f && std::fabs(v->a[S_POS]) <= guard * v->a[S_POS + 3] &&
                     std::fabs(v->a[S_POS + 1]) <= guard * v->a[S_POS + 3];
            for (int k = 0; k < 4; k++) finite = finite && std::isfinite(v->a[S_POS + k]);
        }
        if (!finite) {
            g.stats_.tri_nonfinite++;
            return;
        }
        if (inside) {  // the usual case: nothing to clip, nothing to allocate
            raster(to_screen(v0), to_screen(v1), to_screen(v2));
            return;
        }
        std::vector<Vertex> poly{v0, v1, v2};
        {
            g.stats_.triangles_clipped++;
            clip_polygon(poly, guard);
            if (poly.size() < 3) {
                g.stats_.tri_clip_dropped++;
                return;
            }
        }
        for (size_t i = 1; i + 1 < poly.size(); i++) raster(to_screen(poly[0]), to_screen(poly[i]), to_screen(poly[i + 1]));
    }

    // the attributes the fragment pipeline can read: colour, the three texture coordinate pairs, the quaternion and the view vector of fragment lighting (no projective textures yet)
    static constexpr int kFragmentAttrs[] = {S_COLOR, S_COLOR + 1, S_COLOR + 2, S_COLOR + 3, S_TC0, S_TC0 + 1, S_TC1, S_TC1 + 1, S_TC2, S_TC2 + 1,
                                             S_QUAT, S_QUAT + 1, S_QUAT + 2, S_QUAT + 3, S_VIEW, S_VIEW + 1, S_VIEW + 2};

    // What the fragment stage of one thread collected; merged by the thread that drew the triangle.
    struct FragLocal {
        uint64_t covered = 0;  // pixels inside the triangle, each one a fragment (or one more "not implemented" note)
        bool dirty = false;    // the render target was written
        float lod_grad[3][4] = {};  // per texture coordinate set: du/dx, dv/dx, du/dy, dv/dy of the current fragment
        struct Fate {
            uint64_t scissor = 0, alpha = 0, stencil = 0, depth = 0, no_color_write = 0, written = 0, black = 0, transparent = 0;
        } fate;
        void merge(const FragLocal& o) {
            covered += o.covered, dirty = dirty || o.dirty;
            fate.scissor += o.fate.scissor, fate.alpha += o.fate.alpha, fate.stencil += o.fate.stencil, fate.depth += o.fate.depth;
            fate.no_color_write += o.fate.no_color_write, fate.written += o.fate.written, fate.black += o.fate.black, fate.transparent += o.fate.transparent;
        }
    };

    // The sampling state of a texture unit is the same for every fragment of a triangle: decoded once, by prepare_fragments().
    struct UnitState {
        bool constant = true;       // the unit reads nothing (no address, no size, unknown format): opaque black
        bool note_type = false;     // texture type other than 2D: noted for every fragment of unit 0
        uint32_t coord = 0;         // the coordinate set (0-2) the unit reads
        TextureSampler s;
    };

    // One combiner stage, decoded.
    struct TevStage {
        uint32_t csrc[3], cmod[3], asrc[3], amod[3], cop, aop;
        int cscale, ascale;
        uint32_t cuse, ause;  // which of the three inputs the colour and alpha operations read (bit k = input k)
        int constant[4];
        bool pass;  // previous in, previous out: leaves the result unchanged (only the buffer bookkeeping runs)
    };

    // Fog (3dbrew "GPUREG_TEXENV_UPDATE_BUFFER", "GPUREG_FOG_*"): mode 1 linear, mode 5 look-up table; decoded once per triangle.
    struct FogState {
        int mode = 0;  // 0 off, 1 linear, 2 table
        bool flip = false;
        int color[3] = {};
        float slope = 0, offset = 0;
        float value[128], diff[128];  // table entry and its difference to the next one
    };

    // What every fragment of a draw reads from the registers, decoded once by prepare_fragments().
    struct FragState {
        uint32_t main = 0;
        uint32_t units_needed = 0;  // texture units a combiner stage reads (bit n = unit n)
        bool alpha_test = false;
        uint32_t alpha_func = 0, alpha_ref = 0;
        bool has_depth = false, depth_test = false, depth_write = false, has_stencil_buf = false, stencil_on = false;
        uint32_t depth_func = 0, dmax = 0;
        uint32_t stencil_func = 0, stencil_ref = 0, stencil_wmask = 0, stencil_in_mask = 0, stencil_fail = 0, stencil_zfail = 0, stencil_zpass = 0;
        bool color_write = false, blend = false;
        uint32_t logic_op = 0, color_mask = 0;  // colour mask: bit n = channel n (r, g, b, a)
        uint32_t eq_rgb = 0, eq_a = 0, fsrc_rgb = 0, fdst_rgb = 0, fsrc_a = 0, fdst_a = 0;
        int blend_color[4] = {};
    };

    // state of the draw every triangle shares, set by begin_triangles()
    struct DrawRaster {
        uint32_t smode = 0;
        int64_t sx1 = 0, sy1 = 0, sx2 = 0, sy2 = 0;
        float depth_scale = 0, depth_offset = 0;
        bool wbuffer = false;
    };

    // Everything the pixel stage of one draw reads, decoded from the registers when the draw is queued (a copy goes with the draw until it is shaded).
    struct PixelState {
        DrawRaster dr;
        bool lod_needed = false;
        int attr_list[20] = {};  // the interpolated attributes the fragment stage reads: colour, the texture coordinates of the units in use, quaternion and view for lighting
        int attr_count = 0;
        bool tc_used[3] = {};
        UnitState units[3];
        TevStage stages[6];
        uint32_t tev_update = 0, tev_buf_color = 0, tev_count = 0;  // tev_count: stages up to the last one that changes the result
        FogState fog;
        FragState fs;
        bool lighting = false;                     // some stage reads the lighting colours and lighting is on
        LightingState light;
        uint32_t fragment_mode = 0;                // the operation mode register: 0 normal, otherwise shadow or gas (not implemented)
        std::vector<const char*> notes;            // what every fragment of the draw asks for and is not implemented
    };
    PixelState ps_;

    // What the pixel stage needs of a triangle that passed setup (a triangle that has pixels is shaded after the whole draw is assembled, see flush_triangles).
    struct Tri {
        ScreenVertex a, b, c;
        int64_t x0, x1, y0, y1;                  // pixels the triangle may touch, clipped to the target and the scissor; x1 and y1 are excluded
        int64_t bias0, bias1, bias2;             // fill rule
        int64_t st0, st1, st2, rs0, rs1, rs2;    // edge function change per pixel to the right and per row down
    };
    std::vector<Tri> tris_;

    void begin_triangles() {
        tris_.clear();
        ps_.dr.smode = bits(g.regs_[R_SCISSOR], 0, 2);
        ps_.dr.sx1 = bits(g.regs_[R_SCISSOR + 1], 0, 10), ps_.dr.sy1 = bits(g.regs_[R_SCISSOR + 1], 16, 10);
        ps_.dr.sx2 = bits(g.regs_[R_SCISSOR + 2], 0, 10), ps_.dr.sy2 = bits(g.regs_[R_SCISSOR + 2], 16, 10);
        ps_.dr.depth_scale = f24_to_f32(g.regs_[R_VP_DEPTH_RANGE]), ps_.dr.depth_offset = f24_to_f32(g.regs_[R_VP_DEPTH_NEAR]);
        ps_.dr.wbuffer = bits(g.regs_[R_DEPTHMAP], 0, 1) == 0;
        // the level of detail needs the coordinate gradients; they are worked out only when some enabled unit's result depends on it
        ps_.lod_needed = false;
        for (uint32_t i = 0; i < 3; i++) {
            if (!(g.regs_[R_TEX_MAIN] >> i & 1)) continue;
            const uint32_t cfg = i == 0 ? R_TEX0 : i == 1 ? R_TEX1 : R_TEX2;
            ps_.lod_needed = ps_.lod_needed || bits(g.regs_[cfg + 2], 1, 1) != bits(g.regs_[cfg + 2], 2, 1) || bits(g.regs_[cfg + 3], 16, 4) != 0;
        }
    }

    // Triangle setup: culling, bounding box, fill rule. The pixels come later (flush_triangles).
    void raster(ScreenVertex a, ScreenVertex b, ScreenVertex c) {
        const uint32_t cull = bits(g.regs_[R_CULL], 0, 2);
        int64_t area = edge(a, b, c.x, c.y);
        if (cull == 0 || cull == 3) {
            if (area == 0) {
                g.stats_.tri_degenerate++;
                return;
            }
            if (area < 0) std::swap(b, c), area = -area;
        } else {
            if (cull == 1) std::swap(b, c), area = edge(a, b, c.x, c.y);  // keep clockwise: turn it around
            if (area == 0) {
                g.stats_.tri_degenerate++;
                return;
            }
            if (area < 0) {
                g.stats_.tri_culled++;
                return;
            }
        }
        g.stats_.triangles++;
        // bounding box in pixels
        const int64_t minx = std::min({a.x, b.x, c.x}) >> 4, maxx = (std::max({a.x, b.x, c.x}) + 15) >> 4;
        const int64_t miny = std::min({a.y, b.y, c.y}) >> 4, maxy = (std::max({a.y, b.y, c.y}) + 15) >> 4;
        int64_t x0 = std::max<int64_t>(minx, 0), x1 = std::min<int64_t>(maxx, t.w), y0 = std::max<int64_t>(miny, 0), y1 = std::min<int64_t>(maxy, t.h);
        if (ps_.dr.smode == 3) x0 = std::max(x0, ps_.dr.sx1), x1 = std::min(x1, ps_.dr.sx2 + 1), y0 = std::max(y0, ps_.dr.sy1), y1 = std::min(y1, ps_.dr.sy2 + 1);
        if (x0 >= x1 || y0 >= y1) {
            g.stats_.tri_outside++;
            return;
        }
        Tri T;
        T.x0 = x0, T.x1 = x1, T.y0 = y0, T.y1 = y1;
        T.bias0 = top_left(b, c) ? 0 : -1, T.bias1 = top_left(c, a) ? 0 : -1, T.bias2 = top_left(a, b) ? 0 : -1;
        T.st0 = -(c.y - b.y) * 16, T.st1 = -(a.y - c.y) * 16, T.st2 = -(b.y - a.y) * 16;
        T.rs0 = (c.x - b.x) * 16, T.rs1 = (a.x - c.x) * 16, T.rs2 = (b.x - a.x) * 16;
        T.a = a, T.b = b, T.c = c;
        tris_.push_back(T);
    }

    // The interpolated attributes the fragment stage reads at the pixel centre whose edge function values are f0..f2.
    void interpolate(const PixelState& P, const Tri& T, float f0, float f1, float f2, float* at) const {
        const float iw = f0 * T.a.inv_w + f1 * T.b.inv_w + f2 * T.c.inv_w;
        const float rw = iw == 0 ? 0.0f : 1.0f / iw;
        for (int k = 0; k < P.attr_count; k++) {
            const int i = P.attr_list[k];
            at[i] = (T.a.a[i] * f0 + T.b.a[i] * f1 + T.c.a[i] * f2) * rw;
        }
    }

    // Edge function values change by a constant per pixel step and per row step (28.4 fixed point, 16 units per pixel), so each row is
    // walked from the first covered pixel to the last: [kmin, kmax] of the n pixels from x0 where all three are >= 0.
    static bool clip_span(int64_t e, int64_t step, int64_t& kmin, int64_t& kmax) {
        if (step == 0) return e >= 0;
        if (step > 0) {
            if (e < 0) kmin = std::max(kmin, (-e + step - 1) / step);
        } else {
            if (e < 0) return false;
            kmax = std::min(kmax, e / -step);
        }
        return true;
    }

    // The pixels [xa, xb) x [ya, yb) of one triangle; what the fragment stage needs per pixel is worked out here. Every pixel depends on the
    // triangle and the pixel alone, so the image does not depend on how the area is cut up.
    void shade(const PixelState& P, const Tri& T, int64_t xa, int64_t xb, int64_t ya, int64_t yb, FragLocal& L) {
        const ScreenVertex &a = T.a, &b = T.b, &c = T.c;
        const int64_t n = xb - xa, px0 = xa * 16 + 8;
        const int64_t st0 = T.st0, st1 = T.st1, st2 = T.st2, rs0 = T.rs0, rs1 = T.rs1, rs2 = T.rs2;
        const uint32_t smode = P.dr.smode;
        const int64_t sx1 = P.dr.sx1, sy1 = P.dr.sy1, sx2 = P.dr.sx2, sy2 = P.dr.sy2;
        for (int64_t y = ya; y < yb; y++) {
            const int64_t py = y * 16 + 8;
            const int64_t e0 = edge(b, c, px0, py) + T.bias0, e1 = edge(c, a, px0, py) + T.bias1, e2 = edge(a, b, px0, py) + T.bias2;
            int64_t kmin = 0, kmax = n - 1;
            if (!clip_span(e0, st0, kmin, kmax) || !clip_span(e1, st1, kmin, kmax) || !clip_span(e2, st2, kmin, kmax) || kmin > kmax) continue;
            int64_t w0 = e0 + st0 * kmin, w1 = e1 + st1 * kmin, w2 = e2 + st2 * kmin;
            for (int64_t x = xa + kmin; x <= xa + kmax; x++, w0 += st0, w1 += st1, w2 += st2) {
                if (smode == 1 && x >= sx1 && x <= sx2 && y >= sy1 && y <= sy2) {
                    L.covered++;
                    L.fate.scissor++;
                    continue;
                }
                const float f0 = float(w0), f1 = float(w1), f2 = float(w2), sum = f0 + f1 + f2;
                if (sum <= 0) continue;
                const float iw = f0 * a.inv_w + f1 * b.inv_w + f2 * c.inv_w;
                if (iw == 0) continue;
                const float rw = 1.0f / iw;
                float z = (a.z * f0 + b.z * f1 + c.z * f2) / sum * P.dr.depth_scale + P.dr.depth_offset;
                if (P.dr.wbuffer) z *= rw * sum;
                z = z < 0 ? 0 : z > 1 ? 1 : z;
                float at[S_COUNT];
                for (int k = 0; k < P.attr_count; k++) {
                    const int i = P.attr_list[k];
                    at[i] = (a.a[i] * f0 + b.a[i] * f1 + c.a[i] * f2) * rw;
                }
                if (P.lod_needed) {
                    float ax[S_COUNT], ay[S_COUNT];
                    interpolate(P, T, float(w0 + st0), float(w1 + st1), float(w2 + st2), ax);
                    interpolate(P, T, float(w0 + rs0), float(w1 + rs1), float(w2 + rs2), ay);
                    for (int k = 0; k < 3; k++) {
                        const int tc = k == 0 ? S_TC0 : k == 1 ? S_TC1 : S_TC2;
                        if (!P.tc_used[k]) continue;
                        L.lod_grad[k][0] = ax[tc] - at[tc], L.lod_grad[k][1] = ax[tc + 1] - at[tc + 1];
                        L.lod_grad[k][2] = ay[tc] - at[tc], L.lod_grad[k][3] = ay[tc + 1] - at[tc + 1];
                    }
                }
                L.covered++;
                fragment(P, uint32_t(x), uint32_t(y), z, at, L);
            }
        }
    }

    // Tiles of the target: the unit of parallel work. A pixel belongs to one tile and a tile is shaded by one thread, triangles in the order of
    // the draw, so the image is the one a single thread makes.
    static constexpr int64_t kTile = 32, kParallelArea = 4000;

    // A draw whose triangles are set up waits here with its pixel state until the batch is shaded (flush_jobs): consecutive draws into one render target
    // are shaded together, tile by tile, so that small draws share the parallelism of large ones and the pool is woken once per batch.
    struct Job {
        PixelState ps;
        std::vector<Tri> tris;
    };
    std::vector<Job> jobs_;

    void queue_draw(bool immediate) {
        if (tris_.empty()) return;
        prepare_fragments();
        jobs_.push_back(Job{ps_, std::move(tris_)});
        tris_.clear();
        if (immediate) flush_jobs(false);
    }

    // Shades the queued draws into the render target. Needed before the target is stored, dropped or looked at.
    void flush_jobs(bool count_as_draw_time = true) {
        if (jobs_.empty()) return;
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<Job> jobs = std::move(jobs_);
        jobs_.clear();
        const size_t njobs = jobs.size();
        std::vector<size_t> first(njobs + 1, 0);  // index of each draw's first triangle among all of them
        int64_t area = 0;
        for (size_t j = 0; j < njobs; j++) {
            first[j + 1] = first[j] + jobs[j].tris.size();
            for (const Tri& T : jobs[j].tris) area += (T.x1 - T.x0) * (T.y1 - T.y0);
        }
        std::unique_ptr<std::atomic<uint8_t>[]> hit(new std::atomic<uint8_t>[first[njobs]]());
        std::vector<FragLocal> totals(njobs);
        const bool parallel = area >= kParallelArea && workers() > 0;
        if (parallel) {
            const int64_t tiles_x = (t.w + kTile - 1) / kTile, tiles_y = (t.h + kTile - 1) / kTile;
            std::vector<std::vector<uint64_t>> bins(size_t(tiles_x * tiles_y));  // draw << 32 | triangle, in drawing order
            for (size_t j = 0; j < njobs; j++)
                for (size_t i = 0; i < jobs[j].tris.size(); i++) {
                    const Tri& T = jobs[j].tris[i];
                    for (int64_t ty = T.y0 / kTile; ty <= (T.y1 - 1) / kTile; ty++)
                        for (int64_t tx = T.x0 / kTile; tx <= (T.x1 - 1) / kTile; tx++) bins[size_t(ty * tiles_x + tx)].push_back(uint64_t(j) << 32 | i);
                }
            std::vector<uint32_t> work;
            for (size_t i = 0; i < bins.size(); i++)
                if (!bins[i].empty()) work.push_back(uint32_t(i));
            std::mutex merge_mu;
            pool->run(work.size(), [&](size_t k) {
                const int64_t tx = work[k] % tiles_x * kTile, ty = work[k] / tiles_x * kTile;
                std::vector<FragLocal> locals(njobs);
                for (const uint64_t ref : bins[work[k]]) {
                    const size_t j = size_t(ref >> 32), i = size_t(ref & 0xFFFFFFFFu);
                    const Tri& T = jobs[j].tris[i];
                    FragLocal& L = locals[j];
                    const uint64_t before = L.covered;
                    shade(jobs[j].ps, T, std::max(T.x0, tx), std::min(T.x1, tx + kTile), std::max(T.y0, ty), std::min(T.y1, ty + kTile), L);
                    if (L.covered != before) hit[first[j] + i].store(1, std::memory_order_relaxed);
                }
                std::lock_guard<std::mutex> lk(merge_mu);
                for (size_t j = 0; j < njobs; j++) totals[j].merge(locals[j]);
            });
        } else {
            for (size_t j = 0; j < njobs; j++)
                for (size_t i = 0; i < jobs[j].tris.size(); i++) {
                    const Tri& T = jobs[j].tris[i];
                    const uint64_t before = totals[j].covered;
                    shade(jobs[j].ps, T, T.x0, T.x1, T.y0, T.y1, totals[j]);
                    if (totals[j].covered != before) hit[first[j] + i].store(1, std::memory_order_relaxed);
                }
        }
        const uint64_t ns = since(t0);
        (parallel ? g.stats_.pixels_parallel_ns : g.stats_.pixels_serial_ns) += ns;
        if (count_as_draw_time) g.stats_.draw_ns += ns;
        for (size_t k = 0; k < first[njobs]; k++)
            if (!hit[k].load(std::memory_order_relaxed)) g.stats_.tri_no_coverage++;
        for (size_t j = 0; j < njobs; j++)
            if (totals[j].covered) finish_fragments(jobs[j].ps, totals[j]);
    }

    unsigned workers() {
        if (!pool && threads_ > 0) pool = std::make_unique<TaskPool>(threads_);
        return pool ? pool->workers() : 0;
    }
    unsigned threads_ = default_threads();
    static unsigned default_threads() {
        const unsigned hw = std::thread::hardware_concurrency();
        return hw > 2 ? std::min(hw, 8u) - 1 : 0;
    }

    void finish_fragments(const PixelState& P, const FragLocal& L) {
        if (P.fragment_mode != 0) {
            g.note_unsupported("shadow/gas fragment operation mode", L.covered);
            return;
        }
        g.stats_.fragments += L.covered;
        g.stats_.frag_scissor += L.fate.scissor, g.stats_.frag_alpha += L.fate.alpha, g.stats_.frag_stencil += L.fate.stencil, g.stats_.frag_depth += L.fate.depth;
        g.stats_.frag_no_color_write += L.fate.no_color_write, g.stats_.frag_written += L.fate.written, g.stats_.frag_written_black += L.fate.black;
        g.stats_.frag_written_transparent += L.fate.transparent;
        for (const char* what : P.notes) g.note_unsupported(what, L.covered);
        if (L.dirty) t.dirty = true;
    }

    // fragment pipeline -------------------------------------------------------------------------------------------------------------
    struct Color4 {
        int r = 0, g = 0, b = 0, a = 0;
    };

    std::vector<uint8_t>& texture_data(uint32_t addr, uint32_t bytes) {
        auto& v = tex_cache[addr ^ (bytes * 0x9E3779B1u)];
        if (v.empty()) {
            v.resize(bytes);
            g.stats_.texture_reads++;
            if (!g.mem_.read(addr, v.data(), bytes)) std::fill(v.begin(), v.end(), 0);
        }
        return v;
    }


    // The inputs of a combiner operation (3dbrew "GPUREG_TEXENV_i_OPERATION"): replace reads A; modulate, add, add signed, subtract and the dot products A and B;
    // interpolate, multiply-add and add-multiply A, B and C.
    static uint32_t tev_inputs(uint32_t op) {
        switch (op) {
            case 1: case 2: case 3: case 5: case 6: case 7: return 3;
            case 4: case 8: case 9: return 7;
            default: return 1;
        }
    }

    void decode_fog() {
        const uint32_t reg = g.regs_[R_FOG_MODE], mode = bits(reg, 0, 3);
        ps_.fog.mode = mode == 1 ? 1 : mode == 5 ? 2 : 0;
        if (mode == 7) ps_.notes.push_back("gas");
        else if (mode != 0 && ps_.fog.mode == 0) ps_.notes.push_back("unknown fog mode");
        if (!ps_.fog.mode) return;
        ps_.fog.flip = bits(reg, 16, 1);
        const uint32_t color = g.regs_[R_FOG_COLOR];
        ps_.fog.color[0] = int(bits(color, 0, 8)), ps_.fog.color[1] = int(bits(color, 8, 8)), ps_.fog.color[2] = int(bits(color, 16, 8));
        // fixed point 1.4.11, two's complement
        ps_.fog.slope = float(int16_t(g.regs_[R_FOG_SLOPE])) / 2048.0f, ps_.fog.offset = float(int16_t(g.regs_[R_FOG_OFFSET])) / 2048.0f;
        if (ps_.fog.mode == 2)
            for (int i = 0; i < 128; i++) {
                const uint32_t e = g.fog_lut_[i];
                ps_.fog.value[i] = float(bits(e, 13, 11)) / 2048.0f;
                ps_.fog.diff[i] = float(int32_t(bits(e, 0, 13) << 19) >> 19) / 2048.0f;
            }
    }

    // The share of the fragment colour that stays (the rest is the fog colour); `depth` is the depth map's output in 0..1, as written to the depth buffer.
    int fog_factor(const PixelState& P, float depth) const {
        const float d = P.fog.flip ? 1.0f - depth : depth;
        float f;
        if (P.fog.mode == 1) {
            f = P.fog.slope * d + P.fog.offset;
        } else {
            const float index = d * 128.0f;
            const int i = index >= 127.0f ? 127 : index > 0 ? int(index) : 0;  // a NaN depth reads entry 0
            f = P.fog.value[i] + P.fog.diff[i] * (index - float(i));
        }
        return f == f ? to_byte(f) : 255;
    }

    void prepare_fragments() {
        const uint32_t main = g.regs_[R_TEX_MAIN];
        ps_.fragment_mode = bits(g.regs_[R_OM], 0, 2);
        ps_.notes.clear();
        for (uint32_t unit = 0; unit < 3; unit++) {
            UnitState& u = ps_.units[unit];
            u = UnitState{};
            if (!(main >> unit & 1)) continue;
            u.coord = (unit == 2 && (main >> 13 & 1)) ? 1 : unit;
            const uint32_t cfg = unit == 0 ? R_TEX0 : unit == 1 ? R_TEX1 : R_TEX2;
            TextureSampler& s = u.s;
            s.fmt = bits(g.regs_[unit == 0 ? R_TEX0_FMT : unit == 1 ? R_TEX1_FMT : R_TEX2_FMT], 0, 4);
            const uint32_t addr = bits(g.regs_[cfg + 4], 0, 28) * 8;
            s.w = bits(g.regs_[cfg + 1], 16, 11), s.h = bits(g.regs_[cfg + 1], 0, 11);
            if (!addr) continue;
            if (!s.w || !s.h || s.fmt > 13) continue;
            u.constant = false;
            const uint32_t params = g.regs_[cfg + 2], lod = g.regs_[cfg + 3], type = bits(params, 28, 3);
            s.wrap_s = bits(params, 12, 3), s.wrap_t = bits(params, 8, 3);
            u.note_type = unit == 0 && type != 0;
            if (u.note_type) ps_.notes.push_back("texture type other than 2D (treated as 2D)");
            const uint32_t border = g.regs_[cfg];
            s.border = Rgba{uint8_t(border), uint8_t(border >> 8), uint8_t(border >> 16), uint8_t(border >> 24)};
            s.mag_linear = bits(params, 1, 1), s.min_linear = bits(params, 2, 1), s.mip_linear = bits(params, 24, 1);
            s.max_level = std::min(bits(lod, 16, 4), 15u), s.min_level = std::min(bits(lod, 24, 4), s.max_level);
            s.lod_bias = float(int32_t(bits(lod, 0, 13) << 19) >> 19) / 256.0f;  // fixed point 1.4.8
            const auto& data = texture_data(addr, texture_chain_bytes(s.fmt, s.w, s.h, s.max_level + 1));
            s.data = data.data(), s.size = uint32_t(data.size());
            auto& dec = decoded_cache[{addr, s.fmt, s.w, s.h, s.max_level + 1}];
            if (!dec) dec = std::make_unique<DecodedTexture>(s.fmt, s.w, s.h, s.max_level + 1, s.data, s.size);
            s.cache = dec.get();
        }
        ps_.attr_count = 0;
        for (int c = 0; c < 4; c++) ps_.attr_list[ps_.attr_count++] = S_COLOR + c;
        ps_.tc_used[0] = ps_.tc_used[1] = ps_.tc_used[2] = false;
        for (uint32_t unit = 0; unit < 3; unit++)
            if ((main >> unit & 1) && !ps_.units[unit].constant) ps_.tc_used[ps_.units[unit].coord] = true;
        for (int k = 0; k < 3; k++)
            if (ps_.tc_used[k]) ps_.attr_list[ps_.attr_count++] = (k == 0 ? S_TC0 : k == 1 ? S_TC1 : S_TC2), ps_.attr_list[ps_.attr_count++] = (k == 0 ? S_TC0 : k == 1 ? S_TC1 : S_TC2) + 1;
        if (main >> 10 & 1) ps_.notes.push_back("procedural texture unit 3");
        decode_fog();
        static const uint32_t stage_reg[6] = {R_TEV0, R_TEV1, R_TEV2, R_TEV3, R_TEV4, R_TEV5};
        ps_.tev_buf_color = g.regs_[R_TEV_BUF_COLOR], ps_.tev_update = g.regs_[R_FOG_MODE];
        ps_.tev_count = 0;
        for (uint32_t i = 0; i < 6; i++) {
            const uint32_t* r = &g.regs_[stage_reg[i]];
            const uint32_t src = r[0], mod = r[1], ops = r[2], cst = r[3], scl = r[4];
            TevStage& st = ps_.stages[i];
            for (int k = 0; k < 3; k++) {
                st.csrc[k] = bits(src, 4 * k, 4), st.cmod[k] = bits(mod, 4 * k, 4);
                st.asrc[k] = bits(src, 16 + 4 * k, 4), st.amod[k] = bits(mod, 12 + 4 * k, 3);
            }
            st.cop = bits(ops, 0, 4), st.aop = bits(ops, 16, 4);
            st.cscale = bits(scl, 0, 2) < 3 ? 1 << bits(scl, 0, 2) : 1, st.ascale = bits(scl, 16, 2) < 3 ? 1 << bits(scl, 16, 2) : 1;
            st.constant[0] = int(cst & 0xFF), st.constant[1] = int(cst >> 8 & 0xFF), st.constant[2] = int(cst >> 16 & 0xFF), st.constant[3] = int(cst >> 24);
            st.cuse = tev_inputs(st.cop), st.ause = st.cop == 7 ? 0 : tev_inputs(st.aop);
            st.pass = st.csrc[0] == 15 && st.cmod[0] == 0 && st.cop == 0 && st.asrc[0] == 15 && st.amod[0] == 0 && st.aop == 0 && st.cscale == 1 && st.ascale == 1;
            if (!st.pass) ps_.tev_count = i + 1;
        }
        // fragment lighting runs only when a stage reads its colours (combiner sources 1 and 2)
        ps_.lighting = false;
        if (LightingState::is_enabled(g.regs_)) {
            for (uint32_t s = 0; s < ps_.tev_count; s++) {
                const TevStage& st = ps_.stages[s];
                if (st.pass) continue;
                for (int k = 0; k < 3; k++)
                    if (((st.cuse >> k & 1) && (st.csrc[k] == 1 || st.csrc[k] == 2)) || ((st.ause >> k & 1) && (st.asrc[k] == 1 || st.asrc[k] == 2))) ps_.lighting = true;
            }
        }
        if (ps_.lighting) {
            if (lut_snapshot_version_ != g.light_lut_version_ || !lut_snapshot_) lut_snapshot_ = LightingLuts::make(g.light_lut_), lut_snapshot_version_ = g.light_lut_version_;
            ps_.light = LightingState::decode(g.regs_, lut_snapshot_);
            for (int c = 0; c < 4; c++) ps_.attr_list[ps_.attr_count++] = S_QUAT + c;
            for (int c = 0; c < 3; c++) ps_.attr_list[ps_.attr_count++] = S_VIEW + c;
        }
        decode_fragment_state();
    }

    Color4 sample(const PixelState& P, const UnitState& u, float u_, float v_, const FragLocal& L) {
        if (u.constant) return {0, 0, 0, 255};
        const Rgba c = sample_texture(u.s, u_, v_, P.lod_needed ? L.lod_grad[u.coord] : nullptr);
        return {c.r, c.g, c.b, c.a};
    }

    static int sat(int x) { return x < 0 ? 0 : x > 255 ? 255 : x; }
    // round(clamp01(x) * 255), halves away from zero, without the libm call
    static int to_byte(float x) {
        const float y = clamp01(x) * 255.0f;
        const int i = int(y);
        return i + (y - float(i) >= 0.5f);
    }



    void decode_fragment_state() {
        FragState& f = ps_.fs;
        f = FragState{};
        f.main = g.regs_[R_TEX_MAIN];
        const uint32_t at_reg = g.regs_[R_OM + 4];
        f.alpha_test = at_reg & 1, f.alpha_func = bits(at_reg, 4, 3), f.alpha_ref = bits(at_reg, 8, 8);
        f.has_depth = !t.depth.empty();
        f.dmax = t.dfmt == 0 ? 0xFFFFu : 0xFFFFFFu;
        const uint32_t dcm = g.regs_[R_OM + 7];
        f.depth_test = f.has_depth && (dcm & 1), f.depth_func = bits(dcm, 4, 3);
        f.depth_write = f.has_depth && bits(g.regs_[R_FB_ALLOW_DEPTH], 0, 2) && (dcm >> 12 & 1);
        f.color_mask = bits(dcm, 8, 4);
        const uint32_t sf = g.regs_[R_OM + 5], so = g.regs_[R_OM + 6];
        f.has_stencil_buf = f.has_depth && t.dfmt == 3;
        f.stencil_on = f.has_stencil_buf && (sf & 1);
        f.stencil_func = bits(sf, 4, 3), f.stencil_ref = bits(sf, 16, 8), f.stencil_wmask = bits(sf, 8, 8), f.stencil_in_mask = bits(sf, 24, 8);
        f.stencil_fail = bits(so, 0, 3), f.stencil_zfail = bits(so, 4, 3), f.stencil_zpass = bits(so, 8, 3);
        f.color_write = bits(g.regs_[R_FB_ALLOW_COLOR], 0, 4);
        f.blend = g.regs_[R_OM] >> 8 & 1;
        f.logic_op = bits(g.regs_[R_OM + 2], 0, 4);
        const uint32_t ab = g.regs_[R_OM + 1], bc = g.regs_[R_OM + 3];
        f.eq_rgb = bits(ab, 0, 3), f.eq_a = bits(ab, 8, 3), f.fsrc_rgb = bits(ab, 16, 4), f.fdst_rgb = bits(ab, 20, 4), f.fsrc_a = bits(ab, 24, 4), f.fdst_a = bits(ab, 28, 4);
        f.blend_color[0] = int(bc & 0xFF), f.blend_color[1] = int(bc >> 8 & 0xFF), f.blend_color[2] = int(bc >> 16 & 0xFF), f.blend_color[3] = int(bc >> 24);
        // the units the combiner stages read (a stage's colour and alpha inputs: selector 3, 4, 5 are the units)
        for (uint32_t s = 0; s < ps_.tev_count; s++) {
            const TevStage& st = ps_.stages[s];
            if (st.pass) continue;
            for (int k = 0; k < 3; k++) {
                if ((st.cuse >> k & 1) && st.csrc[k] >= 3 && st.csrc[k] <= 5) f.units_needed |= 1u << (st.csrc[k] - 3);
                if ((st.ause >> k & 1) && st.asrc[k] >= 3 && st.asrc[k] <= 5) f.units_needed |= 1u << (st.asrc[k] - 3);
            }
        }
        if (ps_.lighting) {  // the shadow and bump selectors read texture units too (3 is the procedural unit)
            if (ps_.light.shadow_enable && ps_.light.shadow_selector < 3) f.units_needed |= 1u << ps_.light.shadow_selector;
            if (ps_.light.bump_mode && ps_.light.bump_selector < 3) f.units_needed |= 1u << ps_.light.bump_selector;
        }
        f.units_needed &= f.main;  // a unit that is not enabled reads as transparent black, whatever a stage asks
    }

    // The stencil and depth tests of one fragment, with their effects on the buffers; false when the fragment is rejected (and counted).
    bool depth_stencil(const PixelState& P, size_t i, uint32_t new_depth, FragLocal& L) {
        const FragState& f = P.fs;
        uint8_t old_stencil = f.has_stencil_buf ? t.stencil[i] : 0;
        auto stencil_apply = [&](uint32_t action) {
            uint32_t r = old_stencil;
            switch (action) {
                case 0: break;
                case 1: r = 0; break;
                case 2: r = f.stencil_ref; break;
                case 3: r = old_stencil == 255 ? 255 : old_stencil + 1u; break;
                case 4: r = old_stencil == 0 ? 0 : old_stencil - 1u; break;
                case 5: r = uint8_t(~old_stencil); break;
                case 6: r = uint8_t(old_stencil + 1); break;
                default: r = uint8_t(old_stencil - 1); break;
            }
            t.stencil[i] = uint8_t((old_stencil & ~f.stencil_wmask) | (r & f.stencil_wmask));
            L.dirty = true;
        };
        if (f.stencil_on) {
            if (!compare(f.stencil_func, f.stencil_ref & f.stencil_in_mask, old_stencil & f.stencil_in_mask)) {
                stencil_apply(f.stencil_fail);
                L.fate.stencil++;
                return false;
            }
        }
        if (f.depth_test && !compare(f.depth_func, new_depth, t.depth[i])) {
            if (f.stencil_on) stencil_apply(f.stencil_zfail);
            L.fate.depth++;
            return false;
        }
        if (f.stencil_on) stencil_apply(f.stencil_zpass);
        if (f.depth_write) {
            t.depth[i] = new_depth;
            L.dirty = true;
        }
        return true;
    }

    // Alpha test, then stencil and depth, then the colour write. The depth and stencil tests do not read the fragment's colour, so without an alpha test
    // (which comes first and does) they run before the textures are sampled and the combiners run: a rejected fragment costs almost nothing.
    void fragment(const PixelState& P, uint32_t x, uint32_t y, float depth, const float* at, FragLocal& L) {
        if (P.fragment_mode != 0) return;  // counted as not implemented by finish_fragments
        const FragState& f = P.fs;
        const size_t i = size_t(y) * t.w + x;
        const uint32_t new_depth = uint32_t(depth * float(f.dmax));
        if (!f.alpha_test) {
            if (!depth_stencil(P, i, new_depth, L)) return;
            if (!f.color_write) {
                L.fate.no_color_write++;
                return;
            }
        }
        Color4 tex[4];
        for (uint32_t u = 0; u < 3; u++) {
            if (!(f.units_needed >> u & 1)) continue;
            const uint32_t coord = P.units[u].coord;
            const float uu = coord == 0 ? at[S_TC0] : coord == 1 ? at[S_TC1] : at[S_TC2], vv = coord == 0 ? at[S_TC0 + 1] : coord == 1 ? at[S_TC1 + 1] : at[S_TC2 + 1];
            tex[u] = sample(P, P.units[u], uu, vv, L);
        }
        const Color4 primary{to_byte(at[S_COLOR]), to_byte(at[S_COLOR + 1]), to_byte(at[S_COLOR + 2]), to_byte(at[S_COLOR + 3])};
        Color4 diffuse{}, specular{};
        if (P.lighting) {
            uint8_t t4[4][4];
            for (int k = 0; k < 4; k++) t4[k][0] = uint8_t(tex[k].r), t4[k][1] = uint8_t(tex[k].g), t4[k][2] = uint8_t(tex[k].b), t4[k][3] = uint8_t(tex[k].a);
            float q[4] = {at[S_QUAT], at[S_QUAT + 1], at[S_QUAT + 2], at[S_QUAT + 3]};
            const float ql = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
            if (ql > 0) q[0] /= ql, q[1] /= ql, q[2] /= ql, q[3] /= ql;
            const float view[3] = {at[S_VIEW], at[S_VIEW + 1], at[S_VIEW + 2]};
            float d[4], s[4];
            P.light.evaluate(q, view, t4, d, s);
            diffuse = {to_byte(d[0]), to_byte(d[1]), to_byte(d[2]), to_byte(d[3])};
            specular = {to_byte(s[0]), to_byte(s[1]), to_byte(s[2]), to_byte(s[3])};
        }
        Color4 out = tev(P, tex, primary, diffuse, specular);
        if (f.alpha_test) {
            if (!compare(f.alpha_func, uint32_t(out.a), f.alpha_ref)) {
                L.fate.alpha++;
                return;
            }
            if (!depth_stencil(P, i, new_depth, L)) return;
            if (!f.color_write) {
                L.fate.no_color_write++;
                return;
            }
        }
        if (P.fog.mode) {  // after the alpha test, which only reads alpha: fog leaves alpha alone
            const int fg = fog_factor(P, depth);
            out.r = (out.r * fg + P.fog.color[0] * (255 - fg) + 127) / 255;
            out.g = (out.g * fg + P.fog.color[1] * (255 - fg) + 127) / 255;
            out.b = (out.b * fg + P.fog.color[2] * (255 - fg) + 127) / 255;
        }
        const Rgba d = t.color[i];
        const Color4 dst{d.r, d.g, d.b, d.a};
        const Color4 res = f.blend ? blend(P, out, dst) : logic_op(out, dst, f.logic_op);
        Rgba o = d;
        if (f.color_mask & 1) o.r = uint8_t(res.r);
        if (f.color_mask & 2) o.g = uint8_t(res.g);
        if (f.color_mask & 4) o.b = uint8_t(res.b);
        if (f.color_mask & 8) o.a = uint8_t(res.a);
        t.color[i] = o;
        L.dirty = true;
        L.fate.written++;
        if (res.r == 0 && res.g == 0 && res.b == 0) L.fate.black++;
        if (res.a == 0) L.fate.transparent++;
    }

    static Color4 logic_op(const Color4& s, const Color4& d, uint32_t op) {
        auto f = [op](int a, int b) -> int {
            switch (op) {
                case 0: return 0;
                case 1: return a & b;
                case 2: return a & ~b & 255;
                case 3: return a;
                case 4: return 255;
                case 5: return ~a & 255;
                case 6: return b;
                case 7: return ~b & 255;
                case 8: return ~(a & b) & 255;
                case 9: return a | b;
                case 10: return ~(a | b) & 255;
                case 11: return a ^ b;
                case 12: return ~(a ^ b) & 255;
                case 13: return ~a & b;
                case 14: return a | (~b & 255);
                default: return (~a & 255) | b;
            }
        };
        return {f(s.r, d.r), f(s.g, d.g), f(s.b, d.b), f(s.a, d.a)};
    }

    static int channel(const Color4& c, int ch) { return ch == 0 ? c.r : ch == 1 ? c.g : ch == 2 ? c.b : c.a; }

    Color4 blend(const PixelState& P, const Color4& s, const Color4& d) const {
        const FragState& f = P.fs;
        auto factor = [&](uint32_t fn, int ch) -> int {
            switch (fn) {
                case 0: return 0;
                case 1: return 255;
                case 2: return channel(s, ch);
                case 3: return 255 - channel(s, ch);
                case 4: return channel(d, ch);
                case 5: return 255 - channel(d, ch);
                case 6: return s.a;
                case 7: return 255 - s.a;
                case 8: return d.a;
                case 9: return 255 - d.a;
                case 10: return f.blend_color[ch];
                case 11: return 255 - f.blend_color[ch];
                case 12: return f.blend_color[3];
                case 13: return 255 - f.blend_color[3];
                default: return ch == 3 ? 255 : std::min(s.a, 255 - d.a);
            }
        };
        auto eq = [](uint32_t e, int sv, int sf, int dv, int df) {
            const int a = sv * sf / 255, b = dv * df / 255;
            switch (e) {
                case 0: return sat(a + b);
                case 1: return sat(a - b);
                case 2: return sat(b - a);
                case 3: return std::min(sv, dv);
                default: return std::max(sv, dv);
            }
        };
        Color4 r;
        r.r = eq(f.eq_rgb, s.r, factor(f.fsrc_rgb, 0), d.r, factor(f.fdst_rgb, 0));
        r.g = eq(f.eq_rgb, s.g, factor(f.fsrc_rgb, 1), d.g, factor(f.fdst_rgb, 1));
        r.b = eq(f.eq_rgb, s.b, factor(f.fsrc_rgb, 2), d.b, factor(f.fdst_rgb, 2));
        r.a = eq(f.eq_a, s.a, factor(f.fsrc_a, 3), d.a, factor(f.fdst_a, 3));
        return r;
    }

    // texture environment -------------------------------------------------------------------------------------------------------------
    static void color_operand(const Color4& c, uint32_t mod, int* v) {
        switch (mod) {
            case 0: v[0] = c.r, v[1] = c.g, v[2] = c.b; break;
            case 1: v[0] = 255 - c.r, v[1] = 255 - c.g, v[2] = 255 - c.b; break;
            case 2: v[0] = v[1] = v[2] = c.a; break;
            case 3: v[0] = v[1] = v[2] = 255 - c.a; break;
            case 4: v[0] = v[1] = v[2] = c.r; break;
            case 5: v[0] = v[1] = v[2] = 255 - c.r; break;
            case 8: v[0] = v[1] = v[2] = c.g; break;
            case 9: v[0] = v[1] = v[2] = 255 - c.g; break;
            case 12: v[0] = v[1] = v[2] = c.b; break;
            case 13: v[0] = v[1] = v[2] = 255 - c.b; break;
            default: v[0] = c.r, v[1] = c.g, v[2] = c.b; break;
        }
    }
    static int alpha_operand(const Color4& c, uint32_t mod) {
        switch (mod) {
            case 0: return c.a;
            case 1: return 255 - c.a;
            case 2: return c.r;
            case 3: return 255 - c.r;
            case 4: return c.g;
            case 5: return 255 - c.g;
            case 6: return c.b;
            default: return 255 - c.b;
        }
    }
    static int combine(uint32_t op, int a, int b, int c) {
        switch (op) {
            case 0: return a;
            case 1: return a * b / 255;
            case 2: return sat(a + b);
            case 3: return sat(a + b - 128);
            case 4: return (a * c + b * (255 - c)) / 255;
            case 5: return std::max(a - b, 0);
            case 8: return sat(a * b / 255 + c);
            case 9: return sat(a + b) * c / 255;
            default: return a;
        }
    }

    Color4 tev(const PixelState& P, const Color4* tex, const Color4& primary, const Color4& diffuse, const Color4& specular) const {
        const uint32_t bufc = P.tev_buf_color, upd = P.tev_update;
        Color4 out{}, buffer{}, next{int(bufc & 0xFF), int(bufc >> 8 & 0xFF), int(bufc >> 16 & 0xFF), int(bufc >> 24)};
        Color4 sel[16] = {};  // the combiner sources by selector; the unused numbers read as zero
        sel[0] = primary, sel[1] = diffuse, sel[2] = specular, sel[3] = tex[0], sel[4] = tex[1], sel[5] = tex[2], sel[6] = tex[3];
        for (uint32_t s = 0; s < P.tev_count; s++) {  // the stages after the last real one leave the result alone
            const TevStage& st = P.stages[s];
            if (!st.pass) {
                sel[13] = buffer, sel[14] = Color4{st.constant[0], st.constant[1], st.constant[2], st.constant[3]}, sel[15] = out;
                int cin[3][3] = {}, ain[3] = {};
                for (int k = 0; k < 3; k++) {
                    if (st.cuse >> k & 1) color_operand(sel[st.csrc[k]], st.cmod[k], cin[k]);
                    if (st.ause >> k & 1) ain[k] = alpha_operand(sel[st.asrc[k]], st.amod[k]);
                }
                const uint32_t cop = st.cop, aop = st.aop;
                int res[3];
                if (cop == 6 || cop == 7) {
                    const int dot = (cin[0][0] * 2 - 255) * (cin[1][0] * 2 - 255) + (cin[0][1] * 2 - 255) * (cin[1][1] * 2 - 255) + (cin[0][2] * 2 - 255) * (cin[1][2] * 2 - 255);
                    res[0] = res[1] = res[2] = sat(dot / 255);
                } else {
                    for (int j = 0; j < 3; j++) res[j] = combine(cop, cin[0][j], cin[1][j], cin[2][j]);
                }
                const int ares = (cop == 7) ? res[0] : combine(aop, ain[0], ain[1], ain[2]);
                out = Color4{sat(res[0] * st.cscale), sat(res[1] * st.cscale), sat(res[2] * st.cscale), sat(ares * st.ascale)};
            }
            buffer = next;
            if (s < 4) {
                if (upd >> (8 + s) & 1) next.r = out.r, next.g = out.g, next.b = out.b;
                if (upd >> (12 + s) & 1) next.a = out.a;
            }
        }
        return out;
    }

    // drawing -----------------------------------------------------------------------------------------------------------------------------
    void draw(bool indexed, bool verbose) override {
        Stats& st = g.stats_;
        st.draws++;
        const bool use_gs = bits(g.regs_[R_USE_GS], 0, 2) == 2;
        const bool variable = use_gs && bits(g.regs_[R_GSH_MISC0], 0, 8) == 1;
        if (variable && !indexed) {
            g.note_unsupported("variable-primitive geometry shader without an index buffer");
            return;
        }
        if (bits(g.regs_[R_VS_INPUT_CFG], 24, 8) != 0xA0 && bits(g.regs_[R_VS_INPUT_CFG], 24, 8) != 0x00) g.note_unsupported("unknown shader mode");
        const uint32_t count = g.regs_[R_NUM_VERTICES];
        if (!count || count > 0x10000) {
            st.draws_empty++;
            return;
        }
        if (!bind()) {
            st.draws_no_target++;
            return;
        }
        begin_triangles();
        if (verbose) {
            char b[600];
            const uint32_t main = g.regs_[R_TEX_MAIN];
            std::snprintf(b, sizeof b,
                          "gpu: draw %u vertices%s topology %u target %ux%u fmt %u @0x%08x depth fmt %u @0x%08x viewport %.1fx%.1f corner %u,%u depth range %.3f+%.3f cull %u "
                          "tex %u/%u/%u (fmt %u/%u/%u %ux%u @0x%08x) blend %u rgb eq/src/dst %u/%u/%u depth test %u func %u write %u color mask %x tev0 src 0x%06x ops 0x%08x",
                          count, indexed ? " (indexed)" : "", bits(g.regs_[R_TOPOLOGY], 8, 2), t.w, t.h, t.cfmt, t.color_addr, t.dfmt, t.depth_addr,
                          f24_to_f32(g.regs_[R_VP_X]) * 2, f24_to_f32(g.regs_[R_VP_Y]) * 2, bits(g.regs_[R_VP_CORNER], 0, 10), bits(g.regs_[R_VP_CORNER], 16, 10),
                          f24_to_f32(g.regs_[R_VP_DEPTH_RANGE]), f24_to_f32(g.regs_[R_VP_DEPTH_NEAR]), bits(g.regs_[R_CULL], 0, 2), main & 1, main >> 1 & 1, main >> 2 & 1,
                          bits(g.regs_[R_TEX0_FMT], 0, 4), bits(g.regs_[R_TEX1_FMT], 0, 4), bits(g.regs_[R_TEX2_FMT], 0, 4), bits(g.regs_[R_TEX0 + 1], 16, 11),
                          bits(g.regs_[R_TEX0 + 1], 0, 11), bits(g.regs_[R_TEX0 + 4], 0, 28) * 8, g.regs_[R_OM] >> 8 & 1, bits(g.regs_[R_OM + 1], 0, 3),
                          bits(g.regs_[R_OM + 1], 16, 4), bits(g.regs_[R_OM + 1], 20, 4), g.regs_[R_OM + 7] & 1, bits(g.regs_[R_OM + 7], 4, 3),
                          g.regs_[R_OM + 7] >> 12 & 1, bits(g.regs_[R_OM + 7], 8, 4), g.regs_[R_TEV0] & 0xFFFFFF, g.regs_[R_TEV0 + 2]);
            g.log_(b);
        }
        std::vector<uint32_t> idx(count);
        if (indexed) {
            st.indexed_draws++;
            const uint32_t base = (g.regs_[R_ATTR_BASE] & 0x1FFFFFFE) * 8, off = bits(g.regs_[R_INDEX_ARRAY], 0, 28), shorts = g.regs_[R_INDEX_ARRAY] >> 31;
            std::vector<uint8_t> raw(size_t(count) * (shorts ? 2 : 1));
            if (!g.mem_.read(base + off, raw.data(), uint32_t(raw.size()))) {
                g.log_("gpu: index buffer outside physical memory: draw skipped");
                st.draws_bad_buffer++;
                return;
            }
            for (uint32_t i = 0; i < count; i++) idx[i] = shorts ? raw[2 * i] | raw[2 * i + 1] << 8 : raw[i];
        } else {
            for (uint32_t i = 0; i < count; i++) idx[i] = g.regs_[R_VERTEX_OFFSET] + i;
        }
        // variable-primitive mode: the index buffer interleaves a vertex count with that many vertex indices
        std::vector<uint32_t> counts;
        if (variable) {
            std::vector<uint32_t> vertex_idx;
            for (size_t i = 0; i < idx.size();) {
                const uint32_t n = idx[i++];
                counts.push_back(n);
                for (uint32_t k = 0; k < n && i < idx.size(); k++) vertex_idx.push_back(idx[i++]);
            }
            idx = std::move(vertex_idx);
        }
        std::vector<Attrs> uniq;
        std::vector<uint32_t> slot;
        const auto t_vs = std::chrono::steady_clock::now();
        const bool vs_ok = run_vertices(idx, uniq, slot);
        st.vertex_ns += since(t_vs);
        if (!vs_ok) {
            st.draws_bad_buffer++;
            return;
        }
        st.draws_assembled++;
        st.vertices += count;
        Assembler as;
        as.topo = bits(g.regs_[R_TOPOLOGY], 8, 2);
        if (verbose) {
            for (size_t i = 0; i < slot.size() && i < 8; i++) {
                const auto& v = to_vertex(uniq[slot[i]].data()).a;
                char b[300];
                std::snprintf(b, sizeof b, "gpu:   v%zu idx %u pos %.3f %.3f %.3f %.3f color %.2f %.2f %.2f %.2f tc0 %.3f %.3f", i, idx[i], v[0], v[1], v[2], v[3], v[8], v[9], v[10], v[11],
                              v[12], v[13]);
                g.log_(b);
            }
        }
        if (use_gs) {
            st.geometry_draws++;
            std::vector<Attrs> outs;
            outs.reserve(slot.size());
            for (const uint32_t k : slot) outs.push_back(uniq[k]);
            run_geometry(outs, counts, as);
        } else {
            std::vector<Vertex> verts;
            verts.reserve(uniq.size());
            for (const Attrs& a : uniq) verts.push_back(to_vertex(a.data()));
            for (const uint32_t k : slot) submit(as, verts[k]);
        }
        queue_draw(verbose);
    }
};

// ---- Gpu -------------------------------------------------------------------------------------------------------------------------------

Gpu::Gpu(PhysicalMemory& mem, std::function<void(const std::string&)> log, const BackendFactoryFn& factory) : mem_(mem), log_(std::move(log)) {
    std::unique_ptr<GpuBackend> software = std::make_unique<SoftwareBackend>(*this);
    if (factory) {
        const GpuContext ctx{mem_, regs_, vs_.setup, &vs_version_, fog_lut_, light_lut_, &light_lut_version_, default_attr_, stats_, log_, [this](const char* what, uint64_t times) { note_unsupported(what, times); }};
        backend_ = factory(ctx, software);
    }
    if (!backend_) backend_ = std::move(software);
}

Gpu::~Gpu() = default;

void Gpu::note_unsupported(const char* what, uint64_t times) {
    stats_.unsupported[what] += times;
    if (!reported_[what]) {
        reported_[what] = true;
        log_(std::string("gpu: not implemented, ignored: ") + what);
    }
}

void Gpu::set_worker_threads(unsigned n) { backend_->set_worker_threads(n); }

unsigned Gpu::worker_threads() const { return backend_->worker_threads(); }

void Gpu::memory_changed(uint32_t paddr, uint32_t bytes) { backend_->memory_changed(paddr, bytes); }

void Gpu::flush_to_memory(uint32_t paddr, uint32_t bytes) { backend_->flush_to_memory(paddr, bytes); }

bool Gpu::present(const ScreenRef* screens, const PresentRect* rects, uint32_t out_width, uint32_t out_height, Image* capture) {
    return backend_->present(screens, rects, out_width, out_height, capture);
}

const char* Gpu::backend_name() const { return backend_->name(); }

std::string Gpu::backend_summary() { return backend_->summary(); }

namespace {
// adds the wall time of a scope to a counter
struct BlitTimer {
    uint64_t& ns;
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    explicit BlitTimer(uint64_t& n) : ns(n) {}
    ~BlitTimer() { ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()); }
};
}  // namespace

void Gpu::memory_fill(const MemoryFill& f) {
    BlitTimer timer(stats_.blit_ns);
    stats_.fills++;
    backend_->memory_fill(f);
}

void Gpu::texture_copy(const TextureCopy& t) {
    BlitTimer timer(stats_.blit_ns);
    stats_.texture_copies++;
    backend_->texture_copy(t);
}

void Gpu::display_transfer(const DisplayTransfer& t) {
    BlitTimer timer(stats_.blit_ns);
    stats_.display_transfers++;
    backend_->display_transfer(t);
}

void Gpu::draw(bool indexed) {
    bool verbose = verbose_;
    for (uint32_t n = log_draws_; !verbose && n > 0;) verbose = log_draws_.compare_exchange_weak(n, n - 1);
    Stats before;
    if (verbose) before = stats_;
    const auto t0 = std::chrono::steady_clock::now();
    backend_->draw(indexed, verbose);
    stats_.draw_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
    if (!verbose) return;
    if (!dump_dir_.empty() && stats_.frag_written != before.frag_written) backend_->dump_target(dump_dir_, dump_seq_);
    dump_seq_++;
    char b[400];
    std::snprintf(b, sizeof b,
                  "gpu:   -> triangles %llu: %llu non-finite, %llu clipped away, %llu degenerate, %llu culled, %llu outside, %llu without pixel; fragments %llu: %llu scissor, %llu alpha test, "
                  "%llu stencil, %llu depth, %llu colour mask, %llu written (%llu black)",
                  (unsigned long long)(stats_.triangles_in - before.triangles_in), (unsigned long long)(stats_.tri_nonfinite - before.tri_nonfinite),
                  (unsigned long long)(stats_.tri_clip_dropped - before.tri_clip_dropped), (unsigned long long)(stats_.tri_degenerate - before.tri_degenerate),
                  (unsigned long long)(stats_.tri_culled - before.tri_culled), (unsigned long long)(stats_.tri_outside - before.tri_outside),
                  (unsigned long long)(stats_.tri_no_coverage - before.tri_no_coverage), (unsigned long long)(stats_.fragments - before.fragments),
                  (unsigned long long)(stats_.frag_scissor - before.frag_scissor), (unsigned long long)(stats_.frag_alpha - before.frag_alpha),
                  (unsigned long long)(stats_.frag_stencil - before.frag_stencil), (unsigned long long)(stats_.frag_depth - before.frag_depth),
                  (unsigned long long)(stats_.frag_no_color_write - before.frag_no_color_write), (unsigned long long)(stats_.frag_written - before.frag_written),
                  (unsigned long long)(stats_.frag_written_black - before.frag_written_black));
    log_(b);
}

void Gpu::write_register(uint32_t index, uint32_t value, uint32_t byte_mask) {
    if (index >= kNumRegs) return;
    uint32_t m = 0;
    for (int i = 0; i < 4; i++)
        if (byte_mask >> i & 1) m |= 0xFFu << (8 * i);
    regs_[index] = (regs_[index] & ~m) | (value & m);
    stats_.register_writes++;
    on_write(index, regs_[index]);
}

// A write to a shader unit register: `offset` is the register's offset from the unit's base, `reg` its index (for the registers it reads back).
void Gpu::bank_write(ShaderBank& b, uint32_t reg, uint32_t offset, uint32_t value) {
    ShaderSetup& s = b.setup;
    if (offset == S_BOOL) {
        s.b = uint16_t(value);
    } else if (offset >= S_INT && offset < S_INT + 4) {
        for (int c = 0; c < 4; c++) s.i[offset - S_INT][c] = uint8_t(value >> (8 * c));
    } else if (offset == S_MAIN) {
        s.main_offset = value & 0xFFFF;
    } else if (offset == S_UNIFORM_INDEX) {
        b.uniform_index = value & 0x7F;
        b.uniform_count = 0;
    } else if (offset == S_PROGRAM_OFFSET) {
        b.program_offset = value & 0xFFF;
    } else if (offset == S_SWIZZLE_OFFSET) {
        b.swizzle_offset = value & 0xFFF;
    } else if (offset >= S_UNIFORM_DATA && offset < S_UNIFORM_DATA + 8) {
        const bool f32 = regs_[reg - offset + S_UNIFORM_INDEX] >> 31;
        b.uniform_buf[b.uniform_count++] = value;
        if (b.uniform_count == (f32 ? 4u : 3u)) {
            b.uniform_count = 0;
            if (b.uniform_index < kNumFloatUniforms) {
                Vec4& u = s.f[b.uniform_index];
                if (f32) {
                    for (int c = 0; c < 4; c++) std::memcpy(&u[3 - c], &b.uniform_buf[c], 4);
                } else {
                    u[3] = f24_to_f32(b.uniform_buf[0] >> 8);
                    u[2] = f24_to_f32((b.uniform_buf[0] & 0xFF) << 16 | b.uniform_buf[1] >> 16);
                    u[1] = f24_to_f32((b.uniform_buf[1] & 0xFFFF) << 8 | b.uniform_buf[2] >> 24);
                    u[0] = f24_to_f32(b.uniform_buf[2] & 0xFFFFFF);
                }
            }
            b.uniform_index++;
        }
    } else if (offset >= S_PROGRAM_DATA && offset < S_PROGRAM_DATA + 8) {
        if (b.program_offset < kMaxProgram) s.program[b.program_offset] = value;
        b.program_offset++;
    } else if (offset >= S_SWIZZLE_DATA && offset < S_SWIZZLE_DATA + 8) {
        if (b.swizzle_offset < kMaxSwizzle) s.swizzle[b.swizzle_offset] = value;
        b.swizzle_offset++;
    }
}

void Gpu::on_write(uint32_t index, uint32_t value) {
    if (index >= R_VS_BASE && index < R_VS_BASE + S_END) {
        const uint32_t off = index - R_VS_BASE;
        bank_write(vs_, index, off, value);
        if (off == S_MAIN || (off >= S_PROGRAM_DATA && off < S_PROGRAM_DATA + 8) || (off >= S_SWIZZLE_DATA && off < S_SWIZZLE_DATA + 8)) vs_version_++;
        // Without the geometry unit's own configuration (VSH_COM_MODE bit 0) the unit receives the vertex shader's code and swizzle data, and, while it is not in use
        // (GEOSTAGE_CONFIG bits 0-1 not 2), its constants and output mask: a title that ships one binary for both stages uploads it once to the vertex unit and
        // turns the geometry stage on for some draws (3dbrew GPUREG_VSH_COM_MODE; Azahar pica_core.cpp, the writes of vs.*).
        if (!(regs_[R_VSH_COM_MODE] & 1)) {
            if (off >= S_PROGRAM_OFFSET && off < S_SWIZZLE_DATA + 8) {
                bank_write(gs_, R_GS_BASE + off, off, value);
            } else if (bits(regs_[R_USE_GS], 0, 2) != 2 &&
                       (off == S_BOOL || (off >= S_INT && off < S_INT + 4) || off == S_OUTPUT_MASK || off == S_UNIFORM_INDEX || (off >= S_UNIFORM_DATA && off < S_UNIFORM_DATA + 8))) {
                regs_[R_GS_BASE + off] = value;  // bank_write reads the format of a constant from the unit's own index register, the draw reads the mask
                bank_write(gs_, R_GS_BASE + off, off, value);
            }
        }
        return;
    }
    if (index >= R_GS_BASE && index < R_GS_BASE + S_END) {
        bank_write(gs_, index, index - R_GS_BASE, value);
        return;
    }
    switch (index) {
        case R_DEFAULT_ATTR_INDEX: default_attr_index_ = value & 0xF; default_count_ = 0; return;
        case R_TRIGGER_DRAW: draw(false); return;
        case R_TRIGGER_DRAW_INDEXED: draw(true); return;
        case R_CMDBUF_TRIGGER: case R_CMDBUF_TRIGGER + 1: {
            const uint32_t ch = index - R_CMDBUF_TRIGGER;
            if (!value || depth_ > 2) return;
            depth_++;
            process_command_list(bits(regs_[R_CMDBUF_ADDR + ch], 0, 28) * 8, bits(regs_[R_CMDBUF_SIZE + ch], 0, 20) * 8);
            depth_--;
            return;
        }
        default: break;
    }
    if (index == R_LIGHT_LUT_INDEX) {  // the table number and the entry the next data write fills
        light_lut_index_ = value & 0x1FFF;
        return;
    }
    if (index >= R_LIGHT_LUT_DATA && index < R_LIGHT_LUT_DATA + 8) {  // a FIFO into the selected table: each write fills the next entry
        const uint32_t type = bits(light_lut_index_, 8, 5), entry = light_lut_index_ & 0xFF;
        if (type < 24 && light_lut_[type * 256 + entry] != (value & 0xFFFFFF)) light_lut_[type * 256 + entry] = value & 0xFFFFFF, light_lut_version_++;
        light_lut_index_ = (light_lut_index_ & ~0xFFu) | ((entry + 1) & 0xFF);
        return;
    }
    if (index == R_FOG_LUT_INDEX) {
        fog_lut_index_ = value & 0xFF;
        return;
    }
    if (index >= R_FOG_LUT_DATA && index < R_FOG_LUT_DATA + 8) {  // a FIFO: each write fills the next table entry
        fog_lut_[fog_lut_index_++ & 127] = value & 0xFFFFFF;
        return;
    }
    if (index >= R_DEFAULT_ATTR_DATA && index < R_DEFAULT_ATTR_DATA + 3) {
        default_buf_[default_count_++] = value;
        if (default_count_ == 3) {
            default_count_ = 0;
            Vec4& u = default_attr_[default_attr_index_ & 15];
            u[3] = f24_to_f32(default_buf_[0] >> 8);
            u[2] = f24_to_f32((default_buf_[0] & 0xFF) << 16 | default_buf_[1] >> 16);
            u[1] = f24_to_f32((default_buf_[1] & 0xFFFF) << 8 | default_buf_[2] >> 24);
            u[0] = f24_to_f32(default_buf_[2] & 0xFFFFFF);
            default_attr_index_++;
        }
        return;
    }
}

void Gpu::process_command_list(uint32_t paddr, uint32_t bytes) {
    stats_.lists++;
    if (depth_ == 0) backend_->command_list(true);
    if (verbose_ && depth_ == 0) {
        char b[100];
        std::snprintf(b, sizeof b, "gpu: command list @0x%08x, %u bytes", paddr, bytes);
        log_(b);
    }
    std::vector<uint32_t> w(bytes / 4);
    if (w.empty() || !mem_.read(paddr, w.data(), uint32_t(w.size() * 4))) {
        log_("gpu: command list outside physical memory ignored");
        return;
    }
    size_t i = 0;
    while (i + 1 < w.size()) {
        const uint32_t param = w[i], header = w[i + 1];
        uint32_t id = header & 0xFFFF;
        const uint32_t mask = header >> 16 & 0xF, extra = header >> 20 & 0x7FF;
        const bool group = header >> 31;
        i += 2;
        write_register(id, param, mask);
        for (uint32_t k = 0; k < extra && i < w.size(); k++, i++) write_register(group ? id + 1 + k : id, w[i], mask);
        if (extra & 1) i++;  // commands are padded to 8 bytes
    }
    if (depth_ == 0) backend_->command_list(false);
}

}  // namespace ctrhle::pica
