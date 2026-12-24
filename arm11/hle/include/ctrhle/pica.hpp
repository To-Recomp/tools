// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200 GPU, in software (3dbrew "GPU/Internal Registers", "GPU/Command Lists", GX commands). Project-agnostic: it works on physical addresses through
// `PhysicalMemory` and knows nothing about processes, GSP or a title.
//
// What is implemented: the command list interpreter (register writes with byte masks, consecutive-write groups, nested command buffers), the
// vertex pipeline (attribute loaders and formats, fixed attributes, index buffers, vertex shader in software with `pica_shader.hpp`, output
// semantic map), the geometry shader stage (point, variable-primitive and fixed-primitive input modes, EMIT/SETEMIT, shader primitive topology),
// primitive assembly (list, strip, fan, shader), near-plane clipping, viewport transform, a scanline rasterizer with perspective-correct
// attributes, three texture units (nearest and bilinear filtering, mipmaps and level of detail, all 2D formats incl. ETC1/ETC1A4, wrap modes, border colour), the six texture environment
// stages with the combiner buffer, alpha test, stencil and depth test (D16/D24/D24S8), blending, logic ops fog (linear and table, depth from the depth map, flip), and the write masks into the tiled colour
// and depth buffers, and the GX memory fill, display transfer and texture copy.
//
// Not implemented (said by a log line when a command list asks for it): fragment lighting, procedural textures, gas and
// shadow rendering, cube and projective texture types (treated as 2D), texture units 1-2 coordinate quirks, clip planes
// beyond near, per-draw timing and hardware error behaviour (a command that would hang the GPU is skipped).
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "ctrhle/pica_shader.hpp"

namespace ctrhle::pica {

class GpuBackend;
struct GpuContext;
struct ScreenRef;
struct PresentRect;
using BackendFactoryFn = std::function<std::unique_ptr<GpuBackend>(const GpuContext&, std::unique_ptr<GpuBackend>&)>;

class PhysicalMemory {
public:
    virtual ~PhysicalMemory() = default;
    virtual bool read(uint32_t paddr, void* dst, uint32_t n) = 0;
    virtual bool write(uint32_t paddr, const void* src, uint32_t n) = 0;
};

// Colour formats of display transfers and the LCD framebuffers (numbering of the transfer flags).
enum class PixelFormat : uint8_t { RGBA8 = 0, RGB8 = 1, RGB565 = 2, RGB5A1 = 3, RGBA4 = 4 };
uint32_t bytes_per_pixel(PixelFormat f);

struct Rgba {
    uint8_t r = 0, g = 0, b = 0, a = 0;
};
Rgba decode_pixel(PixelFormat f, const uint8_t* p);
void encode_pixel(PixelFormat f, Rgba c, uint8_t* p);
// Offset of pixel (x, y) in 8x8 Morton tiles of a surface `width` pixels wide with `bpp` bytes per pixel.
uint32_t tiled_offset(uint32_t x, uint32_t y, uint32_t width, uint32_t bpp);

struct MemoryFill {  // physical addresses, end exclusive
    uint32_t start = 0, end = 0, value = 0;
    bool fill24 = false, fill32 = false;
};
struct DisplayTransfer {
    uint32_t src = 0, dst = 0;
    uint32_t in_width = 0, in_height = 0, out_width = 0, out_height = 0;
    uint32_t flags = 0;  // bit 0 flip, 1 linear input, 2 crop, 3 texture copy, 5 no swizzle, 8-10 input format, 12-14 output format, 24-25 scaling
};
struct TextureCopy {
    uint32_t src = 0, dst = 0, size = 0, in_width = 0, in_gap = 0, out_width = 0, out_gap = 0;  // widths and gaps in 16-byte units
};

struct Stats {
    uint64_t lists = 0, register_writes = 0, draws = 0, indexed_draws = 0, vertices = 0, triangles = 0, triangles_clipped = 0, fragments = 0;
    uint64_t shader_invocations = 0, shader_steps = 0, shader_faults = 0;  // vertex and geometry shader runs together
    uint64_t geometry_draws = 0, geometry_runs = 0;                         // draws with the geometry stage on, geometry shader runs
    uint64_t fills = 0, display_transfers = 0, texture_copies = 0;
    uint64_t texture_reads = 0;
    uint64_t draw_ns = 0, blit_ns = 0;  // wall time spent in draws (vertices to fragments) and in fills, transfers and copies
    // where the time in draws went: loading and storing render targets, vertex shading, pixels shaded on several threads / on one (the rest of draw_ns is
    // vertex input, primitive assembly, clipping and triangle setup, on the calling thread)
    uint64_t target_ns = 0, vertex_ns = 0, pixels_parallel_ns = 0, pixels_serial_ns = 0;
    // Where draws, triangles and fragments went (a debugging aid: each draw, triangle and fragment is counted under exactly one reason).
    // draws = draws_empty + draws_no_target + draws_bad_buffer + draws_assembled; triangles_in = tri_nonfinite + tri_clip_dropped + tri_degenerate + tri_culled +
    // tri_outside + tri_no_coverage + triangles_with_pixels (= `triangles` minus the culled and degenerate ones); `fragments` = the pixels inside a drawn triangle.
    uint64_t draws_empty = 0, draws_no_target = 0, draws_bad_buffer = 0, draws_assembled = 0;
    uint64_t triangles_in = 0, tri_nonfinite = 0, tri_clip_dropped = 0, tri_degenerate = 0, tri_culled = 0, tri_outside = 0, tri_no_coverage = 0;
    uint64_t frag_scissor = 0, frag_alpha = 0, frag_stencil = 0, frag_depth = 0, frag_no_color_write = 0, frag_written = 0, frag_written_black = 0,
             frag_written_transparent = 0;
    std::map<std::string, uint64_t> unsupported;  // feature name -> times a draw asked for it
};

// An image read back from an LCD framebuffer.
struct Image {
    uint32_t width = 0, height = 0;
    uint32_t address = 0, stride = 0, format = 0;  // where it was read from (set by Hle::screenshot)
    std::vector<uint8_t> rgba;  // width * height * 4
};
// Reads a screen of the LCD: `width` x `height` pixels as displayed (the framebuffer is stored column by column, bottom pixel first).
bool read_lcd_framebuffer(PhysicalMemory& mem, uint32_t paddr, PixelFormat f, uint32_t stride, uint32_t width, uint32_t height, Image& out);

class Gpu {
public:
    // `factory` (see gpu_backend.hpp) makes the backend below the register file; without one, or when it returns null, the software model runs.
    Gpu(PhysicalMemory& mem, std::function<void(const std::string&)> log, const BackendFactoryFn& factory = {});
    ~Gpu();
    Gpu(const Gpu&) = delete;
    Gpu& operator=(const Gpu&) = delete;

    // Something other than the GPU wrote `bytes` bytes at `paddr` (a DMA, a fill, a transfer): a render target held in the model that overlaps is
    // read again from memory at the next draw.
    void memory_changed(uint32_t paddr, uint32_t bytes);
    void memory_fill(const MemoryFill& f);
    void display_transfer(const DisplayTransfer& t);
    void texture_copy(const TextureCopy& t);
    // The guest (or a service) is about to read [paddr, paddr + bytes) of physical memory: a backend that keeps surfaces on the host writes them back first.
    void flush_to_memory(uint32_t paddr, uint32_t bytes);
    // Draws the two screens into the backend's own output (a window), true when it did.
    bool present(const ScreenRef* screens, const PresentRect* rects, uint32_t out_width, uint32_t out_height, Image* capture = nullptr);
    const char* backend_name() const;
    std::string backend_summary();
    // Threads besides the calling one that shade the pixels of a draw (tiles of the target); 0 shades on the calling thread. The image does not depend
    // on the number. Default: the cores of the host up to 8, less one.
    void set_worker_threads(unsigned n);
    unsigned worker_threads() const;
    // Runs the command list at `paddr` of `bytes` bytes.
    void process_command_list(uint32_t paddr, uint32_t bytes);

    // One register write as a command list entry does it: `mask` selects bytes (bit n = byte n).
    void write_register(uint32_t index, uint32_t value, uint32_t byte_mask = 0xF);
    // Log every draw (target, viewport, vertices, textures, blending) and every command list.
    void set_verbose(bool v) { verbose_ = v; }
    // Log the next `n` draws like set_verbose does (callable from any thread: the run is a few seconds long, the log is not).
    void log_draws(uint32_t n) { log_draws_ = n; }
    // With a directory set, every logged draw that wrote pixels also saves the render target as `DIR/draw-NNNNNN.png` (the target as the
    // GPU holds it: width x height of the framebuffer registers, columns of the LCD as rows).
    void set_dump_dir(const std::string& dir) { dump_dir_ = dir; }
    uint32_t reg(uint32_t index) const { return index < kNumRegs ? regs_[index] : 0; }
    const Stats& stats() const { return stats_; }
    const ShaderSetup& vertex_shader() const { return vs_.setup; }
    const ShaderSetup& geometry_shader() const { return gs_.setup; }

    static constexpr uint32_t kNumRegs = 0x300;

private:
    friend class SoftwareBackend;
    std::unique_ptr<GpuBackend> backend_;
    PhysicalMemory& mem_;
    std::function<void(const std::string&)> log_;
    uint32_t regs_[kNumRegs] = {};
    // One shader unit's register file as the command list writes it (vertex shader at 0x2B0, geometry shader at 0x280: same layout).
    struct ShaderBank {
        ShaderSetup setup;
        uint32_t uniform_index = 0, uniform_count = 0, uniform_buf[4] = {};
        uint32_t program_offset = 0, swizzle_offset = 0;
    };
    ShaderBank vs_, gs_;
    uint32_t vs_version_ = 0;  // see GpuContext::vs_version
    Stats stats_;
    uint32_t default_attr_index_ = 0, default_count_ = 0, default_buf_[4] = {};
    Vec4 default_attr_[16];
    uint32_t depth_ = 0;
    uint32_t fog_lut_[128] = {};  // GPUREG_FOG_LUT_DATA: bits 0-12 difference to the next entry, 13-23 value (fixed point 0.11)
    uint32_t fog_lut_index_ = 0;
    uint32_t light_lut_[24 * 256] = {};  // GPUREG_LIGHTING_LUT_DATA: table `type` (register 0x1C5 bits 8-12) entry `index` (bits 0-7), see pica_lighting.hpp
    uint32_t light_lut_index_ = 0, light_lut_version_ = 0;
    bool verbose_ = false;
    std::atomic<uint32_t> log_draws_{0};
    std::string dump_dir_;
    uint32_t dump_seq_ = 0;
    std::map<std::string, bool> reported_;

    void on_write(uint32_t index, uint32_t value);
    void bank_write(ShaderBank& b, uint32_t reg, uint32_t offset, uint32_t value);
    void draw(bool indexed);
    void note_unsupported(const char* what, uint64_t times = 1);
};

}  // namespace ctrhle::pica
