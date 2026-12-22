// SPDX-License-Identifier: GPL-3.0-or-later
// The host GPU backend (ADR 0006): the PICA200 on OpenGL 3.3 core, through SDL3. Built only with SDL3 (CTRHLE_HAVE_GL).
//
// What it does: a draw's vertex shader program becomes a GLSL vertex shader (pica_glsl.hpp), the fragment pipeline a generated fragment shader; render
// targets are host textures bound to guest addresses (render into them, sample them as textures, display them) and are written back to guest memory only
// when something can read it (`flush_to_memory`: a GX transfer or DMA from it, FlushDataCache, a screenshot); textures from guest memory are decoded
// once into host textures and re-read when the bytes change. A draw the backend cannot make (a geometry shader, a vertex program with an unstructured
// jump) is drawn by the software backend into the same memory, after the surfaces it touches were written back; it is logged once per reason.
//
// Threads: every OpenGL call runs on one thread the backend owns (the context lives there); the methods of `GpuBackend` wait for it.
#pragma once
#include <functional>
#include <memory>
#include <string>

#include "ctrhle/gpu_backend.hpp"

namespace ctrhle::pica {

struct GlBackendConfig {
    // An SDL_Window created with SDL_WINDOW_OPENGL (and the context attributes of `gl_set_context_attributes`) to present into; null: the backend makes
    // a hidden window of its own and `present` does nothing (offscreen: tests, screenshots).
    void* sdl_window = nullptr;
    bool vsync = true;
};

// The attributes SDL needs before it creates a window for the backend (OpenGL 3.3 core profile). Call before SDL_CreateWindow.
void gl_set_context_attributes();

// A backend on a new context; null and `err` when there is no OpenGL 3.3 core context to be had.
std::unique_ptr<GpuBackend> create_gl_backend(const GpuContext& ctx, std::unique_ptr<GpuBackend>& software, const GlBackendConfig& cfg, std::string& err);

// For `Config::gpu_backend`. A failure to make the context is passed to `on_error` and the software model runs instead.
BackendFactoryFn gl_backend_factory(const GlBackendConfig& cfg, std::function<void(const std::string&)> on_error);

}  // namespace ctrhle::pica
