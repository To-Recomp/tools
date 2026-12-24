// SPDX-License-Identifier: GPL-3.0-or-later
// The seam below the PICA200 register file (ADR 0006). `pica::Gpu` owns what a command list writes (registers, shader units' constants, tables), the
// GX commands and the statistics; everything that makes pixels or moves surfaces is a `GpuBackend`. Two implementations: the software model
// (pica_gpu.cpp: the reference, always built) and an OpenGL 3.3 core renderer (pica_gl.hpp, built with SDL3).
//
// A backend sees the guest's memory as the source of truth: a backend that keeps a surface on the host must write it back before the guest can
// read it (`flush_to_memory`) and drop it when something else writes the memory under it (`memory_changed`).
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "ctrhle/pica.hpp"

namespace ctrhle::pica {

// What a backend may look at; every reference stays valid for the life of the `Gpu` and is only read from the thread that calls the backend.
struct GpuContext {
    PhysicalMemory& mem;
    const uint32_t* regs;        // `Gpu::kNumRegs` registers as the command lists left them
    const ShaderSetup& vs;       // vertex shader unit
    const uint32_t* vs_version;  // bumped whenever the vertex program, its operand descriptors or its entry point are written
    const uint32_t* fog_lut;     // GPUREG_FOG_LUT_DATA entries, 128 words (bits 0-12 difference to the next entry, 13-23 value)
    const uint32_t* light_lut;          // the fragment lighting tables, 24 x 256 words as the title wrote them (see pica_lighting.hpp)
    const uint32_t* light_lut_version;  // bumped whenever one of them changes
    const Vec4* default_attr;    // the 16 fixed vertex attributes
    Stats& stats;
    std::function<void(const std::string&)> log;
    std::function<void(const char* what, uint64_t times)> note_unsupported;  // logs once per reason, counts every time
};

// Where a screen of the LCD is in guest memory (as `gsp::Gpu` holds it from SetBufferSwap / the framebuffer info in shared memory).
struct ScreenRef {
    bool valid = false;
    uint32_t paddr = 0, stride = 0, width = 0, height = 0;
    PixelFormat format = PixelFormat::RGBA8;
};
struct PresentRect {  // output pixels, origin top left
    float x = 0, y = 0, w = 0, h = 0;
};

class GpuBackend {
public:
    virtual ~GpuBackend() = default;
    virtual const char* name() const = 0;

    // GPUREG_TRIGGER_DRAW(_INDEXED): the registers describe the draw.
    virtual void draw(bool indexed, bool verbose) = 0;
    // A top-level command list starts (`begin`) or ends. After the end of the last one of a GX command the memory a title reads may be stale only
    // where the backend keeps surfaces lazily (`flush_to_memory` is the contract for those).
    virtual void command_list(bool begin) = 0;
    virtual void memory_fill(const MemoryFill& f) = 0;
    virtual void display_transfer(const DisplayTransfer& t) = 0;
    virtual void texture_copy(const TextureCopy& t) = 0;
    // Something other than this backend wrote guest memory [paddr, paddr + bytes): any copy held of it is stale.
    virtual void memory_changed(uint32_t paddr, uint32_t bytes) = 0;
    // The guest (or a service) is about to read [paddr, paddr + bytes): bring the memory up to date with what was drawn.
    virtual void flush_to_memory(uint32_t paddr, uint32_t bytes) = 0;

    // Debugging aid: the render target as a PNG (see Gpu::set_dump_dir).
    virtual void dump_target(const std::string& dir, uint32_t seq) { (void)dir, (void)seq; }
    // Worker threads of a CPU renderer (software only).
    virtual void set_worker_threads(unsigned n) { (void)n; }
    virtual unsigned worker_threads() const { return 0; }
    // Draws the two screens into the output the backend owns (a window): true when it did; false leaves the presentation to the caller (read the LCD
    // framebuffers from memory). Each screen is looked up as a display surface by address before memory is read.
    // `capture`, when given, receives what was drawn (the output's pixels, RGBA, top row first) before it is shown.
    virtual bool present(const ScreenRef screens[2], const PresentRect rects[2], uint32_t out_width, uint32_t out_height, Image* capture = nullptr) {
        (void)screens, (void)rects, (void)out_width, (void)out_height, (void)capture;
        return false;
    }
    // One line about what only this backend counts (empty for none).
    virtual std::string summary() { return {}; }
};

// Creates the backend a `Gpu` uses. `software` is the software backend of that `Gpu`: a factory that keeps it as its fallback moves it out; one that
// returns null (it could not make its backend) leaves it, and the software backend is used.
using BackendFactory = BackendFactoryFn;

}  // namespace ctrhle::pica
