// Host test for src/arena.hpp: the allocator behind AvPlayer's memory callbacks (alignment, no overlap, coalescing, exhaustion).
#include "../src/arena.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

static int s_failed = 0;
#define CHECK(cond)                                                      \
    do                                                                   \
    {                                                                    \
        if (!(cond))                                                     \
        {                                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            s_failed++;                                                  \
        }                                                                \
    } while (0)

struct Block
{
    uint8_t *p;
    size_t n;
    uint8_t fill;
};

int main()
{
    const size_t kSize = 64 * 1024 * 1024, kAlign2M = 2 * 1024 * 1024;
    uint8_t *raw = (uint8_t *)aligned_alloc(kAlign2M, kSize);
    Arena a;
    a.Init(raw, kSize);

    // Alignment, exhaustion and a full release.
    void *p1 = a.Alloc(2 * 1024 * 1024, 19 * 1024 * 1024);
    void *p2 = a.Alloc(256, 3493888);
    void *p3 = a.Alloc(1, 1);
    CHECK(p1 && p2 && p3);
    CHECK(((uintptr_t)p1 & (kAlign2M - 1)) == 0 && ((uintptr_t)p2 & 255) == 0 && ((uintptr_t)p3 & 63) == 0);
    CHECK(a.Alloc(16, kSize) == nullptr && a.Failures() == 1);
    CHECK(a.Contains(p1, 1) && !a.Contains(raw + kSize, 1) && !a.Contains(raw - 1, 1));
    a.Free(p2);
    a.Free(p1);
    a.Free(p3);
    a.Free(p3);                    // twice: ignored
    a.Free(raw + 123456);          // not a block: ignored
    CHECK(a.Used() == 0);
    void *whole = a.Alloc(2 * 1024 * 1024, kSize); // everything is one free range again
    CHECK(whole == raw);
    a.Free(whole);

    // Random allocations and frees: blocks never overlap, contents survive, memory comes back.
    srand(7);
    std::vector<Block> live;
    for (int step = 0; step < 200000; step++)
    {
        if (live.empty() || (rand() % 100) < 55)
        {
            size_t n = 1 + (size_t)(rand() % 100 == 0 ? rand() % (4 * 1024 * 1024) : rand() % 20000);
            size_t align = (size_t)1 << (rand() % 12);
            uint8_t *p = (uint8_t *)a.Alloc(align, n);
            if (!p)
                continue;
            CHECK(((uintptr_t)p & (align < 64 ? 63 : align - 1)) == 0);
            uint8_t f = (uint8_t)(rand() & 0xFF);
            memset(p, f, n);
            live.push_back(Block{p, n, f});
        }
        else
        {
            size_t i = (size_t)rand() % live.size();
            Block b = live[i];
            bool ok = true;
            for (size_t k = 0; k < b.n && ok; k += 97)
                ok = b.p[k] == b.fill;
            CHECK(ok);
            a.Free(b.p);
            live[i] = live.back();
            live.pop_back();
        }
    }
    for (const Block &b : live)
        a.Free(b.p);
    CHECK(a.Used() == 0);
    void *again = a.Alloc(2 * 1024 * 1024, kSize);
    CHECK(again == raw); // fully coalesced
    a.Free(again);
    CHECK(a.Peak() > 0 && a.Allocs() > 1000);

    free(raw);
    if (s_failed)
        return 1;
    printf("arena_test: ok\n");
    return 0;
}
