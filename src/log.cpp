#include "log.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <signal.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <mutex>
#include <string>
#include <orbis/libkernel.h>
#include <stdint.h>
#include "threads.hpp"

static const char *kPrefixes[] = {"[DEBUG]", "[INFO]", "[WARNING]", "[ERROR]", "[CRITICAL]"};
static std::mutex s_logMutex;

// Inside the sandbox /data can't be opened: lines are kept here and written out as soon as
// the file opens (after the jailbreak).
static std::string s_pending;
static bool s_fileOk = false;
static const size_t kMaxPending = 256 * 1024;
static const long kRotateBytes = 4L * 1024 * 1024;

// -1: config not read yet (lines are held), 0: debug mode off (nothing is written), 1: on.
#ifdef HOST_SMOKE
static volatile int s_fileMode = 1;
#else
static volatile int s_fileMode = -1;
#endif

static char s_step[96] = "start";

extern "C" int sceKernelInstallExceptionHandler(int signum, void (*handler)(int signum, void *context));

static void OpenCrashFd();

static bool AppendToFile(const std::string &text)
{
    FILE *f = fopen(LOG_FILE, "a");
    if (!f)
        return false;
    bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    fclose(f);
    return ok;
}

void LogFmt(int level, const char *fmt, ...)
{
    if (level < 0 || level > 4)
        level = 0;

    char message[4096];
    va_list args;
    va_start(args, fmt);
    vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);

    // Under the log mutex: musl's time-zone state is only locked when it thinks there are threads,
    // and it never does with libkernel threads (see libc_locks.cpp).
    std::lock_guard<std::mutex> lock(s_logMutex);
    time_t now = time(nullptr);
    struct tm local;
    char stamp[64];
    if (localtime_r(&now, &local))
        strftime(stamp, sizeof(stamp), "%m/%d/%Y @ %I:%M:%S%p", &local);
    else
        strcpy(stamp, "00/00/0000 @ 00:00:00AM");

    char line[4200];
    snprintf(line, sizeof(line), "[FPKGiV2] %s %s\n", kPrefixes[level], message);
    sceKernelDebugOutText(0, line); // klog (GoldHEN klog server), works inside the sandbox
    fputs(line, stderr);

    std::string entry = std::string(stamp) + " " + kPrefixes[level] + " " + message + "\n";
    if (s_fileMode == 0)
        return;
    if (s_fileMode < 0)
    {
        if (s_pending.size() < kMaxPending)
            s_pending += entry;
        return;
    }
    if (s_fileOk)
    {
        if (AppendToFile(entry))
            return;
        s_fileOk = false;
    }
    std::string all = s_pending + entry;
    if (AppendToFile(all))
    {
        s_pending.clear();
        s_fileOk = true;
        OpenCrashFd();
        return;
    }
    if (s_pending.size() < kMaxPending)
        s_pending += entry;
}

void LogFlush()
{
    std::lock_guard<std::mutex> lock(s_logMutex);
    if (s_fileMode != 1 || s_pending.empty())
        return;
    if (AppendToFile(s_pending))
    {
        s_pending.clear();
        s_fileOk = true;
    }
    if (s_fileOk)
        OpenCrashFd();
}

void LogStep(const char *step)
{
    {
        std::lock_guard<std::mutex> lock(s_logMutex);
        strncpy(s_step, step, sizeof(s_step) - 1);
        s_step[sizeof(s_step) - 1] = '\0';
    }
    LogFmt(LOG_INFO, "Step: %s", step);
}

const char *LogCurrentStep()
{
    return s_step;
}

// Fatal signal: write the last step with plain syscalls (no locks, no malloc) and die.
static void CrashHandler(int sig)
{
    char line[200];
    int n = snprintf(line, sizeof(line), "[CRITICAL] FPKGi V2 crashed: signal %d during step \"%s\"\n", sig, s_step);
    if (n > 0)
    {
        sceKernelDebugOutText(0, line);
        int fd = open(LOG_FILE, O_WRONLY | O_CREAT | O_APPEND, 0666);
        if (fd >= 0)
        {
            if (!s_pending.empty())
                (void)!write(fd, s_pending.data(), s_pending.size());
            (void)!write(fd, line, (size_t)n);
            close(fd);
        }
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

// Descriptor kept open for the crash handler, opened as soon as the log file works: opening
// files from inside the exception handler didn't produce anything on console.
static volatile int s_crashFd = -1;

static void OpenCrashFd()
{
    if (s_crashFd >= 0)
        return;
    int fd = sceKernelOpen(LOG_FILE, 0x0001 | 0x0008 | 0x0200, 0666); // O_WRONLY | O_APPEND | O_CREAT
    char msg[96];
    snprintf(msg, sizeof(msg), "[FPKGiV2] crash log fd: %d (0x%08X)\n", fd, (unsigned)fd);
    sceKernelDebugOutText(0, msg);
    if (fd >= 0)
        s_crashFd = fd;
}

// Plain-syscall write (no locks, no malloc, no stdio). Reports each result to klog.
static void CrashWrite(const char *text, size_t length)
{
    char msg[128];
    if (s_fileMode != 1)
        return; // debug mode off: the crash only goes to klog
    int fd = s_crashFd;
    if (fd < 0)
    {
        fd = sceKernelOpen(LOG_FILE, 0x0001 | 0x0008 | 0x0200, 0666);
        snprintf(msg, sizeof(msg), "[FPKGiV2] crash handler: open " LOG_FILE " -> 0x%08X\n", (unsigned)fd);
        sceKernelDebugOutText(0, msg);
        if (fd < 0)
            return;
        s_crashFd = fd;
        if (!s_pending.empty())
            sceKernelWrite(fd, s_pending.data(), s_pending.size());
    }
    long w = (long)sceKernelWrite(fd, text, length);
    int f = sceKernelFsync(fd);
    snprintf(msg, sizeof(msg), "[FPKGiV2] crash handler: write %zu -> %ld, fsync 0x%08X\n", length, w, (unsigned)f);
    sceKernelDebugOutText(0, msg);
}

static void CrashOut(const char *text, size_t length)
{
    sceKernelDebugOutText(0, text);
    CrashWrite(text, length);
}

// libkernel's exception hook (what GoldHEN plugins use); musl's signal() may not reach the kernel.
// The context layout isn't documented for this hook, so its first 64 qwords are dumped raw and
// those that look like code addresses (near &LogFmt, i.e. inside the eboot) are listed apart:
// address in build/fpkgi-v2.elf = value - LogFmt + (nm build/fpkgi-v2.elf | grep LogFmt).
static char s_crashBuf[4096];
extern "C" char __text_start[]; // link.x: start of .text (eboot base)
#ifdef HOST_SMOKE
char __text_start[1];
#endif
static const uint64_t kTextStartElf = 0; // __text_start in build/fpkgi-v2.elf (nm): ELF addr = runtime - base

static void KernelExceptionHandler(int sig, void *context)
{
    static volatile int entered = 0;
    if (entered++)
        _exit(1);
    char *buf = s_crashBuf;
    size_t cap = sizeof(s_crashBuf);
    int n = snprintf(buf, cap, "[CRITICAL] FPKGi V2 crashed (exception %d) during step \"%s\" in thread \"%s\" [klog]\n", sig, s_step,
                     CurrentThreadName());
    CrashOut(buf, (size_t)n);

    uintptr_t anchor = (uintptr_t)&LogFmt;
    uintptr_t base = (uintptr_t)__text_start; // ELF vaddr = runtime address - base + textStartElf
    n = snprintf(buf, cap, "[CRITICAL] LogFmt=0x%llx text_start=0x%llx context=%p\n", (unsigned long long)anchor,
                 (unsigned long long)base, context);
    CrashOut(buf, (size_t)n);
    if (context)
    {
        // In this hook the FreeBSD mcontext starts at ctx[8]: trapno [24], addr [25], err [27], rip [28], rsp [31].
        const uint64_t *mc = (const uint64_t *)context;
        uint64_t rip = mc[28], rsp = mc[31];
        n = snprintf(buf, cap,
                     "[CRITICAL] rip=0x%llx (ELF 0x%llx, LogFmt%+lld) rsp=0x%llx addr=0x%llx err=0x%llx trapno=%llu\n",
                     (unsigned long long)rip, (unsigned long long)(rip - base + kTextStartElf), (long long)(rip - anchor),
                     (unsigned long long)rsp, (unsigned long long)mc[25], (unsigned long long)mc[27],
                     (unsigned long long)(mc[24] & 0xFFFFFFFF));
        CrashOut(buf, (size_t)n);
        // Return addresses on the stack that point into the eboot (a rough backtrace).
        n = snprintf(buf, cap, "[CRITICAL] stack code ptrs (ELF):");
        const uint64_t *sp = (const uint64_t *)rsp;
        uintptr_t textEnd = base + 0x2000000;
        int found = 0;
        for (int i = 0; sp && i < 256 && found < 16; i++)
        {
            uint64_t v = sp[i];
            if (v > base && v < textEnd)
            {
                n += snprintf(buf + n, cap - n, " 0x%llx", (unsigned long long)(v - base + kTextStartElf));
                found++;
            }
        }
        n += snprintf(buf + n, cap - n, "\n");
        CrashOut(buf, (size_t)n);

        const uint64_t *q = (const uint64_t *)context;
        n = 0;
        for (int i = 0; i < 64; i++)
        {
            n += snprintf(buf + n, cap - n, "%s%02d:%016llx%s", i % 4 == 0 ? "[CRITICAL] ctx " : "", i, (unsigned long long)q[i],
                          i % 4 == 3 ? "\n" : " ");
        }
        CrashOut(buf, (size_t)n);
        n = snprintf(buf, cap, "[CRITICAL] code-like:");
        for (int i = 0; i < 64; i++)
        {
            uint64_t v = q[i];
            if (v + 0x2000000 > anchor && v < anchor + 0x2000000)
                n += snprintf(buf + n, cap - n, " [%d]=%+lld", i, (long long)(v - anchor));
        }
        n += snprintf(buf + n, cap - n, " (offsets from LogFmt)\n");
        CrashOut(buf, (size_t)n);
    }
    _exit(1);
}

void LogInstallCrashHandlers()
{
    // 4 SIGILL, 6 SIGABRT, 8 SIGFPE, 10 SIGBUS (FreeBSD numbering), 11 SIGSEGV
    const int sigs[] = {4, 6, 8, 10, 11};
    for (int s : sigs)
        signal(s, CrashHandler);
    // A write to a socket the server closed must not kill the process silently (SIGPIPE's default
    // action ends it without any handler; MSG_NOSIGNAL in this toolchain is Linux's value).
    void (*prev)(int) = signal(13, SIG_IGN); // SIGPIPE
    char pipeMsg[96];
    snprintf(pipeMsg, sizeof(pipeMsg), "[FPKGiV2] signal(SIGPIPE, SIG_IGN): %s\n", prev == SIG_ERR ? "failed" : "ok");
    sceKernelDebugOutText(0, pipeMsg);
    int a = sceKernelInstallExceptionHandler(11, KernelExceptionHandler); // SIGSEGV
    int b = sceKernelInstallExceptionHandler(10, KernelExceptionHandler); // SIGBUS
    int c = sceKernelInstallExceptionHandler(4, KernelExceptionHandler);  // SIGILL
    char msg[128];
    snprintf(msg, sizeof(msg), "[FPKGiV2] sceKernelInstallExceptionHandler: 0x%08X 0x%08X 0x%08X\n", (unsigned)a, (unsigned)b, (unsigned)c);
    sceKernelDebugOutText(0, msg);
}

// Size through fseek/ftell: the toolchain's struct stat doesn't match libkernel's (see STATUS.md).
static long LogFileSize()
{
    FILE *f = fopen(LOG_FILE, "rb");
    if (!f)
        return -1;
    long size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    fclose(f);
    return size;
}

void LogSetFileEnabled(bool on)
{
#ifdef HOST_SMOKE
    (void)on;
#else
    std::lock_guard<std::mutex> lock(s_logMutex);
    s_fileMode = on ? 1 : 0;
    if (!on)
    {
        s_pending.clear();
        s_fileOk = false;
        if (s_crashFd >= 0)
        {
            sceKernelClose(s_crashFd);
            s_crashFd = -1;
        }
        return;
    }
    mkdir("/data/FPKGi", 0777);
    if (LogFileSize() > kRotateBytes)
    {
        if (s_crashFd >= 0)
        {
            sceKernelClose(s_crashFd);
            s_crashFd = -1;
        }
        rename(LOG_FILE, LOG_FILE_OLD);
    }
    if (AppendToFile(s_pending))
    {
        s_pending.clear();
        s_fileOk = true;
        OpenCrashFd();
    }
#endif
}

bool LogFileEnabled()
{
    return s_fileMode == 1;
}
