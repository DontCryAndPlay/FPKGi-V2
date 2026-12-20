#include <SDL2/SDL.h>
// Host stand-ins for the console-only modules (system, installer, tasks, http, portal).
#include "../../src/content.hpp"
#include "../../src/gpu.hpp"
#include "../../src/install_paths.hpp"
#include "../../src/i18n.hpp"
#include "../../src/http.hpp"
#include "../../src/portal.hpp"
#include "../../src/selfupdate.hpp"
#include "../../src/config.hpp"
#include "../../src/download.hpp"
#include "../../src/uisound.hpp"
#include "../../src/system.hpp"
#include "../../src/tasks.hpp"
#include "../../src/util.hpp"

#include <time.h>
#include <unistd.h>

int32_t g_userId = 0x10000000;
void InitSystem() {}
const char *GetFWVersion() { return " 9.000.001"; }
double GetFWNumber() { return 9.00; }
bool IsFreeOfSandbox() { return true; }
void Notify(const char *, ...) {}
bool AppExists(const std::string &t) { return t == "CUSA03455" || t == "CUSA06407"; }
std::string InstalledAppVersion(const std::string &t) { return t == "CUSA06407" ? "10.05" : (t == "CUSA03455" ? "01.05" : ""); }
bool GetDiskInfo(const std::string &p, DiskInfo &d) { d.mount = p; d.fsType = "ufs"; d.total = 900000000000ULL; d.free = getenv("HOSTSMOKE_FREE_GB") ? strtoull(getenv("HOSTSMOKE_FREE_GB"), nullptr, 10) * 1000000000ULL : 250000000000ULL; return true; }
std::vector<DiskInfo> ListDisks()
{
    std::vector<DiskInfo> v(2);
    GetDiskInfo("/user", v[0]);
    v[1].mount = "/mnt/usb0"; v[1].fsType = "exfatfs"; v[1].total = 2000000000000ULL; v[1].free = 50000000000ULL;
    return v;
}
void ExitToSystem() {}

void TasksStart() {}
uint64_t TaskSpaceNeeded(const Item &item) { return SpaceNeededToDownload(item.size, 0); }
void TasksEnqueue(const Item &) {}
void TasksCancelCurrent() {}
void TasksCancelAll() {}
bool TasksBusy() { return true; }
bool TasksIsQueued(const std::string &url) { return url.find("CUSA05179") != std::string::npos || url.find("CUSA25359/Game") != std::string::npos; }
TaskStatus TasksGetStatus()
{
    TaskStatus s;
    s.active = true;
    s.phase = PHASE_DOWNLOADING;
    s.name = "Farming Simulator 22";
    s.url = "https://portal.example.com/token/f/pkg/CUSA25359/Game/Farming.Simulator.22_CUSA25359_v1.00_%5B9.00%5D_DUMPER.pkg";
    s.titleId = "CUSA25359";
    s.message = T("Downloading..."); // the real task translates its messages when it sets them
    s.coverUrl = "local";
    s.downloaded = 4200000000LL;
    s.total = 12769693696LL;
    s.speedBps = 61000000;
    s.connections = 8;
    s.queued = 3;
    s.upcoming = {"[DLC] AGI Pack", "[DLC] Antonio Carraro Pack", "[DLC] Kubota Pack"};
    s.done = 2;
    s.failed = 1;
    s.history = {"OK: 7 Days To Die - " + std::string(T("Ready to play")),
                 "Failed: House Flipper - " + TF("Not enough space: need {0}, free {1}", {"8.85 GB", "1.20 GB"})};
    return s;
}
std::string TaskPackagePath(const Item &i) { return "/tmp/" + i.titleId + ".pkg"; }
bool TaskPackageDownloaded(const Item &i) { return i.titleId == "CUSA02636"; }

// Covers: every URL gets the app icon so the cover pipeline (decode, scale, cache) runs.
// PlayStation Store answers recorded from the real API (tests/hostsmoke/store/<content id>.<locale>.json);
// other products get the store's "not available" answer.
static bool StoreStub(const std::string &url, std::string &out, const HttpOptions &o)
{
    size_t at = url.find("productId%22%3A%22");
    std::string id = at == std::string::npos ? "" : url.substr(at + 18, 36), locale;
    for (auto &h : o.headers)
        if (h.compare(0, 29, "x-psn-store-locale-override: ") == 0)
            locale = h.substr(29);
    usleep(300000);
    std::string kind = url.find("StarRating") != std::string::npos ? ".stars" : "";
    if (ReadWholeFile("/app/tests/hostsmoke/store/" + id + "." + locale + kind + ".json", out))
        return true;
    out = "{\"errors\":[{\"message\":\"Product not available\"}],\"data\":{\"productRetrieve\":null}}";
    return true;
}

bool HttpFetch(const std::string &url, std::string &out, const HttpOptions &o, long *code)
{
    if (code) *code = 200;
    if (url.find("/graphql/") != std::string::npos)
        return StoreStub(url, out, o);
    for (auto &h : o.headers)
        if (h.compare(0, 6, "Range:") == 0)
        {
            if (code) *code = 404; // package headers: none on the host
            return false;
        }
    if (url.size() > 11 && url.compare(url.size() - 11, 11, "/index.json") == 0)
        return ReadWholeFile(APP0_DIR "/tests/hostsmoke/store/index.json", out); // the metadata DB's filter index
    if (url.find(".json") != std::string::npos)
        return false;
    if (url.find("-fail.") != std::string::npos)
    {
        if (code) *code = 0; // an image host this console can't reach (screenshots: hidden, viewer falls back)
        return false;
    }
    usleep(20000);
    return ReadWholeFile(HOSTSMOKE_COVER, out);
}
bool HttpFetch(const std::string &url, std::string &out, const std::atomic<bool> *, long, size_t, long *code)
{
    HttpOptions o;
    return HttpFetch(url, out, o, code);
}
bool FetchContentJson(const std::string &, std::string &, long *code) { if (code) *code = 0; return false; }
std::string ProperFormatUrl(const std::string &url) { return url.empty() ? url : (url.find("://") == std::string::npos ? "http://" + url : url); }
bool IsValidUrl(const std::string &url) { return url.size() > 10; }
std::string UrlDecode(const std::string &s) { return s; }

void PortalInit() {}
std::string PortalHost() { return "portal.example.com"; }
bool PortalEnabled() { return true; }
bool PortalIsPortalUrl(const std::string &url) { return url.find(PortalHost()) != std::string::npos; }
std::string PortalJsonUrl(int) { return ""; }
std::string PortalUserAgent() { return "FPKGi/2.00 (FW 9.00)"; }
std::vector<std::string> PortalHeaders() { return {}; }
std::string PortalDeviceId() { return "0123456789abcdef0123456789abcdef"; }
std::string PortalErrorMessage(long, const std::string &) { return ""; }
void PortalSetStatus(const std::string &) {}
std::string PortalStatus() { return std::string(T("Portal: console pending approval")) + ": ABCD1234"; }
std::string PortalStablePath(const std::string &) { return ""; }

std::string SelfUpdateUrl() { return g_config.updateUrl.empty() ? std::string(SELF_UPDATE_DEFAULT_URL) : g_config.updateUrl; }
void StartSelfUpdateCheck(bool) {}
bool SelfUpdateTake(UpdateManifest &, std::string &) { return false; }
extern "C" int sceKernelInstallExceptionHandler(int, void (*)(int, void *)) { return 0; }
uintptr_t LibcHeapLockOwner() { return 0; }
uintptr_t LibcFileLockOwner() { return 0; }
unsigned long LibcHeapLockCount() { return 0; }
unsigned long LibcHeapLockContended() { return 0; }
bool DownloadUiIdle() { return false; }
void UiSoundPlay(UiSound) {} // no audio on the host
void UiSoundSetMuted(bool) {}
std::string DownloadOptionString(const char *) { return ""; } // render.cpp reads options (zero-copy fences): defaults on the host
SDL_Surface *FrameSurface(SDL_Window *w) { return SDL_GetWindowSurface(w); }
bool HostGpuOn();
void HostGpuPresent(SDL_Window *window);
void PresentFrame(SDL_Window *w)
{
    if (HostGpuOn())
        HostGpuPresent(w);
    SDL_UpdateWindowSurface(w);
}
bool DisplayActive() { return false; }
void GpuFrameBegin() {}
void GpuFrameAnimating(bool) {}
void GpuSetWaitHook(bool (*)()) {}
bool GpuVblankActive() { return false; }
int64_t GpuVblankLastMs() { return 0; }
uint64_t GpuVblankCount() { return 0; }
bool GpuFailedLastTime() { return getenv("HOSTSMOKE_GPU_LAST") != nullptr; }
std::string GpuFallbackReason() { const char *e = getenv("HOSTSMOKE_GPU_FAIL"); return e ? e : ""; }
bool PadDirectLeftStick(int *, int *) { return false; }
bool ImeDialogOpen(const std::string &, const std::string &, int) { return false; } // the built-in keyboard on the host
int ImeDialogPoll(std::string &) { return -1; }
