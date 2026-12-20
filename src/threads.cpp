#include "threads.hpp"
#include "log.hpp"

#include <string.h>
#include <string>
#include <atomic>
#ifndef HOST_SMOKE
#include <orbis/libkernel.h>
#endif

namespace
{
struct ThreadStart
{
    std::string name;
    std::function<void()> fn;
};

// Fixed table (no locks, no malloc) so the crash handler can name the faulting thread.
// Slots are freed when a thread ends (downloads start 8 threads each time).
const int kMaxNamed = 64;
std::atomic<pthread_t> s_ids[kMaxNamed];
std::atomic<int> s_claimed[kMaxNamed];
char s_names[kMaxNamed][32];
int s_nameIdx[kMaxNamed];

// Distinct thread names, for the allocation counters (kAllocNameSlots - 1 at most).
char s_distinct[kAllocNameSlots - 1][32];
std::atomic<int> s_distinctCount(0);
std::atomic<int> s_distinctLock(0);

int NameIndex(const char *name)
{
    while (s_distinctLock.exchange(1, std::memory_order_acquire))
        ;
    int n = s_distinctCount.load();
    int found = -1;
    for (int i = 0; i < n && found < 0; i++)
        if (strncmp(s_distinct[i], name, sizeof(s_distinct[i]) - 1) == 0)
            found = i;
    if (found < 0 && n < kAllocNameSlots - 1)
    {
        strncpy(s_distinct[n], name, sizeof(s_distinct[n]) - 1);
        s_distinctCount.store(n + 1);
        found = n;
    }
    s_distinctLock.store(0, std::memory_order_release);
    return found;
}
const int s_named = kMaxNamed; // slots scanned

} // namespace

void RegisterCurrentThread(const char *name)
{
    for (int i = 0; i < kMaxNamed; i++)
    {
        int expected = 0;
        if (s_claimed[i].compare_exchange_strong(expected, 1))
        {
            strncpy(s_names[i], name, sizeof(s_names[i]) - 1);
            s_names[i][sizeof(s_names[i]) - 1] = '\0';
            s_nameIdx[i] = NameIndex(name);
            s_ids[i].store(pthread_self());
            return;
        }
    }
}

static void UnregisterCurrentThread()
{
    pthread_t self = pthread_self();
    for (int i = 0; i < kMaxNamed; i++)
        if (s_claimed[i].load() && s_ids[i].load() == self)
        {
            s_ids[i].store(pthread_t());
            s_claimed[i].store(0);
            return;
        }
}

// Scheduling: libkernel threads don't necessarily inherit the main thread's CPU mask and priority
// (downloads ran at ~12 MB/s against 80-120 MB/s in the 1.x PRX). Each thread logs its own, and
// gets the main thread's when its mask is a single core or differs from it.
static uint64_t s_mainAffinity = 0;
#ifndef HOST_SMOKE
static OrbisPthread s_mainThread;
#endif
static int s_mainPrio = 0;

#ifndef HOST_SMOKE
typedef int (*GetAffinityFn)(OrbisPthread, uint64_t *);
typedef int (*SetAffinityFn)(OrbisPthread, uint64_t);

static int GetAffinity(uint64_t *mask)
{
    *mask = 0;
    return ((GetAffinityFn)(void *)scePthreadGetaffinity)(scePthreadSelf(), mask);
}

static int SetAffinity(uint64_t mask)
{
    return ((SetAffinityFn)(void *)scePthreadSetaffinity)(scePthreadSelf(), mask);
}

static int PopCount(uint64_t v)
{
    int n = 0;
    for (; v; v &= v - 1)
        n++;
    return n;
}
#endif

void CaptureMainScheduling()
{
#ifndef HOST_SMOKE
    s_mainThread = scePthreadSelf();
    int a = GetAffinity(&s_mainAffinity);
    int p = scePthreadGetprio(scePthreadSelf(), &s_mainPrio);
    LogFmt(LOG_INFO, "Main thread: affinity 0x%llX (rc 0x%08X), priority %d (rc 0x%08X), cpu mode %d",
           (unsigned long long)s_mainAffinity, (unsigned)a, s_mainPrio, (unsigned)p, sceKernelGetCpumode());
    // The UI thread above the workers (PS4: lower number = higher priority, 256..767, default 700),
    // so 8 download connections can't starve drawing. Other threads keep the original priority.
    int uiPrio = s_mainPrio > 256 + 100 ? s_mainPrio - 100 : s_mainPrio;
    int rc = scePthreadSetprio(scePthreadSelf(), uiPrio);
    int now = 0;
    scePthreadGetprio(scePthreadSelf(), &now);
    LogFmt(LOG_INFO, "Main thread priority %d -> %d (rc 0x%08X)", s_mainPrio, now, (unsigned)rc);
#endif
}

static void ApplyScheduling(const char *name)
{
#ifndef HOST_SMOKE
    uint64_t mask = 0;
    int prio = 0;
    GetAffinity(&mask);
    scePthreadGetprio(scePthreadSelf(), &prio);
    uint64_t want = mask;
    if (PopCount(mask) <= 1 || (s_mainAffinity && mask != s_mainAffinity))
        want = PopCount(s_mainAffinity) > 1 ? s_mainAffinity : 0x3F;
    int setA = want != mask ? SetAffinity(want) : 0;
    // Background helpers keep their priority; the rest runs like main.
    bool background = strcmp(name, "cover") == 0 || strcmp(name, "ui watchdog") == 0;
    int setP = 0;
    if (!background && s_mainPrio && prio != s_mainPrio)
        setP = scePthreadSetprio(scePthreadSelf(), s_mainPrio);
    uint64_t now = 0;
    GetAffinity(&now);
    int nowPrio = 0;
    scePthreadGetprio(scePthreadSelf(), &nowPrio);
    LogFmt(LOG_DEBUG, "Thread \"%s\": affinity 0x%llX -> 0x%llX (rc 0x%08X), priority %d -> %d (rc 0x%08X)", name,
           (unsigned long long)mask, (unsigned long long)now, (unsigned)setA, prio, nowPrio, (unsigned)setP);
#else
    (void)name;
#endif
}

namespace
{

void *ThreadEntry(void *arg)
{
    ThreadStart *start = static_cast<ThreadStart *>(arg);
    RegisterCurrentThread(start->name.c_str());
    ApplyScheduling(start->name.c_str());
    LogFmt(LOG_DEBUG, "Thread \"%s\" running.", start->name.c_str());
    start->fn();
    LogFmt(LOG_DEBUG, "Thread \"%s\" finished.", start->name.c_str());
    delete start;
    UnregisterCurrentThread();
    return nullptr;
}

bool Create(pthread_t *id, const char *name, std::function<void()> fn, size_t stackBytes, bool detached)
{
    ThreadStart *start = new ThreadStart{name, fn};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stackBytes);
    if (detached)
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    LogFmt(LOG_DEBUG, "Creating thread \"%s\" (stack %zu KB)...", name, stackBytes / 1024);
    int ret = pthread_create(id, &attr, ThreadEntry, start);
    pthread_attr_destroy(&attr);
    if (ret != 0)
    {
        LogFmt(LOG_CRIT, "pthread_create(\"%s\") failed: %d (%s)", name, ret, strerror(ret));
        delete start;
        return false;
    }
    LogFmt(LOG_DEBUG, "Thread \"%s\" created.", name);
    return true;
}
} // namespace

bool StartThread(const char *name, std::function<void()> fn, size_t stackBytes)
{
    pthread_t id;
    return Create(&id, name, fn, stackBytes, true);
}

bool StartJoinableThread(ThreadHandle &handle, const char *name, std::function<void()> fn, size_t stackBytes)
{
    handle.valid = Create(&handle.id, name, fn, stackBytes, false);
    return handle.valid;
}

void JoinThread(ThreadHandle &handle)
{
    if (handle.valid)
        pthread_join(handle.id, nullptr);
    handle.valid = false;
}

const char *CurrentThreadName()
{
    pthread_t self = pthread_self();
    int n = s_named;
    for (int i = n - 1; i >= 0; i--)
        if (s_ids[i].load() == self)
            return s_names[i];
    return "unregistered (SDL/curl/system thread?)";
}

const char *ThreadNameOf(uintptr_t id)
{
    if (id == 0)
        return "-";
    int n = s_named;
    for (int i = n - 1; i >= 0; i--)
        if ((uintptr_t)s_ids[i].load() == id)
            return s_names[i];
    return "unregistered";
}

int CurrentThreadNameIndex()
{
    pthread_t self = pthread_self();
    for (int i = 0; i < kMaxNamed; i++)
        if (s_ids[i].load(std::memory_order_relaxed) == self && s_claimed[i].load(std::memory_order_relaxed))
            return s_nameIdx[i];
    return -1;
}

const char *ThreadNameByIndex(int i)
{
    return i >= 0 && i < s_distinctCount.load() ? s_distinct[i] : "";
}

void SetUiThreadPriority(int prio)
{
#ifndef HOST_SMOKE
    int rc = scePthreadSetprio(s_mainThread, prio);
    int now = 0;
    scePthreadGetprio(s_mainThread, &now);
    LogFmt(LOG_INFO, "UI thread priority -> %d (rc 0x%08X)", now, (unsigned)rc);
#else
    (void)prio;
#endif
}
