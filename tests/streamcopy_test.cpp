// Host test for src/streamcopy.hpp: the SSE4.1 streaming copy against memcpy for sizes and alignments around the 64-byte lines.
#include "../src/streamcopy.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <vector>

int main()
{
    int fails = 0;
    const size_t kMax = 70000;
    uint8_t *src = (uint8_t *)aligned_alloc(64, kMax + 128), *dst = (uint8_t *)aligned_alloc(64, kMax + 128);
    srand(3);
    for (size_t i = 0; i < kMax + 128; i++)
        src[i] = (uint8_t)rand();
    const size_t sizes[] = {0, 1, 15, 16, 17, 63, 64, 65, 127, 128, 129, 1000, 4096, 65536, 65537, 69999, 3000};
    for (size_t n : sizes)
        for (size_t so = 0; so < 24; so += (so < 4 ? 1 : 7))
            for (size_t dof = 0; dof < 24; dof += (dof < 4 ? 1 : 9))
            {
                for (size_t i = 0; i < n + 64; i++)
                    dst[dof + i] = 0xCC;
                StreamCopy(dst + dof, src + so, n);
                bool ok = n == 0 || memcmp(dst + dof, src + so, n) == 0;
                for (size_t i = n; i < n + 8; i++)
                    ok = ok && dst[dof + i] == 0xCC; // nothing written past the end
                if (!ok)
                {
                    printf("FAIL size %zu src+%zu dst+%zu\n", n, so, dof);
                    fails++;
                }
            }
    free(src);
    free(dst);
    if (fails)
        return 1;
    printf("streamcopy_test: ok\n");
    return 0;
}
