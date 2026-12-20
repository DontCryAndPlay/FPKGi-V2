// Start-up memory benchmark (console diagnostics): is heap memory as fast for the CPU as the
// eboot's own .bss? Downloads, disk writes and drawing were all several times slower than the 1.x
// PRX on the same console, without lock contention or network limits.
#include "membench.hpp"
#include "log.hpp"
#include "threads.hpp"

#include <stdint.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <orbis/libkernel.h>
extern "C" {
#include <polarssl/aesni.h>
}
#include <polarssl/gcm.h>
#include <SDL2/SDL.h>
#include "util.hpp"

extern "C" int RawClockGettime(int freeBsdId, struct timespec *ts);

namespace
{
const size_t kSize = 4 * 1024 * 1024;
alignas(64) unsigned char s_bss[2 * kSize];

int64_t NowUs()
{
    return (int64_t)sceKernelGetProcessTime();
}

struct Speeds
{
    double write, read, copy, gcm; // MB/s, 0 = not measured
};

double Mbps(size_t bytes, int64_t us)
{
    return us > 0 ? bytes / 1048576.0 * 1e6 / us : 0;
}

// buf: 2 * size bytes (copy goes from the first half to the second).
Speeds Measure(unsigned char *buf, size_t size, bool gcm)
{
    Speeds s = {0, 0, 0, 0};
    const int rounds = size >= kSize ? 4 : 64;
    int64_t t = NowUs();
    for (int r = 0; r < rounds; r++)
        memset(buf, r, 2 * size);
    s.write = Mbps(2 * size * rounds, NowUs() - t);

    volatile uint64_t sink = 0;
    t = NowUs();
    for (int r = 0; r < rounds; r++)
    {
        const uint64_t *p = (const uint64_t *)buf;
        uint64_t sum = 0;
        for (size_t i = 0; i < size / 8; i++)
            sum += p[i];
        sink += sum;
    }
    s.read = Mbps(size * rounds, NowUs() - t);

    t = NowUs();
    for (int r = 0; r < rounds; r++)
        memcpy(buf + size, buf, size);
    s.copy = Mbps(size * rounds, NowUs() - t);

    if (gcm)
    {
        gcm_context ctx;
        unsigned char key[16] = {1, 2, 3}, iv[12] = {4, 5, 6}, tag[16];
        if (gcm_init(&ctx, POLARSSL_CIPHER_ID_AES, key, 128) == 0)
        {
            t = NowUs();
            gcm_crypt_and_tag(&ctx, GCM_DECRYPT, size, iv, sizeof(iv), nullptr, 0, buf, buf + size, sizeof(tag), tag);
            s.gcm = Mbps(size, NowUs() - t);
            gcm_free(&ctx);
        }
    }
    (void)sink;
    return s;
}

void Report(const char *what, const Speeds &s)
{
    if (s.gcm > 0)
        LogFmt(LOG_INFO, "Memory benchmark %-28s write %7.0f MB/s, read %7.0f MB/s, memcpy %7.0f MB/s, AES-128-GCM %6.1f MB/s", what,
               s.write, s.read, s.copy, s.gcm);
    else
        LogFmt(LOG_INFO, "Memory benchmark %-28s write %7.0f MB/s, read %7.0f MB/s, memcpy %7.0f MB/s", what, s.write, s.read, s.copy);
}

typedef int (*AllocDirectFn)(off_t, off_t, size_t, size_t, int, off_t *);
typedef int (*MapDirectFn)(void **, size_t, int, int, off_t, size_t);
} // namespace

// Direct memory, WB_ONION (CPU cached), mapped read/write for the CPU. Returns null on failure.
void *DirectMemoryAlloc(size_t size, off_t *physOut)
{
    const size_t align = 64 * 1024;
    size = (size + align - 1) & ~(align - 1);
    off_t phys = 0;
    int rc = ((AllocDirectFn)(void *)sceKernelAllocateDirectMemory)(0, (off_t)sceKernelGetDirectMemorySize(), size, align,
                                                                    0 /* SCE_KERNEL_WB_ONION */, &phys);
    if (rc != 0)
        return nullptr;
    void *addr = nullptr;
    rc = ((MapDirectFn)(void *)sceKernelMapDirectMemory)(&addr, size, 0x03 /* CPU read|write */, 0, phys, align);
    if (rc != 0)
    {
        sceKernelReleaseDirectMemory(phys, size);
        return nullptr;
    }
    *physOut = phys;
    return addr;
}

void DirectMemoryFree(void *addr, size_t size, off_t phys)
{
    const size_t align = 64 * 1024;
    size = (size + align - 1) & ~(align - 1);
    munmap(addr, size);
    sceKernelReleaseDirectMemory(phys, size);
}

MemBenchResult RunMemoryBenchmark()
{
    MemBenchResult result = {0, 0, 0};
    LogFmt(LOG_INFO, "PolarSSL: AES-NI %s, PCLMULQDQ %s (aesni_supports)", aesni_supports(POLARSSL_AESNI_AES) ? "yes" : "no",
           aesni_supports(POLARSSL_AESNI_CLMUL) ? "yes" : "no");
    {
        // Clock check: SDL_GetTicks looked frozen on the console (spinners, waves).
        int64_t n0 = NowMs();
        Uint32 t0 = SDL_GetTicks();
        uint64_t p0 = sceKernelGetProcessTime();
        struct timespec v0, v1;
        RawClockGettime(1, &v0); // FreeBSD CLOCK_VIRTUAL: what CLOCK_MONOTONIC used to reach
        SDL_Delay(100);
        RawClockGettime(1, &v1);
        LogFmt(LOG_INFO, "Clock check over SDL_Delay(100): monotonic (wrapped) %lld ms, SDL_GetTicks %u ms, sceKernelGetProcessTime %llu ms, "
                         "FreeBSD CLOCK_VIRTUAL %lld ms",
               (long long)(NowMs() - n0), (unsigned)(SDL_GetTicks() - t0), (unsigned long long)((sceKernelGetProcessTime() - p0) / 1000),
               (long long)((v1.tv_sec - v0.tv_sec) * 1000 + (v1.tv_nsec - v0.tv_nsec) / 1000000));
    }
    Speeds bss = Measure(s_bss, kSize, true);
    Report("(b) .bss 4 MB:", bss);
    result.bssRead = bss.read;

    unsigned char *heap = (unsigned char *)malloc(2 * kSize);
    if (heap)
    {
        Speeds s = Measure(heap, kSize, true);
        Report("(a) malloc 4 MB:", s);
        result.heapRead = s.read;
        free(heap);
    }

    // (c) stack, on a thread with the usual 4 MB stack.
    ThreadHandle h;
    if (StartJoinableThread(h, "memory benchmark", [] {
            alignas(64) unsigned char stackBuf[2 * 128 * 1024];
            Report("(c) stack 2x128 KB:", Measure(stackBuf, sizeof(stackBuf) / 2, false));
        }))
        JoinThread(h);

    void *anon = mmap(nullptr, 2 * kSize, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (anon != MAP_FAILED)
    {
        Report("(e) mmap anonymous 4 MB:", Measure((unsigned char *)anon, kSize, false));
        munmap(anon, 2 * kSize);
    }

    off_t phys = 0;
    void *direct = DirectMemoryAlloc(2 * kSize, &phys);
    if (direct)
    {
        Speeds s = Measure((unsigned char *)direct, kSize, true);
        Report("(d) direct memory WB_ONION 4 MB:", s);
        result.directRead = s.read;
        DirectMemoryFree(direct, 2 * kSize, phys);
    }
    else
        LogFmt(LOG_INFO, "Memory benchmark (d) direct memory: allocation failed");
    return result;
}
