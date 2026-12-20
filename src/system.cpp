#include "system.hpp"
#include "installer.hpp"
#include "log.hpp"
#include "sandbox.hpp"
#include "util.hpp"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include "kernel_statfs.hpp"

#include <orbis/libkernel.h>
#include <orbis/Sysmodule.h>
#include <orbis/UserService.h>
#include <orbis/SystemService.h>
#include <orbis/Net.h>


int32_t g_userId = -1;

static SandboxCred s_creds, s_rootCreds;
static bool s_brokeOut = false;
static bool s_haveCreds = false;
static bool s_credSwapped = false; // our root cred is set: put the original back at exit

bool IsFreeOfSandbox()
{
    if (s_brokeOut)
        return true;

    FILE *f = fopen("/user/.jailbreak", "w");
    if (!f)
        return false;
    fclose(f);
    remove("/user/.jailbreak");
    return true;
}

// Root credentials with init's prison and root directory (sandbox.cpp); PS5 is not supported by V2.
static void BreakFromSandbox()
{
    if (IsFreeOfSandbox())
    {
        LogFmt(LOG_INFO, "Already outside the sandbox.");
        s_brokeOut = true;
        return;
    }

    bool got = SandboxGetCred(s_creds);
    s_haveCreds = got;
    s_rootCreds = s_creds;
    bool root = got && SandboxMakeRoot(s_rootCreds);
    bool set = root && SandboxSetCred(s_rootCreds);
    s_credSwapped = set;
    s_brokeOut = IsFreeOfSandbox();
    LogFmt(s_brokeOut ? LOG_INFO : LOG_ERROR, "BreakFromSandbox: read cred %d (uid %u, authid 0x%llx), root cred %d, set %d, free=%d", got,
           s_creds.uid, (unsigned long long)s_creds.authId, root, set, s_brokeOut);
}

// Puts the process back on the credentials it had before BreakFromSandbox(). Used around the
// BGFT register call, which UnityOrbisBridge makes with the original cred. Pair with ReturnToRootCred().
bool RestoreOriginalCred()
{
    if (!s_haveCreds)
        return false;
    bool ok = SandboxSetCred(s_creds);
    LogFmt(ok ? LOG_INFO : LOG_ERROR, "RestoreOriginalCred: %s", ok ? "ok" : "failed");
    return ok;
}

bool ReturnToRootCred()
{
    if (!s_brokeOut)
        return false;
    bool ok = SandboxSetCred(s_rootCreds);
    LogFmt(ok ? LOG_INFO : LOG_ERROR, "ReturnToRootCred: %s", ok ? "ok" : "failed");
    return ok;
}

const char *GetFWVersion()
{
    static char versionString[32];
    if (versionString[0])
        return versionString;

    OrbisKernelSwVersion info;
    memset(&info, 0, sizeof(info));
    info.Size = sizeof(info);
    if (sceKernelGetSystemSwVersion(&info) < 0)
        return "00.00";

    strncpy(versionString, info.VersionString, sizeof(versionString) - 1);
    versionString[sizeof(versionString) - 1] = '\0';
    return versionString[0] ? versionString : "00.00";
}

static int Bcd(uint32_t v)
{
    return (int)(((v >> 4) & 0xF) * 10 + (v & 0xF));
}

double GetFWNumber()
{
    static double cached = -1.0;
    if (cached >= 0.0)
        return cached;

    OrbisKernelSwVersion info;
    memset(&info, 0, sizeof(info));
    info.Size = sizeof(info);
    if (sceKernelGetSystemSwVersion(&info) >= 0 && info.Version != 0)
    {
        // 0x06720001 -> 6.72, 0x11000001 -> 11.00 (BCD)
        cached = Bcd(info.Version >> 24) + Bcd(info.Version >> 16) / 100.0;
        return cached;
    }

    // Fallback: " 9.000.001" -> 9.00
    const char *s = GetFWVersion();
    while (*s == ' ' || *s == '0')
        s++;
    int major = atoi(s);
    const char *dot = strchr(s, '.');
    int minor = dot ? (int)strtol(std::string(dot + 1, dot[1] && dot[2] ? 2 : 1).c_str(), nullptr, 10) : 0;
    cached = major + minor / 100.0;
    return cached;
}

void Notify(const char *fmt, ...)
{
    char buf[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    // Resolved at run time so libSceSysUtil isn't a load-time dependency of the eboot.
    typedef void (*FnNotify)(int, const char *);
    static FnNotify notify = nullptr;
    static bool looked = false;
    if (!looked)
    {
        looked = true;
        int handle = (int)sceKernelLoadStartModule("/system/common/lib/libSceSysUtil.sprx", 0, 0, 0, 0, 0);
        void *addr = nullptr;
        if (handle >= 0)
            sceKernelDlsym(handle, "sceSysUtilSendSystemNotificationWithText", &addr);
        notify = (FnNotify)addr;
    }
    LogFmt(LOG_INFO, "Notify: %s", buf);
    if (notify)
        notify(222, buf);
}

void EscapeSandbox()
{
    LogStep("jailbreak (sandbox.cpp)");
    BreakFromSandbox();
    LogFlush();
}

void InitSystem()
{
    LogFmt(LOG_INFO, "FW %s (%.2f)", GetFWVersion(), GetFWNumber());

    // SDL's PS4 port runs sceUserServiceInitialize itself (and fails its joystick init if it was
    // already done), so only the foreground user is asked here, after SDL_Init.
    LogStep("user service");
    int ret = sceUserServiceGetForegroundUser(&g_userId);
    LogFmt(ret == 0 ? LOG_INFO : LOG_WARN, "sceUserServiceGetForegroundUser: 0x%08X user_id=0x%X", ret, g_userId);

    LogStep("network module");
    ret = (int)sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NET);
    LogFmt(ret == 0 ? LOG_DEBUG : LOG_WARN, "sceSysmoduleLoadModuleInternal(NET): 0x%08X", ret);
    ret = sceNetInit();
    LogFmt(ret == 0 ? LOG_DEBUG : LOG_WARN, "sceNetInit: 0x%08X", ret);

    LogStep("AppInstUtil + BGFT");
    InstallerInit();
}

bool AppExists(const std::string &titleId)
{
    if (titleId.size() < 9)
        return false;

    // Same check as the plugin's CheckIfAppExists(): a stat of the app folder. It runs while
    // drawing rows, so it must not go through sceAppInstUtilAppExists (an IPC call to the
    // system that the UI thread was seen hanging on).
    return DirExists("/user/app/" + titleId) || DirExists("/mnt/ext0/user/app/" + titleId);
}

static bool ReadSfoString(const std::string &path, const char *wanted, std::string &out)
{
    std::string data;
    if (!ReadWholeFile(path, data) || data.size() < 20 || memcmp(data.data(), "\0PSF", 4) != 0)
        return false;

    auto u32 = [&](size_t off) -> uint32_t {
        if (off + 4 > data.size())
            return 0;
        const unsigned char *p = (const unsigned char *)data.data() + off;
        return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
    };
    auto u16 = [&](size_t off) -> uint32_t {
        if (off + 2 > data.size())
            return 0;
        const unsigned char *p = (const unsigned char *)data.data() + off;
        return p[0] | (p[1] << 8);
    };

    uint32_t keyTable = u32(8), dataTable = u32(12), count = u32(16);
    for (uint32_t i = 0; i < count && i < 256; i++)
    {
        size_t entry = 20 + i * 16;
        if (entry + 16 > data.size())
            break;
        size_t keyOff = keyTable + u16(entry);
        uint32_t len = u32(entry + 4);
        size_t valOff = dataTable + u32(entry + 12);
        if (keyOff >= data.size() || valOff + len > data.size())
            continue;
        if (strcmp(data.c_str() + keyOff, wanted) == 0)
        {
            out.assign(data.data() + valOff, len);
            while (!out.empty() && out.back() == '\0')
                out.pop_back();
            return true;
        }
    }
    return false;
}

std::string InstalledAppVersion(const std::string &titleId)
{
    if (titleId.size() < 9)
        return "";
    std::string version;
    const char *roots[] = {"/system_data/priv/appmeta/", "/user/appmeta/"};
    for (const char *root : roots)
        if (ReadSfoString(std::string(root) + titleId + "/param.sfo", "APP_VER", version))
            return version;
    return "";
}

bool GetDiskInfo(const std::string &path, DiskInfo &out)
{
    static int (*kernelFstatfs)(int fd, KernelStatfs *buf) = nullptr;
    static bool looked = false;
    if (!looked)
    {
        looked = true;
        int libKernel = (int)sceKernelLoadStartModule("/system/common/lib/libkernel.sprx", 0, 0, 0, 0, 0);
        sceKernelDlsym(libKernel, "_fstatfs", (void **)&kernelFstatfs);
        if (!kernelFstatfs)
            LogFmt(LOG_WARN, "_fstatfs not found in libkernel: disk info unavailable.");
    }
    if (!kernelFstatfs)
        return false;

    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0)
        return false;
    KernelStatfs st;
    memset(&st, 0, sizeof(st));
    int ret = kernelFstatfs(fd, &st);
    close(fd);
    if (ret != 0 || st.f_blocks == 0)
        return false;

    out.mount = path;
    out.bsize = st.f_bsize;
    out.blocks = st.f_blocks;
    out.bfree = st.f_bfree;
    out.bavail = st.f_bavail;
    out.total = (uint64_t)st.f_blocks * st.f_bsize;
    out.free = (uint64_t)(st.f_bavail > 0 ? st.f_bavail : 0) * st.f_bsize;
    st.f_fstypename[sizeof(st.f_fstypename) - 1] = '\0';
    out.fsType = st.f_fstypename;
    return true;
}

std::string DiskInfoRaw(const DiskInfo &d)
{
    char b[200];
    snprintf(b, sizeof(b), "%s (%s): bsize %llu, blocks %llu, bfree %llu, bavail %lld -> free %.2f GB of %.2f GB", d.mount.c_str(),
             d.fsType.c_str(), (unsigned long long)d.bsize, (unsigned long long)d.blocks, (unsigned long long)d.bfree,
             (long long)d.bavail, d.free / 1e9, d.total / 1e9);
    return b;
}

std::vector<DiskInfo> ListDisks()
{
    std::vector<DiskInfo> disks;
    std::vector<std::string> paths = {"/user"};
    for (int i = 0; i < 8; i++)
        paths.push_back("/mnt/usb" + std::to_string(i));
    paths.push_back("/mnt/ext0");
    paths.push_back("/mnt/ext1");

    for (auto &p : paths)
    {
        if (p != "/user" && !DirExists(p))
            continue;
        DiskInfo info;
        if (GetDiskInfo(p, info))
            disks.push_back(info);
    }
    return disks;
}

void ExitToSystem()
{
    LogFmt(LOG_INFO, "Exiting.");
    InstallerShutdown();
    if (s_credSwapped)
        SandboxSetCred(s_creds); // the sandbox's own directories and prison back (their references balance again)
    sceSystemServiceLoadExec("exit", nullptr);
}
