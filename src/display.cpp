#include "display.hpp"
#include "gpu.hpp"
#include "log.hpp"

#include <string.h>
#include <sys/types.h>
#include <orbis/libkernel.h>
#include <orbis/VideoOut.h>

namespace
{
const int kBuffers = 3;
int s_handle = -1;
OrbisKernelEqueue s_queue = 0;
void *s_fb[kBuffers];
off_t s_fbPhys = 0;
size_t s_fbTotal = 0;
SDL_Surface *s_surface = nullptr; // cached memory, drawn by the software renderer
int s_last = -1;                  // buffer of the last submitted flip
int s_width = 0, s_height = 0;
uint64_t s_flips = 0, s_waits = 0;

typedef int (*AllocDirectFn)(off_t, off_t, size_t, size_t, int, off_t *);
typedef int (*MapDirectFn)(void **, size_t, int, int, off_t, size_t);
typedef int (*WaitEqueueFn)(OrbisKernelEqueue, OrbisKernelEvent *, int, int *, OrbisKernelUseconds *);

void Teardown()
{
    if (s_handle >= 0)
    {
        sceVideoOutClose(s_handle);
        s_handle = -1;
    }
    if (s_fbTotal)
    {
        sceKernelMunmap(s_fb[0], s_fbTotal);
        sceKernelReleaseDirectMemory(s_fbPhys, s_fbTotal);
        s_fbTotal = 0;
    }
    if (s_surface)
    {
        SDL_FreeSurface(s_surface);
        s_surface = nullptr;
    }
}
} // namespace

bool DisplayInit(int width, int height)
{
    s_width = width;
    s_height = height;
    s_handle = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, nullptr);
    if (s_handle < 0)
    {
        LogFmt(LOG_WARN, "Display: sceVideoOutOpen failed 0x%08X, using SDL's video", (unsigned)s_handle);
        s_handle = -1;
        return false;
    }
    int rc = sceKernelCreateEqueue(&s_queue, "fpkgi flip");
    if (rc == 0)
        rc = sceVideoOutAddFlipEvent(s_queue, s_handle, nullptr);
    if (rc != 0)
    {
        LogFmt(LOG_WARN, "Display: flip event setup failed 0x%08X, using SDL's video", (unsigned)rc);
        Teardown();
        return false;
    }

    // Three linear framebuffers in GPU-visible write-combined memory (what SDL's port uses too).
    const size_t align = 2 * 1024 * 1024;
    size_t one = ((size_t)width * height * 4 + align - 1) & ~(align - 1);
    s_fbTotal = one * kBuffers;
    rc = ((AllocDirectFn)(void *)sceKernelAllocateDirectMemory)(0, (off_t)sceKernelGetDirectMemorySize(), s_fbTotal, align,
                                                                3 /* WC_GARLIC */, &s_fbPhys);
    void *base = nullptr;
    if (rc == 0)
        rc = ((MapDirectFn)(void *)sceKernelMapDirectMemory)(&base, s_fbTotal, 0x33 /* CPU+GPU rw */, 0, s_fbPhys, align);
    if (rc != 0)
    {
        LogFmt(LOG_WARN, "Display: framebuffer memory failed 0x%08X, using SDL's video", (unsigned)rc);
        if (s_fbPhys && !base)
        {
            sceKernelReleaseDirectMemory(s_fbPhys, s_fbTotal);
            s_fbTotal = 0;
        }
        Teardown();
        return false;
    }
    for (int i = 0; i < kBuffers; i++)
    {
        s_fb[i] = (char *)base + i * one;
        memset(s_fb[i], 0, (size_t)width * height * 4);
    }
    OrbisVideoOutBufferAttribute attr;
    memset(&attr, 0, sizeof(attr));
    sceVideoOutSetBufferAttribute(&attr, ORBIS_VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB, ORBIS_VIDEO_OUT_TILING_MODE_LINEAR,
                                  ORBIS_VIDEO_OUT_ASPECT_RATIO_16_9, width, height, width);
    rc = sceVideoOutRegisterBuffers(s_handle, 0, s_fb, kBuffers, &attr);
    if (rc != 0)
    {
        LogFmt(LOG_WARN, "Display: sceVideoOutRegisterBuffers failed 0x%08X, using SDL's video", (unsigned)rc);
        Teardown();
        return false;
    }
    sceVideoOutSetFlipRate(s_handle, ORBIS_VIDEO_OUT_FLIP_60HZ);

    // A8B8G8R8 in memory is R, G, B, A: SDL's XBGR8888 ("BGR888").
    s_surface = SDL_CreateRGBSurfaceWithFormat(0, width, height, 32, SDL_PIXELFORMAT_BGR888);
    if (!s_surface)
    {
        LogFmt(LOG_WARN, "Display: frame surface failed (%s), using SDL's video", SDL_GetError());
        Teardown();
        return false;
    }
    LogFmt(LOG_INFO, "Display: VideoOut handle %d, %d linear %dx%d framebuffers (A8B8G8R8), drawing into a cached surface",
           s_handle, kBuffers, width, height);
    DisplayLogStatus();
    return true;
}

bool DisplayActive()
{
    return s_surface != nullptr;
}

void DisplayLogStatus()
{
    if (s_handle < 0)
        return;
    OrbisVideoOutResolutionStatus res;
    memset(&res, 0, sizeof(res));
    int rc = sceVideoOutGetResolutionStatus(s_handle, &res);
    LogFmt(LOG_INFO, "Display: output %ux%u (pane %ux%u), refresh %llu, rc 0x%08X; %llu flips, %llu waits for a free buffer",
           res.width, res.height, res.paneWidth, res.paneHeight, (unsigned long long)res.refreshRate, (unsigned)rc,
           (unsigned long long)s_flips, (unsigned long long)s_waits);
}

static void DisplayPresent()
{
    int next = (s_last + 1) % kBuffers;
    // `next` is neither on screen nor queued while at most one flip is pending (three buffers, round
    // robin); wait only if two are still pending.
    for (int tries = 0; tries < 10; tries++)
    {
        OrbisVideoOutFlipStatus st;
        memset(&st, 0, sizeof(st));
        if (sceVideoOutGetFlipStatus(s_handle, &st) != 0 || st.numFlipPending < 2)
            break;
        OrbisKernelEvent ev;
        int count = 0;
        OrbisKernelUseconds timeout = 20000;
        ((WaitEqueueFn)(void *)sceKernelWaitEqueue)(s_queue, &ev, 1, &count, &timeout);
        s_waits++;
    }
    const size_t rowBytes = (size_t)s_width * 4;
    char *dst = (char *)s_fb[next];
    const char *src = (const char *)s_surface->pixels;
    if ((size_t)s_surface->pitch == rowBytes)
        memcpy(dst, src, rowBytes * s_height);
    else
        for (int y = 0; y < s_height; y++)
            memcpy(dst + y * rowBytes, src + (size_t)y * s_surface->pitch, rowBytes);
    sceVideoOutSubmitFlip(s_handle, next, ORBIS_VIDEO_OUT_FLIP_VSYNC, (int64_t)s_flips);
    s_last = next;
    s_flips++;
}

SDL_Surface *FrameSurface(SDL_Window *window)
{
    if (GpuActive())
        return GpuFrameSurface();
    return s_surface ? s_surface : SDL_GetWindowSurface(window);
}

void PresentFrame(SDL_Window *window)
{
    if (GpuActive())
        GpuPresent();
    else if (s_surface)
        DisplayPresent();
    else
        SDL_UpdateWindowSurface(window);
}
