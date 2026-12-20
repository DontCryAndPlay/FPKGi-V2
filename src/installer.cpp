#include "installer.hpp"
#include "system.hpp"
#include "assets.hpp"
#include "config.hpp"
#include <unistd.h>
#include "log.hpp"
#include "i18n.hpp"
#include "util.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mutex>

#include <orbis/libkernel.h>

#define BGFT_HEAP_SIZE (1 * 1024 * 1024)

// Prototypes as the UnityOrbisBridge plugin used them (orbis_defs.hpp).
typedef int (*FnVoid)(void);
typedef int (*FnBgftInit)(struct bgft_init_params *);
typedef int (*FnTaskId)(int);
typedef int (*FnGetProgress)(int, SceBgftTaskProgress *);
typedef int (*FnRegisterEx)(struct bgft_download_param_ex *, int *);
typedef int (*FnRegister)(struct bgft_download_param *, int *);
typedef int (*FnExists)(const char *, int *);
typedef int (*FnStr)(const char *);
typedef int (*FnTitleFromPkg)(const char *, char *, int *);
typedef int (*FnInstallPkg)(const char *, void *);
typedef int (*FnInstallProgress)(const char *, unsigned int *);

static FnBgftInit sceBgftServiceInit;
static FnVoid sceBgftServiceTerm;
static FnTaskId sceBgftServiceDownloadStartTask;
static FnGetProgress sceBgftServiceDownloadGetProgress;
static FnRegisterEx sceBgftServiceIntDownloadRegisterTaskByStorageEx;
static FnRegister sceBgftServiceIntDebugDownloadRegisterPkg;
static FnVoid sceAppInstUtilInitialize;
static FnVoid sceAppInstUtilTerminate;
static FnExists sceAppInstUtilAppExists;
static FnStr sceAppInstUtilAppUnInstall;
static FnTitleFromPkg sceAppInstUtilGetTitleIdFromPkg;
static FnInstallPkg sceAppInstUtilAppInstallPkg;
static FnInstallProgress sceAppInstUtilGetInstallProgress;

static bool s_resolved = false;

template <typename T>
static void Resolve(int handle, const char *name, T &fn)
{
    void *addr = nullptr;
    int ret = handle >= 0 ? sceKernelDlsym(handle, name, &addr) : -1;
    fn = (T)addr;
    if (!addr)
        LogFmt(LOG_ERROR, "dlsym %s failed: 0x%08X", name, (unsigned)ret);
}

static void ResolveAll()
{
    if (s_resolved)
        return;
    s_resolved = true;

    int appInst = (int)sceKernelLoadStartModule("/system/common/lib/libSceAppInstUtil.sprx", 0, 0, 0, 0, 0);
    LogFmt(appInst >= 0 ? LOG_INFO : LOG_CRIT, "Load libSceAppInstUtil.sprx: 0x%08X", (unsigned)appInst);
    int bgft = (int)sceKernelLoadStartModule("/system/common/lib/libSceBgft.sprx", 0, 0, 0, 0, 0);
    LogFmt(bgft >= 0 ? LOG_INFO : LOG_CRIT, "Load libSceBgft.sprx: 0x%08X", (unsigned)bgft);

    Resolve(appInst, "sceAppInstUtilInitialize", sceAppInstUtilInitialize);
    Resolve(appInst, "sceAppInstUtilTerminate", sceAppInstUtilTerminate);
    Resolve(appInst, "sceAppInstUtilAppExists", sceAppInstUtilAppExists);
    Resolve(appInst, "sceAppInstUtilAppUnInstall", sceAppInstUtilAppUnInstall);
    Resolve(appInst, "sceAppInstUtilGetTitleIdFromPkg", sceAppInstUtilGetTitleIdFromPkg);
    Resolve(appInst, "sceAppInstUtilAppInstallPkg", sceAppInstUtilAppInstallPkg);
    Resolve(appInst, "sceAppInstUtilGetInstallProgress", sceAppInstUtilGetInstallProgress);

    Resolve(bgft, "sceBgftServiceInit", sceBgftServiceInit);
    Resolve(bgft, "sceBgftServiceTerm", sceBgftServiceTerm);
    Resolve(bgft, "sceBgftServiceDownloadStartTask", sceBgftServiceDownloadStartTask);
    Resolve(bgft, "sceBgftServiceDownloadGetProgress", sceBgftServiceDownloadGetProgress);
    Resolve(bgft, "sceBgftServiceIntDownloadRegisterTaskByStorageEx", sceBgftServiceIntDownloadRegisterTaskByStorageEx);
    Resolve(bgft, "sceBgftServiceIntDebugDownloadRegisterPkg", sceBgftServiceIntDebugDownloadRegisterPkg);
}

static bool s_appInstReady = false;
static bool s_bgftReady = false;
static bgft_init_params s_bgftParams;
static std::mutex s_installMutex;

static std::string s_linkPath; // hard link made for a BGFT retry, removed by InstallerDropLink

void InstallerDropLink()
{
    if (!s_linkPath.empty())
    {
        LogFmt(LOG_INFO, "Removing install link %s: %d", s_linkPath.c_str(), unlink(s_linkPath.c_str()));
        s_linkPath.clear();
    }
}

// Icon of the console's download entry when the catalog has no cover: our own assets/images/default_icon.png,
// copied once to a real path the system's downloader can read (the sandbox's /app0 isn't visible to it).
static std::string DefaultIcon()
{
    static std::string s_path;
    if (!s_path.empty())
        return s_path;
    const std::string &png = AssetData(ASSET_DEFAULT_ICON);
    std::string path = std::string(FPKGI_DIR) + "default_icon.png";
    if (png.empty())
        return "";
    if (FileSize(path) != (int64_t)png.size() && !WriteWholeFile(path, png))
    {
        LogFmt(LOG_WARN, "Default icon: can't write %s", path.c_str());
        return "";
    }
    s_path = path;
    return s_path;
}

void InstallerInit()
{
    ResolveAll();

    if (!s_appInstReady && sceAppInstUtilInitialize)
    {
        int ret = sceAppInstUtilInitialize();
        s_appInstReady = ret == 0;
        LogFmt(ret == 0 ? LOG_INFO : LOG_CRIT, "sceAppInstUtilInitialize: 0x%08X", ret);
    }

    if (!s_bgftReady && sceBgftServiceInit && sceBgftServiceDownloadStartTask && sceBgftServiceDownloadGetProgress)
    {
        memset(&s_bgftParams, 0, sizeof(s_bgftParams));
        s_bgftParams.heapSize = BGFT_HEAP_SIZE;
        s_bgftParams.heap = calloc(1, BGFT_HEAP_SIZE);
        if (!s_bgftParams.heap)
        {
            LogFmt(LOG_CRIT, "No memory for the BGFT heap.");
            return;
        }
        int ret = sceBgftServiceInit(&s_bgftParams);
        s_bgftReady = ret == 0;
        LogFmt(ret == 0 ? LOG_INFO : LOG_CRIT, "sceBgftServiceInit: 0x%08X", ret);
        if (!s_bgftReady)
        {
            free(s_bgftParams.heap);
            s_bgftParams.heap = nullptr;
        }
    }
}

bool InstallerReady()
{
    return s_appInstReady;
}

int AppInstAppExists(const char *titleId, int *exists)
{
    if (!s_appInstReady || !sceAppInstUtilAppExists)
        return -1;
    return sceAppInstUtilAppExists(titleId, exists);
}

void InstallerShutdown()
{
    if (s_bgftReady)
    {
        if (sceBgftServiceTerm)
            sceBgftServiceTerm();
        free(s_bgftParams.heap);
        s_bgftParams.heap = nullptr;
        s_bgftReady = false;
    }
    if (s_appInstReady)
    {
        if (sceAppInstUtilTerminate)
            sceAppInstUtilTerminate();
        s_appInstReady = false;
    }
}

bool IsValidPkgFile(const std::string &path)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    unsigned char magic[4] = {0};
    size_t n = fread(magic, 1, 4, f);
    fclose(f);
    return n == 4 && magic[0] == 0x7F && magic[1] == 'C' && magic[2] == 'N' && magic[3] == 'T';
}

static std::string Hex(int value)
{
    char buf[16];
    snprintf(buf, sizeof(buf), "0x%08X", (unsigned)value);
    return buf;
}

int InstallLocalPkg(const std::string &path, const std::string &name, const std::string &iconUrl,
                    int *taskId, std::string &message)
{
    std::lock_guard<std::mutex> lock(s_installMutex);
    *taskId = -1;

    int64_t size = FileSize(path);
    if (size <= 0)
    {
        message = "Package file not found";
        LogFmt(LOG_ERROR, "Install: %s doesn't exist.", path.c_str());
        return -1;
    }
    if (!IsValidPkgFile(path))
    {
        message = "The file isn't a valid package";
        LogFmt(LOG_ERROR, "Install: %s doesn't start with \\x7FCNT, refusing to install.", path.c_str());
        return -1;
    }

    InstallerInit();
    if (!s_bgftReady)
    {
        message = "The console's installer isn't available";
        return -1;
    }

    char titleId[16] = {0};
    int isApp = 0;
    int ret = s_appInstReady && sceAppInstUtilGetTitleIdFromPkg ? sceAppInstUtilGetTitleIdFromPkg(path.c_str(), titleId, &isApp) : -1;
    LogFmt(LOG_INFO, "sceAppInstUtilGetTitleIdFromPkg(%s): 0x%08X title_id=%s is_app=%d", path.c_str(), ret, titleId, isApp);

    // FPKGi 1.x asked sceAppInstUtilAppGetSize() for this and gave up when it failed (it does
    // for titles that aren't installed yet); the size of the file is what BGFT needs.
    std::string icon = iconUrl.empty() ? DefaultIcon() : iconUrl;

    struct bgft_download_param_ex params;
    memset(&params, 0, sizeof(params));
    params.param.user_id = 0;
    params.param.entitlement_type = 5;
    params.param.id = "";
    params.param.content_url = path.c_str();
    params.param.content_ex_url = "";
    params.param.content_name = name.c_str();
    params.param.icon_path = icon.c_str();
    params.param.sku_id = "";
    params.param.option = BGFT_TASK_OPTION_DISABLE_CDN_QUERY_PARAM;
    params.param.playgo_scenario_id = "0";
    params.param.release_date = "";
    params.param.package_type = "";
    params.param.package_sub_type = "";
    params.param.package_size = (unsigned long)size;
    params.slot = 0;

    int id = -1;
    bool uninstalled = false;
    int variant = 0;
    std::string &linkPath = s_linkPath;
    linkPath.clear();
    if (!sceBgftServiceIntDownloadRegisterTaskByStorageEx)
    {
        message = "The console's installer isn't available";
        return -1;
    }
    // Test: register with the root credentials. Set kRegisterAsOriginalCred to true to register
    // with the original (sandboxed) credentials instead, as UnityOrbisBridge does.
    const bool kRegisterAsOriginalCred = false;
    const bool switchedCred = kRegisterAsOriginalCred && RestoreOriginalCred();
    while (true)
    {
        ret = sceBgftServiceIntDownloadRegisterTaskByStorageEx(&params, &id);
        LogFmt(ret == 0 ? LOG_INFO : LOG_ERROR, "sceBgftServiceIntDownloadRegisterTaskByStorageEx(%s, %lld bytes): %s task_id=%d",
               name.c_str(), (long long)size, Hex(ret).c_str(), id);

        if ((ret == (int)0x80990088 || ret == (int)0x80990015) && !uninstalled && isApp && titleId[0] &&
            sceAppInstUtilAppUnInstall)
        {
            // Same recovery as the plugin, but only for a base application package: for a
            // patch or DLC the title id is the game's, and uninstalling it would delete the game.
            int un = sceAppInstUtilAppUnInstall(titleId);
            LogFmt(LOG_WARN, "Conflicting installation of [%s]; sceAppInstUtilAppUnInstall: %s", titleId, Hex(un).c_str());
            uninstalled = true;
            if (un == 0)
                continue;
        }
        // 0x80990061: retry with the local default icon, then with package type "PS4GD". (The path
        // is made plain by the task before installing and it still failed: the cause is unconfirmed.)
        if (ret == (int)0x80990061 && variant < 2)
        {
            variant++;
            if (variant == 1)
            {
                static std::string s_icon;
                s_icon = DefaultIcon();
                params.param.icon_path = s_icon.c_str();
                LogFmt(LOG_WARN, "BGFT retry %d: default icon", variant);
            }
            else
            {
                params.param.package_type = "PS4GD";
                LogFmt(LOG_WARN, "BGFT retry %d: package_type PS4GD", variant);
            }
            continue;
        }
        break;
    }
    if (switchedCred)
        ReturnToRootCred();

    if (ret == (int)0x80990086)
    {
        message = "Already queued in notifications: cancel it there and retry";
        return ret;
    }
    if (ret != 0)
    {
        message = TF("Couldn't start the install ({0})", {Hex(ret)});
        return ret;
    }

    ret = sceBgftServiceDownloadStartTask(id);
    LogFmt(ret == 0 ? LOG_INFO : LOG_ERROR, "sceBgftServiceDownloadStartTask(%d): %s", id, Hex(ret).c_str());
    if (ret != 0)
    {
        message = TF("Couldn't start the install ({0})", {Hex(ret)});
        return ret;
    }

    *taskId = id;
    message = "Installing";
    return 0;
}

int InstallViaAppInstUtil(const std::string &path, std::string &message)
{
    std::lock_guard<std::mutex> lock(s_installMutex);
    if (!IsValidPkgFile(path))
    {
        message = "The file isn't a valid package";
        return -1;
    }
    InstallerInit();
    if (!s_appInstReady || !sceAppInstUtilAppInstallPkg)
    {
        message = "The console's installer isn't available";
        return -1;
    }
    int64_t started = NowMs();
    int ret = sceAppInstUtilAppInstallPkg(path.c_str(), nullptr);
    LogFmt(ret == 0 ? LOG_INFO : LOG_ERROR, "sceAppInstUtilAppInstallPkg(%s): %s after %lld ms", path.c_str(),
           Hex(ret).c_str(), (long long)(NowMs() - started));
    message = ret == 0 ? std::string(T("Installing...")) : TF("Couldn't start the install ({0})", {Hex(ret)});
    return ret;
}

int AppInstGetProgress(const std::string &contentId, int *retOut)
{
    unsigned int progress = 0;
    int ret = contentId.empty() || !sceAppInstUtilGetInstallProgress ? -1
              : sceAppInstUtilGetInstallProgress(contentId.c_str(), &progress);
    if (retOut)
        *retOut = ret;
    if (ret != 0)
        return -1;
    return progress > 100 ? 100 : (int)progress;
}

int InstallWebPkg(const std::string &url, const std::string &name, const std::string &titleId,
                  const std::string &iconUrl, std::string &message)
{
    std::lock_guard<std::mutex> lock(s_installMutex);
    InstallerInit();
    if (!s_bgftReady)
    {
        message = "The console's installer isn't available";
        return -1;
    }

    std::string icon = iconUrl.empty() ? DefaultIcon() : iconUrl;
    struct bgft_download_param params;
    memset(&params, 0, sizeof(params));
    params.user_id = 0;
    params.entitlement_type = 5;
    params.id = "";
    params.content_url = url.c_str();
    params.content_ex_url = "";
    params.content_name = name.c_str();
    params.icon_path = icon.c_str();
    params.sku_id = "";
    params.option = BGFT_TASK_OPTION_DISABLE_CDN_QUERY_PARAM;
    params.playgo_scenario_id = "0";
    params.release_date = "";
    params.package_type = "";
    params.package_sub_type = "";
    params.package_size = 0;

    if (!sceBgftServiceIntDebugDownloadRegisterPkg)
    {
        message = "The console's installer isn't available";
        return -1;
    }
    int id = -1;
    int ret = sceBgftServiceIntDebugDownloadRegisterPkg(&params, &id);
    LogFmt(ret == 0 ? LOG_INFO : LOG_ERROR, "sceBgftServiceIntDebugDownloadRegisterPkg(%s): %s task_id=%d [%s]",
           name.c_str(), Hex(ret).c_str(), id, titleId.c_str());

    if (ret == (int)0x80F00633)
    {
        message = "Set NP Environment to SP-INT in Debug Settings";
        return ret;
    }
    if (ret == (int)0x80990086)
    {
        message = "Already queued in notifications: cancel it there and retry";
        return ret;
    }
    if (ret != 0)
    {
        message = TF("Couldn't send it to the console's downloads ({0})", {Hex(ret)});
        return ret;
    }

    ret = sceBgftServiceDownloadStartTask(id);
    LogFmt(ret == 0 ? LOG_INFO : LOG_ERROR, "sceBgftServiceDownloadStartTask(%d): %s", id, Hex(ret).c_str());
    if (ret != 0)
    {
        message = TF("Couldn't start the install ({0})", {Hex(ret)});
        return ret;
    }
    message = "Sent to the console's Downloads (see Notifications)";
    return 0;
}

InstallProgress InstallGetProgress(int taskId)
{
    InstallProgress result;
    SceBgftTaskProgress progress;
    memset(&progress, 0, sizeof(progress));
    if (!s_bgftReady)
    {
        result.ret = -1;
        return result;
    }
    result.ret = sceBgftServiceDownloadGetProgress(taskId, &progress);
    result.error = progress.error_result;
    result.transferred = progress.transferred;
    result.length = progress.length;
    result.restSec = progress.restSec;
    return result;
}
