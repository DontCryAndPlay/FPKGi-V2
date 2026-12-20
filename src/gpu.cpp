#include "gpu.hpp"
#include "download.hpp"
#include "gl_api.hpp"
#include "log.hpp"
#include "render.hpp"
#include "threads.hpp"
#include "util.hpp"

#include <orbis/SystemService.h>
#include <orbis/VideoOut.h>

#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <algorithm>
#include <string>
#include <orbis/libkernel.h>

namespace
{
// Piglet's own and EGL entry points (the GL ones go into `gl`, gl_api.hpp).
#define EGL_FUNCS(X)                                                                                                    \
    X(scePigletSetConfigurationVSH) X(scePigletGetConfigurationVSH) X(eglGetDisplay) X(eglInitialize) X(eglBindAPI)      \
    X(eglSwapInterval) X(eglChooseConfig) X(eglCreateWindowSurface) X(eglCreateContext) X(eglMakeCurrent)               \
    X(eglDestroySurface) X(eglDestroyContext) X(eglSwapBuffers) X(eglGetError) X(eglQueryString)

struct Egl
{
#define EGL_DECLARE(n) decltype(&::n) n;
    EGL_FUNCS(EGL_DECLARE)
#undef EGL_DECLARE
};

Egl egl;
bool s_active = false;
bool s_drawUi = true; // false: download_options.txt gpu_draw=cpu (M1: CPU drawing, GPU present)
std::string s_failure;
int s_width = 0, s_height = 0;
EGLDisplay s_display = EGL_NO_DISPLAY;
EGLSurface s_surface = EGL_NO_SURFACE;
EGLContext s_context = EGL_NO_CONTEXT;
OrbisPglWindow s_window;
void *(*s_eglGetProcAddress)(const char *) = nullptr;
bool s_swapped = false; // Piglet takes the display on the first swap
SDL_Surface *s_frame = nullptr;
const char *kMarker = "/user/data/FPKGi/gpu_start.txt";
bool s_markerPending = false, s_failedLastTime = false;
uint64_t s_activeSince = 0, s_presentCount = 0;

// Vblank pacing of the whole UI: a vblank event of the display (the handle Piglet uses isn't exposed, so VideoOut is asked for it), waited
// for after each swap (40 ms at most) in place of the 60 fps sleep, so one frame is shown per refresh. eglSwapInterval does nothing on
// the compositor's surface. download_options.txt ui_vblank=0 keeps the sleep (to compare).
typedef int32_t (*VblankAddFn)(OrbisKernelEqueue, int32_t, void *);
typedef int32_t (*VblankDeleteFn)(OrbisKernelEqueue, int32_t);
typedef int (*WaitEqueueFn)(OrbisKernelEqueue, OrbisKernelEvent *, int, int *, OrbisKernelUseconds *);
OrbisKernelEqueue s_vbQueue = 0;
int s_vbHandle = -1;
bool s_vbTried = false, s_vbOk = false, s_vbPacing = false;
uint64_t s_vbCount = 0, s_vbTimeouts = 0;
int64_t s_vbLastMs = 0;
// UI frame statistics, logged once a second while frames are drawn (and for a burst of frames that ended): the work of a frame (from the
// start of its drawing to the swap), the swap, the wait for the vblank, and, for animations (frames wanted back to back), the period (end of
// one present to the end of the next) and the refreshes missed.
uint64_t s_frameEndUs = 0, s_frameBeginUs = 0, s_fsSince = 0;
bool s_frameAnimating = false, s_prevAnimating = false; // the UI wanted frames back to back (an animation) in this / the previous frame
uint64_t s_fsFrames = 0, s_fsPeriods = 0, s_fsPeriodSum = 0, s_fsPeriodMax = 0, s_fsWorkSum = 0, s_fsWorkMax = 0, s_fsSwapSum = 0, s_fsSwapMax = 0,
         s_fsWaitSum = 0, s_fsWaitMax = 0, s_fsImmediate = 0, s_fsMisses = 0, s_fsOver = 0, s_fsTimeouts = 0;
const uint64_t kRefreshUs = 16667, kBurstGapUs = 100000;

void ClearMarker(const char *why)
{
    if (!s_markerPending)
        return;
    s_markerPending = false;
    unlink(kMarker);
    LogFmt(LOG_INFO, "GPU: start marker cleared (%s)", why);
}

uint64_t Now()
{
    return sceKernelGetProcessTime();
}

bool Fail(const std::string &step)
{
    s_failure = step;
    LogFmt(LOG_ERROR, "GPU: %s", step.c_str());
    return false;
}

std::string Hex(unsigned v)
{
    char b[16];
    snprintf(b, sizeof(b), "0x%X", v);
    return b;
}

int LoadModule()
{
    // Out of the sandbox /system/common/lib is readable (as for BGFT); inside it, the sandbox word path.
    std::string paths[2] = {"/system/common/lib/libScePigletv2VSH.sprx",
                            std::string("/") + sceKernelGetFsSandboxRandomWord() + "/common/lib/libScePigletv2VSH.sprx"};
    for (const std::string &p : paths)
    {
        int startRet = 0;
        uint64_t t0 = Now();
        int handle = (int)sceKernelLoadStartModule(p.c_str(), 0, nullptr, 0, nullptr, &startRet);
        LogFmt(handle >= 0 ? LOG_INFO : LOG_WARN, "GPU: load %s -> %s%08X (module_start %d), %.1f ms", p.c_str(),
               handle >= 0 ? "handle 0x" : "error 0x", (unsigned)handle, startRet, (Now() - t0) / 1000.0);
        if (handle >= 0)
            return handle;
    }
    return -1;
}

bool Resolve(int handle)
{
    int missing = 0;
    std::string names;
    // glShaderSource/glCompileShader only work with a compiler module (not on retail): optional.
#define GPU_RESOLVE(table, n)                                                                                           \
    {                                                                                                                   \
        void *addr = nullptr;                                                                                           \
        if ((sceKernelDlsym(handle, #n, &addr) != 0 || !addr) && strcmp(#n, "glShaderSource") != 0 &&                  \
            strcmp(#n, "glCompileShader") != 0)                                                                         \
        {                                                                                                               \
            missing++;                                                                                                  \
            names += " " #n;                                                                                            \
        }                                                                                                               \
        table.n = (decltype(table.n))addr;                                                                              \
    }
#define GPU_RESOLVE_EGL(n) GPU_RESOLVE(egl, n)
#define GPU_RESOLVE_GL(n) GPU_RESOLVE(gl, n)
    EGL_FUNCS(GPU_RESOLVE_EGL)
    GL_API_FUNCS(GPU_RESOLVE_GL)
#define GPU_RESOLVE_OPTIONAL(n)                                                                                         \
    {                                                                                                                   \
        void *addr = nullptr;                                                                                           \
        if (sceKernelDlsym(handle, #n, &addr) != 0 || !addr)                                                            \
            LogFmt(LOG_WARN, "GPU: optional %s missing", #n);                                                           \
        gl.n = (decltype(gl.n))addr;                                                                                    \
    }
    GL_API_OPTIONAL_FUNCS(GPU_RESOLVE_OPTIONAL)
#undef GPU_RESOLVE_OPTIONAL
    {
        // Fences: by name if exported, else render.cpp asks eglGetProcAddress when it first needs them.
        void *f = nullptr, *w = nullptr, *d = nullptr;
        if (sceKernelDlsym(handle, "glFenceSync", &f) != 0)
            f = nullptr;
        if (sceKernelDlsym(handle, "glClientWaitSync", &w) != 0)
            w = nullptr;
        if (sceKernelDlsym(handle, "glDeleteSync", &d) != 0)
            d = nullptr;
        gl.glFenceSync = (PfnFenceSync)f;
        gl.glClientWaitSync = (PfnClientWaitSync)w;
        gl.glDeleteSync = (PfnDeleteSync)d;
        LogFmt(LOG_INFO, "GPU: fences by name: glFenceSync %p, glClientWaitSync %p, glDeleteSync %p", f, w, d);
    }
    {
        // eglGetProcAddress: the GL_SCE_* extension functions (glTexImageResourceSCE ...) are not exported by name, only registered with it
        // (found in the module: its table maps those names to the functions once a context exists).
        void *addr = nullptr;
        if (sceKernelDlsym(handle, "eglGetProcAddress", &addr) != 0 || !addr)
            addr = nullptr;
        s_eglGetProcAddress = (void *(*)(const char *))addr;
        LogFmt(LOG_INFO, "GPU: eglGetProcAddress %s", addr ? "found" : "missing");
    }
#undef GPU_RESOLVE_GL
#undef GPU_RESOLVE_EGL
#undef GPU_RESOLVE
    if (missing)
        return Fail("missing Piglet symbols:" + names);
    return true;
}

void Release()
{
    if (!egl.eglMakeCurrent || s_display == EGL_NO_DISPLAY)
        return;
    // No eglTerminate: Piglet can't be initialised again in this process.
    egl.eglMakeCurrent(s_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (s_context != EGL_NO_CONTEXT)
        egl.eglDestroyContext(s_display, s_context);
    if (s_surface != EGL_NO_SURFACE)
        egl.eglDestroySurface(s_display, s_surface);
    s_context = EGL_NO_CONTEXT;
    s_surface = EGL_NO_SURFACE;
    LogFmt(LOG_INFO, "GPU: EGL surface and context released%s", s_swapped ? " (after a swap: VideoOut may stay taken)" : "");
}

size_t OptionMb(const char *key, size_t def)
{
    std::string v = DownloadOptionString(key);
    long n = v.empty() ? 0 : strtol(v.c_str(), nullptr, 10);
    return (n > 0 && n <= 1024 ? (size_t)n : def) * 1024 * 1024;
}

bool InitSteps(int width, int height)
{
    uint64_t t0 = Now();
    int handle = LoadModule();
    if (handle < 0)
        return Fail("libScePigletv2VSH.sprx doesn't load");
    if (!Resolve(handle))
        return false;
    uint64_t tm = Now();

    // Values of the OpenOrbis sample / liborbisGl / RetroArch (flags 0x8 | 0x80 | 0x60, process order
    // 1, unk_0x5C 2); the memory sizes can be changed in download_options.txt (gpu_sys_mb,
    // gpu_video_mb, gpu_flex_mb).
    OrbisPglConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.size = sizeof(cfg);
    cfg.flags = ORBIS_PGL_FLAGS_USE_COMPOSITE_EXT | ORBIS_PGL_FLAGS_USE_FLEXIBLE_MEMORY | 0x60;
    cfg.processOrder = 1;
    // Piglet's pools come out of the app's flexible memory (416 MB free at this point on the console),
    // which musl's heap needs too: modest sizes, watched in the log.
    cfg.systemSharedMemorySize = OptionMb("gpu_sys_mb", 16);
    cfg.videoSharedMemorySize = OptionMb("gpu_video_mb", 96);
    cfg.maxMappedFlexibleMemory = OptionMb("gpu_flex_mb", 64);
    cfg.drawCommandBufferSize = 1024 * 1024;
    cfg.lcueResourceBufferSize = 1024 * 1024;
    cfg.dbgPosCmd_0x40 = width;
    cfg.dbgPosCmd_0x44 = height;
    cfg.unk_0x5C = 2;
    if (!egl.scePigletSetConfigurationVSH(&cfg))
        return Fail("scePigletSetConfigurationVSH failed");
    OrbisPglConfig got;
    memset(&got, 0, sizeof(got));
    got.size = sizeof(got);
    egl.scePigletGetConfigurationVSH(&got);
    LogFmt(LOG_INFO, "GPU: Piglet config: flags 0x%X, system %llu MB, video %llu MB, flexible %llu MB, commands %u KB",
           got.flags, (unsigned long long)(got.systemSharedMemorySize >> 20), (unsigned long long)(got.videoSharedMemorySize >> 20),
           (unsigned long long)(got.maxMappedFlexibleMemory >> 20), got.drawCommandBufferSize >> 10);

    uint64_t t1 = Now();
    // The system splash stays up during the whole set-up (main.cpp hides it after the first real splash frame), so
    // nothing black or plain is ever seen. If Piglet wants it hidden first, hide it here, as late as possible.
    LogFmt(LOG_INFO, "GPU: eglGetDisplay with the system splash still up");
    s_display = egl.eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (s_display == EGL_NO_DISPLAY)
    {
        unsigned err = egl.eglGetError();
        int hide = sceSystemServiceHideSplashScreen();
        s_display = egl.eglGetDisplay(EGL_DEFAULT_DISPLAY);
        LogFmt(LOG_WARN, "GPU: eglGetDisplay with the system splash up: no display (EGL 0x%X); hid the splash (0x%08X) and retried: %s",
               err, (unsigned)hide, s_display == EGL_NO_DISPLAY ? "still none" : "ok");
    }
    else
        LogFmt(LOG_INFO, "GPU: eglGetDisplay works with the system splash up");
    // It fails in a title whose param.sfo CATEGORY is "gd" (every Piglet title uses "gde"), and
    // without enough free flexible memory for the pools.
    LogFmt(LOG_INFO, "GPU: after eglGetDisplay: %s", LibcMemoryReport().c_str());
    if (s_display == EGL_NO_DISPLAY)
        return Fail("eglGetDisplay returned no display, EGL error " + Hex(egl.eglGetError()));
    EGLint major = 0, minor = 0;
    if (!egl.eglInitialize(s_display, &major, &minor))
        return Fail("eglInitialize failed, EGL error " + Hex(egl.eglGetError()));
    if (!egl.eglBindAPI(EGL_OPENGL_ES_API))
        return Fail("eglBindAPI failed, EGL error " + Hex(egl.eglGetError()));
    // Interval 0 as in every PS4 port: with 1 the first swaps were seen never to return.
    if (!egl.eglSwapInterval(s_display, 0))
        LogFmt(LOG_WARN, "GPU: eglSwapInterval(0) failed, EGL error 0x%X", egl.eglGetError());
    const EGLint attribs[] = {EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 0,
                              EGL_STENCIL_SIZE, 0, EGL_SAMPLE_BUFFERS, 0, EGL_SAMPLES, 0, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                              EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_NONE};
    EGLConfig config = nullptr;
    EGLint numConfigs = 0;
    if (!egl.eglChooseConfig(s_display, attribs, &config, 1, &numConfigs) || numConfigs < 1)
        return Fail("eglChooseConfig found no RGBA8888 config, EGL error " + Hex(egl.eglGetError()));
    memset(&s_window, 0, sizeof(s_window));
    s_window.uID = 0;
    s_window.uWidth = width;
    s_window.uHeight = height;
    const EGLint surfaceAttribs[] = {EGL_RENDER_BUFFER, EGL_BACK_BUFFER, EGL_NONE};
    s_surface = egl.eglCreateWindowSurface(s_display, config, &s_window, surfaceAttribs);
    if (s_surface == EGL_NO_SURFACE)
        return Fail("eglCreateWindowSurface failed, EGL error " + Hex(egl.eglGetError()));
    const EGLint contextAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    s_context = egl.eglCreateContext(s_display, config, EGL_NO_CONTEXT, contextAttribs);
    if (s_context == EGL_NO_CONTEXT)
        return Fail("eglCreateContext failed, EGL error " + Hex(egl.eglGetError()));
    if (!egl.eglMakeCurrent(s_display, s_surface, s_surface, s_context))
        return Fail("eglMakeCurrent failed, EGL error " + Hex(egl.eglGetError()));
    RenderSetProcResolver(s_eglGetProcAddress);
    {
        // The module's EGL scene sync (GL sync objects are a stub in it): by name, else through eglGetProcAddress (now that a context is current).
        void *fn[3] = {nullptr, nullptr, nullptr};
        const char *names[3] = {"eglPigletCreateSyncSCE", "eglPigletClientWaitSyncSCE", "eglPigletDestroySyncSCE"};
        for (int i = 0; i < 3; i++)
        {
            if (sceKernelDlsym(handle, names[i], &fn[i]) != 0)
                fn[i] = nullptr;
            if (!fn[i] && s_eglGetProcAddress)
                fn[i] = s_eglGetProcAddress(names[i]);
        }
        LogFmt(LOG_INFO, "GPU: EGL scene sync: create %p, wait %p, destroy %p", fn[0], fn[1], fn[2]);
        RenderSetEglSync(s_display, fn[0], fn[1], fn[2]);
    }
    uint64_t t2 = Now();
    const char *vendor = (const char *)gl.glGetString(GL_VENDOR);
    const char *renderer = (const char *)gl.glGetString(GL_RENDERER);
    const char *version = (const char *)gl.glGetString(GL_VERSION);
    const char *glsl = (const char *)gl.glGetString(GL_SHADING_LANGUAGE_VERSION);
    const char *ext = (const char *)gl.glGetString(GL_EXTENSIONS);
    GLint maxTex = 0, units = 0, binFormats = 0;
    gl.glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTex);
    gl.glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
    gl.glGetIntegerv(GL_NUM_SHADER_BINARY_FORMATS, &binFormats);
    LogFmt(LOG_INFO, "GPU: EGL %d.%d (%s), %u configs; GL %s / %s / %s / %s; max texture %d, %d units, %d binary formats", major,
           minor, egl.eglQueryString(s_display, EGL_VENDOR) ? egl.eglQueryString(s_display, EGL_VENDOR) : "?", (unsigned)numConfigs,
           vendor ? vendor : "?", renderer ? renderer : "?", version ? version : "?", glsl ? glsl : "?", maxTex, units, binFormats);
    LogFmt(LOG_INFO, "GPU: extensions: %s", ext ? ext : "?");
    LogFmt(LOG_INFO, "GPU: module %.1f ms, config %.1f ms, EGL setup %.1f ms", (tm - t0) / 1000.0, (t1 - tm) / 1000.0, (t2 - t1) / 1000.0);

    std::string error;
    if (!RenderGlInit(width, height, &error))
        return Fail(error);
    if (!RenderGlTestFrame(&error))
        return Fail(error);
    // No swap here: the first frame on screen is the app's splash (main.cpp's first SplashShow presents it).
    RenderGlBeginFrame();

    // The software renderer of main.cpp still needs a surface to exist; with gpu_draw=cpu it is
    // where the UI draws, uploaded at every present.
    s_frame = SDL_CreateRGBSurfaceWithFormat(0, width, height, 32, SDL_PIXELFORMAT_BGR888);
    if (!s_frame)
        return Fail(std::string("frame surface: ") + SDL_GetError());
    s_drawUi = DownloadOptionString("gpu_draw") != "cpu";
    LogFmt(LOG_INFO, "GPU: init total %.1f ms; %s", (Now() - t0) / 1000.0, LibcMemoryReport().c_str());
    return true;
}
} // namespace

bool GpuInit(int width, int height)
{
    s_width = width;
    s_height = height;
    LogFmt(LOG_INFO, "GPU: renderer \"gpu\" requested, starting Piglet (%dx%d)", width, height);
    FILE *f = fopen(kMarker, "w");
    if (f)
    {
        fputs("GPU start in progress\n", f);
        fclose(f);
        s_markerPending = true;
    }
    else
        LogFmt(LOG_WARN, "GPU: can't write %s: no boot guard this time", kMarker);
    if (InitSteps(width, height))
    {
        s_active = true;
        s_activeSince = Now();
        LogFmt(LOG_INFO, "GPU: active; %s", s_drawUi ? "the UI draws on the GPU" : "gpu_draw=cpu: the UI draws on the CPU, presented through GLES2");
        return true;
    }
    Release();
    if (s_failure.empty())
        s_failure = "unknown step";
    LogFmt(LOG_WARN, "GPU: falling back to the CPU renderer for this session (%s)", s_failure.c_str());
    ClearMarker("init failed cleanly");
    return false;
}

bool GpuPreviousStartFailed()
{
    if (access(kMarker, F_OK) != 0)
        return false;
    unlink(kMarker);
    s_failedLastTime = true;
    LogFmt(LOG_WARN, "GPU: %s is still there: the last GPU session crashed or hung before 10 s; CPU renderer this time", kMarker);
    return true;
}

bool GpuFailedLastTime()
{
    return s_failedLastTime;
}

void GpuSessionEnded()
{
    ClearMarker("clean exit");
}

bool GpuActive()
{
    return s_active;
}

bool GpuDrawsUi()
{
    return s_active && s_drawUi;
}

std::string GpuFallbackReason()
{
    return s_active ? std::string() : s_failure;
}

SDL_Surface *GpuFrameSurface()
{
    return s_frame;
}

// One line: the frames since the window started (`endUs` is when the last of them ended).
static void LogFrameStats(uint64_t endUs)
{
    if (!s_fsFrames)
        return;
    double secs = (endUs - s_fsSince) / 1000000.0;
    LogFmt(LOG_INFO, "UI frames: %llu in %.2f s (%s); work (draw to swap) avg %.1f max %.1f ms (%llu over a refresh); animation period avg %.1f max %.1f ms "
                     "(%llu); swap avg %.2f max %.2f ms; vblank wait avg %.1f max %.1f ms (%llu returned at once, %llu timeouts); %llu vblanks missed",
           (unsigned long long)s_fsFrames, secs, s_vbPacing ? "vblank" : "sleep pacing", s_fsWorkSum / 1000.0 / s_fsFrames, s_fsWorkMax / 1000.0,
           (unsigned long long)s_fsOver, s_fsPeriods ? s_fsPeriodSum / 1000.0 / s_fsPeriods : 0.0, s_fsPeriodMax / 1000.0, (unsigned long long)s_fsPeriods,
           s_fsSwapSum / 1000.0 / s_fsFrames, s_fsSwapMax / 1000.0, s_fsWaitSum / 1000.0 / s_fsFrames, s_fsWaitMax / 1000.0,
           (unsigned long long)s_fsImmediate, (unsigned long long)s_fsTimeouts, (unsigned long long)s_fsMisses);
    s_fsFrames = s_fsPeriods = s_fsPeriodSum = s_fsPeriodMax = s_fsWorkSum = s_fsWorkMax = s_fsSwapSum = s_fsSwapMax = s_fsWaitSum = s_fsWaitMax =
        s_fsImmediate = s_fsMisses = s_fsOver = s_fsTimeouts = 0;
}

// Stale vblank events (the display kept ticking while nothing was drawn) would make the next wait return at once: drop them.
static void DrainVblank()
{
    OrbisKernelEvent ev;
    int count = 0;
    OrbisKernelUseconds timeout = 1;
    ((WaitEqueueFn)(void *)sceKernelWaitEqueue)(s_vbQueue, &ev, 1, &count, &timeout);
}

void GpuFrameBegin()
{
    s_frameBeginUs = Now();
}

void GpuFrameAnimating(bool animating)
{
    s_frameAnimating = animating;
}

bool GpuVblankStart();

static bool (*s_waitHook)() = nullptr;

void GpuSetWaitHook(bool (*fn)())
{
    s_waitHook = fn;
}

void GpuPresent()
{
    if (!s_active)
        return;
    if (s_drawUi)
        RenderGlEndFrame();
    else
        RenderGlBlitSurface(s_frame);
    // The UI redraws only when something changes: after a pause the frames come in a new burst, with its own statistics line.
    uint64_t tIn = Now();
    bool continuing = s_frameEndUs && tIn - s_frameEndUs < kBurstGapUs;
    if (!continuing)
    {
        if (s_fsFrames >= 4)
            LogFrameStats(s_frameEndUs);
        else
            s_fsFrames = s_fsPeriods = s_fsPeriodSum = s_fsPeriodMax = s_fsWorkSum = s_fsWorkMax = s_fsSwapSum = s_fsSwapMax = s_fsWaitSum =
                s_fsWaitMax = s_fsImmediate = s_fsMisses = s_fsOver = s_fsTimeouts = 0;
        s_fsSince = tIn;
        if (s_vbPacing && s_frameEndUs)
            DrainVblank();
    }
    uint64_t t0 = Now();
    static int s_swapErrors = 0;
    if (!egl.eglSwapBuffers(s_display, s_surface) && s_swapErrors++ < 5)
        LogFmt(LOG_ERROR, "GPU: eglSwapBuffers failed, EGL error 0x%X", egl.eglGetError());
    uint64_t t1 = Now();
    double swapMs = (t1 - t0) / 1000.0;
    if (!s_swapped)
    {
        LogFmt(LOG_INFO, "GPU: first swap (the splash) %.2f ms", swapMs);
        s_swapped = true;
        // Piglet has the display now: ask VideoOut for a vblank event to hold the UI to the refresh.
        if (DownloadOptionString("ui_vblank") != "0")
            s_vbPacing = GpuVblankStart();
    }
    if (s_drawUi)
        RenderGlBeginFrame();
    RenderGlLogStats(swapMs);
    s_presentCount++;
    if (s_markerPending && s_presentCount >= 30 && t1 - s_activeSince >= 10000000ull)
        ClearMarker("10 s of frames");
    // With swap interval 0 nothing waits for the display: hold the UI to the refresh on the vblank event, else to ~60 frames a second by
    // sleeping (the CPU path is held by its own present).
    static uint64_t s_lastPresent = 0;
    const uint64_t kFrameUs = 16666;
    uint64_t waitUs = 0;
    bool vblankSeen = false, timedOut = false;
    if (s_vbPacing)
    {
        OrbisKernelEvent ev;
        int count = 0;
        uint64_t w0 = Now();
        int rc = -1;
        // With a hook (a fence to poll) the wait is cut into 3 ms slices, the hook between them; the whole wait is still 40 ms at most.
        while (true)
        {
            if (s_waitHook && !s_waitHook())
                s_waitHook = nullptr;
            uint64_t spent = Now() - w0;
            if (spent >= 40000)
                break;
            uint64_t left = 40000 - spent;
            OrbisKernelUseconds timeout = (OrbisKernelUseconds)(s_waitHook && left > 3000 ? 3000 : left);
            count = 0;
            rc = ((WaitEqueueFn)(void *)sceKernelWaitEqueue)(s_vbQueue, &ev, 1, &count, &timeout);
            if (rc == 0 && count > 0)
                break;
        }
        waitUs = Now() - w0;
        if (rc == 0 && count > 0)
        {
            vblankSeen = true;
            s_vbCount++;
            s_vbLastMs = NowMs();
        }
        else
        {
            timedOut = true; // a missed event falls back to the sleep
            s_vbTimeouts++;
        }
    }
    if (!vblankSeen && s_lastPresent && t1 - s_lastPresent < kFrameUs)
        sceKernelUsleep((unsigned)(kFrameUs - (t1 - s_lastPresent)));
    uint64_t tEnd = Now();
    s_lastPresent = tEnd;
    // Statistics.
    s_fsFrames++;
    s_fsSwapSum += t1 - t0;
    s_fsSwapMax = std::max<uint64_t>(s_fsSwapMax, t1 - t0);
    s_fsWaitSum += waitUs;
    s_fsWaitMax = std::max<uint64_t>(s_fsWaitMax, waitUs);
    s_fsImmediate += s_vbPacing && vblankSeen && waitUs < 1500;
    s_fsTimeouts += timedOut;
    uint64_t work = s_frameBeginUs && t0 > s_frameBeginUs && t0 - s_frameBeginUs < 1000000 ? t0 - s_frameBeginUs : t0 - tIn;
    s_fsWorkSum += work;
    s_fsWorkMax = std::max<uint64_t>(s_fsWorkMax, work);
    s_fsOver += work + (t1 - t0) > kRefreshUs + 100;
    if (continuing && s_frameAnimating && s_prevAnimating)
    {
        uint64_t period = tEnd - s_frameEndUs;
        s_fsPeriods++;
        s_fsPeriodSum += period;
        s_fsPeriodMax = std::max<uint64_t>(s_fsPeriodMax, period);
        // Refreshes that went by without a new frame (a 33 ms period is one missed).
        uint64_t shown = (period + kRefreshUs / 2) / kRefreshUs;
        s_fsMisses += shown > 1 ? shown - 1 : 0;
    }
    s_prevAnimating = s_frameAnimating;
    s_frameBeginUs = 0;
    s_frameEndUs = tEnd;
    if (tEnd - s_fsSince >= 1000000)
    {
        LogFrameStats(tEnd);
        s_fsSince = tEnd;
    }
}

// ---- vblank pacing (the whole UI) ----
bool GpuVblankStart()
{
    if (s_vbOk)
        return true;
    if (s_vbTried || !s_active)
        return false;
    s_vbTried = true;
    int opened = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, nullptr);
    LogFmt(LOG_INFO, "GPU: vblank: sceVideoOutOpen -> 0x%08X (Piglet has the display: a handle here may be refused)", (unsigned)opened);
    int rc = sceKernelCreateEqueue(&s_vbQueue, "fpkgi vblank");
    if (rc != 0)
    {
        LogFmt(LOG_WARN, "GPU: vblank: sceKernelCreateEqueue 0x%08X: timer pacing", (unsigned)rc);
        return false;
    }
    int candidates[3] = {opened >= 0 ? opened : -1, 1, 0};
    for (int i = 0; i < 3 && !s_vbOk; i++)
    {
        int h = candidates[i];
        if (h < 0 || (i > 0 && h == candidates[0]) || (i == 2 && h == candidates[1]))
            continue;
        OrbisVideoOutResolutionStatus res;
        memset(&res, 0, sizeof(res));
        int rs = sceVideoOutGetResolutionStatus(h, &res);
        int ra = ((VblankAddFn)(void *)sceVideoOutAddVblankEvent)(s_vbQueue, h, nullptr);
        LogFmt(LOG_INFO, "GPU: vblank: handle %d: resolution status 0x%08X, sceVideoOutAddVblankEvent 0x%08X", h, (unsigned)rs, (unsigned)ra);
        if (ra == 0)
        {
            s_vbHandle = h;
            s_vbOk = true;
        }
    }
    if (!s_vbOk)
    {
        sceKernelDeleteEqueue(s_vbQueue);
        s_vbQueue = 0;
        LogFmt(LOG_WARN, "GPU: vblank: no vblank event: the player's frames are paced by timer");
    }
    return s_vbOk;
}

bool GpuVblankActive()
{
    return s_vbPacing;
}

int64_t GpuVblankLastMs()
{
    return s_vbLastMs;
}

uint64_t GpuVblankCount()
{
    return s_vbCount;
}
