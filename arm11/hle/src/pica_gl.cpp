// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200 on OpenGL 3.3 core: see ctrhle/pica_gl.hpp.
#include "ctrhle/pica_gl.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

#include "ctrhle/pica_glsl.hpp"
#include "pica_blit.hpp"
#include "pica_glfuncs.hpp"
#include "pica_lighting.hpp"
#include "pica_regs.hpp"
#include "pica_texture.hpp"
#include "pica_vertex.hpp"

namespace ctrhle::pica {

void gl_set_context_attributes() {
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
}

namespace {

// ---- the thread that owns the context ------------------------------------------------------------------------------------------------

class GlThread {
public:
    GlThread() = default;
    ~GlThread() { stop(); }
    void start(std::function<void()> init) {
        thread_ = std::thread([this, init = std::move(init)] {
            init();
            std::unique_lock<std::mutex> lk(m_);
            for (;;) {
                cv_.wait(lk, [&] { return quit_ || !jobs_.empty(); });
                if (jobs_.empty() && quit_) break;
                auto job = std::move(jobs_.front());
                jobs_.pop_front();
                lk.unlock();
                job();
                lk.lock();
            }
        });
        id_ = thread_.get_id();
    }
    // Runs `fn` on the thread and waits for it.
    template <class F>
    void call(F&& fn) {
        if (!thread_.joinable() || std::this_thread::get_id() == id_) return fn();
        std::mutex dm;
        std::condition_variable dcv;
        bool done = false;
        {
            std::lock_guard<std::mutex> lk(m_);
            jobs_.push_back([&] {
                fn();
                std::lock_guard<std::mutex> g(dm);
                done = true;
                dcv.notify_all();
            });
        }
        cv_.notify_one();
        std::unique_lock<std::mutex> lk(dm);
        dcv.wait(lk, [&] { return done; });
    }
    void stop() {
        if (!thread_.joinable()) return;
        {
            std::lock_guard<std::mutex> lk(m_);
            quit_ = true;
        }
        cv_.notify_one();
        thread_.join();
    }

private:
    std::thread thread_;
    std::thread::id id_;
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> jobs_;
    bool quit_ = false;
};

// ---- helpers -----------------------------------------------------------------------------------------------------------------------

// The framebuffer colour format register (0 RGBA8, 1 RGB8, 2 RGB5A1, 3 RGB565, 4 RGBA4) as a PixelFormat; the transfer flags number them 2 RGB565, 3 RGB5A1.
PixelFormat color_format(uint32_t f) {
    static const PixelFormat t[5] = {PixelFormat::RGBA8, PixelFormat::RGB8, PixelFormat::RGB5A1, PixelFormat::RGB565, PixelFormat::RGBA4};
    return t[std::min(f, 4u)];
}
uint32_t register_format(uint32_t transfer_fmt) { return transfer_fmt == 2 ? 3 : transfer_fmt == 3 ? 2 : transfer_fmt; }
uint32_t depth_bytes(uint32_t f) { return f == 0 ? 2 : f == 2 ? 3 : 4; }
bool has_alpha(uint32_t cfmt) { return cfmt == 0 || cfmt == 2 || cfmt == 4; }

uint64_t hash_bytes(const uint8_t* p, size_t n) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        std::memcpy(&w, p + i, 8);
        h = (h ^ w) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 32;
    }
    uint64_t w = 0;
    std::memcpy(&w, p + i, n - i);
    h = (h ^ w) * 0xC4CEB9FE1A85EC53ull;
    return h ^ h >> 29;
}

bool overlaps(uint32_t a, uint64_t an, uint32_t b, uint64_t bn) { return a < b + bn && b < a + an; }

GLenum compare_func(uint32_t f) {
    static const GLenum t[8] = {GL_NEVER, GL_ALWAYS, GL_EQUAL, GL_NOTEQUAL, GL_LESS, GL_LEQUAL, GL_GREATER, GL_GEQUAL};
    return t[f & 7];
}
GLenum stencil_op(uint32_t o) {
    static const GLenum t[8] = {GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP};
    return t[o & 7];
}
GLenum blend_factor(uint32_t f) {
    switch (f) {
        case 0: return GL_ZERO;
        case 1: return GL_ONE;
        case 2: return GL_SRC_COLOR;
        case 3: return GL_ONE_MINUS_SRC_COLOR;
        case 4: return GL_DST_COLOR;
        case 5: return GL_ONE_MINUS_DST_COLOR;
        case 6: return GL_SRC_ALPHA;
        case 7: return GL_ONE_MINUS_SRC_ALPHA;
        case 8: return GL_DST_ALPHA;
        case 9: return GL_ONE_MINUS_DST_ALPHA;
        case 10: return GL_CONSTANT_COLOR;
        case 11: return GL_ONE_MINUS_CONSTANT_COLOR;
        case 12: return GL_CONSTANT_ALPHA;
        case 13: return GL_ONE_MINUS_CONSTANT_ALPHA;
        default: return GL_SRC_ALPHA_SATURATE;
    }
}
GLenum blend_equation(uint32_t e) {
    switch (e) {
        case 0: return GL_FUNC_ADD;
        case 1: return GL_FUNC_SUBTRACT;
        case 2: return GL_FUNC_REVERSE_SUBTRACT;
        case 3: return GL_MIN;
        default: return GL_MAX;
    }
}
GLenum logic_op(uint32_t o) {
    static const GLenum t[16] = {GL_CLEAR, GL_AND, GL_AND_REVERSE, GL_COPY, GL_SET, GL_COPY_INVERTED, GL_NOOP, GL_INVERT,
                                 GL_NAND, GL_OR, GL_NOR, GL_XOR, GL_EQUIV, GL_AND_INVERTED, GL_OR_REVERSE, GL_OR_INVERTED};
    return t[o & 15];
}
GLenum wrap_mode(uint32_t m) {
    switch (m) {
        case 0: return GL_CLAMP_TO_EDGE;
        case 1: return GL_CLAMP_TO_BORDER;
        case 3: return GL_MIRRORED_REPEAT;
        default: return GL_REPEAT;
    }
}

// A guest colour buffer (tiled, rows stored bottom pixel first: row r of the host image is memory row h - 1 - r) as RGBA8, row 0 first.
std::vector<uint8_t> decode_color(const uint8_t* raw, PixelFormat f, uint32_t w, uint32_t h) {
    const uint32_t bpp = bytes_per_pixel(f);
    std::vector<uint8_t> out(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            const Rgba c = decode_pixel(f, &raw[tiled_offset(x, h - 1 - y, w, bpp)]);
            uint8_t* o = &out[(size_t(y) * w + x) * 4];
            o[0] = c.r, o[1] = c.g, o[2] = c.b, o[3] = c.a;
        }
    return out;
}

}  // namespace

namespace {

// A guest memory range kept on the host: a render target (colour or depth) or the image a display transfer made.
struct Surface {
    enum Kind { Color, Depth, Display } kind = Color;
    uint32_t addr = 0, w = 0, h = 0, fmt = 0;  // Color: framebuffer colour format 0-4; Depth: depth format 0 (D16), 2 (D24), 3 (D24S8); Display: output pixel format
    uint32_t bytes = 0;                        // size in guest memory
    bool tiled = true;                         // Display: the rows are in 8x8 tiles (the "no swizzle" transfers), else linear
    GLuint tex = 0;
    bool dirty = false;                        // the host copy is newer than guest memory
    uint64_t used = 0;
    // where pixel (x, row) of the host image is in guest memory: a render target stores its rows from the bottom pixel up, a display image from the top
    uint32_t offset(uint32_t x, uint32_t row, uint32_t bpp) const {
        if (kind == Display) return tiled ? tiled_offset(x, row, w, bpp) : (x + row * w) * bpp;
        return tiled_offset(x, h - 1 - row, w, bpp);
    }
};

struct TexEntry {
    uint32_t addr = 0, fmt = 0, w = 0, h = 0, levels = 0, bytes = 0;
    uint64_t hash = 0, epoch = 0, used = 0, gpu_bytes = 0;
    GLuint tex = 0;
};

struct Program {
    GLuint id = 0;
    GLint c = -1, i = -1, b = -1, vp = -1, z = -1, tex[3] = {-1, -1, -1}, tevc = -1, tevbuf = -1, aref = -1, fogc = -1, fogls = -1, fogtab = -1, zs = -1, sc = -1;
    GLint lut = -1, lc = -1, lp = -1, ls = -1, ld = -1, lamb = -1;  // fragment lighting
};

// the sampling state of a texture unit, decoded from the registers
struct UnitCfg {
    bool enabled = false;   // the unit is on
    bool samples = false;   // and has a texture to read (an address, a size, a format)
    uint32_t addr = 0, fmt = 0, w = 0, h = 0, levels = 1;
    uint32_t wrap_s = 0, wrap_t = 0, min_level = 0, max_level = 0;
    bool mag_linear = false, min_linear = false, mip_linear = false;
    float lod_bias = 0, border[4] = {};
};

const char* kBlitVertex =
    "#version 330 core\n"
    "out vec2 v_uv;\n"
    "void main() {\n"
    "  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
    "  v_uv = p;\n"
    "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";
// the display transfer: out pixel (x, row) of the output image is read from the tiled source (rows counted from the bottom pixel up, so memory row m
// is host row in_h - 1 - m); `u_p`: x scale shift (0, 1), y scale shift, flip, out height; `u_q`: in height, output format
const char* kTransferFragment =
    "#version 330 core\n"
    "uniform sampler2D u_src;\n"
    "uniform ivec4 u_p;\n"
    "uniform ivec4 u_q;\n"
    "layout(location = 0) out vec4 fragColor;\n"
    "ivec4 px(int x, int m) { return ivec4(texelFetch(u_src, ivec2(x, u_q.x - 1 - m), 0) * 255.0 + 0.5); }\n"
    "int q5(int v) { v >>= 3; return v << 3 | v >> 2; }\n"
    "int q6(int v) { v >>= 2; return v << 2 | v >> 4; }\n"
    "int q4(int v) { v >>= 4; return v << 4 | v; }\n"
    "void main() {\n"
    "  int x = int(gl_FragCoord.x), row = int(gl_FragCoord.y);\n"
    "  int m = u_p.z != 0 ? u_p.w - 1 - row : row;\n"
    "  int ix = x << u_p.x, iy = m << u_p.y;\n"
    "  ivec4 c = px(ix, iy);\n"
    "  if (u_p.x == 1 && u_p.y == 0) c = (c + px(ix + 1, iy)) / 2;\n"
    "  else if (u_p.y == 1) c = (c + px(ix + 1, iy) + px(ix, iy + 1) + px(ix + 1, iy + 1)) / 4;\n"
    "  int f = u_q.y;\n"
    "  if (f == 1) c.a = 255;\n"
    "  else if (f == 2) c = ivec4(q5(c.r), q6(c.g), q5(c.b), 255);\n"
    "  else if (f == 3) c = ivec4(q5(c.r), q5(c.g), q5(c.b), c.a >= 128 ? 255 : 0);\n"
    "  else if (f == 4) c = ivec4(q4(c.r), q4(c.g), q4(c.b), q4(c.a));\n"
    "  fragColor = vec4(c) / 255.0;\n"
    "}\n";
// a screen of the LCD from the image of a transfer: pixel (X, Y) of the screen is (239 - Y, X) of the linear image
const char* kPresentFragment =
    "#version 330 core\n"
    "in vec2 v_uv;\n"
    "uniform sampler2D u_src;\n"
    "uniform int u_kind;\n"
    "layout(location = 0) out vec4 fragColor;\n"
    "void main() {\n"
    "  vec2 uv = u_kind == 0 ? vec2(v_uv.y, v_uv.x) : vec2(v_uv.x, 1.0 - v_uv.y);\n"
    "  fragColor = vec4(texture(u_src, uv).rgb, 1.0);\n"
    "}\n";

class GlBackend final : public GpuBackend {
public:
    GlBackend(const GpuContext& c, std::unique_ptr<GpuBackend> software, const GlBackendConfig& cfg) : c_(c), sw_(std::move(software)), cfg_(cfg) {}
    ~GlBackend() override {
        th_.call([this] { shutdown(); });
        th_.stop();
        if (own_window_ && window_) SDL_DestroyWindow(window_);
    }

    bool init(std::string& err) {
        if (!SDL_WasInit(SDL_INIT_VIDEO) && !SDL_InitSubSystem(SDL_INIT_VIDEO)) {
            err = std::string("SDL video: ") + SDL_GetError();
            return false;
        }
        window_ = static_cast<SDL_Window*>(cfg_.sdl_window);
        if (!window_) {
            gl_set_context_attributes();
            window_ = SDL_CreateWindow("ctrhle gl", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
            own_window_ = true;
            if (!window_) {
                err = std::string("SDL_CreateWindow: ") + SDL_GetError();
                return false;
            }
        }
        std::string thread_err;
        th_.start([&] { thread_err = init_gl(); });
        th_.call([] {});  // the thread has finished init_gl when this returns
        if (!thread_err.empty()) {
            err = thread_err;
            th_.stop();
            return false;
        }
        return true;
    }

    const char* name() const override { return "gl"; }
    std::unique_ptr<GpuBackend> take_software() { return std::move(sw_); }

    void command_list(bool begin) override {
        if (begin) epoch_++;  // atomic: no round trip to the GL thread for it
    }
    void draw(bool indexed, bool verbose) override { th_.call([&] { do_draw(indexed, verbose); }); }
    void memory_fill(const MemoryFill& f) override { th_.call([&] { do_fill(f); }); }
    void display_transfer(const DisplayTransfer& t) override { th_.call([&] { do_transfer(t); }); }
    void texture_copy(const TextureCopy& t) override { th_.call([&] { do_copy(t); }); }
    void memory_changed(uint32_t paddr, uint32_t bytes) override {
        th_.call([&] { external_write(paddr, bytes); });
        sw_->memory_changed(paddr, bytes);
    }
    void flush_to_memory(uint32_t paddr, uint32_t bytes) override { th_.call([&] { flush_range(paddr, bytes, "read by the guest"); }); }
    bool present(const ScreenRef screens[2], const PresentRect rects[2], uint32_t out_width, uint32_t out_height, Image* capture) override {
        if (own_window_) return false;
        th_.call([&] { do_present(screens, rects, out_width, out_height, capture); });
        return true;
    }
    void set_worker_threads(unsigned n) override { sw_->set_worker_threads(n); }
    unsigned worker_threads() const override { return sw_->worker_threads(); }
    std::string summary() override {
        std::string r;
        th_.call([&] {
            char b[400];
            std::snprintf(b, sizeof b,
                          "gl: %s; %llu draws on the host GPU, %llu by the software model; %llu surface readbacks (%.1f MB), %llu surface uploads, %llu texture uploads (%.1f MB), %llu program compilations",
                          renderer_.c_str(), (unsigned long long)n_draws_, (unsigned long long)n_fallbacks_, (unsigned long long)n_readbacks_, double(readback_bytes_) / 1e6,
                          (unsigned long long)n_surface_loads_, (unsigned long long)n_texture_uploads_, double(texture_upload_bytes_) / 1e6, (unsigned long long)n_programs_);
            r = b;
            for (const auto& k : readbacks_by_) r += "; readbacks (" + k.first + "): " + std::to_string(k.second);
            r += "; draws using:";
            for (const auto& k : features_) r += " " + k.first + " " + std::to_string(k.second) + ",";
        });
        return r;
    }

private:
    // ---- context -----------------------------------------------------------------------------------------------------------------
    std::string init_gl() {
        ctx_ = SDL_GL_CreateContext(window_);
        if (!ctx_) return std::string("SDL_GL_CreateContext (OpenGL 3.3 core): ") + SDL_GetError();
        if (!SDL_GL_MakeCurrent(window_, ctx_)) return std::string("SDL_GL_MakeCurrent: ") + SDL_GetError();
        if (const char* missing = gl.load(); *missing) return std::string("OpenGL entry point glXXX missing: ") + missing;
        SDL_GL_SetSwapInterval(0);  // the window loop paces the presents (a swap that waits for a frame callback blocks the GPU thread, and with it the title, while the window is hidden)
        renderer_ = reinterpret_cast<const char*>(gl.GetString(GL_RENDERER));
        gl.GenVertexArrays(1, &vao_);
        gl.BindVertexArray(vao_);
        gl.GenBuffers(1, &vbo_);
        gl.GenBuffers(1, &ebo_);
        gl.GenSamplers(3, samplers_);
        gl.GenTextures(1, &black_);
        gl.BindTexture(GL_TEXTURE_2D, black_);
        const uint8_t black[4] = {0, 0, 0, 255};
        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, black);
        gl.PixelStorei(GL_PACK_ALIGNMENT, 1);
        gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
        blit_ = make_program(kBlitVertex, kTransferFragment);
        present_ = make_program(kBlitVertex, kPresentFragment);
        if (!blit_ || !present_) return "the internal blit shaders do not compile";
        return {};
    }

    void shutdown() {
        if (!ctx_) return;
        for (auto& s : surfaces_) gl.DeleteTextures(1, &s->tex);
        surfaces_.clear();
        for (auto& t : textures_) gl.DeleteTextures(1, &t.second.tex);
        textures_.clear();
        SDL_GL_MakeCurrent(window_, nullptr);
        SDL_GL_DestroyContext(ctx_);
        ctx_ = nullptr;
    }

    void log(const std::string& s) { c_.log("gl: " + s); }
    // CTRHLE_GL_DEBUG=1: look at glGetError after every operation of the backend (a debugging aid: it costs a round trip each)
    bool debug_ = std::getenv("CTRHLE_GL_DEBUG") != nullptr;
    void check_gl(const char* where) {
        if (!debug_) return;
        while (const GLenum e = gl.GetError()) log(std::string("GL error ") + std::to_string(e) + " after " + where);
    }

    GLuint compile(GLenum type, const std::string& src) {
        const GLuint sh = gl.CreateShader(type);
        const char* p = src.c_str();
        gl.ShaderSource(sh, 1, &p, nullptr);
        gl.CompileShader(sh);
        GLint ok = 0;
        gl.GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char buf[2048];
            GLsizei n = 0;
            gl.GetShaderInfoLog(sh, sizeof buf - 1, &n, buf);
            buf[n] = 0;
            log(std::string(type == GL_VERTEX_SHADER ? "vertex" : "fragment") + " shader does not compile: " + buf);
            gl.DeleteShader(sh);
            return 0;
        }
        return sh;
    }
    GLuint make_program(const std::string& vs, const std::string& fs) {
        const GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
        if (!v || !f) {
            if (v) gl.DeleteShader(v);
            if (f) gl.DeleteShader(f);
            return 0;
        }
        const GLuint p = gl.CreateProgram();
        gl.AttachShader(p, v);
        gl.AttachShader(p, f);
        for (int i = 0; i < 16; i++) {
            char n[8];
            std::snprintf(n, sizeof n, "v%d", i);
            gl.BindAttribLocation(p, GLuint(i), n);
        }
        gl.LinkProgram(p);
        gl.DeleteShader(v);
        gl.DeleteShader(f);
        GLint ok = 0;
        gl.GetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) {
            char buf[2048];
            GLsizei n = 0;
            gl.GetProgramInfoLog(p, sizeof buf - 1, &n, buf);
            buf[n] = 0;
            log(std::string("program does not link: ") + buf);
            gl.DeleteProgram(p);
            return 0;
        }
        n_programs_++;
        return p;
    }

    // ---- surfaces ----------------------------------------------------------------------------------------------------------------
    GLuint new_texture(GLenum internal, GLenum format, GLenum type, uint32_t w, uint32_t h, const void* data) {
        GLuint t = 0;
        gl.GenTextures(1, &t);
        gl.BindTexture(GL_TEXTURE_2D, t);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        gl.TexImage2D(GL_TEXTURE_2D, 0, GLint(internal), GLsizei(w), GLsizei(h), 0, format, type, data);
        return t;
    }

    Surface* find_exact(Surface::Kind kind, uint32_t addr, uint32_t w, uint32_t h, uint32_t fmt) {
        for (auto& s : surfaces_)
            if (s->kind == kind && s->addr == addr && s->w == w && s->h == h && s->fmt == fmt) return s.get();
        return nullptr;
    }

    void destroy(Surface* s) {
        for (auto it = fbos_.begin(); it != fbos_.end();) {
            if (it->first.first == s->tex || it->first.second == s->tex) {
                gl.DeleteFramebuffers(1, &it->second);
                it = fbos_.erase(it);
            } else {
                ++it;
            }
        }
        gl.DeleteTextures(1, &s->tex);
        surfaces_.erase(std::find_if(surfaces_.begin(), surfaces_.end(), [&](const std::unique_ptr<Surface>& p) { return p.get() == s; }));
    }

    GLuint fbo_for(const Surface* color, const Surface* depth) {
        const std::pair<GLuint, GLuint> key{color->tex, depth ? depth->tex : 0};
        auto it = fbos_.find(key);
        if (it != fbos_.end()) return it->second;
        GLuint f = 0;
        gl.GenFramebuffers(1, &f);
        gl.BindFramebuffer(GL_FRAMEBUFFER, f);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color->tex, 0);
        if (depth) gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, depth->tex, 0);
        if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) log("framebuffer incomplete");
        fbos_[key] = f;
        return f;
    }

    // Brings guest memory up to date with a dirty surface, leaving the bytes [keep_lo, keep_hi) (written by the guest since) alone.
    void write_back(Surface& s, const char* why, uint32_t keep_lo = 0, uint32_t keep_hi = 0) {
        readbacks_by_[why]++;
        std::vector<uint8_t> img(s.bytes);
        const GLuint fbo = fbo_for_read(s);
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
        n_readbacks_++;
        readback_bytes_ += s.bytes;
        if (s.kind == Surface::Depth) {
            std::vector<uint32_t> px(size_t(s.w) * s.h);
            gl.ReadPixels(0, 0, GLsizei(s.w), GLsizei(s.h), GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, px.data());
            const uint32_t db = depth_bytes(s.fmt);
            for (uint32_t r = 0; r < s.h; r++)
                for (uint32_t x = 0; x < s.w; x++) {
                    const uint32_t v = px[size_t(r) * s.w + x], d24 = v >> 8;
                    uint8_t* p = &img[s.offset(x, r, db)];
                    if (s.fmt == 0) {
                        const uint32_t d16 = (d24 + 128) / 257;
                        p[0] = uint8_t(d16), p[1] = uint8_t(d16 >> 8);
                    } else {
                        p[0] = uint8_t(d24), p[1] = uint8_t(d24 >> 8), p[2] = uint8_t(d24 >> 16);
                        if (db == 4) p[3] = uint8_t(v);
                    }
                }
        } else {
            std::vector<uint8_t> px(size_t(s.w) * s.h * 4);
            gl.ReadPixels(0, 0, GLsizei(s.w), GLsizei(s.h), GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            const PixelFormat f = s.kind == Surface::Display ? PixelFormat(s.fmt) : color_format(s.fmt);
            const uint32_t bpp = bytes_per_pixel(f);
            for (uint32_t r = 0; r < s.h; r++)
                for (uint32_t x = 0; x < s.w; x++) {
                    const uint8_t* o = &px[(size_t(r) * s.w + x) * 4];
                    encode_pixel(f, Rgba{o[0], o[1], o[2], o[3]}, &img[s.offset(x, r, bpp)]);
                }
        }
        const uint32_t end = s.addr + s.bytes;
        auto put = [&](uint32_t a, uint32_t b) {
            if (b > a) c_.mem.write(a, &img[a - s.addr], b - a);
        };
        if (keep_hi > keep_lo && keep_lo < end && keep_hi > s.addr) {
            put(s.addr, std::max(s.addr, keep_lo));
            put(std::min(end, keep_hi), end);
        } else {
            put(s.addr, end);
        }
        check_gl("readback");
        s.dirty = false;
        invalidate_textures(s.addr, s.bytes);
    }

    GLuint fbo_for_read(const Surface& s) {
        // a framebuffer with only this surface attached
        const std::pair<GLuint, GLuint> key{s.kind == Surface::Depth ? 0 : s.tex, s.kind == Surface::Depth ? s.tex : 0};
        auto it = fbos_.find(key);
        if (it != fbos_.end()) return it->second;
        GLuint f = 0;
        gl.GenFramebuffers(1, &f);
        gl.BindFramebuffer(GL_FRAMEBUFFER, f);
        if (s.kind == Surface::Depth) {
            gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, s.tex, 0);
            gl.ReadBuffer(GL_NONE);
            gl.DrawBuffer(GL_NONE);
        } else {
            gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s.tex, 0);
        }
        fbos_[key] = f;
        return f;
    }

    // Writes every dirty surface that overlaps [addr, addr + bytes) back to memory.
    void flush_range(uint32_t addr, uint64_t bytes, const char* why) {
        for (auto& s : surfaces_)
            if (s->dirty && overlaps(s->addr, s->bytes, addr, bytes)) write_back(*s, why);
    }
    void flush_all(const char* why) {
        for (auto& s : surfaces_)
            if (s->dirty) write_back(*s, why);
    }

    // Surfaces over [addr, addr + bytes) are stale (memory was written there): dropped. `preserve`: the guest wrote these bytes after the surface was
    // drawn, so the rest of a dirty surface still has to reach memory.
    void drop_range(uint32_t addr, uint64_t bytes, bool preserve, const Surface* keep = nullptr) {
        for (size_t i = 0; i < surfaces_.size();) {
            Surface& s = *surfaces_[i];
            if (&s == keep || !overlaps(s.addr, s.bytes, addr, bytes)) {
                i++;
                continue;
            }
            if (s.dirty && preserve) write_back(s, "guest wrote over it", addr, uint32_t(std::min<uint64_t>(addr + bytes, 0xFFFFFFFFu)));
            destroy(&s);
        }
        invalidate_textures(addr, bytes);
    }
    void external_write(uint32_t addr, uint32_t bytes) { drop_range(addr, bytes, true); }

    void invalidate_textures(uint32_t addr, uint64_t bytes) {
        for (auto it = textures_.begin(); it != textures_.end();) {
            if (overlaps(it->second.addr, it->second.bytes, addr, bytes)) {
                texture_bytes_total_ -= std::min(texture_bytes_total_, it->second.gpu_bytes);
                gl.DeleteTextures(1, &it->second.tex);
                it = textures_.erase(it);
            } else {
                ++it;
            }
        }
    }

    // The surface of exactly this geometry, made (and loaded from memory) when there is none; other surfaces over the same memory are written back
    // and dropped first. Null when the memory is not readable.
    Surface* acquire(Surface::Kind kind, uint32_t addr, uint32_t w, uint32_t h, uint32_t fmt, bool load) {
        if (Surface* s = find_exact(kind, addr, w, h, fmt)) {
            s->used = ++tick_;
            return s;
        }
        const uint32_t bpp = kind == Surface::Depth ? depth_bytes(fmt) : bytes_per_pixel(color_format(fmt));
        const uint32_t bytes = w * h * bpp;
        for (size_t i = 0; i < surfaces_.size();) {
            Surface& o = *surfaces_[i];
            if (!overlaps(o.addr, o.bytes, addr, bytes)) {
                i++;
                continue;
            }
            if (o.dirty) write_back(o, "another surface over the same memory");
            destroy(&o);
        }
        std::vector<uint8_t> raw;
        if (load) {
            raw.resize(bytes);
            if (!c_.mem.read(addr, raw.data(), bytes)) return nullptr;
        }
        check_gl("before making a surface");
        auto s = std::make_unique<Surface>();
        s->kind = kind, s->addr = addr, s->w = w, s->h = h, s->fmt = fmt, s->bytes = bytes, s->used = ++tick_;
        if (kind == Surface::Depth) {
            std::vector<uint32_t> px;
            if (load) {
                px.resize(size_t(w) * h);
                for (uint32_t r = 0; r < h; r++)
                    for (uint32_t x = 0; x < w; x++) {
                        const uint8_t* p = &raw[s->offset(x, r, bpp)];
                        uint32_t d24, st = 0;
                        if (fmt == 0) d24 = uint32_t(p[0] | p[1] << 8) * 257;
                        else d24 = p[0] | p[1] << 8 | p[2] << 16, st = bpp == 4 ? p[3] : 0;
                        px[size_t(r) * w + x] = d24 << 8 | st;
                    }
            }
            s->tex = new_texture(GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, w, h, load ? px.data() : nullptr);
        } else {
            std::vector<uint8_t> px;
            if (load) px = decode_color(raw.data(), color_format(fmt), w, h);
            s->tex = new_texture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, w, h, load ? px.data() : nullptr);
        }
        check_gl("making a surface");
        n_surface_loads_ += load;
        remember(kind, addr, w, h, fmt);
        if (surfaces_.size() >= 96) evict_one();
        surfaces_.push_back(std::move(s));
        return surfaces_.back().get();
    }

    void evict_one() {
        Surface* victim = nullptr;
        for (auto& s : surfaces_)
            if (!victim || s->used < victim->used) victim = s.get();
        if (!victim) return;
        if (victim->dirty) write_back(*victim, "evicted");
        destroy(victim);
    }

    // The geometries of the render targets seen: a memory fill over exactly one of them is a clear of a surface that need not be read first.
    struct Known {
        Surface::Kind kind;
        uint32_t addr, w, h, fmt;
    };
    std::vector<Known> known_;
    void remember(Surface::Kind kind, uint32_t addr, uint32_t w, uint32_t h, uint32_t fmt) {
        if (kind == Surface::Display) return;
        for (const Known& k : known_)
            if (k.kind == kind && k.addr == addr && k.w == w && k.h == h && k.fmt == fmt) return;
        if (known_.size() >= 32) known_.erase(known_.begin());
        known_.push_back({kind, addr, w, h, fmt});
    }

    // ---- GX memory fill, display transfer, texture copy -------------------------------------------------------------------------------
    // The bytes of the fill pattern at `n` consecutive pixels of `bpp` bytes (the pattern repeats with period 2, 3 or 4).
    static std::vector<uint8_t> fill_pattern(const MemoryFill& f, uint32_t n) {
        std::vector<uint8_t> b(n);
        const uint32_t period = f.fill24 ? 3 : f.fill32 ? 4 : 2;
        for (uint32_t i = 0; i < n; i++) b[i] = uint8_t(f.value >> (8 * (i % period)));
        return b;
    }

    // A clear of the whole surface `s` with the fill's pattern, when every pixel of the pattern is the same; false: the pattern needs the memory path.
    bool clear_surface(Surface& s, const MemoryFill& f) {
        const uint32_t bpp = s.kind == Surface::Depth ? depth_bytes(s.fmt) : bytes_per_pixel(color_format(s.fmt));
        const std::vector<uint8_t> pat = fill_pattern(f, bpp * 12);
        for (uint32_t k = 1; k < 12; k++)
            if (std::memcmp(&pat[0], &pat[k * bpp], bpp) != 0) return false;
        gl.Disable(GL_SCISSOR_TEST);
        gl.Disable(GL_CLIP_DISTANCE0);
        if (s.kind == Surface::Depth) {
            uint32_t d24, st = 0;
            if (s.fmt == 0) d24 = uint32_t(pat[0] | pat[1] << 8) * 257;
            else d24 = pat[0] | pat[1] << 8 | pat[2] << 16, st = bpp == 4 ? pat[3] : 0;
            gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo_for_read(s));
            gl.DepthMask(GL_TRUE);
            gl.StencilMaskSeparate(GL_FRONT_AND_BACK, 0xFF);
            gl.ClearBufferfi(GL_DEPTH_STENCIL, 0, float(d24) / 16777215.0f, GLint(st));
        } else {
            const Rgba c = decode_pixel(color_format(s.fmt), pat.data());
            const float rgba[4] = {c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f};
            gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo_for_read(s));
            gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            gl.ClearBufferfv(GL_COLOR, 0, rgba);
        }
        check_gl("clear");
        s.dirty = true;
        invalidate_textures(s.addr, s.bytes);
        return true;
    }

    void do_fill(const MemoryFill& f) {
        if (f.end > f.start) {
            const uint32_t n = f.end - f.start;
            Surface* target = nullptr;
            for (auto& s : surfaces_)
                if (s->kind != Surface::Display && s->addr == f.start && s->bytes == n) target = s.get();
            if (!target) {  // a clear of a target seen before that is not on the host now
                for (const Known& k : known_) {
                    const uint32_t bpp = k.kind == Surface::Depth ? depth_bytes(k.fmt) : bytes_per_pixel(color_format(k.fmt));
                    if (k.addr == f.start && k.w * k.h * bpp == n) {
                        drop_range(f.start, n, true);  // other surfaces over this memory die with the clear
                        target = acquire(k.kind, k.addr, k.w, k.h, k.fmt, false);
                        break;
                    }
                }
            }
            if (target) {
                // everything else over the range is stale after the fill
                bool others = false;
                for (auto& s : surfaces_) others = others || (s.get() != target && overlaps(s->addr, s->bytes, f.start, n));
                if (!others && clear_surface(*target, f)) return;
            }
        }
        flush_range(f.start, f.end > f.start ? f.end - f.start : 0, "memory fill");
        const Written w = blit_memory_fill(c_.mem, c_.log, f);
        if (w.bytes) drop_range(w.addr, w.bytes, false);
        sw_->memory_changed(f.start, f.end > f.start ? f.end - f.start : 0);
    }

    void do_transfer(const DisplayTransfer& d) {
        const uint32_t flags = d.flags;
        const bool flip = flags & 1, linear_in = flags >> 1 & 1, crop = flags >> 2 & 1, no_swizzle = flags >> 5 & 1;
        const uint32_t ifmt = flags >> 8 & 7, ofmt = flags >> 12 & 7, scaling = flags >> 24 & 3;
        // The source is a render target, or the part of one from a whole row of tiles on (a title renders into a canvas larger than the screen and
        // transfers the screen's part of it: the canvas is 256x512, the screen 240x400 from tile row 14 on).
        Surface* src = nullptr;
        uint32_t row0 = 0;
        if (!linear_in && d.in_width && d.in_height && ifmt <= 4 && ofmt <= 4 && scaling <= 2 && d.out_width && d.out_height) {
            for (auto& s : surfaces_) {
                if (s->kind != Surface::Color || s->w != d.in_width || s->fmt != register_format(ifmt) || d.src < s->addr || d.src >= s->addr + s->bytes) continue;
                const uint32_t row_bytes = s->w * bytes_per_pixel(color_format(s->fmt));
                if ((d.src - s->addr) % (row_bytes * 8) == 0) {
                    src = s.get();
                    row0 = (d.src - s->addr) / row_bytes;
                    break;
                }
            }
        }
        if (src) {
            const uint32_t hs = scaling ? 1 : 0, vs = scaling == 2 ? 1 : 0;
            const uint32_t ow = d.out_width >> hs, oh = d.out_height >> vs, ob = bytes_per_pixel(PixelFormat(ofmt));
            uint32_t dst = d.dst;
            if (flip && crop) dst += (d.in_width - d.out_width) * (d.out_height - 1) * ob;
            const uint32_t bytes = ow * oh * ob;
            // the source has to cover what the shader reads
            if (ow && oh && ow << hs <= src->w && row0 + (oh << vs) <= src->h && ow <= 2048 && oh <= 2048 && uint64_t(dst) + bytes <= 0x30000000ull) {
                // memory the destination covers is replaced: other surfaces over it are stale (the source is not one of them: that would be an in-place transfer)
                if (!overlaps(dst, bytes, src->addr, src->bytes)) {
                    Surface* out = acquire_display(dst, ow, oh, ofmt, no_swizzle, bytes);
                    drop_range(dst, bytes, false, out);
                    transfer_blit(*src, row0, *out, hs, vs, flip, ofmt);
                    return;
                }
            }
        }
        // anything else: through guest memory
        flush_range(d.src, uint64_t(d.in_width) * d.in_height * 4, "display transfer source");
        const Written w = blit_display_transfer(c_.mem, c_.log, d);
        if (w.bytes) drop_range(w.addr, w.bytes, false);
        sw_->memory_changed(w.addr, w.bytes);
    }

    Surface* acquire_display(uint32_t addr, uint32_t w, uint32_t h, uint32_t fmt, bool tiled, uint32_t bytes) {
        for (auto& s : surfaces_)
            if (s->kind == Surface::Display && s->addr == addr && s->w == w && s->h == h && s->fmt == fmt && s->tiled == tiled) {
                s->used = ++tick_;
                return s.get();
            }
        auto s = std::make_unique<Surface>();
        s->kind = Surface::Display, s->addr = addr, s->w = w, s->h = h, s->fmt = fmt, s->tiled = tiled, s->bytes = bytes, s->used = ++tick_;
        s->tex = new_texture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, w, h, nullptr);
        if (surfaces_.size() >= 96) evict_one();
        surfaces_.push_back(std::move(s));
        return surfaces_.back().get();
    }

    void transfer_blit(Surface& src, uint32_t row0, Surface& out, uint32_t hs, uint32_t vs, bool flip, uint32_t ofmt) {
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo_for_read(out));
        gl.Disable(GL_SCISSOR_TEST), gl.Disable(GL_DEPTH_TEST), gl.Disable(GL_BLEND), gl.Disable(GL_STENCIL_TEST), gl.Disable(GL_CULL_FACE);
        gl.Disable(GL_COLOR_LOGIC_OP), gl.Disable(GL_CLIP_DISTANCE0);
        gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        gl.Viewport(0, 0, GLsizei(out.w), GLsizei(out.h));
        gl.UseProgram(blit_);
        gl.ActiveTexture(GL_TEXTURE0);
        gl.BindTexture(GL_TEXTURE_2D, src.tex);
        gl.BindSampler(0, 0);
        gl.Uniform1i(gl.GetUniformLocation(blit_, "u_src"), 0);
        gl.Uniform4i(gl.GetUniformLocation(blit_, "u_p"), GLint(hs), GLint(vs), flip ? 1 : 0, GLint(out.h));
        gl.Uniform4i(gl.GetUniformLocation(blit_, "u_q"), GLint(src.h - row0), GLint(ofmt), 0, 0);
        gl.DrawArrays(GL_TRIANGLES, 0, 3);
        check_gl("display transfer");
        out.dirty = true;
        src.used = tick_;
    }

    void do_copy(const TextureCopy& t) {
        const uint64_t span_in = uint64_t(t.size) + (uint64_t(t.size) / std::max<uint32_t>(t.in_width * 16, 16) + 1) * t.in_gap * 16;
        flush_range(t.src, span_in, "texture copy source");
        const Written w = blit_texture_copy(c_.mem, c_.log, t);
        if (w.bytes) drop_range(w.addr, w.bytes, false);
        sw_->memory_changed(w.addr, w.bytes);
    }

    // ---- presenting --------------------------------------------------------------------------------------------------------------
    void do_present(const ScreenRef screens[2], const PresentRect rects[2], uint32_t out_w, uint32_t out_h, Image* capture) {
        int pw = 0, ph = 0;
        SDL_GetWindowSizeInPixels(window_, &pw, &ph);
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        gl.Disable(GL_SCISSOR_TEST), gl.Disable(GL_DEPTH_TEST), gl.Disable(GL_BLEND), gl.Disable(GL_STENCIL_TEST), gl.Disable(GL_CULL_FACE);
        gl.Disable(GL_COLOR_LOGIC_OP), gl.Disable(GL_CLIP_DISTANCE0);
        gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        gl.Viewport(0, 0, pw, ph);
        gl.ClearColor(0, 0, 0, 1);
        gl.Clear(GL_COLOR_BUFFER_BIT);
        const float sx = out_w ? float(pw) / float(out_w) : 1.0f, sy = out_h ? float(ph) / float(out_h) : 1.0f;
        for (int i = 0; i < 2; i++) {
            const ScreenRef& r = screens[i];
            if (!r.valid || rects[i].w <= 0) continue;
            GLuint tex = 0;
            int kind = 0;
            const uint32_t bpp = bytes_per_pixel(r.format);
            for (auto& s : surfaces_)
                if (s->kind == Surface::Display && s->addr == r.paddr && s->fmt == uint32_t(r.format) && s->w == r.height && s->h == r.width && r.stride == r.height * bpp) {
                    tex = s->tex, s->used = ++tick_;
                }
            if (!tex) {  // the screen was not made by a display transfer on the host: whatever memory holds
                flush_range(r.paddr, uint64_t(r.stride) * r.width, "screen not from a display transfer");
                Image img;
                if (!read_lcd_framebuffer(c_.mem, r.paddr, r.format, r.stride, r.width, r.height, img)) continue;
                if (!screen_tex_[i]) screen_tex_[i] = new_texture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, r.width, r.height, img.rgba.data());
                else {
                    gl.BindTexture(GL_TEXTURE_2D, screen_tex_[i]);
                    gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, GLsizei(r.width), GLsizei(r.height), GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
                }
                tex = screen_tex_[i], kind = 1;
            }
            if (debug_) log("present screen " + std::to_string(i) + (kind ? " from memory" : " from a display surface") + " viewport " + std::to_string(GLint(rects[i].x * sx)) + "," + std::to_string(GLint(float(ph) - (rects[i].y + rects[i].h) * sy)) + " " + std::to_string(GLsizei(rects[i].w * sx)) + "x" + std::to_string(GLsizei(rects[i].h * sy)) + " window " + std::to_string(pw) + "x" + std::to_string(ph));
            gl.Viewport(GLint(rects[i].x * sx), GLint(float(ph) - (rects[i].y + rects[i].h) * sy), GLsizei(rects[i].w * sx), GLsizei(rects[i].h * sy));
            gl.UseProgram(present_);
            gl.ActiveTexture(GL_TEXTURE0);
            gl.BindTexture(GL_TEXTURE_2D, tex);
            gl.BindSampler(0, 0);
            gl.Uniform1i(gl.GetUniformLocation(present_, "u_src"), 0);
            gl.Uniform1i(gl.GetUniformLocation(present_, "u_kind"), kind);
            gl.DrawArrays(GL_TRIANGLES, 0, 3);
        }
        check_gl("present");
        if (capture) {
            std::vector<uint8_t> px(size_t(pw) * ph * 4);
            gl.ReadPixels(0, 0, pw, ph, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            capture->width = uint32_t(pw), capture->height = uint32_t(ph), capture->rgba.resize(px.size());
            for (int y = 0; y < ph; y++) std::memcpy(&capture->rgba[size_t(y) * pw * 4], &px[size_t(ph - 1 - y) * pw * 4], size_t(pw) * 4);
        }
        SDL_GL_SwapWindow(window_);
    }

    // ---- textures ----------------------------------------------------------------------------------------------------------------
    UnitCfg unit_cfg(uint32_t unit) const {
        const uint32_t* R = c_.regs;
        UnitCfg u;
        const uint32_t main = R[R_TEX_MAIN];
        u.enabled = main >> unit & 1;
        if (!u.enabled) return u;
        const uint32_t cfg = unit == 0 ? R_TEX0 : unit == 1 ? R_TEX1 : R_TEX2;
        u.fmt = bits(R[unit == 0 ? R_TEX0_FMT : unit == 1 ? R_TEX1_FMT : R_TEX2_FMT], 0, 4);
        u.addr = bits(R[cfg + 4], 0, 28) * 8;
        u.w = bits(R[cfg + 1], 16, 11), u.h = bits(R[cfg + 1], 0, 11);
        if (!u.addr || !u.w || !u.h || u.fmt > 13) return u;
        u.samples = true;
        const uint32_t params = R[cfg + 2], lod = R[cfg + 3];
        u.wrap_s = bits(params, 12, 3), u.wrap_t = bits(params, 8, 3);
        const uint32_t border = R[cfg];
        for (int k = 0; k < 4; k++) u.border[k] = float(border >> (8 * k) & 0xFF) / 255.0f;
        u.mag_linear = bits(params, 1, 1), u.min_linear = bits(params, 2, 1), u.mip_linear = bits(params, 24, 1);
        u.max_level = std::min(bits(lod, 16, 4), 15u), u.min_level = std::min(bits(lod, 24, 4), u.max_level);
        u.levels = u.max_level + 1;
        u.lod_bias = float(int32_t(bits(lod, 0, 13) << 19) >> 19) / 256.0f;
        return u;
    }

    // The host texture of a unit: a render target of the same geometry, or the decoded texture in guest memory (uploaded when the bytes changed).
    GLuint texture_for(const UnitCfg& u, const Surface* avoid) {
        if (u.levels == 1 && u.fmt <= 4)
            for (auto& s : surfaces_)
                if (s->kind == Surface::Color && s.get() != avoid && s->addr == u.addr && s->w == u.w && s->h == u.h && s->fmt == u.fmt) {
                    s->used = ++tick_;
                    return s->tex;
                }
        const uint32_t bytes = texture_chain_bytes(u.fmt, u.w, u.h, u.levels);
        flush_range(u.addr, bytes, "texture over a render target");
        const std::array<uint32_t, 5> key{u.addr, u.fmt, u.w, u.h, u.levels};
        TexEntry& e = textures_[key];
        if (e.tex && e.epoch == epoch_) {
            e.used = ++tick_;
            return e.tex;
        }
        std::vector<uint8_t> raw(bytes);
        c_.stats.texture_reads++;
        if (!c_.mem.read(u.addr, raw.data(), bytes)) std::fill(raw.begin(), raw.end(), 0);
        const uint64_t h = hash_bytes(raw.data(), raw.size());
        if (e.tex && e.hash == h) {
            e.epoch = epoch_.load(), e.used = ++tick_;
            return e.tex;
        }
        if (e.tex) {
            texture_bytes_total_ -= std::min(texture_bytes_total_, e.gpu_bytes);
            gl.DeleteTextures(1, &e.tex);
        }
        uint32_t gl_levels = 1;
        while (gl_levels < u.levels && (std::max(u.w, u.h) >> gl_levels) > 0) gl_levels++;
        gl.GenTextures(1, &e.tex);
        gl.BindTexture(GL_TEXTURE_2D, e.tex);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, GLint(gl_levels - 1));
        uint32_t off = 0;
        uint64_t gpu_bytes = 0;
        std::vector<uint8_t> px;
        for (uint32_t l = 0; l < u.levels; l++) {
            const uint32_t lw = std::max(u.w >> l, 1u), lh = std::max(u.h >> l, 1u);
            if (l < gl_levels) {
                px.resize(size_t(lw) * lh * 4);
                for (uint32_t r = 0; r < lh; r++)  // host row r is the texture row r counted up from the bottom: stored row lh - 1 - r
                    for (uint32_t x = 0; x < lw; x++) {
                        const Rgba c = off >= raw.size() ? Rgba{0, 0, 0, 255} : decode_texel(u.fmt, raw.data() + off, uint32_t(raw.size()) - off, lw, x, lh - 1 - r);
                        uint8_t* o = &px[(size_t(r) * lw + x) * 4];
                        o[0] = c.r, o[1] = c.g, o[2] = c.b, o[3] = c.a;
                    }
                gl.TexImage2D(GL_TEXTURE_2D, GLint(l), GL_RGBA8, GLsizei(lw), GLsizei(lh), 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
                gpu_bytes += px.size();
            }
            off += texture_bytes(u.fmt, lw, lh);
        }
        e.addr = u.addr, e.fmt = u.fmt, e.w = u.w, e.h = u.h, e.levels = u.levels, e.bytes = bytes, e.hash = h, e.epoch = epoch_.load(), e.used = ++tick_, e.gpu_bytes = gpu_bytes;
        texture_bytes_total_ += gpu_bytes;
        n_texture_uploads_++;
        texture_upload_bytes_ += gpu_bytes;
        if (texture_bytes_total_ > (512u << 20)) evict_textures(e.tex);
        return e.tex;
    }

    void evict_textures(GLuint keep) {
        while (texture_bytes_total_ > (384u << 20)) {
            auto victim = textures_.end();
            for (auto it = textures_.begin(); it != textures_.end(); ++it)
                if (it->second.tex != keep && (victim == textures_.end() || it->second.used < victim->second.used)) victim = it;
            if (victim == textures_.end()) return;
            texture_bytes_total_ -= std::min(texture_bytes_total_, victim->second.gpu_bytes);
            gl.DeleteTextures(1, &victim->second.tex);
            textures_.erase(victim);
        }
    }

    void bind_unit(uint32_t unit, const UnitCfg& u, GLuint tex) {
        gl.ActiveTexture(GL_TEXTURE0 + unit);
        gl.BindTexture(GL_TEXTURE_2D, u.samples ? tex : black_);
        gl.BindSampler(unit, samplers_[unit]);
        if (!u.samples) return;
        const GLuint sm = samplers_[unit];
        const bool mips = u.max_level > 0;
        const GLenum min = mips ? (u.min_linear ? (u.mip_linear ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR_MIPMAP_NEAREST) : (u.mip_linear ? GL_NEAREST_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST))
                                : (u.min_linear ? GL_LINEAR : GL_NEAREST);
        gl.SamplerParameteri(sm, GL_TEXTURE_MIN_FILTER, GLint(min));
        gl.SamplerParameteri(sm, GL_TEXTURE_MAG_FILTER, u.mag_linear ? GL_LINEAR : GL_NEAREST);
        gl.SamplerParameteri(sm, GL_TEXTURE_WRAP_S, GLint(wrap_mode(u.wrap_s)));
        gl.SamplerParameteri(sm, GL_TEXTURE_WRAP_T, GLint(wrap_mode(u.wrap_t)));
        gl.SamplerParameterfv(sm, GL_TEXTURE_BORDER_COLOR, u.border);
        gl.SamplerParameterf(sm, GL_TEXTURE_LOD_BIAS, u.lod_bias);
        gl.SamplerParameterf(sm, GL_TEXTURE_MIN_LOD, float(u.min_level));
        gl.SamplerParameterf(sm, GL_TEXTURE_MAX_LOD, float(u.max_level));
    }

    // ---- fragment lighting -------------------------------------------------------------------------------------------------------
    GLuint lut_tex_ = 0;
    uint32_t lut_version_ = 0xFFFFFFFFu;

    // The lookup tables as an RG32F texture (value, difference), 256 entries by 24 tables, uploaded when the title wrote a table; the lights' numbers as uniforms.
    void upload_lighting(const Program* prog, const glsl::FragmentKey& fk) {
        (void)fk;
        if (!lut_tex_) {
            gl.GenTextures(1, &lut_tex_);
            gl.ActiveTexture(GL_TEXTURE0 + 3);
            gl.BindTexture(GL_TEXTURE_2D, lut_tex_);
            gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RG32F, 256, 24, 0, GL_RG, GL_FLOAT, nullptr);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        gl.ActiveTexture(GL_TEXTURE0 + 3);
        gl.BindTexture(GL_TEXTURE_2D, lut_tex_);
        gl.BindSampler(3, 0);
        if (lut_version_ != *c_.light_lut_version) {
            lut_version_ = *c_.light_lut_version;
            std::vector<float> tab(size_t(kLightLutTables) * kLightLutEntries * 2);
            for (size_t i = 0; i < size_t(kLightLutTables) * kLightLutEntries; i++) {
                const uint32_t e = c_.light_lut[i];
                tab[2 * i] = float(bits(e, 0, 12)) / 4095.0f;
                const float d = float(bits(e, 12, 11)) / 2047.0f;
                tab[2 * i + 1] = bits(e, 23, 1) ? -d : d;
            }
            gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
            gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 24, GL_RG, GL_FLOAT, tab.data());
            gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
        }
        gl.Uniform1i(prog->lut, 3);
        gl.ActiveTexture(GL_TEXTURE0);
        const LightingState L = LightingState::decode(c_.regs, nullptr);
        float lc[32 * 4], lp[8 * 4], ls[8 * 4], ld[8 * 2];
        for (int n = 0; n < 8; n++) {
            const LightingState::Light& l = L.light[n];
            const float* col[4] = {l.specular0, l.specular1, l.diffuse, l.ambient};
            for (int j = 0; j < 4; j++) lc[(4 * n + j) * 4] = col[j][0], lc[(4 * n + j) * 4 + 1] = col[j][1], lc[(4 * n + j) * 4 + 2] = col[j][2], lc[(4 * n + j) * 4 + 3] = 0;
            lp[4 * n] = l.position[0], lp[4 * n + 1] = l.position[1], lp[4 * n + 2] = l.position[2], lp[4 * n + 3] = 0;
            ls[4 * n] = l.spot[0], ls[4 * n + 1] = l.spot[1], ls[4 * n + 2] = l.spot[2], ls[4 * n + 3] = 0;
            ld[2 * n] = l.dist_scale, ld[2 * n + 1] = l.dist_bias;
        }
        gl.Uniform4fv(prog->lc, 32, lc), gl.Uniform4fv(prog->lp, 8, lp), gl.Uniform4fv(prog->ls, 8, ls), gl.Uniform2fv(prog->ld, 8, ld);
        gl.Uniform4f(prog->lamb, L.global_ambient[0], L.global_ambient[1], L.global_ambient[2], 0.0f);
    }

    // ---- the vertex program ------------------------------------------------------------------------------------------------------
    struct VsKey {
        uint32_t version = 0xFFFFFFFF, mask = 0, total = 0, map[7] = {};
        bool operator==(const VsKey& o) const { return !std::memcmp(this, &o, sizeof *this); }
    };
    VsKey vs_key_;
    glsl::VertexShader vs_;

    const glsl::VertexShader& vertex_program() {
        const uint32_t* R = c_.regs;
        VsKey k;
        k.version = *c_.vs_version, k.mask = R[R_VS_OUTPUT_MASK] & 0xFFFF, k.total = bits(R[R_VS_OUT_TOTAL], 0, 3);
        for (uint32_t i = 0; i < 7; i++) k.map[i] = R[R_VS_OUT_ATTR + i];
        if (vs_key_ == k && !vs_.source.empty()) return vs_;
        glsl::VertexShaderSpec spec;
        spec.setup = &c_.vs;
        spec.output_mask = k.mask, spec.out_total = k.total;
        for (uint32_t i = 0; i < 7; i++) spec.out_map[i] = k.map[i];
        vs_ = glsl::translate_vertex_shader(spec);
        if (!vs_.ok) vs_.source = "-";  // remembered as untranslatable
        vs_key_ = k;
        return vs_;
    }

    const Program* program_for(const glsl::VertexShader& vs, const glsl::FragmentKey& fk) {
        const std::string key = vs.source + '\0' + fk.serialize();
        auto it = programs_.find(key);
        if (it != programs_.end()) return it->second.id ? &it->second : nullptr;
        Program p;
        p.id = make_program(vs.source, glsl::generate_fragment_shader(fk));
        if (p.id) {
            auto loc = [&](const char* n) { return gl.GetUniformLocation(p.id, n); };
            p.c = loc("u_c"), p.i = loc("u_i"), p.b = loc("u_b"), p.vp = loc("u_vp"), p.z = loc("u_z");
            p.tex[0] = loc("u_tex0"), p.tex[1] = loc("u_tex1"), p.tex[2] = loc("u_tex2");
            p.tevc = loc("u_tevc"), p.tevbuf = loc("u_tevbuf"), p.aref = loc("u_aref"), p.fogc = loc("u_fogc"), p.fogls = loc("u_fogls");
            p.fogtab = loc("u_fogtab"), p.zs = loc("u_zs"), p.sc = loc("u_sc");
            p.lut = loc("u_lut"), p.lc = loc("u_lc"), p.lp = loc("u_lp"), p.ls = loc("u_ls"), p.ld = loc("u_ld"), p.lamb = loc("u_lamb");
        }
        auto& slot = programs_[key] = p;
        return slot.id ? &slot : nullptr;
    }

    // ---- drawing -----------------------------------------------------------------------------------------------------------------
    // A draw the host path cannot make goes to the software model: what memory holds must be current for it and what it writes replaces the surfaces.
    void fallback(bool indexed, bool verbose, const std::string& why) {
        c_.note_unsupported(("host GPU, drawn by the software model: " + why).c_str(), 1);
        n_fallbacks_++;
        flush_all("software fallback draw");
        sw_->memory_changed(0, 0xFFFFFFFFu);
        sw_->draw(indexed, verbose);
        sw_->command_list(false);  // stored to memory at once
        const uint32_t* R = c_.regs;
        const uint32_t dim = R[R_FB_DIM], w = bits(dim, 0, 11), h = bits(dim, 12, 10) + 1;
        const uint32_t caddr = bits(R[R_FB_COLOR_ADDR], 0, 28) * 8, daddr = bits(R[R_FB_DEPTH_ADDR], 0, 28) * 8;
        drop_range(caddr, uint64_t(w) * h * 4, false);
        if (daddr) drop_range(daddr, uint64_t(w) * h * 4, false);
    }

    void do_draw(bool indexed, bool verbose) {
        check_gl("whatever came before the draw");
        const uint32_t* R = c_.regs;
        Stats& st = c_.stats;
        if (bits(R[R_USE_GS], 0, 2) == 2) return fallback(indexed, verbose, "geometry shader stage");
        const glsl::VertexShader& vs = vertex_program();
        if (!vs.ok) return fallback(indexed, verbose, "vertex program not translatable: " + vs_.error);
        st.draws++;
        if (bits(R[R_OM], 0, 2) != 0) {  // shadow and gas modes: the software model does not draw them either
            c_.note_unsupported("shadow/gas fragment operation mode", 1);
            return;
        }
        const uint32_t count = R[R_NUM_VERTICES];
        if (!count || count > 0x10000) {
            st.draws_empty++;
            return;
        }
        const uint32_t dim = R[R_FB_DIM];
        const uint32_t w = bits(dim, 0, 11), h = bits(dim, 12, 10) + 1, cfmt = bits(R[R_FB_COLOR_FMT], 16, 3), dfmt = bits(R[R_FB_DEPTH_FMT], 0, 2);
        const uint32_t caddr = bits(R[R_FB_COLOR_ADDR], 0, 28) * 8, daddr = bits(R[R_FB_DEPTH_ADDR], 0, 28) * 8;
        if (!w || !h || w > 1024 || h > 1024 || cfmt > 4 || !caddr) {
            st.draws_no_target++;
            return;
        }
        Surface* depth = nullptr;
        if (daddr && dfmt != 1) depth = acquire(Surface::Depth, daddr, w, h, dfmt, true);
        Surface* color = acquire(Surface::Color, caddr, w, h, cfmt, true);
        if (depth && !find_exact(Surface::Depth, daddr, w, h, dfmt)) depth = nullptr;  // (a colour buffer over the depth buffer's memory replaced it)
        if (!color) {
            c_.log("gpu: colour buffer outside physical memory: draw skipped");
            st.draws_no_target++;
            return;
        }
        // indices and the distinct vertices
        std::vector<uint32_t> idx(count);
        if (indexed) {
            st.indexed_draws++;
            const uint32_t base = (R[R_ATTR_BASE] & 0x1FFFFFFE) * 8, off = bits(R[R_INDEX_ARRAY], 0, 28), shorts = R[R_INDEX_ARRAY] >> 31;
            std::vector<uint8_t> raw(size_t(count) * (shorts ? 2 : 1));
            if (!c_.mem.read(base + off, raw.data(), uint32_t(raw.size()))) {
                c_.log("gpu: index buffer outside physical memory: draw skipped");
                st.draws_bad_buffer++;
                return;
            }
            for (uint32_t i = 0; i < count; i++) idx[i] = shorts ? raw[2 * i] | raw[2 * i + 1] << 8 : raw[i];
        } else {
            for (uint32_t i = 0; i < count; i++) idx[i] = R[R_VERTEX_OFFSET] + i;
        }
        uint32_t lo = 0xFFFFFFFF, hi = 0;
        for (uint32_t i : idx) lo = std::min(lo, i), hi = std::max(hi, i);
        std::vector<uint32_t> first, slot(count);
        std::vector<int32_t> seen(size_t(hi - lo) + 1, -1);
        for (uint32_t k = 0; k < count; k++) {
            int32_t& at = seen[idx[k] - lo];
            if (at < 0) at = int32_t(first.size()), first.push_back(idx[k]);
            slot[k] = uint32_t(at);
        }
        VertexInputs in;
        std::string err;
        if (!load_vertex_inputs(R, c_.mem, c_.default_attr, first, in, err)) {
            c_.log("gpu: " + err + ": draw skipped");
            st.draws_bad_buffer++;
            return;
        }
        st.draws_assembled++;
        st.vertices += count;
        st.shader_invocations += first.size();
        const uint32_t topo = bits(R[R_TOPOLOGY], 8, 2);
        st.triangles += topo == 1 || topo == 2 ? (count >= 2 ? count - 2 : 0) : count / 3;

        // fragment pipeline
        UnitCfg units[3];
        uint8_t samples[3];
        for (uint32_t u = 0; u < 3; u++) units[u] = unit_cfg(u), samples[u] = units[u].samples;
        if (units[0].samples && bits(R[R_TEX0 + 2], 28, 3) != 0) c_.note_unsupported("texture type other than 2D (treated as 2D)", 1);
        const uint32_t main = R[R_TEX_MAIN];
        if (main >> 10 & 1) c_.note_unsupported("procedural texture unit 3", 1);
        if (bits(R[R_FOG_MODE], 0, 3) == 7) c_.note_unsupported("gas", 1);
        else if (bits(R[R_FOG_MODE], 0, 3) != 0 && bits(R[R_FOG_MODE], 0, 3) != 1 && bits(R[R_FOG_MODE], 0, 3) != 5) c_.note_unsupported("unknown fog mode", 1);
        const glsl::FragmentKey fk = glsl::decode_fragment_key(R, samples);
        const Program* prog = program_for(vs, fk);
        if (!prog) return fallback(indexed, verbose, "shader did not compile");
        for (uint32_t u = 0; u < 3; u++)
            if (units[u].samples && ((u == 0 && fk.units_needed & 1) || (u > 0 && fk.units_needed >> u & 1)) && (units[u].wrap_s >= 4 || units[u].wrap_t >= 4))
                c_.note_unsupported("texture wrap mode 4-7 (treated as repeat)", 1);
        GLuint tex[3] = {0, 0, 0};
        for (uint32_t u = 0; u < 3; u++)
            if (units[u].samples && (fk.units_needed >> u & 1)) tex[u] = texture_for(units[u], color);
        // the textures may have replaced surfaces: look the targets up again
        color = find_exact(Surface::Color, caddr, w, h, cfmt);
        if (depth) depth = find_exact(Surface::Depth, daddr, w, h, dfmt);
        if (!color) {
            st.draws_no_target++;
            return;
        }

        auto check = [&](const char* where) { check_gl(where); };
        check("texture upload");
        gl.BindFramebuffer(GL_FRAMEBUFFER, fbo_for(color, depth));
        gl.Viewport(0, 0, GLsizei(w), GLsizei(h));
        gl.Enable(GL_DEPTH_CLAMP);
        gl.Enable(GL_CLIP_DISTANCE0);
        // culling (3dbrew "GPUREG_FACECULLING_CONFIG"): 2 keeps counter-clockwise triangles, 1 clockwise; the model's rasterizer works in the same y-up window space
        const uint32_t cull = bits(R[R_CULL], 0, 2);
        if (cull == 1 || cull == 2) {
            gl.Enable(GL_CULL_FACE);
            gl.CullFace(GL_BACK);
            gl.FrontFace(cull == 2 ? GL_CCW : GL_CW);
        } else {
            gl.Disable(GL_CULL_FACE);
        }
        const uint32_t smode = bits(R[R_SCISSOR], 0, 2);
        if (smode == 3) {
            const GLint x1 = GLint(bits(R[R_SCISSOR + 1], 0, 10)), y1 = GLint(bits(R[R_SCISSOR + 1], 16, 10));
            const GLint x2 = GLint(bits(R[R_SCISSOR + 2], 0, 10)), y2 = GLint(bits(R[R_SCISSOR + 2], 16, 10));
            gl.Enable(GL_SCISSOR_TEST);
            gl.Scissor(x1, y1, std::max(0, x2 - x1 + 1), std::max(0, y2 - y1 + 1));
        } else {
            gl.Disable(GL_SCISSOR_TEST);
        }
        // depth and stencil (3dbrew "GPUREG_DEPTHBUFFER_*", "GPUREG_STENCIL_*")
        const uint32_t dcm = R[R_OM + 7];
        const bool depth_test = depth && (dcm & 1), depth_write = depth && bits(R[R_FB_ALLOW_DEPTH], 0, 2) && (dcm >> 12 & 1);
        if (depth && (depth_test || depth_write)) {
            gl.Enable(GL_DEPTH_TEST);
            gl.DepthFunc(depth_test ? compare_func(bits(dcm, 4, 3)) : GL_ALWAYS);  // depth writes need the test on in GL
        } else {
            gl.Disable(GL_DEPTH_TEST);
        }
        gl.DepthMask(depth_write ? GL_TRUE : GL_FALSE);
        const uint32_t sf = R[R_OM + 5], so = R[R_OM + 6];
        const bool stencil_on = depth && dfmt == 3 && (sf & 1);
        if (stencil_on) {
            gl.Enable(GL_STENCIL_TEST);
            gl.StencilFuncSeparate(GL_FRONT_AND_BACK, compare_func(bits(sf, 4, 3)), GLint(bits(sf, 16, 8)), bits(sf, 24, 8));
            gl.StencilMaskSeparate(GL_FRONT_AND_BACK, bits(sf, 8, 8));
            gl.StencilOpSeparate(GL_FRONT_AND_BACK, stencil_op(bits(so, 0, 3)), stencil_op(bits(so, 4, 3)), stencil_op(bits(so, 8, 3)));
        } else {
            gl.Disable(GL_STENCIL_TEST);
        }
        // colour: write mask, blending or a logic operation
        const bool color_write = bits(R[R_FB_ALLOW_COLOR], 0, 4) != 0;
        const uint32_t cmask = color_write ? bits(dcm, 8, 4) : 0;
        gl.ColorMask(cmask & 1, cmask >> 1 & 1, cmask >> 2 & 1, (cmask >> 3 & 1) && has_alpha(cfmt));  // a format without alpha reads back 255: keep it
        if (R[R_OM] >> 8 & 1) {
            const uint32_t ab = R[R_OM + 1], bc = R[R_OM + 3];
            gl.Disable(GL_COLOR_LOGIC_OP);
            gl.Enable(GL_BLEND);
            gl.BlendEquationSeparate(blend_equation(bits(ab, 0, 3)), blend_equation(bits(ab, 8, 3)));
            gl.BlendFuncSeparate(blend_factor(bits(ab, 16, 4)), blend_factor(bits(ab, 20, 4)), blend_factor(bits(ab, 24, 4)), blend_factor(bits(ab, 28, 4)));
            gl.BlendColor(float(bc & 0xFF) / 255.0f, float(bc >> 8 & 0xFF) / 255.0f, float(bc >> 16 & 0xFF) / 255.0f, float(bc >> 24) / 255.0f);
        } else {
            gl.Disable(GL_BLEND);
            const uint32_t op = bits(R[R_OM + 2], 0, 4);
            if (op != 3) {
                gl.Enable(GL_COLOR_LOGIC_OP);
                gl.LogicOp(logic_op(op));
            } else {
                gl.Disable(GL_COLOR_LOGIC_OP);
            }
        }

        check("pipeline state");
        // vertex data
        gl.BindVertexArray(vao_);
        gl.BindBuffer(GL_ARRAY_BUFFER, vbo_);
        gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(in.v.size() * sizeof(Vec4)), in.v.data(), GL_STREAM_DRAW);
        bool provided[16] = {};
        for (uint32_t a = 0; a < in.nattr; a++) {
            const uint32_t reg = in.reg[a];
            gl.EnableVertexAttribArray(reg);
            gl.VertexAttribPointer(reg, 4, GL_FLOAT, GL_FALSE, GLsizei(in.nattr * sizeof(Vec4)), reinterpret_cast<const void*>(uintptr_t(a * sizeof(Vec4))));
            provided[reg] = true;
        }
        for (uint32_t r = 0; r < 16; r++)
            if (!provided[r]) gl.DisableVertexAttribArray(r), gl.VertexAttrib4f(r, 0, 0, 0, 0);
        gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo_);
        gl.BufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(slot.size() * 4), slot.data(), GL_STREAM_DRAW);

        check("vertex data");
        // uniforms
        gl.UseProgram(prog->id);
        gl.Uniform4fv(prog->c, kNumFloatUniforms, &c_.vs.f[0][0]);
        GLint ic[16];
        for (int i = 0; i < 4; i++) ic[4 * i] = c_.vs.i[i][0], ic[4 * i + 1] = c_.vs.i[i][1], ic[4 * i + 2] = c_.vs.i[i][2], ic[4 * i + 3] = 0;
        gl.Uniform4iv(prog->i, 4, ic);
        gl.Uniform1i(prog->b, c_.vs.b);
        const float hx = f24_to_f32(R[R_VP_X]), hy = f24_to_f32(R[R_VP_Y]);
        const float cx = float(bits(R[R_VP_CORNER], 0, 10)), cy = float(bits(R[R_VP_CORNER], 16, 10));
        gl.Uniform4f(prog->vp, 2.0f * hx / float(w), (hx + cx) * 2.0f / float(w) - 1.0f, 2.0f * hy / float(h), (hy + cy) * 2.0f / float(h) - 1.0f);
        const float zscale = f24_to_f32(R[R_VP_DEPTH_RANGE]), zoff = f24_to_f32(R[R_VP_DEPTH_NEAR]);
        gl.Uniform2f(prog->z, 2.0f * zscale, 2.0f * zoff - 1.0f);
        gl.Uniform2f(prog->zs, zscale, zoff);
        for (uint32_t u = 0; u < 3; u++) {
            bind_unit(u, units[u], tex[u]);
            gl.Uniform1i(prog->tex[u], GLint(u));
        }
        static const uint32_t stage_reg[6] = {R_TEV0, R_TEV1, R_TEV2, R_TEV3, R_TEV4, R_TEV5};
        GLint tc[24];
        for (int i = 0; i < 6; i++) {
            const uint32_t cst = R[stage_reg[i] + 3];
            tc[4 * i] = GLint(cst & 0xFF), tc[4 * i + 1] = GLint(cst >> 8 & 0xFF), tc[4 * i + 2] = GLint(cst >> 16 & 0xFF), tc[4 * i + 3] = GLint(cst >> 24);
        }
        gl.Uniform4iv(prog->tevc, 6, tc);
        const uint32_t tb = R[R_TEV_BUF_COLOR];
        gl.Uniform4i(prog->tevbuf, GLint(tb & 0xFF), GLint(tb >> 8 & 0xFF), GLint(tb >> 16 & 0xFF), GLint(tb >> 24));
        gl.Uniform1i(prog->aref, GLint(bits(R[R_OM + 4], 8, 8)));
        const uint32_t fc = R[R_FOG_COLOR];
        gl.Uniform3i(prog->fogc, GLint(fc & 0xFF), GLint(fc >> 8 & 0xFF), GLint(fc >> 16 & 0xFF));
        gl.Uniform2f(prog->fogls, float(int16_t(R[R_FOG_SLOPE])) / 2048.0f, float(int16_t(R[R_FOG_OFFSET])) / 2048.0f);
        if (fk.fog_mode == 2) {
            float tab[256];
            for (int i = 0; i < 128; i++) {
                const uint32_t e = c_.fog_lut[i];
                tab[2 * i] = float(bits(e, 13, 11)) / 2048.0f;
                tab[2 * i + 1] = float(int32_t(bits(e, 0, 13) << 19) >> 19) / 2048.0f;
            }
            gl.Uniform2fv(prog->fogtab, 128, tab);
        }
        if (fk.lighting) upload_lighting(prog, fk);
        if (fk.scissor_exclude)
            gl.Uniform4i(prog->sc, GLint(bits(R[R_SCISSOR + 1], 0, 10)), GLint(bits(R[R_SCISSOR + 1], 16, 10)), GLint(bits(R[R_SCISSOR + 2], 0, 10)) + 1,
                         GLint(bits(R[R_SCISSOR + 2], 16, 10)) + 1);

        check("uniforms and textures");
        if (verbose) {
            char b[256];
            std::snprintf(b, sizeof b, "gpu: draw %u vertices (%zu distinct)%s topology %u target %ux%u fmt %u @0x%08x depth fmt %u @0x%08x on the host GPU", count, first.size(),
                          indexed ? " (indexed)" : "", topo, w, h, cfmt, caddr, dfmt, daddr);
            c_.log(b);
        }
        gl.DrawElements(topo == 1 ? GL_TRIANGLE_STRIP : topo == 2 ? GL_TRIANGLE_FAN : GL_TRIANGLES, GLsizei(slot.size()), GL_UNSIGNED_INT, nullptr);
        n_draws_++;
        check_gl("the draw call");
        features_[topo == 1 ? "strips" : topo == 2 ? "fans" : "lists"]++;
        if (fk.wbuffer) features_["w-buffer depth"]++;
        if (fk.fog_mode) features_[fk.fog_mode == 1 ? "linear fog" : "table fog"]++;
        if (fk.lighting) features_["fragment lighting"]++;
        if (fk.alpha_test) features_["alpha test"]++;
        if (fk.scissor_exclude) features_["scissor exclusion"]++;
        if (smode == 3) features_["scissor"]++;
        if (R[R_OM] >> 8 & 1) features_["blending"]++;
        else if (bits(R[R_OM + 2], 0, 4) != 3) features_["logic operation"]++;
        if (stencil_on) features_["stencil"]++;
        if (depth_test) features_["depth test"]++;
        if (cull == 1 || cull == 2) features_["culling"]++;
        for (uint32_t u = 0; u < 3; u++)
            if (units[u].samples && (fk.units_needed >> u & 1)) {
                features_["texture units"]++;
                if (units[u].max_level) features_["mipmapped textures"]++;
                if (units[u].mag_linear || units[u].min_linear) features_["bilinear textures"]++;
                features_["texture format " + std::to_string(units[u].fmt)]++;
            }
        features_["combiner stages " + std::to_string(fk.tev_count)]++;
        if (color_write) color->dirty = true, invalidate_textures(color->addr, color->bytes);
        if (depth && (depth_write || stencil_on)) depth->dirty = true;
    }

    // ---- state ---------------------------------------------------------------------------------------------------------------------
    GpuContext c_;
    std::unique_ptr<GpuBackend> sw_;
    GlBackendConfig cfg_;
    GlThread th_;
    GlFuncs gl;
    SDL_Window* window_ = nullptr;
    SDL_GLContext ctx_ = nullptr;
    bool own_window_ = false;
    std::string renderer_;
    GLuint vao_ = 0, vbo_ = 0, ebo_ = 0, black_ = 0, samplers_[3] = {}, blit_ = 0, present_ = 0, screen_tex_[2] = {};
    std::vector<std::unique_ptr<Surface>> surfaces_;
    std::map<std::pair<GLuint, GLuint>, GLuint> fbos_;
    std::map<std::array<uint32_t, 5>, TexEntry> textures_;
    std::unordered_map<std::string, Program> programs_;
    std::atomic<uint64_t> epoch_{1};
    uint64_t tick_ = 0, texture_bytes_total_ = 0;
    std::map<std::string, uint64_t> readbacks_by_, features_;
    uint64_t n_draws_ = 0, n_fallbacks_ = 0, n_readbacks_ = 0, readback_bytes_ = 0, n_surface_loads_ = 0, n_texture_uploads_ = 0, texture_upload_bytes_ = 0, n_programs_ = 0;
};

}  // namespace

std::unique_ptr<GpuBackend> create_gl_backend(const GpuContext& ctx, std::unique_ptr<GpuBackend>& software, const GlBackendConfig& cfg, std::string& err) {
    auto b = std::make_unique<GlBackend>(ctx, std::move(software), cfg);
    if (!b->init(err)) {
        software = b->take_software();
        return nullptr;
    }
    return b;
}

BackendFactoryFn gl_backend_factory(const GlBackendConfig& cfg, std::function<void(const std::string&)> on_error) {
    return [cfg, on_error](const GpuContext& ctx, std::unique_ptr<GpuBackend>& software) -> std::unique_ptr<GpuBackend> {
        std::string err;
        auto b = create_gl_backend(ctx, software, cfg, err);
        if (!b && on_error) on_error(err);
        return b;
    };
}

}  // namespace ctrhle::pica
