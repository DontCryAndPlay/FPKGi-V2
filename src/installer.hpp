#pragma once

#include <stdint.h>
#include <string>

// Prototypes as used by the UnityOrbisBridge plugin (orbis_defs.hpp), which are known to work
// on hardware; the toolchain's Bgft.h uses 32-bit sizes, so it is deliberately not included.
enum bgft_task_option_t
{
    BGFT_TASK_OPTION_NONE = 0x0,
    BGFT_TASK_OPTION_DELETE_AFTER_UPLOAD = 0x1,
    BGFT_TASK_OPTION_INVISIBLE = 0x2,
    BGFT_TASK_OPTION_ENABLE_PLAYGO = 0x4,
    BGFT_TASK_OPTION_FORCE_UPDATE = 0x8,
    BGFT_TASK_OPTION_REMOTE = 0x10,
    BGFT_TASK_OPTION_COPY_CRASH_REPORT_FILES = 0x20,
    BGFT_TASK_OPTION_DISABLE_INSERT_POPUP = 0x40,
    BGFT_TASK_OPTION_DISABLE_CDN_QUERY_PARAM = 0x10000,
};

struct bgft_download_param
{
    int user_id;
    int entitlement_type;
    const char *id;
    const char *content_url;
    const char *content_ex_url;
    const char *content_name;
    const char *icon_path;
    const char *sku_id;
    enum bgft_task_option_t option;
    const char *playgo_scenario_id;
    const char *release_date;
    const char *package_type;
    const char *package_sub_type;
    unsigned long package_size;
};

struct bgft_download_param_ex
{
    struct bgft_download_param param;
    unsigned int slot;
};

struct bgft_init_params
{
    void *heap;
    size_t heapSize;
};

struct SceBgftTaskProgress
{
    unsigned int bits;
    int error_result;
    unsigned long length;
    unsigned long transferred;
    unsigned long lengthTotal;
    unsigned long transferredTotal;
    unsigned int numIndex;
    unsigned int numTotal;
    unsigned int restSec;
    unsigned int restSecTotal;
    int preparingPercent;
    int localCopyPercent;
};

// The AppInstUtil / BGFT entry points are resolved at run time (sceKernelLoadStartModule +
// sceKernelDlsym) instead of being linked, so the app still starts if a module can't load.

void InstallerInit();
// Removes the hard link a BGFT retry may have created (call when the install has finished).
void InstallerDropLink();
bool InstallerReady();
// sceAppInstUtilAppExists; returns its error code (-1 if unavailable).
int AppInstAppExists(const char *titleId, int *exists);
void InstallerShutdown();

// "\x7F" "CNT" at offset 0, i.e. a real PS4 package (and not an HTML error page).
bool IsValidPkgFile(const std::string &path);

// Registers a BGFT install of a local .pkg and starts it. Returns 0 and the task id on
// success, otherwise the error code. message gets a short human readable reason.
int InstallLocalPkg(const std::string &path, const std::string &name, const std::string &iconUrl,
                    int *taskId, std::string &message);

// Direct sceAppInstUtilAppInstallPkg (experimental "AppInstUtil" install method). Returns
// its error code; progress can then be polled with AppInstGetProgress(contentId).
int InstallViaAppInstUtil(const std::string &path, std::string &message);
// 0..100, or -1 when the call fails (no install in progress for that content id).
int AppInstGetProgress(const std::string &contentId, int *ret);

// BGFT web install (FPKGi's InstallWebPackage): the console downloads the URL itself.
int InstallWebPkg(const std::string &url, const std::string &name, const std::string &titleId,
                  const std::string &iconUrl, std::string &message);

struct InstallProgress
{
    int ret = 0;         // return of sceBgftServiceDownloadGetProgress
    int error = 0;       // error_result
    uint64_t transferred = 0;
    uint64_t length = 0;
    uint32_t restSec = 0;
};
InstallProgress InstallGetProgress(int taskId);
