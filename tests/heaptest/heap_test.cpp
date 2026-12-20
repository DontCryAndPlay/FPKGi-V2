// Host test of src/libc_locks.cpp. glibc stands in for musl (__real_*), and a canary-checked
// allocator stands in for the system one, so a block freed by the wrong allocator aborts.
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <chrono>
#include <thread>
#include <vector>
#include "../../src/threads.hpp"

extern "C" void *__real_malloc(size_t);
extern "C" void __real_free(void *);
extern "C" void *__real_realloc(void *, size_t);

static const uint64_t kCanary = 0xC0FFEE0DDF00D123ULL;
static void *SysMalloc(size_t n)
{
    char *p = (char *)__real_malloc(n + 64);
    *(uint64_t *)p = kCanary;
    return p + 64;
}
static void SysFree(void *q)
{
    if (!q)
        return;
    char *p = (char *)q - 64;
    if (*(uint64_t *)p != kCanary)
    {
        printf("system free got a block it didn't allocate\n");
        abort();
    }
    *(uint64_t *)p = 0;
    __real_free(p);
}
static void *SysRealloc(void *q, size_t n)
{
    if (!q)
        return SysMalloc(n);
    char *p = (char *)q - 64;
    if (*(uint64_t *)p != kCanary)
        abort();
    p = (char *)__real_realloc(p, n + 64);
    return p ? p + 64 : nullptr;
}

extern "C" uint32_t sceKernelLoadStartModule(const char *, size_t, const void *, uint32_t, void *, void *) { return 2; }
extern "C" int32_t sceKernelDlsym(int32_t, const char *name, void **addr)
{
    *addr = !strcmp(name, "malloc") ? (void *)SysMalloc : !strcmp(name, "free") ? (void *)SysFree
            : !strcmp(name, "realloc") ? (void *)SysRealloc : nullptr;
    return *addr ? 0 : -1;
}
extern "C" size_t sceKernelGetDirectMemorySize() { return 0; }
extern "C" int32_t sceKernelAvailableDirectMemorySize(off_t, off_t, size_t, off_t *, size_t *) { return 0; }
extern "C" int32_t sceKernelAvailableFlexibleMemorySize(size_t *) { return 0; }
void *DirectMemoryAlloc(size_t, off_t *) { return nullptr; }
void DirectMemoryFree(void *, size_t, off_t) {}
extern "C" int sceKernelInstallExceptionHandler(int, void (*)(int, void *)) { return 0; }

static double Bench(int threads, int iterations)
{
    auto start = std::chrono::steady_clock::now();
    std::vector<std::thread> ts;
    for (int t = 0; t < threads; t++)
        ts.emplace_back([iterations, t] {
            std::vector<void *> live(64, nullptr);
            unsigned x = 12345 + t;
            for (int i = 0; i < iterations; i++)
            {
                x = x * 1103515245 + 12345;
                int slot = (x >> 8) % 64;
                free(live[slot]);
                live[slot] = malloc(16 + (x >> 16) % 4000);
            }
            for (void *p : live)
                free(p);
        });
    for (auto &t : ts)
        t.join();
    double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return threads * (double)iterations / s / 1e6;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "bench"))
    {
        bool cache = argc > 2 && !strcmp(argv[2], "cache");
        if (cache)
            TcacheInit();
        printf("throughput, 8 threads, %s: %.1f M malloc+free/s\n", cache ? "musl stand-in + per-thread cache" : "lock only",
               Bench(8, 2000000));
        return 0;
    }
    if (!TcacheClassesOk())
        return printf("size classes wrong\n"), 1;

    // Blocks made before the cache starts (plain "musl" blocks) must keep going to musl.
    std::vector<void *> early;
    for (int i = 0; i < 1000; i++)
    {
        void *p = malloc(i * 7 + 1);
        memset(p, i & 0xFF, i * 7 + 1);
        early.push_back(p);
    }
    void *alignedEarly = nullptr;
    if (posix_memalign(&alignedEarly, 256, 1000))
        return 1;
    TcacheInit();
    for (int i = 0; i < 1000; i += 2)
    {
        early[i] = realloc(early[i], i * 7 + 500);
        if (((unsigned char *)early[i])[i * 7] != (i & 0xFF))
            return printf("realloc lost data\n"), 1;
    }
    // Cached blocks: realloc keeps data across classes.
    char *g = (char *)malloc(10);
    memcpy(g, "abcdefghi", 10);
    g = (char *)realloc(g, 50000);
    if (strcmp(g, "abcdefghi"))
        return printf("cache realloc lost data\n"), 1;
    g = (char *)realloc(g, 200000); // to a plain musl block
    if (strcmp(g, "abcdefghi"))
        return printf("realloc to musl lost data\n"), 1;
    free(g);

    // Blocks allocated in one thread and freed in another.
    std::vector<void *> handoff;
    std::thread producer([&] {
        for (int i = 0; i < 20000; i++)
            handoff.push_back(malloc(i % 3000 + 1));
    });
    producer.join();
    std::thread consumer([&] {
        for (void *p : handoff)
            free(p);
    });
    consumer.join();

    // The system allocator (debug option) on top: blocks of all three origins coexist.
    void *cachedBefore = malloc(100);
    char report[256];
    bool ok = LibcHeapInit(report, sizeof(report));
    printf("%s -> %d\n", report, ok);
    for (int i = 1; i < 1000; i += 2)
    {
        early[i] = realloc(early[i], i * 7 + 500);
        if (((unsigned char *)early[i])[i * 7] != (i & 0xFF))
            return printf("realloc lost data\n"), 1;
    }
    for (void *p : early)
        free(p);
    free(alignedEarly);
    free(cachedBefore);

    std::vector<std::thread> ts;
    for (int t = 0; t < 8; t++)
        ts.emplace_back([] {
            for (int i = 0; i < 100000; i++)
            {
                std::string s(i % 300, 'x');
                char *p = (char *)calloc(1, i % 5000 + 1);
                if (p[i % 5000])
                    abort();
                p = (char *)realloc(p, i % 7000 + 1);
                void *q = nullptr;
                if (posix_memalign(&q, 64 << (i % 4), 128) || ((uintptr_t)q & ((64 << (i % 4)) - 1)))
                    abort();
                void *m = memalign(32, 77);
                free(m);
                free(q);
                free(p);
            }
        });
    for (auto &t : ts)
        t.join();
    printf("OK\n");
    return 0;
}
