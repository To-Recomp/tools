// SPDX-License-Identifier: GPL-3.0-or-later
// The OpenGL 3.3 core entry points the host GPU backend uses, loaded through SDL (the prototypes of SDL_opengl.h are never called or linked: only their
// types are used, so that nothing depends on libGL at link time).
#pragma once
#define GL_GLEXT_PROTOTYPES 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>

#define CTRHLE_GL_FUNCS(X)                                                                                                                                  \
    X(Clear) X(ClearColor) X(ClearDepth) X(ClearStencil) X(ColorMask) X(DepthMask) X(Enable) X(Disable) X(Viewport) X(Scissor) X(BlendFuncSeparate)           \
    X(BlendEquationSeparate) X(BlendColor) X(LogicOp) X(DepthFunc) X(DepthRange) X(StencilFuncSeparate) X(StencilOpSeparate) X(StencilMaskSeparate)           \
    X(CullFace) X(FrontFace) X(DrawElements) X(DrawArrays) X(ReadPixels) X(PixelStorei) X(GetError) X(GetString) X(GetIntegerv) X(Finish) X(Flush)            \
    X(GenTextures) X(DeleteTextures) X(BindTexture) X(TexImage2D) X(TexSubImage2D) X(TexParameteri) X(TexParameterfv) X(ActiveTexture) X(GenSamplers)        \
    X(DeleteSamplers) X(BindSampler) X(SamplerParameteri) X(SamplerParameterf) X(SamplerParameterfv) X(GenFramebuffers) X(DeleteFramebuffers)                  \
    X(BindFramebuffer) X(FramebufferTexture2D) X(CheckFramebufferStatus) X(BlitFramebuffer) X(DrawBuffer) X(ReadBuffer) X(GenBuffers) X(DeleteBuffers)       \
    X(BindBuffer) X(BufferData) X(BufferSubData) X(GetBufferSubData) X(GenVertexArrays) X(DeleteVertexArrays) X(BindVertexArray)                              \
    X(EnableVertexAttribArray) X(DisableVertexAttribArray) X(VertexAttribPointer) X(VertexAttrib4f) X(CreateShader) X(ShaderSource) X(CompileShader)          \
    X(GetShaderiv) X(GetShaderInfoLog) X(DeleteShader) X(CreateProgram) X(AttachShader) X(DetachShader) X(BindAttribLocation) X(LinkProgram) X(GetProgramiv)  \
    X(GetProgramInfoLog) X(DeleteProgram) X(UseProgram) X(GetUniformLocation) X(Uniform1i) X(Uniform1f) X(Uniform2f) X(Uniform4f) X(Uniform3i) X(Uniform4i)   \
    X(Uniform1iv) X(Uniform2fv) X(Uniform4fv) X(Uniform4iv) X(TransformFeedbackVaryings) X(BeginTransformFeedback) X(EndTransformFeedback)                    \
    X(BindBufferBase) X(ClearBufferfv) X(ClearBufferfi) X(ClearBufferiv) X(GetTexImage)

namespace ctrhle::pica {

struct GlFuncs {
#define X(n) decltype(&::gl##n) n = nullptr;
    CTRHLE_GL_FUNCS(X)
#undef X
    // Loads every entry point of the current context; the name of the first one missing, empty when all are there.
    const char* load() {
#define X(n)                                                                    \
    n = reinterpret_cast<decltype(n)>(SDL_GL_GetProcAddress("gl" #n)); \
    if (!n) return #n;
        CTRHLE_GL_FUNCS(X)
#undef X
        return "";
    }
};

}  // namespace ctrhle::pica
