// HOSTSMOKE_GPU=1: the UI draws through render.cpp's GLES2 backend on Mesa (EGL surfaceless,
// llvmpipe) into a 1920x1080 framebuffer object; every present reads it back into the SDL window
// surface, so the same screenshots compare the GPU path with the CPU one. The shaders are compiled
// from the GLSL source carried inside the same Piglet blobs the console loads.
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <stdio.h>
#include <string>
#include <vector>

#include "../../src/gl_api.hpp"
#include "../../src/render.hpp"

static std::vector<unsigned char> s_pixels;
static bool s_on = false;

bool HostGpuInit(SDL_Renderer *renderer, int w, int h)
{
    PFNEGLGETPLATFORMDISPLAYEXTPROC getPlatformDisplay =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay dpy = getPlatformDisplay ? getPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr) : EGL_NO_DISPLAY;
    EGLint major = 0, minor = 0;
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &major, &minor) || !eglBindAPI(EGL_OPENGL_ES_API))
    {
        printf("host gpu: no EGL display (0x%X)\n", eglGetError());
        return false;
    }
    const EGLint attribs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE};
    EGLConfig config = nullptr;
    EGLint n = 0;
    eglChooseConfig(dpy, attribs, &config, 1, &n);
    const EGLint ctxAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLContext ctx = eglCreateContext(dpy, n ? config : EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ctxAttribs);
    if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx))
    {
        printf("host gpu: no context (0x%X)\n", eglGetError());
        return false;
    }
#define FILL(n) gl.n = &::n;
    GL_API_FUNCS(FILL)
    GL_API_OPTIONAL_FUNCS(FILL)
#undef FILL
    gl.glFenceSync = (PfnFenceSync)eglGetProcAddress("glFenceSync");
    gl.glClientWaitSync = (PfnClientWaitSync)eglGetProcAddress("glClientWaitSync");
    gl.glDeleteSync = (PfnDeleteSync)eglGetProcAddress("glDeleteSync");
    printf("host gpu: fences: glFenceSync %p, glClientWaitSync %p, glDeleteSync %p\n", (void *)gl.glFenceSync, (void *)gl.glClientWaitSync,
           (void *)gl.glDeleteSync);
    GLuint fbo = 0, rb = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8_OES, w, h);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
    {
        printf("host gpu: framebuffer incomplete\n");
        return false;
    }
    printf("host gpu: EGL %d.%d, %s / %s\n", major, minor, (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
    std::string error;
    if (!RenderGlInit(w, h, &error) || !RenderGlTestFrame(&error))
    {
        printf("host gpu: %s\n", error.c_str());
        return false;
    }
    // What the first splash frame is drawn over on the console: the splash colour, never the test quad.
    unsigned char px[4] = {0};
    glReadPixels(150, h - 150, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    if (px[0] != 8 || px[1] != 20 || px[2] != 50)
    {
        printf("HOSTSMOKE FAIL: after the GPU test frame the back buffer shows %u,%u,%u, not the splash colour\n", px[0], px[1], px[2]);
        return false;
    }
    RenderGlBeginFrame();
    RenderUseGpu(renderer);
    // The trailer player's NV12 conversion (blending passes into render targets) against the formula.
    int videoError = RenderVideoSelfTest(renderer);
    printf("host gpu: video conversion self-test, worst channel error %d\n", videoError);
    if (videoError < 0 || videoError > 6)
    {
        printf("HOSTSMOKE FAIL: GPU NV12 conversion error %d (limit 6)\n", videoError);
        return false;
    }
    // The zero-copy variant (the host "wraps" the planes by uploading them): the plane quads into the render targets, orientation and formats.
    std::vector<uint8_t> zy(64 * 32), zuv(64 * 16);
    int zcError = RenderVideoSelfTestZeroCopy(renderer, zy.data(), zuv.data(), 64);
    printf("host gpu: zero-copy video conversion self-test, worst channel error %d\n", zcError);
    if (zcError < 0 || zcError > 6)
    {
        printf("HOSTSMOKE FAIL: GPU zero-copy NV12 conversion error %d (limit 6)\n", zcError);
        return false;
    }
    // The GNM test's check (gnm_test=2|3): RGBA memory wrapped as a texture (uploaded here), drawn 1:1 and read back: must be identical.
    std::vector<uint8_t> rgba(64 * 64 * 4);
    for (size_t i = 0; i < rgba.size(); i++)
        rgba[i] = (uint8_t)(i * 7 + i / 256);
    SDL_Rect show = {160, 140, 256, 256};
    int gnmError = RenderGnmTextureCheck(renderer, rgba.data(), 64, 64, &show);
    RenderGnmTextureDrop();
    RenderGlBeginFrame();
    printf("host gpu: GNM test texture check, worst channel error %d\n", gnmError);
    if (gnmError != 0)
    {
        printf("HOSTSMOKE FAIL: GNM test texture check error %d (want 0)\n", gnmError);
        return false;
    }
    s_pixels.resize((size_t)w * h * 4);
    s_on = true;
    return true;
}

// Present: what the console swaps, read back (bottom-up, R G B A) into the window surface.
void HostGpuPresent(SDL_Window *window)
{
    SDL_Surface *ws = SDL_GetWindowSurface(window);
    if (!s_on || !ws)
        return;
    RenderGlEndFrame();
    int w = ws->w, h = ws->h;
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, s_pixels.data());
    SDL_LockSurface(ws);
    for (int y = 0; y < h; y++)
    {
        const unsigned char *src = &s_pixels[(size_t)(h - 1 - y) * w * 4];
        Uint32 *dst = (Uint32 *)((Uint8 *)ws->pixels + (size_t)y * ws->pitch);
        if (ws->format->format == SDL_PIXELFORMAT_RGB888)
            for (int x = 0; x < w; x++)
                dst[x] = 0xFF000000u | (Uint32)src[x * 4] << 16 | (Uint32)src[x * 4 + 1] << 8 | src[x * 4 + 2];
        else
            for (int x = 0; x < w; x++)
                dst[x] = SDL_MapRGB(ws->format, src[x * 4], src[x * 4 + 1], src[x * 4 + 2]);
    }
    SDL_UnlockSurface(ws);
    RenderGlBeginFrame();
    RenderGlLogStats(0);
}

bool HostGpuOn()
{
    return s_on;
}
