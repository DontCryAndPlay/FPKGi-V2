#pragma once

#include <string>
#include <SDL2/SDL.h>

// GPU output through the console's Piglet module (OpenGL ES 2 + EGL, libScePigletv2VSH.sprx), used
// when config.json says "renderer": "gpu". Piglet owns the display then: our own VideoOut
// (display.cpp) is not opened. Every module/EGL/GL entry point is resolved with sceKernelDlsym, so the
// eboot doesn't depend on Piglet to start. Retail Piglet has no GLSL compiler: the shaders are
// precompiled binaries (third_party/ioq3-shaderbin, render.cpp).
//
// GpuInit runs after the sandbox escape and before DisplayInit. If any step fails it logs the step,
// releases what it can and returns false: the session then uses the CPU path (GpuFallbackReason()
// says why, for a toast). Piglet can be configured only once per process, so there is no retry.
bool GpuInit(int width, int height);
// Boot guard ("gpu" is the default): GpuInit leaves a marker file that is removed once the UI has
// presented for 10 s (or at a clean exit). Found at the next start, the previous GPU session
// crashed or hung: this call removes it, logs, and returns true; that session uses the CPU.
bool GpuPreviousStartFailed();
bool GpuFailedLastTime();
void GpuSessionEnded();
bool GpuActive();
// Non-empty when the GPU renderer was asked for but didn't start this session.
std::string GpuFallbackReason();

// The UI draws on the GPU (render.hpp) unless download_options.txt has gpu_draw=cpu: then it draws
// into GpuFrameSurface() on the CPU (as with VideoOut) and each present uploads that surface and
// draws it full screen (the M1 path, kept to compare the two).
bool GpuDrawsUi();
SDL_Surface *GpuFrameSurface();
// Draws what is batched (or the CPU surface) and swaps.
void GpuPresent();

// Vblank pacing of the whole UI (not only the trailer player): after each swap, wait for the display's vblank (an event added to our own
// queue; the VideoOut handle is found by trying sceVideoOutOpen and the usual handle numbers, never closed; 40 ms at most) instead of
// sleeping to ~60 fps, so one frame is shown per refresh. Started with the first swap; download_options.txt ui_vblank=0 keeps the sleep, and
// so does a missing event (logged). The UI still redraws only when something changes or animates.
bool GpuVblankActive();
int64_t GpuVblankLastMs();   // NowMs() when the last vblank was waited for
uint64_t GpuVblankCount();   // vblanks waited for since start

// UI frame statistics (logged once a second while frames are drawn, "UI frames: ..."): the UI calls GpuFrameBegin at the start of drawing a
// frame and GpuFrameAnimating(true) when it wants the next frame at once (an animation: only those count the vblanks missed).
void GpuFrameBegin();
void GpuFrameAnimating(bool animating);

// While GpuPresent waits for the vblank it calls fn (UI thread: GL calls are fine) right after the swap and then every few ms, until fn
// returns false (it is then removed). The player uses it to poll the fence of a zero-copy decoder frame at the earliest moment.
void GpuSetWaitHook(bool (*fn)());
