#pragma once

#include <stdint.h>
#include <string>
#include <vector>

extern int32_t g_userId;

// Leaves the sandbox (sandbox.cpp), first thing in main; flushes the buffered log.
void EscapeSandbox();
// After SDL_Init: foreground user, network module, AppInstUtil + BGFT.
void InitSystem();

const char *GetFWVersion();     // raw version string, e.g. " 9.000.001"
double GetFWNumber();           // 9.00, 11.02...
bool IsFreeOfSandbox();
bool RestoreOriginalCred();
bool ReturnToRootCred();
void Notify(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

bool AppExists(const std::string &titleId);
// APP_VER of the installed app (patched version if a patch is installed), "" if unknown.
std::string InstalledAppVersion(const std::string &titleId);

struct DiskInfo
{
    std::string mount;
    std::string fsType;
    uint64_t total = 0;
    uint64_t free = 0;
    uint64_t bsize = 0, blocks = 0, bfree = 0; // raw statfs values, for the log
    int64_t bavail = 0;
};
// statfs (libkernel's _fstatfs, as the plugin's GetDiskInfo) of one mount point.
bool GetDiskInfo(const std::string &path, DiskInfo &out);
// One log line with the raw statfs numbers and the result.
std::string DiskInfoRaw(const DiskInfo &d);
// /user, /mnt/usb0-7 and /mnt/ext0-1 that are mounted.
std::vector<DiskInfo> ListDisks();

void ExitToSystem();
