// FPKGi V2: native (C++/SDL2) package installer for jailbroken PS4, based on FPKGi 1.10.
#include <stdio.h>
#include <exception>
#include <SDL2/SDL.h>
#include <unistd.h>
#include <orbis/libkernel.h>
#include <orbis/Sysmodule.h>
#include <orbis/SystemService.h>

#include "assets.hpp"
#include "config.hpp"
#include "threads.hpp"
#include "util.hpp"
#include "content.hpp"
#include "download.hpp"
#include "membench.hpp"
#include "display.hpp"
#include "gnm_video.hpp"
#include "gpu.hpp"
#include "render.hpp"
#include "i18n.hpp"
#include "log.hpp"
#include "portal.hpp"
#include "selfupdate.hpp"
#include "splash.hpp"
#include "system.hpp"
#include "tasks.hpp"
#include "tls.hpp"
#include "ui.hpp"

#define FRAME_WIDTH 1920
#define FRAME_HEIGHT 1080

// HTTPS (tls.hpp): the CA bundle copied out of the package to a path curl can open (/app0 is gone once out of the sandbox), and the
// hosts from the current config: GitHub, the portal and the update URL always verified, the opted-out catalogs' hosts not.
static std::string s_caFile;

static void WriteCaBundle()
{
    const std::string &pem = AssetData(ASSET_CA_BUNDLE);
    std::string path = std::string(FPKGI_DIR) + "cacert.pem", old;
    if (pem.empty() || ((FileSize(path) != (int64_t)pem.size() || !ReadAssetFile(path.c_str(), old) || old != pem) && !WriteWholeFile(path, pem)))
    {
        LogFmt(LOG_CRIT, "TLS: no CA bundle (%zu bytes, %s): HTTPS requests will fail their certificate checks", pem.size(), path.c_str());
        return;
    }
    s_caFile = path;
}

static TlsPolicy CurrentTlsPolicy()
{
    TlsPolicy p;
    p.caFile = s_caFile;
    p.protectedHosts = {"github.com", ".github.com", ".githubusercontent.com", UrlHost(SelfUpdateUrl())};
    if (!g_config.portalHost.empty())
        p.protectedHosts.push_back(UrlHost(g_config.portalHost));
    for (auto &key : g_config.insecureCatalogs)
        for (int k = 0; k < KIND_COUNT; k++)
            if (key == KindUrlKey(k) && !g_config.contentUrls[k].empty())
                p.insecureHosts.push_back(UrlHost(g_config.contentUrls[k]));
    return p;
}

static int Run()
{
    const int64_t startMs = NowMs(); // start-up timings: what the system splash covers
    // 1. Out of the sandbox first (as FPKGi 1.x): until then /data can't be written and the log
    //    is kept in memory (and sent to klog).
    LogStep("preload /app0 assets");
    PreloadAssets(); // /app0 is unreachable once the sandbox is left
    I18nPreload();

    EscapeSandbox();

    // Can we still write where FPKGi writes, from the main thread and from another thread?
    LogStep("filesystem + thread self-test");
    MkdirP("/user/data/FPKGi/");
    const char *probes[] = {"/data/FPKGi/.v2test", "/user/data/FPKGi/.v2test"};
    for (const char *p : probes)
    {
        FILE *f = fopen(p, "w");
        LogFmt(f ? LOG_INFO : LOG_ERROR, "Write test %s: %s", p, f ? "ok" : "FAILED");
        if (f)
        {
            fclose(f);
            unlink(p);
        }
    }
    ThreadHandle selfTest;
    if (StartJoinableThread(selfTest, "self-test", []() { LogFmt(LOG_INFO, "Thread self-test: logging from a thread works."); }))
        JoinThread(selfTest);

    LogStep("config");
    LoadConfig();
    WriteCaBundle();
    TlsSetPolicySource(CurrentTlsPolicy);
    LogSetFileEnabled(g_config.debugLog);
    StatSelfCheck(LOG_FILE);
    I18nSelect(g_config.language);

    // 2. Window as early as possible, so there is never a black screen.
    LogFmt(LOG_INFO, "Memory before SDL_Init: %s", LibcMemoryReport().c_str());
    // Our own VideoOut (three framebuffers, no wait for vsync on present) unless it fails or
    // download_options.txt says video=sdl; then SDL's video and window as before.
    LogStep("display");
    // "renderer": "gpu": Piglet (GLES2) owns the display instead; any failure falls back to the
    // CPU path below for this session. The system splash stays up until the app's own splash is on screen (below):
    // hiding it first showed ~0.5 s of black and a plain-colour frame (gpu.cpp hides it itself only if
    // eglGetDisplay refuses to work under it).
    bool gpu = false;
    if (g_config.renderer == "gpu" && !GpuPreviousStartFailed())
    {
        LogStep("GPU (Piglet)");
        int64_t t = NowMs();
        gpu = GpuInit(FRAME_WIDTH, FRAME_HEIGHT);
        LogFmt(LOG_INFO, "Start-up: GPU init %lld ms (from %lld ms after start), system splash still up", (long long)(NowMs() - t),
               (long long)(t - startMs));
        LogStep("display");
    }
    bool direct = gpu || (DownloadOptionString("video") != "sdl" && DisplayInit(FRAME_WIDTH, FRAME_HEIGHT));
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1"); // pad input even without a focused SDL window
    LogStep("SDL_Init");
    if (SDL_Init(direct ? SDL_INIT_JOYSTICK : (SDL_INIT_VIDEO | SDL_INIT_JOYSTICK)) != 0)
    {
        LogFmt(LOG_CRIT, "SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    LogFmt(LOG_INFO, "SDL_Init ok (%s), %d joystick(s)", direct ? (gpu ? "joystick only, Piglet display" : "joystick only, own VideoOut") : "video + joystick",
           SDL_NumJoysticks());
    SDL_Window *window = nullptr;
    if (!direct)
    {
        LogStep("SDL window + renderer");
        window = SDL_CreateWindow("FPKGi V2", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, FRAME_WIDTH, FRAME_HEIGHT, 0);
        if (!window)
        {
            LogFmt(LOG_CRIT, "SDL_CreateWindow failed: %s", SDL_GetError());
            return 1;
        }
        LogFmt(LOG_INFO, "SDL_CreateWindow ok");
    }
    SDL_Surface *windowSurface = FrameSurface(window);
    LogFmt(windowSurface ? LOG_INFO : LOG_CRIT, "Frame surface: %s %dx%d %s", windowSurface ? "ok" : SDL_GetError(),
           windowSurface ? windowSurface->w : 0, windowSurface ? windowSurface->h : 0,
           windowSurface ? SDL_GetPixelFormatName(windowSurface->format->format) : "");
    SDL_Renderer *renderer = windowSurface ? SDL_CreateSoftwareRenderer(windowSurface) : nullptr;
    if (!renderer)
    {
        LogFmt(LOG_CRIT, "SDL_CreateSoftwareRenderer failed: %s", SDL_GetError());
        return 1;
    }

    LogFmt(LOG_INFO, "SDL_CreateSoftwareRenderer ok");
    if (GpuDrawsUi())
        RenderUseGpu(renderer); // same UI code, its drawing calls go to GLES2 (render.cpp)
    LogFmt(LOG_INFO, "Memory after SDL video: %s", LibcMemoryReport().c_str());

    // Debug option only: the system allocator's memory turned out slow for the CPU in this process
    // (~200 MB/s copies), so musl + the per-thread cache is the default.
    if (DownloadOptionsWantSystemHeap())
    {
        char heapReport[256];
        LibcHeapInit(heapReport, sizeof(heapReport));
        LogFmt(LOG_INFO, "%s", heapReport);
        LogFmt(LOG_INFO, "Memory after the heap switch: %s", LibcMemoryReport().c_str());
    }
    else
        LogFmt(LOG_INFO, "heap: musl + per-thread cache");

    // Is heap memory as fast as .bss? If musl's large blocks are much slower and direct memory
    // isn't, blocks above 64 KB (piece buffers, curl buffers, textures) come from direct memory.
    // download_options.txt big_heap=direct|musl overrides the decision.
    {
        MemBenchResult bench = RunMemoryBenchmark();
        std::string choice = DownloadOptionString("big_heap");
        bool slow = bench.heapRead > 0 && bench.bssRead > 0 && bench.heapRead < bench.bssRead * 0.5;
        bool directFast = bench.directRead > bench.heapRead * 1.5;
        bool useDirect = choice == "direct" || (choice != "musl" && slow && directFast);
        LibcLargeBlocksFromDirectMemory(useDirect);
        LogFmt(LOG_INFO, "Large blocks (> 64 KB): %s (heap read %.0f MB/s, .bss %.0f, direct %.0f; big_heap=%s)",
               useDirect ? "direct memory" : "musl", bench.heapRead, bench.bssRead, bench.directRead,
               choice.empty() ? "auto" : choice.c_str());
    }
    LogStep("splash");
    SplashInit(window, renderer);
    // The font is already in memory, so the first frame can carry the text too: it has to match
    // sce_sys/pic0.png (the system's launch screen, a picture of this frame) pixel for pixel.
    SplashLoadFont();
    int64_t tSplash = NowMs();
    SplashShow("Starting...", 0.1); // the first frame presented, CPU or GPU: the real splash
    int64_t tShown = NowMs();
    int rc = sceSystemServiceHideSplashScreen(); // only now: system splash -> app splash, nothing in between
    LogFmt(LOG_INFO, "Start-up: first app frame (splash, %s) presented %lld ms after start (drawn in %lld ms); system splash hidden "
                     "right after it (0x%08X)",
           GpuActive() ? "GPU" : "CPU", (long long)(tShown - startMs), (long long)(tShown - tSplash), rc);
    GnmTestRun(renderer); // the trailer's GNM conversion set up (GPU renderer), and download_options.txt gnm_test=N (gnm_video.hpp)
    SplashShow("Starting system services...", 0.3);

    // 4. System services (after SDL: its PS4 port initialises the user service itself).
    InitSystem();
    SplashShow("Preparing network...", 0.6);

    LogStep("portal");
    PortalInit();
    // curl_global_init runs lazily on the first request (download.cpp).
    SplashShow("Loading content...", 0.8);

    // The first load happens here, before the UI and the cover threads exist.
    LogStep("catalog (splash)");
    SplashLoadCatalog();

    LogStep("task worker");
    TasksStart();
    LogFmt(LOG_INFO, "Task worker started");

    LogStep("UI");
    SplashDone();
    RunUi(window, renderer);
    LogStep("exit");
    GpuSessionEnded();

    if (TasksBusy())
    {
        TasksCancelAll();
        for (int i = 0; i < 50 && downloadActive.load(); i++)
            SDL_Delay(100);
    }

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;
    TcacheInit(); // per-thread cache in front of musl's allocator
    setvbuf(stdout, NULL, _IONBF, 0);
    RegisterCurrentThread("main");
    CaptureMainScheduling();
    LogInstallCrashHandlers();
    LogFmt(LOG_INFO, "==== FPKGi V2 2.00 starting ====");

    int ret = 1;
    try
    {
        ret = Run();
    }
    catch (const std::exception &e)
    {
        LogFmt(LOG_CRIT, "Unhandled exception during step \"%s\": %s", LogCurrentStep(), e.what());
    }
    catch (...)
    {
        LogFmt(LOG_CRIT, "Unhandled exception during step \"%s\"", LogCurrentStep());
    }
    if (ret != 0)
        LogFmt(LOG_CRIT, "Start-up failed during step \"%s\"", LogCurrentStep());
    LogFlush();
    ExitToSystem();
    return ret;
}
