// Locks around the toolchain's musl allocator and stdio open-file list.
//
// musl only locks malloc/free (and __lock users such as the open-file list) when
// libc.threads_minus_1 != 0, and only its own pthread_create raises it. On PS4 threads come from
// libkernel's pthread_create, so that counter stays 0 forever (nothing in the eboot writes it) and
// malloc runs unlocked while the UI, the cover thread, the task worker, curl and SDL allocate at
// the same time: heap corruption (crashes in alloc_rev, SIGBUS/SIGSEGV in random places).
//
// The Makefile links with --wrap for these symbols, so every caller (our code, libc++, SDL, curl,
// polarssl, the rest of musl) goes through the wrappers below.
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "threads.hpp"
#include "membench.hpp"
#include <atomic>
#include <pthread.h>
#include <string>
#include <sys/types.h>
#include <orbis/libkernel.h>

namespace
{
// Recursive (musl's calloc/realloc/fopen call wrapped functions again on the same thread), on a
// libkernel mutex: a sleeping lock. The first version spun with scePthreadYield, which never lets a
// lower-priority holder run on the same core: with the 8 download connections starting at once the
// heap lock got stuck and every thread (log, watchdog included) froze behind it.
// PTHREAD_MUTEX_INITIALIZER (zero) is initialised lazily by libkernel with its own allocator.
class SpinLock
{
public:
    void Lock()
    {
        uintptr_t self = (uintptr_t)pthread_self(); // same id as threads.cpp registers
        if (m_owner.load(std::memory_order_acquire) == self)
        {
            m_depth++;
            return;
        }
        if (pthread_mutex_trylock(&m_mutex) != 0)
        {
            m_contended.fetch_add(1, std::memory_order_relaxed);
            pthread_mutex_lock(&m_mutex);
        }
        m_owner.store(self, std::memory_order_release);
        m_depth = 1;
        m_acquired.fetch_add(1, std::memory_order_relaxed);
    }
    void Unlock()
    {
        if (--m_depth > 0)
            return;
        m_owner.store(0, std::memory_order_release);
        pthread_mutex_unlock(&m_mutex);
    }
    uintptr_t Owner() const { return m_owner.load(std::memory_order_acquire); }
    unsigned long Acquired() const { return m_acquired.load(std::memory_order_relaxed); }
    unsigned long Contended() const { return m_contended.load(std::memory_order_relaxed); }

private:
    pthread_mutex_t m_mutex = PTHREAD_MUTEX_INITIALIZER;
    std::atomic<uintptr_t> m_owner{0};
    int m_depth = 0;
    std::atomic<unsigned long> m_acquired{0};
    std::atomic<unsigned long> m_contended{0};
};

struct Guard
{
    explicit Guard(SpinLock &l) : lock(l) { lock.Lock(); }
    ~Guard() { lock.Unlock(); }
    SpinLock &lock;
};

SpinLock s_heap;  // malloc family
SpinLock s_files; // fopen/fdopen/fclose/fflush (open-file list); these call malloc/free inside
SpinLock s_atexit;
} // namespace

extern "C" {
void *__real_malloc(size_t);
void __real_free(void *);
void *__real_calloc(size_t, size_t);
void *__real_realloc(void *, size_t);
int __real_posix_memalign(void **, size_t, size_t);
void *__real_memalign(size_t, size_t);
FILE *__real_fopen(const char *, const char *);
FILE *__real_fdopen(int, const char *);
int __real_fclose(FILE *);
int __real_fflush(FILE *);
int __real___cxa_atexit(void (*)(void *), void *, void *);

}

// ---------------------------------------------------------------------------------------------
// Heap: musl (normal cacheable memory) with a per-thread cache in front.
//
// musl behind one global lock was the download bottleneck (2.2 M lock takes in 105 s, 40% waiting).
// The system allocator (libSceLibcInternal) removed the contention but its memory is slow for the
// CPU in this process (~200 MB/s copies: textures, piece buffers), so it is only a debug option
// (download_options.txt "heap=system"). Instead, blocks up to 64 KB come from per-thread free
// lists by size class (44 classes), refilled from / flushed to per-class global lists in batches;
// only those batch moves and blocks above 64 KB touch musl's lock.
//
// Every block knows where it came from by the word right before it (p-8): kTcMagic|class for the
// cache's blocks, kSysMagic for the system allocator's, anything else is a plain musl block (that
// word is musl's chunk size, never one of the magics). The cache starts in TcacheInit() (first
// thing in main); blocks made before it are plain musl blocks.
namespace
{
// --- size classes: 16..128 by 16, then 4 steps per power of two up to 64 KB
const int kClasses = 44;
const size_t kMaxSmall = 65536;

inline int ClassOf(size_t n)
{
    if (n <= 16)
        return 0;
    if (n <= 128)
        return (int)((n + 15) / 16) - 1;
    size_t m = n - 1;
    int p = 63 - __builtin_clzll((unsigned long long)m); // 2^p <= n-1 < 2^(p+1)
    return 8 + (p - 7) * 4 + (int)((m - ((size_t)1 << p)) >> (p - 2));
}

inline size_t ClassSize(int c)
{
    if (c < 8)
        return (size_t)(c + 1) * 16;
    int p = 7 + (c - 8) / 4, k = (c - 8) % 4;
    return ((size_t)1 << p) + (size_t)(k + 1) * ((size_t)1 << (p - 2));
}

const uint64_t kTcMagic = 0x7C0FFEE5A11C0000ULL; // | class (low byte)
const uint64_t kSysMagic = 0xFEEDFACE5EEDB10CULL;

inline uint64_t Tag(const void *p)
{
    return ((const uint64_t *)p)[-1];
}
inline bool IsTcBlock(const void *p)
{
    return (Tag(p) & ~0xFFULL) == kTcMagic;
}
inline bool IsSysBlock(const void *p)
{
    return Tag(p) == kSysMagic;
}

struct FreeNode
{
    FreeNode *next;
};

// Per-class global pools, each with its own lock.
struct Pool
{
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    FreeNode *head = nullptr;
    size_t count = 0;
};
Pool s_pools[kClasses];

struct ThreadCache
{
    FreeNode *head[kClasses];
    unsigned count[kClasses];
};

pthread_key_t s_cacheKey;
std::atomic<bool> s_tcOn(false);
std::atomic<unsigned long> s_batchFromMusl(0), s_poolWaits(0);

inline unsigned MaxCached(int c)
{
    size_t n = (size_t)64 * 1024 / ClassSize(c); // ~64 KB per class and thread
    return n < 4 ? 4 : n > 128 ? 128 : (unsigned)n;
}
inline size_t PoolCap(int c)
{
    size_t n = (size_t)2 * 1024 * 1024 / ClassSize(c); // ~2 MB per class kept globally
    return n < 16 ? 16 : n;
}

void LockPool(Pool &pool)
{
    if (pthread_mutex_trylock(&pool.mutex) != 0)
    {
        s_poolWaits.fetch_add(1, std::memory_order_relaxed);
        pthread_mutex_lock(&pool.mutex);
    }
}

// A fresh block of class c from musl: [16-byte header][ClassSize(c)].
void *NewTcBlock(int c)
{
    char *m;
    {
        Guard g(s_heap);
        m = (char *)__real_malloc(ClassSize(c) + 16);
    }
    if (!m)
        return nullptr;
    ((uint64_t *)m)[1] = kTcMagic | (uint64_t)c;
    return m + 16;
}

void ReleaseTcBlock(void *p) // back to musl
{
    Guard g(s_heap);
    __real_free((char *)p - 16);
}

void FlushClass(ThreadCache *tc, int c, unsigned keep)
{
    Pool &pool = s_pools[c];
    FreeNode *spill = nullptr;
    LockPool(pool);
    while (tc->count[c] > keep)
    {
        FreeNode *n = tc->head[c];
        tc->head[c] = n->next;
        tc->count[c]--;
        if (pool.count < PoolCap(c))
        {
            n->next = pool.head;
            pool.head = n;
            pool.count++;
        }
        else
        {
            n->next = spill;
            spill = n;
        }
    }
    pthread_mutex_unlock(&pool.mutex);
    while (spill)
    {
        FreeNode *n = spill;
        spill = n->next;
        ReleaseTcBlock(n);
    }
}

void ThreadCacheGone(void *arg)
{
    ThreadCache *tc = (ThreadCache *)arg;
    for (int c = 0; c < kClasses; c++)
        if (tc->count[c])
            FlushClass(tc, c, 0);
    Guard g(s_heap);
    __real_free(tc);
}

ThreadCache *MyCache()
{
    ThreadCache *tc = (ThreadCache *)pthread_getspecific(s_cacheKey);
    if (tc)
        return tc;
    {
        Guard g(s_heap);
        tc = (ThreadCache *)__real_malloc(sizeof(ThreadCache));
    }
    if (!tc)
        return nullptr;
    memset(tc, 0, sizeof(*tc));
    pthread_setspecific(s_cacheKey, tc);
    return tc;
}

void *TcAlloc(size_t n)
{
    int c = ClassOf(n);
    ThreadCache *tc = MyCache();
    if (!tc)
        return NewTcBlock(c);
    if (!tc->head[c])
    {
        // Refill half the cache: from the global pool first, then fresh blocks from musl.
        unsigned want = MaxCached(c) / 2;
        if (want < 1)
            want = 1;
        Pool &pool = s_pools[c];
        LockPool(pool);
        while (pool.head && tc->count[c] < want)
        {
            FreeNode *f = pool.head;
            pool.head = f->next;
            pool.count--;
            f->next = tc->head[c];
            tc->head[c] = f;
            tc->count[c]++;
        }
        pthread_mutex_unlock(&pool.mutex);
        if (!tc->head[c])
        {
            s_batchFromMusl.fetch_add(1, std::memory_order_relaxed);
            for (unsigned i = 0; i < want; i++)
            {
                FreeNode *f = (FreeNode *)NewTcBlock(c);
                if (!f)
                    break;
                f->next = tc->head[c];
                tc->head[c] = f;
                tc->count[c]++;
            }
            if (!tc->head[c])
                return nullptr;
        }
    }
    FreeNode *f = tc->head[c];
    tc->head[c] = f->next;
    tc->count[c]--;
    return f;
}

void TcFree(void *p)
{
    int c = (int)(Tag(p) & 0xFF);
    ThreadCache *tc = MyCache();
    if (!tc || c >= kClasses)
    {
        ReleaseTcBlock(p);
        return;
    }
    FreeNode *f = (FreeNode *)p;
    f->next = tc->head[c];
    tc->head[c] = f;
    if (++tc->count[c] > MaxCached(c))
        FlushClass(tc, c, MaxCached(c) / 2);
}

// --- large blocks (> 64 KB) from direct memory, when the start-up benchmark finds musl's memory
// slow: 64-byte header [phys][mapped size][user size][..][..][..][..][kDirMagic].
const uint64_t kDirMagic = 0xD1EC7B10C5A1E5EDULL;
std::atomic<bool> s_bigDirect(false);
const size_t kDirHeader = 64;

inline bool IsDirBlock(const void *p)
{
    return Tag(p) == kDirMagic;
}

void *DirAlloc(size_t n)
{
    if (n > ((size_t)1 << 36))
        return nullptr;
    off_t phys = 0;
    size_t mapped = (n + kDirHeader + 0xFFFF) & ~(size_t)0xFFFF;
    char *base = (char *)DirectMemoryAlloc(mapped, &phys);
    if (!base)
        return nullptr;
    uint64_t *h = (uint64_t *)base;
    h[0] = (uint64_t)phys;
    h[1] = mapped;
    h[2] = n;
    h[7] = kDirMagic;
    return base + kDirHeader;
}

size_t DirSize(const void *p)
{
    return (size_t)((const uint64_t *)((const char *)p - kDirHeader))[2];
}

void DirFree(void *p)
{
    uint64_t *h = (uint64_t *)((char *)p - kDirHeader);
    h[7] = 0;
    DirectMemoryFree(h, (size_t)h[1], (off_t)h[0]);
}

// --- optional system allocator (debug): 32-byte header [base][size][unused][kSysMagic]
std::atomic<bool> s_sysOn(false);
typedef void *(*MallocFn)(size_t);
typedef void (*FreeFn)(void *);
typedef void *(*ReallocFn)(void *, size_t);
MallocFn s_sysMalloc;
FreeFn s_sysFree;
ReallocFn s_sysRealloc;
const size_t kSysHeader = 32;

struct SysHeader
{
    void *base;
    size_t size;
    uint64_t unused;
    uint64_t magic;
};

inline SysHeader *SysHeaderOf(void *p)
{
    return (SysHeader *)((char *)p - kSysHeader);
}

void *SysAlloc(size_t n, size_t align)
{
    if (n > ((size_t)1 << 40))
        return nullptr;
    size_t extra = align > 16 ? align : 0;
    void *base = s_sysMalloc(n + kSysHeader + extra);
    if (!base)
        return nullptr;
    uintptr_t p = (uintptr_t)base + kSysHeader;
    if (extra)
        p = (p + align - 1) & ~(uintptr_t)(align - 1);
    SysHeader *h = SysHeaderOf((void *)p);
    h->base = base;
    h->size = n;
    h->unused = 0;
    h->magic = kSysMagic;
    return (void *)p;
}

// Usable size of a block we own (for realloc copies); 0 for plain musl blocks (not needed there).
size_t TcSize(const void *p)
{
    return ClassSize((int)(Tag(p) & 0xFF));
}

// Allocation counters (by thread name and by size), read by the download stats.
std::atomic<unsigned long> s_byName[kAllocNameSlots];
std::atomic<unsigned long> s_bySize[kAllocSizeBuckets];

// Sampled return addresses of malloc calls made by the download connections.
const int kCallerSlots = 64;
std::atomic<uintptr_t> s_callerAddr[kCallerSlots];
std::atomic<unsigned long> s_callerHits[kCallerSlots];
std::atomic<unsigned long> s_sampleTick(0);
std::atomic<int> s_dlNameIndex(-2); // -2 unknown yet

void SampleCaller(int name, void *ra)
{
    int dl = s_dlNameIndex.load(std::memory_order_relaxed);
    if (dl == -2 && name >= 0 && strcmp(ThreadNameByIndex(name), "download connection") == 0)
        s_dlNameIndex.store(dl = name);
    if (name != dl || name < 0)
        return;
    uintptr_t a = (uintptr_t)ra;
    for (int i = 0; i < kCallerSlots; i++)
    {
        int slot = (int)((a >> 4) + i) % kCallerSlots;
        uintptr_t cur = s_callerAddr[slot].load(std::memory_order_relaxed);
        if (cur == 0 && s_callerAddr[slot].compare_exchange_strong(cur, a))
            cur = a;
        if (cur == a)
        {
            s_callerHits[slot].fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
}

inline void Count(size_t n, void *ra = nullptr)
{
    int name = CurrentThreadNameIndex();
    if (ra && s_sampleTick.fetch_add(1, std::memory_order_relaxed) % 1000 == 0)
        SampleCaller(name, ra);
    s_byName[name < 0 || name >= kAllocNameSlots - 1 ? kAllocNameSlots - 1 : name].fetch_add(1, std::memory_order_relaxed);
    int b = n <= 16 ? 0 : n <= 64 ? 1 : n <= 256 ? 2 : n <= 1024 ? 3 : n <= 4096 ? 4 : n <= 16384 ? 5 : n <= 65536 ? 6 : n <= 1048576 ? 7 : 8;
    s_bySize[b].fetch_add(1, std::memory_order_relaxed);
}

void *AllocAny(size_t n)
{
    if (s_sysOn.load(std::memory_order_acquire))
    {
        void *p = SysAlloc(n, 16);
        if (p)
            return p;
    }
    if (n <= kMaxSmall && s_tcOn.load(std::memory_order_acquire))
    {
        void *p = TcAlloc(n);
        if (p)
            return p;
    }
    if (n > kMaxSmall && s_bigDirect.load(std::memory_order_acquire))
    {
        void *p = DirAlloc(n);
        if (p)
            return p;
    }
    Guard g(s_heap);
    return __real_malloc(n);
}

void FreeAny(void *p)
{
    if (IsTcBlock(p))
        TcFree(p);
    else if (IsDirBlock(p))
        DirFree(p);
    else if (IsSysBlock(p))
    {
        SysHeader *h = SysHeaderOf(p);
        h->magic = 0;
        s_sysFree(h->base);
    }
    else
    {
        Guard g(s_heap);
        __real_free(p);
    }
}
} // namespace

extern "C" {
void *__wrap_malloc(size_t n)
{
    Count(n, __builtin_return_address(0));
    return AllocAny(n);
}

void __wrap_free(void *p)
{
    if (p)
        FreeAny(p);
}

void *__wrap_calloc(size_t n, size_t size)
{
    if (size && n > (size_t)-1 / size)
        return nullptr;
    Count(n * size, __builtin_return_address(0));
    if (s_sysOn.load(std::memory_order_acquire) || s_bigDirect.load(std::memory_order_acquire) ||
        (n * size <= kMaxSmall && s_tcOn.load(std::memory_order_acquire)))
    {
        void *p = AllocAny(n * size);
        if (p)
            memset(p, 0, n * size);
        return p;
    }
    Guard g(s_heap);
    return __real_calloc(n, size);
}

void *__wrap_realloc(void *p, size_t n)
{
    if (!p)
        return __wrap_malloc(n);
    if (n == 0)
    {
        __wrap_free(p);
        return nullptr;
    }
    Count(n, __builtin_return_address(0));
    if (IsTcBlock(p))
    {
        size_t have = TcSize(p);
        if (n <= have && n > have / 2)
            return p; // still the right class
        void *q = AllocAny(n);
        if (q)
        {
            memcpy(q, p, have < n ? have : n);
            TcFree(p);
        }
        return q;
    }
    if (IsDirBlock(p))
    {
        size_t have = DirSize(p);
        void *q = AllocAny(n);
        if (q)
        {
            memcpy(q, p, have < n ? have : n);
            DirFree(p);
        }
        return q;
    }
    if (IsSysBlock(p))
    {
        SysHeader *h = SysHeaderOf(p);
        void *q = AllocAny(n);
        if (q)
        {
            memcpy(q, p, h->size < n ? h->size : n);
            FreeAny(p);
        }
        return q;
    }
    // A plain musl block stays with musl.
    Guard g(s_heap);
    return __real_realloc(p, n);
}

int __wrap_posix_memalign(void **out, size_t align, size_t n)
{
    if (align < sizeof(void *) || (align & (align - 1)))
        return 22; // EINVAL
    Count(n);
    if (align <= 16)
    {
        *out = AllocAny(n);
        return *out ? 0 : 12;
    }
    if (s_sysOn.load(std::memory_order_acquire))
    {
        void *p = SysAlloc(n, align);
        if (p)
        {
            *out = p;
            return 0;
        }
    }
    Guard g(s_heap);
    return __real_posix_memalign(out, align, n);
}

// SDL's audio driver calls memalign directly.
void *__wrap_memalign(size_t align, size_t n)
{
    if (align < sizeof(void *))
        align = sizeof(void *);
    if (align > 16 && !s_sysOn.load(std::memory_order_acquire))
    {
        // musl's posix_memalign calls memalign: go straight to it (the lock is recursive).
        Count(n);
        Guard g(s_heap);
        return __real_memalign(align, n);
    }
    void *p = nullptr;
    return __wrap_posix_memalign(&p, align, n) == 0 ? p : nullptr;
}

FILE *__wrap_fopen(const char *path, const char *mode)
{
    Guard g(s_files);
    return __real_fopen(path, mode);
}

FILE *__wrap_fdopen(int fd, const char *mode)
{
    Guard g(s_files);
    return __real_fdopen(fd, mode);
}

int __wrap_fclose(FILE *f)
{
    Guard g(s_files);
    return __real_fclose(f);
}

int __wrap_fflush(FILE *f)
{
    if (f)
        return __real_fflush(f); // a single stream: no shared list involved
    Guard g(s_files);
    return __real_fflush(f);
}

int __wrap___cxa_atexit(void (*fn)(void *), void *arg, void *dso)
{
    Guard g(s_atexit);
    return __real___cxa_atexit(fn, arg, dso);
}
}

// Watchdog diagnostics (lock-free reads).
uintptr_t LibcHeapLockOwner()
{
    return s_heap.Owner();
}
uintptr_t LibcFileLockOwner()
{
    return s_files.Owner();
}
unsigned long LibcHeapLockCount()
{
    return s_heap.Acquired();
}
unsigned long LibcHeapLockContended()
{
    return s_heap.Contended();
}

std::string LibcMemoryReport()
{
    typedef int (*AvailDirectFn)(off_t, off_t, size_t, off_t *, size_t *);
    typedef int (*AvailFlexFn)(size_t *);
    size_t total = sceKernelGetDirectMemorySize();
    off_t phys = 0;
    size_t largest = 0, flexible = 0;
    int a = ((AvailDirectFn)(void *)sceKernelAvailableDirectMemorySize)(0, (off_t)total, 0, &phys, &largest);
    int f = ((AvailFlexFn)(void *)sceKernelAvailableFlexibleMemorySize)(&flexible);
    char buf[160];
    snprintf(buf, sizeof(buf), "direct memory %zu MB total, largest free block %zu MB (rc 0x%08X); flexible free %zu MB (rc 0x%08X)",
             total >> 20, largest >> 20, (unsigned)a, flexible >> 20, (unsigned)f);
    return buf;
}

bool LibcHeapInit(char *report, size_t reportSize)
{
    const char *paths[] = {"libSceLibcInternal.sprx", "/system/common/lib/libSceLibcInternal.sprx"};
    int handle = -1;
    for (const char *path : paths)
    {
        handle = (int)sceKernelLoadStartModule(path, 0, nullptr, 0, nullptr, nullptr);
        if (handle >= 0)
            break;
    }
    void *m = nullptr, *f = nullptr, *r = nullptr;
    if (handle >= 0)
    {
        sceKernelDlsym(handle, "malloc", &m);
        sceKernelDlsym(handle, "free", &f);
        sceKernelDlsym(handle, "realloc", &r);
    }
    bool ok = m && f && r;
    if (ok)
    {
        // Round trip before switching: allocate, write, grow, free.
        char *t = (char *)((MallocFn)m)(64);
        ok = t != nullptr;
        if (ok)
        {
            memset(t, 0x5A, 64);
            char *g = (char *)((ReallocFn)r)(t, 4096);
            ok = g && g[63] == 0x5A;
            ((FreeFn)f)(g ? g : t);
        }
    }
    if (ok)
    {
        s_sysMalloc = (MallocFn)m;
        s_sysFree = (FreeFn)f;
        s_sysRealloc = (ReallocFn)r;
        s_sysOn.store(true, std::memory_order_release);
    }
    snprintf(report, reportSize, "heap: %s (libSceLibcInternal handle 0x%X, malloc %p, free %p, realloc %p)",
             ok ? "system allocator (debug option; musl blocks made before keep going to musl)" : "musl + per-thread cache (system allocator unavailable)",
             (unsigned)handle, m, f, r);
    return ok;
}

void AllocCountersRead(AllocCounters *out)
{
    for (int i = 0; i < kAllocNameSlots; i++)
        out->byName[i] = s_byName[i].load(std::memory_order_relaxed);
    for (int i = 0; i < kAllocSizeBuckets; i++)
        out->bySize[i] = s_bySize[i].load(std::memory_order_relaxed);
}

bool TcacheInit()
{
    if (s_tcOn.load())
        return true;
    if (pthread_key_create(&s_cacheKey, ThreadCacheGone) != 0)
        return false;
    s_tcOn.store(true, std::memory_order_release);
    return true;
}

unsigned long LibcHeapBatches()
{
    return s_batchFromMusl.load(std::memory_order_relaxed);
}

unsigned long LibcHeapPoolWaits()
{
    return s_poolWaits.load(std::memory_order_relaxed);
}

// Self-check of the size classes (host test).
bool TcacheClassesOk()
{
    for (size_t n = 1; n <= kMaxSmall; n++)
    {
        int c = ClassOf(n);
        if (c < 0 || c >= kClasses || ClassSize(c) < n || (c > 0 && ClassSize(c - 1) >= n))
            return false;
    }
    return ClassOf(kMaxSmall) == kClasses - 1;
}

extern "C" char __text_start[];

std::string LibcTopAllocCallers(int n)
{
    struct Hit
    {
        uintptr_t addr;
        unsigned long hits;
    };
    Hit hits[kCallerSlots];
    int count = 0;
    for (int i = 0; i < kCallerSlots; i++)
    {
        uintptr_t a = s_callerAddr[i].load();
        if (a)
            hits[count++] = Hit{a, s_callerHits[i].load()};
    }
    std::string out;
    for (int k = 0; k < n && count > 0; k++)
    {
        int best = 0;
        for (int i = 1; i < count; i++)
            if (hits[i].hits > hits[best].hits)
                best = i;
        char buf[64];
        // __text_start is 0 in build/fpkgi-v2.elf: ELF address = runtime address - __text_start.
        snprintf(buf, sizeof(buf), "%s0x%llx x%lu", out.empty() ? "" : ", ",
                 (unsigned long long)(hits[best].addr - (uintptr_t)__text_start), hits[best].hits);
        out += buf;
        hits[best] = hits[--count];
    }
    return out.empty() ? "none sampled" : out;
}

void LibcLargeBlocksFromDirectMemory(bool on)
{
    s_bigDirect.store(on, std::memory_order_release);
}
