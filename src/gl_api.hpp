#pragma once

#include <stdint.h>

// The OpenGL ES 2 entry points the GPU renderer uses, called through one table: on the console it is
// filled with sceKernelDlsym from Piglet (gpu.cpp), so the eboot doesn't depend on the module to
// start; in the host smoke test from the system's libGLESv2 (tests/hostsmoke).
#ifdef __ORBIS__
#include <orbis/Pigletv2VSH.h>
#else
#include <GLES2/gl2.h>
#endif

#define GL_API_FUNCS(X)                                                                                                 \
    X(glGetString) X(glGetError) X(glGetIntegerv) X(glViewport) X(glClearColor) X(glClear) X(glColorMask)               \
    X(glCreateShader) X(glShaderBinary) X(glShaderSource) X(glCompileShader) X(glGetShaderiv) X(glGetShaderInfoLog)     \
    X(glDeleteShader) X(glCreateProgram) X(glAttachShader) X(glLinkProgram) X(glGetProgramiv) X(glGetProgramInfoLog)    \
    X(glDeleteProgram) X(glUseProgram) X(glGetUniformLocation) X(glGetAttribLocation) X(glUniform1i) X(glUniform4f)    \
    X(glUniformMatrix4fv) X(glGenTextures) X(glDeleteTextures) X(glBindTexture) X(glActiveTexture) X(glTexParameteri)  \
    X(glTexImage2D) X(glTexSubImage2D) X(glPixelStorei) X(glEnableVertexAttribArray) X(glDisableVertexAttribArray)      \
    X(glVertexAttribPointer) X(glDrawArrays) X(glDrawElements) X(glEnable) X(glDisable) X(glBlendFunc) X(glScissor)    \
    X(glFinish) X(glFlush) X(glReadPixels) X(glBindBuffer)

// Optional (the trailer player's GPU conversion; without them it converts on the CPU): render targets, blend equation.
#define GL_API_OPTIONAL_FUNCS(X)                                                                                        \
    X(glGenFramebuffers) X(glDeleteFramebuffers) X(glBindFramebuffer) X(glFramebufferTexture2D)                         \
    X(glCheckFramebufferStatus) X(glBlendEquation)

// GL_SCE_texture_resource (Piglet): a texture backed by a GPU descriptor (sce::Gnm::Texture, 32 bytes) of memory the application owns, no copy.
// Resolved by name like the rest; null where Piglet has no such entry point (host).
typedef void (*PfnTexImageResourceSCE)(unsigned int target, const void *descriptor, int descriptorSize);
typedef void (*PfnMapTextureResourceSCE)(unsigned int target, void *descriptor, int *descriptorSize);
typedef void (*PfnUnmapTextureResourceSCE)(unsigned int target);

// Fences (GL ES 3 / OES-style sync objects; Piglet has them, the GLES2 headers don't declare them): resolved by name, or through
// eglGetProcAddress. Null where missing; the zero-copy path (the only one that must know the GPU is done) is then off.
typedef void *(*PfnFenceSync)(unsigned int condition, unsigned int flags);
typedef unsigned int (*PfnClientWaitSync)(void *sync, unsigned int flags, uint64_t timeoutNs);
typedef void (*PfnDeleteSync)(void *sync);

struct GlApi
{
    PfnFenceSync glFenceSync;
    PfnClientWaitSync glClientWaitSync;
    PfnDeleteSync glDeleteSync;
    PfnTexImageResourceSCE glTexImageResourceSCE;
    PfnMapTextureResourceSCE glMapTextureResourceSCE;
    PfnUnmapTextureResourceSCE glUnmapTextureResourceSCE;
#define GL_API_DECLARE(n) decltype(&::n) n;
    GL_API_FUNCS(GL_API_DECLARE)
    GL_API_OPTIONAL_FUNCS(GL_API_DECLARE)
#undef GL_API_DECLARE
};

extern GlApi gl;
